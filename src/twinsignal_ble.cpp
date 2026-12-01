// TwinSignal BLE, NVS Persistence, and TSOT Dual-Slot OTA Implementation
// SPDX-License-Identifier: Apache-2.0

#if defined(ARDUINO_ARCH_ESP32)

#include "twinsignal_ble.h"
#include <Arduino.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include <esp_system.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/sha256.h>
#include <mbedtls/md.h>
#include "twinsignal_auth_session.h"
#include "twinsignal_ota_policy.h"
#include <atomic>
#include <string.h>

namespace TwinSignalBle {

namespace {

static constexpr const char* NVS_NAMESPACE = "twinsignal";
static constexpr uint32_t NVS_MAGIC = 0x54534331u; // "TSC1"
static constexpr size_t CMD_QUEUE_CAP = 16;

Preferences s_prefs;
bool s_nvsLoaded = false;
uint8_t s_nvsSaveCount = 0;
uint8_t s_nvsErrorCount = 0;

NimBLEServer* s_server = nullptr;
NimBLECharacteristic* s_liveChar = nullptr;
NimBLECharacteristic* s_diagChar = nullptr;
NimBLECharacteristic* s_cmdChar = nullptr;
NimBLECharacteristic* s_resChar = nullptr;
NimBLECharacteristic* s_snapChar = nullptr;
NimBLECharacteristic* s_capsChar = nullptr;
NimBLECharacteristic* s_identChar = nullptr;
NimBLECharacteristic* s_authChallengeChar = nullptr;
NimBLECharacteristic* s_authProofChar = nullptr;
NimBLECharacteristic* s_authStatusChar = nullptr;

std::atomic<bool> s_connected{false};
std::atomic<uint16_t> s_connHandle{BLE_HS_CONN_HANDLE_NONE};
std::atomic<bool> s_liveSub{false};
std::atomic<bool> s_diagSub{false};
std::atomic<bool> s_resSub{false};
std::atomic<bool> s_authSub{false};

struct QueuedCmd {
  uint8_t data[244];
  uint8_t len;
  uint16_t connHandle;
  uint32_t counter;
  uint8_t rejectionStatus;
};

portMUX_TYPE s_queueMux = portMUX_INITIALIZER_UNLOCKED;
QueuedCmd s_cmdQueue[CMD_QUEUE_CAP];
volatile size_t s_qHead = 0;
volatile size_t s_qTail = 0;
volatile size_t s_qCount = 0;

uint16_t s_liveSeq = 0;
uint16_t s_diagSeq = 0;
uint32_t s_lastLiveMs = 0;
uint32_t s_lastDiagMs = 0;
uint32_t s_lastAdvCheckMs = 0;

// --- OTA State (TSOT) -------------------------------------------------------
enum class OtaState : uint8_t { Idle = 0, Active = 1, RebootPending = 2 };
OtaState s_otaState = OtaState::Idle;
uint32_t s_otaTotalSize = 0;
uint32_t s_otaBytesWritten = 0;
uint16_t s_otaExpectedChunk = 0;
uint32_t s_otaRunningCrc32 = 0xFFFFFFFFu;
uint8_t s_otaTrailer[76] = {0};
size_t s_otaTrailerLen = 0;
// Leading ESP app image header bytes of the incoming package, buffered until
// the chip-id field (offset 12..13) has arrived for early target validation.
uint8_t s_otaHeaderBuf[16] = {0};
size_t s_otaHeaderLen = 0;
bool s_otaHeaderChecked = false;
uint32_t s_otaRebootAtMs = 0;
bool s_otaRebootScheduled = false;
esp_ota_handle_t s_otaHandle = 0;
const esp_partition_t* s_otaPartition = nullptr;
mbedtls_sha256_context s_shaCtx;
bool s_shaActive = false;
TwinSignalSecurity::AuthSession s_authSession;
uint8_t s_authKey[TWINSIGNAL_AUTH_KEY_BYTES] = {0};
uint32_t s_authPasskey = 0;
bool s_authCredentialProvisioned = false;
uint8_t s_deviceId[6] = {0};
static constexpr uint32_t AUTH_NVS_MAGIC = 0x54534132u; // "TSA2"
static char s_serialLine[96] = {0};
static size_t s_serialLineLen = 0;
static bool s_authConfigChanged = false;

static void publishSnapshotAndCaps(const TwinSignalRuntimeConfig& cfg);

static inline uint16_t readU16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static inline uint32_t readU32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

static void writeU32(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>(value);
  p[1] = static_cast<uint8_t>(value >> 8);
  p[2] = static_cast<uint8_t>(value >> 16);
  p[3] = static_cast<uint8_t>(value >> 24);
}

static bool verifyAuthProof(
    const uint8_t* key, size_t keyLen, const uint8_t* message, size_t messageLen,
    const uint8_t proof[TWINSIGNAL_AUTH_PROOF_BYTES]
) {
  if (key == nullptr || keyLen != TWINSIGNAL_AUTH_KEY_BYTES || message == nullptr || proof == nullptr) return false;
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (info == nullptr) return false;
  uint8_t expected[TWINSIGNAL_AUTH_PROOF_BYTES] = {0};
  const int rc = mbedtls_md_hmac(info, key, keyLen, message, messageLen, expected);
  uint8_t diff = 0;
  if (rc == 0) {
    for (size_t i = 0; i < sizeof(expected); ++i) diff |= static_cast<uint8_t>(expected[i] ^ proof[i]);
  } else {
    diff = 1;
  }
  memset(expected, 0, sizeof(expected));
  return diff == 0;
}

static bool loadAuthCredential() {
  Preferences authPrefs;
  if (!authPrefs.begin("tsauth", true)) return false;
  const bool shapeOk = authPrefs.getUInt("magic", 0) == AUTH_NVS_MAGIC &&
      authPrefs.getBytesLength("key") == sizeof(s_authKey);
  uint8_t candidate[TWINSIGNAL_AUTH_KEY_BYTES] = {0};
  const size_t copied = shapeOk ? authPrefs.getBytes("key", candidate, sizeof(candidate)) : 0;
  const uint32_t passkey = authPrefs.getUInt("pin", 0xFFFFFFFFu);
  authPrefs.end();
  uint8_t nonZero = 0;
  for (uint8_t byte : candidate) nonZero |= byte;
  if (copied != sizeof(candidate) || nonZero == 0 || passkey > 999999u) {
    memset(candidate, 0, sizeof(candidate));
    return false;
  }
  memcpy(s_authKey, candidate, sizeof(s_authKey));
  memset(candidate, 0, sizeof(candidate));
  s_authPasskey = passkey;
  return true;
}

static bool storeAuthCredential(const uint8_t key[TWINSIGNAL_AUTH_KEY_BYTES], uint32_t passkey) {
  if (key == nullptr || passkey > 999999u) return false;
  uint8_t nonZero = 0;
  for (size_t i = 0; i < TWINSIGNAL_AUTH_KEY_BYTES; ++i) nonZero |= key[i];
  if (nonZero == 0) return false;
  Preferences authPrefs;
  if (!authPrefs.begin("tsauth", false)) return false;
  const bool ok = authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
      authPrefs.putBytes("key", key, TWINSIGNAL_AUTH_KEY_BYTES) == TWINSIGNAL_AUTH_KEY_BYTES &&
      authPrefs.putUInt("pin", passkey) == sizeof(uint32_t);
  authPrefs.end();
  if (!ok) return false;
  memcpy(s_authKey, key, sizeof(s_authKey));
  s_authPasskey = passkey;
  s_authCredentialProvisioned = true;
  NimBLEDevice::setSecurityPasskey(s_authPasskey);
  return true;
}

static bool clearAuthCredential() {
  Preferences authPrefs;
  if (!authPrefs.begin("tsauth", false)) return false;
  const bool ok = authPrefs.remove("magic") && authPrefs.remove("key") && authPrefs.remove("pin");
  authPrefs.end();
  if (!ok) return false;
  memset(s_authKey, 0, sizeof(s_authKey));
  s_authPasskey = 0;
  s_authCredentialProvisioned = false;
  s_authSession.reset();
  if (NimBLEDevice::isInitialized()) NimBLEDevice::setSecurityPasskey(0);
  return true;
}

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool parseHexCredential(const char* text, uint8_t key[TWINSIGNAL_AUTH_KEY_BYTES]) {
  if (text == nullptr || strlen(text) != TWINSIGNAL_AUTH_KEY_BYTES * 2) return false;
  for (size_t i = 0; i < TWINSIGNAL_AUTH_KEY_BYTES; ++i) {
    const int hi = hexNibble(text[i * 2]);
    const int lo = hexNibble(text[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    key[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

static void processProvisioningLine(const char* line) {
  if (strcmp(line, "TSAUTH STATUS") == 0) {
    Serial.println(s_authCredentialProvisioned ? "TSAUTH STATUS PROVISIONED" : "TSAUTH STATUS UNPROVISIONED");
    return;
  }
  static constexpr const char* SET_PREFIX = "TSAUTH SET ";
  if (strncmp(line, SET_PREFIX, strlen(SET_PREFIX)) == 0) {
    const char* payload = line + strlen(SET_PREFIX);
    const char* separator = strchr(payload, ' ');
    uint8_t key[TWINSIGNAL_AUTH_KEY_BYTES] = {0};
    if (s_connected.load(std::memory_order_acquire) || s_authCredentialProvisioned || separator == nullptr ||
        strlen(separator + 1) != 6) {
      Serial.println("TSAUTH SET DENIED");
      return;
    }
    char hex[TWINSIGNAL_AUTH_KEY_BYTES * 2 + 1] = {0};
    const size_t hexLen = static_cast<size_t>(separator - payload);
    if (hexLen != sizeof(hex) - 1) {
      Serial.println("TSAUTH SET INVALID");
      return;
    }
    memcpy(hex, payload, hexLen);
    uint32_t passkey = 0;
    for (const char* digit = separator + 1; *digit; ++digit) {
      if (*digit < '0' || *digit > '9') {
        Serial.println("TSAUTH SET INVALID");
        return;
      }
      passkey = passkey * 10u + static_cast<uint32_t>(*digit - '0');
    }
    if (!parseHexCredential(hex, key)) {
      Serial.println("TSAUTH SET INVALID");
      memset(key, 0, sizeof(key));
      return;
    }
    const bool ok = storeAuthCredential(key, passkey);
    memset(key, 0, sizeof(key));
    memset(hex, 0, sizeof(hex));
    s_authConfigChanged = ok;
    Serial.println(ok ? "TSAUTH SET OK" : "TSAUTH SET STORAGE_ERROR");
    return;
  }
  if (strcmp(line, "TSAUTH CLEAR OWNER") == 0) {
    if (s_connected.load(std::memory_order_acquire)) {
      Serial.println("TSAUTH CLEAR DENIED: disconnect BLE first");
      return;
    }
    const bool ok = clearAuthCredential();
    s_authConfigChanged = ok;
    Serial.println(ok ? "TSAUTH CLEAR OK" : "TSAUTH CLEAR STORAGE_ERROR");
    return;
  }
  Serial.println("TSAUTH ERROR: unknown command");
}

static void pollProvisioningSerial() {
  while (Serial.available() > 0) {
    const int readValue = Serial.read();
    if (readValue < 0) break;
    const char c = static_cast<char>(readValue);
    if (c == '\r') continue;
    if (c == '\n') {
      s_serialLine[s_serialLineLen] = '\0';
      if (s_serialLineLen > 0) processProvisioningLine(s_serialLine);
      memset(s_serialLine, 0, sizeof(s_serialLine));
      s_serialLineLen = 0;
    } else if (s_serialLineLen + 1 < sizeof(s_serialLine)) {
      s_serialLine[s_serialLineLen++] = c;
    } else {
      memset(s_serialLine, 0, sizeof(s_serialLine));
      s_serialLineLen = 0;
      Serial.println("TSAUTH ERROR: line too long");
    }
  }
}

static uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc;
}

static bool verifyTsotSignature(const uint8_t sha256[32], const uint8_t sig64[64]) {
  mbedtls_ecp_group grp;
  mbedtls_ecp_point q;
  mbedtls_mpi r, s;
  mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point_init(&q);
  mbedtls_mpi_init(&r);
  mbedtls_mpi_init(&s);

  bool ok = false;
  if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
      mbedtls_ecp_point_read_binary(&grp, &q, TWINSIGNAL_OTA_PUBLIC_KEY, sizeof(TWINSIGNAL_OTA_PUBLIC_KEY)) == 0 &&
      mbedtls_mpi_read_binary(&r, sig64, 32) == 0 &&
      mbedtls_mpi_read_binary(&s, sig64 + 32, 32) == 0) {
    ok = (mbedtls_ecdsa_verify(&grp, sha256, 32, &q, &r, &s) == 0);
  }

  mbedtls_mpi_free(&s);
  mbedtls_mpi_free(&r);
  mbedtls_ecp_point_free(&q);
  mbedtls_ecp_group_free(&grp);
  return ok;
}

static void abortOtaSession() {
  if (s_otaHandle != 0) {
    esp_ota_abort(s_otaHandle);
    s_otaHandle = 0;
  }
  if (s_shaActive) {
    mbedtls_sha256_free(&s_shaCtx);
    s_shaActive = false;
  }
  s_otaState = OtaState::Idle;
  s_otaTotalSize = 0;
  s_otaBytesWritten = 0;
  s_otaExpectedChunk = 0;
  s_otaTrailerLen = 0;
  s_otaHeaderLen = 0;
  s_otaHeaderChecked = false;
  s_otaPartition = nullptr;
}

static uint8_t activeOtaSlot() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (!running) return 0xFF;
  if (running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return 0;
  if (running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return 1;
  return 0xFF;
}

static uint8_t computeOtaFlags() {
  uint8_t flags = 0;
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  if (next != nullptr && next->size >= TWINSIGNAL_OTA_MAX_PACKAGE_BYTES) {
    flags |= 0x03; // bit0: OTA available, bit1: dual-slot
  }
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (running && esp_ota_get_state_partition(running, &state) == ESP_OK) {
    if (state == ESP_OTA_IMG_PENDING_VERIFY) flags |= 0x04;
  }
  return flags;
}

static bool loadConfigFromNvs(TwinSignalRuntimeConfig& cfg) {
  if (!s_prefs.begin(NVS_NAMESPACE, true)) return false;
  const uint32_t magic = s_prefs.getUInt("magic", 0);
  if (magic != NVS_MAGIC) {
    s_prefs.end();
    return false;
  }
  TwinSignalRuntimeConfig candidate = cfg;
  candidate.brightness = s_prefs.getUChar("bright", cfg.brightness);
  candidate.leftPixelCount = s_prefs.getUShort("lpx", cfg.leftPixelCount);
  candidate.rightPixelCount = s_prefs.getUShort("rpx", cfg.rightPixelCount);
  candidate.leftReverseSweep = s_prefs.getBool("lrev", cfg.leftReverseSweep);
  candidate.rightReverseSweep = s_prefs.getBool("rrev", cfg.rightReverseSweep);
  candidate.indicatorPeriodMs = s_prefs.getUShort("iper", cfg.indicatorPeriodMs);
  candidate.indicatorOnMs = s_prefs.getUShort("ion", cfg.indicatorOnMs);
  candidate.sweepDurationMs = s_prefs.getUShort("swp", cfg.sweepDurationMs);
  candidate.indicatorFadeMs = s_prefs.getUShort("fade", cfg.indicatorFadeMs);
  candidate.brakeStrobeMs = s_prefs.getUShort("bstr", cfg.brakeStrobeMs);
  candidate.brakeStrobeStepMs = s_prefs.getUShort("bstp", cfg.brakeStrobeStepMs);
  candidate.runStartupAnimation = s_prefs.getBool("srun", cfg.runStartupAnimation);
  candidate.skipStartupOnBrake = s_prefs.getBool("sskp", cfg.skipStartupOnBrake);
  candidate.configRevision = s_prefs.getUInt("rev", 1);
  s_prefs.end();

  if (!validateTwinSignalConfig(candidate)) return false;
  cfg = candidate;
  return true;
}

static bool saveConfigToNvs(const TwinSignalRuntimeConfig& cfg) {
  if (!validateTwinSignalConfig(cfg)) return false;
  if (!s_prefs.begin(NVS_NAMESPACE, false)) {
    ++s_nvsErrorCount;
    return false;
  }
  bool ok = true;
  ok &= (s_prefs.putUInt("magic", NVS_MAGIC) > 0);
  ok &= (s_prefs.putUChar("bright", cfg.brightness) > 0);
  ok &= (s_prefs.putUShort("lpx", cfg.leftPixelCount) > 0);
  ok &= (s_prefs.putUShort("rpx", cfg.rightPixelCount) > 0);
  ok &= (s_prefs.putBool("lrev", cfg.leftReverseSweep) > 0);
  ok &= (s_prefs.putBool("rrev", cfg.rightReverseSweep) > 0);
  ok &= (s_prefs.putUShort("iper", cfg.indicatorPeriodMs) > 0);
  ok &= (s_prefs.putUShort("ion", cfg.indicatorOnMs) > 0);
  ok &= (s_prefs.putUShort("swp", cfg.sweepDurationMs) > 0);
  ok &= (s_prefs.putUShort("fade", cfg.indicatorFadeMs) > 0);
  ok &= (s_prefs.putUShort("bstr", cfg.brakeStrobeMs) > 0);
  ok &= (s_prefs.putUShort("bstp", cfg.brakeStrobeStepMs) > 0);
  ok &= (s_prefs.putBool("srun", cfg.runStartupAnimation) > 0);
  ok &= (s_prefs.putBool("sskp", cfg.skipStartupOnBrake) > 0);
  ok &= (s_prefs.putUInt("rev", cfg.configRevision) > 0);
  s_prefs.end();

  if (!ok) {
    ++s_nvsErrorCount;
    return false;
  }

  TwinSignalRuntimeConfig verified{};
  if (!loadConfigFromNvs(verified) ||
      verified.brightness != cfg.brightness ||
      verified.leftPixelCount != cfg.leftPixelCount ||
      verified.rightPixelCount != cfg.rightPixelCount ||
      verified.leftReverseSweep != cfg.leftReverseSweep ||
      verified.rightReverseSweep != cfg.rightReverseSweep ||
      verified.indicatorPeriodMs != cfg.indicatorPeriodMs ||
      verified.indicatorOnMs != cfg.indicatorOnMs ||
      verified.sweepDurationMs != cfg.sweepDurationMs ||
      verified.indicatorFadeMs != cfg.indicatorFadeMs ||
      verified.brakeStrobeMs != cfg.brakeStrobeMs ||
      verified.brakeStrobeStepMs != cfg.brakeStrobeStepMs ||
      verified.runStartupAnimation != cfg.runStartupAnimation ||
      verified.skipStartupOnBrake != cfg.skipStartupOnBrake ||
      verified.configRevision != cfg.configRevision) {
    ++s_nvsErrorCount;
    return false;
  }

  ++s_nvsSaveCount;
  return true;
}

static void publishSnapshotAndCaps(const TwinSignalRuntimeConfig& cfg) {
  if (s_snapChar) {
    TwinSignalConfigSnapshotPacket snap{};
    snap.version = 1;
    snap.brightness = cfg.brightness;
    snap.leftPixelCount = cfg.leftPixelCount;
    snap.rightPixelCount = cfg.rightPixelCount;
    snap.flags = (cfg.leftReverseSweep ? 0x01 : 0x00) |
                 (cfg.rightReverseSweep ? 0x02 : 0x00) |
                 (cfg.runStartupAnimation ? 0x04 : 0x00) |
                 (cfg.skipStartupOnBrake ? 0x08 : 0x00);
    snap.indicatorPeriodMs = cfg.indicatorPeriodMs;
    snap.indicatorOnMs = cfg.indicatorOnMs;
    snap.sweepDurationMs = cfg.sweepDurationMs;
    snap.indicatorFadeMs = cfg.indicatorFadeMs;
    snap.brakeStrobeMs = cfg.brakeStrobeMs;
    snap.brakeStrobeStepMs = cfg.brakeStrobeStepMs;
    snap.configRevision = cfg.configRevision;
    s_snapChar->setValue(reinterpret_cast<const uint8_t*>(&snap), sizeof(snap));
  }
  if (s_capsChar) {
    TwinSignalCapabilitiesPacket caps{};
    caps.version = 2;
    caps.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
    caps.featureMask = 0x000001FFu; // v1 lighting features + authenticated v2 command channel
    caps.configRevision = cfg.configRevision;
    caps.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
    caps.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
    caps.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
    caps.otaActiveSlot = activeOtaSlot();
    caps.otaFlags = computeOtaFlags();
    caps.maxPixelsPerStrip = 120;
    caps.securityFlags = TS_SECURITY_AUTH_REQUIRED | TS_SECURITY_BLE_ENCRYPTION_REQUIRED |
        TS_SECURITY_BLE_MITM_REQUIRED | (s_authCredentialProvisioned ? TS_SECURITY_CREDENTIAL_PROVISIONED : 0);
    s_capsChar->setValue(reinterpret_cast<const uint8_t*>(&caps), sizeof(caps));
  }
}

static void sendResult(uint8_t opcode, uint32_t counter, uint8_t status, uint32_t rev) {
  TwinSignalConfigResultPacketV2 res{};
  res.version = 2;
  res.respondedOpcode = opcode;
  res.counter = counter;
  res.status = status;
  res.activeRevision = rev;
  res.payloadLength = 0;
  if (s_resChar) {
    s_resChar->setValue(reinterpret_cast<const uint8_t*>(&res), sizeof(res));
    const uint16_t conn = s_connHandle.load(std::memory_order_acquire);
    if (s_connected.load(std::memory_order_acquire) &&
        s_resSub.load(std::memory_order_acquire) &&
        conn != BLE_HS_CONN_HANDLE_NONE) {
      s_resChar->notify(reinterpret_cast<const uint8_t*>(&res), sizeof(res), conn);
    }
  }
}

static void sendAuthStatus(uint16_t connHandle, uint8_t status, uint32_t firstCounter) {
  TwinSignalAuthStatusPacket res{};
  res.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  res.status = status;
  res.firstCounter = firstCounter;
  if (!s_authStatusChar) return;
  s_authStatusChar->setValue(reinterpret_cast<const uint8_t*>(&res), sizeof(res));
  if (s_authSub.load(std::memory_order_acquire) && connHandle != BLE_HS_CONN_HANDLE_NONE) {
    s_authStatusChar->notify(reinterpret_cast<const uint8_t*>(&res), sizeof(res), connHandle);
  }
}

class ServerCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    s_authSession.reset();
    s_authSub.store(false, std::memory_order_release);
    portENTER_CRITICAL(&s_queueMux);
    s_qHead = s_qTail = s_qCount = 0;
    portEXIT_CRITICAL(&s_queueMux);
    s_connHandle.store(connInfo.getConnHandle(), std::memory_order_release);
    s_connected.store(true, std::memory_order_release);
    pServer->updateConnParams(connInfo.getConnHandle(), 16, 32, 0, 200);
  }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int) override {
    s_authSession.reset();
    s_connected.store(false, std::memory_order_release);
    s_connHandle.store(BLE_HS_CONN_HANDLE_NONE, std::memory_order_release);
    s_liveSub.store(false, std::memory_order_release);
    s_diagSub.store(false, std::memory_order_release);
    s_resSub.store(false, std::memory_order_release);
    s_authSub.store(false, std::memory_order_release);
    portENTER_CRITICAL(&s_queueMux);
    s_qHead = s_qTail = s_qCount = 0;
    portEXIT_CRITICAL(&s_queueMux);
    abortOtaSession();
  }
  uint32_t onPassKeyDisplay() override { return s_authPasskey; }
  void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
    if (!connInfo.isEncrypted() || !connInfo.isAuthenticated() || !connInfo.isBonded()) {
      s_authSession.reset();
    }
  }
};

class SubCb : public NimBLECharacteristicCallbacks {
public:
  explicit SubCb(std::atomic<bool>& flag) : flag_(flag) {}
  void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo&, uint16_t subValue) override {
    flag_.store((subValue & 0x01) != 0, std::memory_order_release);
  }
private:
  std::atomic<bool>& flag_;
};

class CmdCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    const std::string val = pChar->getValue();
    if (val.size() < 2 || val.size() > 244) return;
    const uint16_t conn = connInfo.getConnHandle();
    const uint8_t ver = static_cast<uint8_t>(val[0]);
    const uint8_t op = static_cast<uint8_t>(val[1]);
    const uint32_t counter = val.size() >= 6 ? readU32(reinterpret_cast<const uint8_t*>(val.data() + 2)) : 0;
    uint8_t rejectionStatus = TS_STATUS_OK;
    if (ver != 2 || val.size() < 9) {
      rejectionStatus = TS_STATUS_VERSION_MISMATCH;
    } else {
      const uint16_t payloadLen = readU16(reinterpret_cast<const uint8_t*>(val.data() + 6));
      if (payloadLen > 235u || static_cast<size_t>(9u + payloadLen) > val.size()) {
        rejectionStatus = TS_STATUS_INVALID_PARAM;
      } else if (!connInfo.isEncrypted() || !connInfo.isAuthenticated() || !connInfo.isBonded()) {
        rejectionStatus = TS_STATUS_UNAUTHORIZED;
      } else if (!s_authSession.isAuthorized(conn)) {
        rejectionStatus = TS_STATUS_UNAUTHORIZED;
      } else if (!s_authSession.expectsCommand(conn, counter)) {
        rejectionStatus = TS_STATUS_REPLAY;
      }
    }
    portENTER_CRITICAL(&s_queueMux);
    if (s_qCount < CMD_QUEUE_CAP) {
      QueuedCmd& slot = s_cmdQueue[s_qTail];
      slot.len = static_cast<uint8_t>(val.size());
      memcpy(slot.data, val.data(), slot.len);
      slot.connHandle = conn;
      slot.counter = counter;
      slot.rejectionStatus = rejectionStatus;
      if (rejectionStatus == TS_STATUS_OK && !s_authSession.consumeCommand(conn, counter)) {
        slot.rejectionStatus = TS_STATUS_REPLAY;
      }
      s_qTail = (s_qTail + 1) % CMD_QUEUE_CAP;
      ++s_qCount;
    }
    portEXIT_CRITICAL(&s_queueMux);
  }
};

ServerCb s_serverCb;
SubCb s_liveCb(s_liveSub);
SubCb s_diagCb(s_diagSub);
SubCb s_resCb(s_resSub);
SubCb s_authCb(s_authSub);
CmdCb s_cmdCb;

class AuthChallengeCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    TwinSignalAuthChallengePacket packet{};
    packet.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    memcpy(packet.deviceId, s_deviceId, sizeof(packet.deviceId));
    if (!s_authCredentialProvisioned) {
      packet.status = TS_AUTH_UNPROVISIONED;
    } else if (!connInfo.isEncrypted() || !connInfo.isAuthenticated() || !connInfo.isBonded()) {
      packet.status = TS_AUTH_BLE_SECURITY_REQUIRED;
    } else {
      packet.status = TS_AUTH_OK;
      esp_fill_random(packet.serverNonce, sizeof(packet.serverNonce));
      if (!s_authSession.issueChallenge(connInfo.getConnHandle(), packet.serverNonce, millis())) {
        packet.status = TS_AUTH_INVALID_FRAME;
        memset(packet.serverNonce, 0, sizeof(packet.serverNonce));
      }
    }
    pChar->setValue(reinterpret_cast<const uint8_t*>(&packet), sizeof(packet));
  }
};

class AuthProofCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    const std::string value = pChar->getValue();
    if (value.size() != sizeof(TwinSignalAuthProofPacket)) {
      sendAuthStatus(connInfo.getConnHandle(), TS_AUTH_INVALID_FRAME, 0);
      return;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(value.data());
    const uint8_t protocolMajor = bytes[0];
    const uint8_t* clientNonce = bytes + 1;
    const uint32_t firstCounter = readU32(bytes + 17);
    const uint8_t* proof = bytes + 21;
    bool authenticated = false;
    if (protocolMajor == TWINSIGNAL_BLE_PROTOCOL_MAJOR && s_authCredentialProvisioned &&
        connInfo.isEncrypted() && connInfo.isAuthenticated() && connInfo.isBonded()) {
      authenticated = s_authSession.authenticate(
          connInfo.getConnHandle(), s_deviceId, clientNonce, firstCounter, proof,
          s_authKey, sizeof(s_authKey), millis(), true, true, verifyAuthProof);
    }
    sendAuthStatus(connInfo.getConnHandle(), authenticated ? TS_AUTH_OK :
        (s_authCredentialProvisioned ? TS_AUTH_BAD_PROOF : TS_AUTH_UNPROVISIONED), firstCounter);
  }
};

AuthChallengeCb s_authChallengeCb;
AuthProofCb s_authProofCb;

} // namespace

void begin(TwinSignalRuntimeConfig& cfg, ConfigApplyFn onConfigApplied) {
  s_nvsLoaded = loadConfigFromNvs(cfg);
  if (s_nvsLoaded && onConfigApplied) {
    onConfigApplied(cfg);
  }

  s_authCredentialProvisioned = loadAuthCredential();
  if (esp_read_mac(s_deviceId, ESP_MAC_BT) != ESP_OK) memset(s_deviceId, 0, sizeof(s_deviceId));

  if (!NimBLEDevice::init(TWINSIGNAL_BLE_DEVICE_NAME)) return;
  NimBLEDevice::setMTU(512);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEDevice::setSecurityAuth(true, true, true); // bonding + MITM + LE Secure Connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY); // passkey supplied by factory provisioning label
  NimBLEDevice::setSecurityPasskey(s_authPasskey);
  NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
  NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);

  s_server = NimBLEDevice::createServer();
  s_server->setCallbacks(&s_serverCb);
  s_server->advertiseOnDisconnect(false);

  NimBLEService* svc = s_server->createService(TWINSIGNAL_BLE_SERVICE_UUID);
  if (!svc) return;

  s_liveChar = svc->createCharacteristic(TWINSIGNAL_CHAR_LIVE_STATE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_liveChar) s_liveChar->setCallbacks(&s_liveCb);

  s_diagChar = svc->createCharacteristic(TWINSIGNAL_CHAR_DIAGNOSTICS_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_diagChar) s_diagChar->setCallbacks(&s_diagCb);

  s_cmdChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_CMD_UUID,
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_AUTHEN);
  if (s_cmdChar) s_cmdChar->setCallbacks(&s_cmdCb);

  s_resChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_RESULT_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_resChar) s_resChar->setCallbacks(&s_resCb);

  s_snapChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_SNAPSHOT_UUID, NIMBLE_PROPERTY::READ);
  s_capsChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CAPABILITIES_UUID, NIMBLE_PROPERTY::READ);
  s_identChar = svc->createCharacteristic(TWINSIGNAL_CHAR_DEVICE_IDENTITY_UUID, NIMBLE_PROPERTY::READ);
  s_authChallengeChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_CHALLENGE_UUID, NIMBLE_PROPERTY::READ);
  s_authProofChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_PROOF_UUID,
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_AUTHEN);
  s_authStatusChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_STATUS_UUID,
      NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_authChallengeChar) s_authChallengeChar->setCallbacks(&s_authChallengeCb);
  if (s_authProofChar) s_authProofChar->setCallbacks(&s_authProofCb);
  if (s_authStatusChar) s_authStatusChar->setCallbacks(&s_authCb);

  if (s_identChar) {
    TwinSignalDeviceIdentityPacket id{};
    id.identitySchemaVersion = 1;
    id.productId = TWINSIGNAL_PRODUCT_ID;
    id.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
    id.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    id.protocolMinor = TWINSIGNAL_BLE_PROTOCOL_MINOR;
    id.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
    id.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
    id.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
    s_identChar->setValue(reinterpret_cast<const uint8_t*>(&id), sizeof(id));
  }

  publishSnapshotAndCaps(cfg);
  svc->start();

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->enableScanResponse(true);
  adv->addServiceUUID(TWINSIGNAL_BLE_SERVICE_UUID);
  adv->setName(TWINSIGNAL_BLE_DEVICE_NAME);
  adv->start();
  s_lastAdvCheckMs = millis();
  Serial.println("TSAUTH READY");
}

void poll(
    uint32_t nowMs,
    bool brakeActive,
    bool leftActive,
    bool rightActive,
    bool indicatorPulse,
    uint8_t startupPhase,
    uint32_t brakeEdges,
    uint32_t leftEdges,
    uint32_t rightEdges,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
) {
  pollProvisioningSerial();
  if (s_authConfigChanged) {
    s_authConfigChanged = false;
    publishSnapshotAndCaps(cfg);
  }
  if (s_otaRebootScheduled && static_cast<int32_t>(nowMs - s_otaRebootAtMs) >= 0) {
    esp_restart();
  }

  if (!s_connected.load(std::memory_order_acquire)) {
    if (nowMs - s_lastAdvCheckMs >= 1000u) {
      s_lastAdvCheckMs = nowMs;
      NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
      if (adv && !adv->isAdvertising()) {
        adv->enableScanResponse(true);
        adv->start();
      }
    }
    return;
  }

  // Drain up to 4 queued commands per frame
  for (int i = 0; i < 4; ++i) {
    QueuedCmd item{};
    bool hasCmd = false;
    portENTER_CRITICAL(&s_queueMux);
    if (s_qCount > 0) {
      item = s_cmdQueue[s_qHead];
      s_qHead = (s_qHead + 1) % CMD_QUEUE_CAP;
      --s_qCount;
      hasCmd = true;
    }
    portEXIT_CRITICAL(&s_queueMux);
    if (!hasCmd) break;

    if (item.connHandle != s_connHandle.load(std::memory_order_acquire)) continue;

    const uint8_t ver = item.data[0];
    const uint8_t op = item.data[1];
    const uint32_t counter = item.counter;
    const uint16_t plen = item.len >= 9 ? readU16(&item.data[6]) : 0xFFFFu;
    const uint8_t* p = &item.data[9];

    if (item.rejectionStatus != TS_STATUS_OK) {
      sendResult(op, counter, item.rejectionStatus, cfg.configRevision);
      continue;
    }

    if (ver != 2 || plen > 235 || static_cast<size_t>(9 + plen) > item.len) {
      sendResult(op, counter, TS_STATUS_VERSION_MISMATCH, cfg.configRevision);
      continue;
    }

    uint8_t status = TS_STATUS_OK;
    bool changed = false;

    switch (op) {
      case TS_OP_SET_BRIGHTNESS: {
        if (plen < 1) { status = TS_STATUS_INVALID_PARAM; break; }
        cfg.brightness = p[0];
        changed = true;
        break;
      }
      case TS_OP_SET_STRIP_CONFIG: {
        if (plen < 4) { status = TS_STATUS_INVALID_PARAM; break; }
        TwinSignalRuntimeConfig next = cfg;
        const uint8_t side = p[0];
        const uint16_t px = readU16(&p[1]);
        const bool rev = p[3] != 0;
        if (side == 0) { next.leftPixelCount = px; next.leftReverseSweep = rev; }
        else if (side == 1) { next.rightPixelCount = px; next.rightReverseSweep = rev; }
        else { status = TS_STATUS_INVALID_PARAM; break; }
        if (!validateTwinSignalConfig(next)) { status = TS_STATUS_INVALID_PARAM; break; }
        cfg = next;
        changed = true;
        break;
      }
      case TS_OP_SET_INDICATOR_TIME: {
        if (plen < 8) { status = TS_STATUS_INVALID_PARAM; break; }
        TwinSignalRuntimeConfig next = cfg;
        next.indicatorPeriodMs = readU16(&p[0]);
        next.indicatorOnMs = readU16(&p[2]);
        next.sweepDurationMs = readU16(&p[4]);
        next.indicatorFadeMs = readU16(&p[6]);
        if (!validateTwinSignalConfig(next)) { status = TS_STATUS_INVALID_PARAM; break; }
        cfg = next;
        changed = true;
        break;
      }
      case TS_OP_SET_BRAKE_STROBE: {
        if (plen < 4) { status = TS_STATUS_INVALID_PARAM; break; }
        TwinSignalRuntimeConfig next = cfg;
        next.brakeStrobeMs = readU16(&p[0]);
        next.brakeStrobeStepMs = readU16(&p[2]);
        if (!validateTwinSignalConfig(next)) { status = TS_STATUS_INVALID_PARAM; break; }
        cfg = next;
        changed = true;
        break;
      }
      case TS_OP_SET_STARTUP_OPTIONS: {
        if (plen < 2) { status = TS_STATUS_INVALID_PARAM; break; }
        cfg.runStartupAnimation = (p[0] != 0);
        cfg.skipStartupOnBrake = (p[1] != 0);
        changed = true;
        break;
      }
      case TS_OP_SAVE_CONFIG: {
        if (!saveConfigToNvs(cfg)) status = TS_STATUS_STORAGE_ERROR;
        else s_nvsLoaded = true;
        break;
      }
      case TS_OP_RESTORE_DEFAULTS: {
        cfg.brightness = 255;
        cfg.leftPixelCount = 20;
        cfg.rightPixelCount = 20;
        cfg.leftReverseSweep = false;
        cfg.rightReverseSweep = false;
        cfg.indicatorPeriodMs = 1000;
        cfg.indicatorOnMs = 500;
        cfg.sweepDurationMs = 260;
        cfg.indicatorFadeMs = 80;
        cfg.brakeStrobeMs = 360;
        cfg.brakeStrobeStepMs = 60;
        cfg.runStartupAnimation = true;
        cfg.skipStartupOnBrake = true;
        changed = true;
        if (!saveConfigToNvs(cfg)) status = TS_STATUS_STORAGE_ERROR;
        break;
      }
      case TS_OP_RESTART_DEVICE: {
        s_otaRebootScheduled = true;
        s_otaRebootAtMs = nowMs + 300u;
        break;
      }
      case TS_OP_OTA_BEGIN: {
        if (plen < 4) { status = TS_STATUS_INVALID_PARAM; break; }
        if (s_otaState != OtaState::Idle) { status = TS_STATUS_BUSY; break; }
        // Rollback safety: refuse to overwrite the fallback slot while the
        // running image is still unconfirmed (pending-verify). Once the
        // client confirms (or rollback completes), updates proceed again.
        // This is a firmware-integrity interlock only - CAN state, if any
        // CAN hardware is attached in a future variant, never gates OTA.
        {
          const esp_partition_t* running = esp_ota_get_running_partition();
          esp_ota_img_states_t runningState = ESP_OTA_IMG_UNDEFINED;
          if (running && esp_ota_get_state_partition(running, &runningState) == ESP_OK &&
              runningState == ESP_OTA_IMG_PENDING_VERIFY) {
            status = TS_STATUS_INVALID_STATE;
            break;
          }
        }
        const uint32_t totalSize = readU32(&p[0]);
        if (totalSize < 65536u || totalSize > TWINSIGNAL_OTA_MAX_PACKAGE_BYTES) {
          status = TS_STATUS_INVALID_PARAM;
          break;
        }
        s_otaPartition = esp_ota_get_next_update_partition(nullptr);
        if (!s_otaPartition || s_otaPartition->size < totalSize) {
          status = TS_STATUS_UNSUPPORTED;
          break;
        }
        if (esp_ota_begin(s_otaPartition, totalSize - 76u, &s_otaHandle) != ESP_OK) {
          s_otaHandle = 0;
          status = TS_STATUS_OTA_FLASH;
          break;
        }
        s_otaTotalSize = totalSize;
        s_otaBytesWritten = 0;
        s_otaExpectedChunk = 0;
        s_otaRunningCrc32 = 0xFFFFFFFFu;
        s_otaTrailerLen = 0;
        s_otaHeaderLen = 0;
        s_otaHeaderChecked = false;
        mbedtls_sha256_init(&s_shaCtx);
        mbedtls_sha256_starts(&s_shaCtx, 0);
        s_shaActive = true;
        s_otaState = OtaState::Active;
        break;
      }
      case TS_OP_OTA_DATA: {
        if (s_otaState != OtaState::Active || plen < 3) { status = TS_STATUS_INVALID_STATE; break; }
        const uint16_t chunkIdx = readU16(&p[0]);
        if (chunkIdx != s_otaExpectedChunk) { status = TS_STATUS_INVALID_PARAM; break; }
        const uint8_t* chunkData = &p[2];
        const size_t chunkLen = plen - 2;
        if (s_otaBytesWritten + chunkLen > s_otaTotalSize) {
          abortOtaSession();
          status = TS_STATUS_INVALID_PARAM;
          break;
        }
        const uint32_t appSize = s_otaTotalSize - 76u;
        size_t offset = 0;
        if (s_otaBytesWritten < appSize) {
          const size_t toApp = min(chunkLen, static_cast<size_t>(appSize - s_otaBytesWritten));
          // Early image-header validation: buffer the leading ESP image header
          // bytes and, once the chip-id field has arrived, reject packages
          // produced for any chip other than the ESP32-C3. esp_ota_end() still
          // re-verifies the complete image before the boot slot is switched.
          if (!s_otaHeaderChecked) {
            const size_t toCopy = min(sizeof(s_otaHeaderBuf) - s_otaHeaderLen, toApp);
            memcpy(s_otaHeaderBuf + s_otaHeaderLen, chunkData, toCopy);
            s_otaHeaderLen += toCopy;
            if (s_otaHeaderLen >= TWINSIGNAL_OTA_IMAGE_CHIP_ID_OFFSET + 2) {
              s_otaHeaderChecked = true;
              if (s_otaHeaderBuf[0] != TWINSIGNAL_OTA_IMAGE_MAGIC ||
                  readU16(&s_otaHeaderBuf[TWINSIGNAL_OTA_IMAGE_CHIP_ID_OFFSET]) != TWINSIGNAL_OTA_IMAGE_CHIP_ID) {
                abortOtaSession();
                status = TS_STATUS_OTA_CHECKSUM;
                break;
              }
            }
          }
          s_otaRunningCrc32 = crc32Update(s_otaRunningCrc32, chunkData, toApp);
          mbedtls_sha256_update(&s_shaCtx, chunkData, toApp);
          if (esp_ota_write(s_otaHandle, chunkData, toApp) != ESP_OK) {
            abortOtaSession();
            status = TS_STATUS_OTA_FLASH;
            break;
          }
          offset += toApp;
        }
        if (offset < chunkLen) {
          const size_t toTrailer = chunkLen - offset;
          if (s_otaTrailerLen + toTrailer <= 76u) {
            memcpy(s_otaTrailer + s_otaTrailerLen, chunkData + offset, toTrailer);
            s_otaTrailerLen += toTrailer;
          }
        }
        s_otaBytesWritten += static_cast<uint32_t>(chunkLen);
        ++s_otaExpectedChunk;
        break;
      }
      case TS_OP_OTA_END: {
        if (s_otaState != OtaState::Active || s_otaBytesWritten != s_otaTotalSize || s_otaTrailerLen != 76u) {
          abortOtaSession();
          status = TS_STATUS_INVALID_STATE;
          break;
        }
        uint8_t sha256[32];
        mbedtls_sha256_finish(&s_shaCtx, sha256);
        mbedtls_sha256_free(&s_shaCtx);
        s_shaActive = false;

        const uint32_t crc = s_otaRunningCrc32 ^ 0xFFFFFFFFu;
        const bool magicOk = (memcmp(s_otaTrailer, "TSOT", 4) == 0) &&
                             (s_otaTrailer[4] == 1);
        const uint32_t expectedCrc = readU32(&s_otaTrailer[6]);
        const uint16_t sigLen = readU16(&s_otaTrailer[10]);
        const auto sigMode = twinsignal_ota::classifyTrailer(
            s_otaTrailer[5], sigLen, &s_otaTrailer[12]);

        // CRC32 and trailer structure are enforced for every package. The
        // ECDSA check runs only for packages that declare themselves signed;
        // unsigned packages (flags bit 0) must carry explicitly empty
        // signature fields and still pass every integrity and structure
        // check (header magic, chip id, esp_ota_end image verification).
        if (!magicOk || sigMode == twinsignal_ota::SignatureMode::Malformed ||
            expectedCrc != crc ||
            (sigMode == twinsignal_ota::SignatureMode::Signed &&
             !verifyTsotSignature(sha256, &s_otaTrailer[12]))) {
          abortOtaSession();
          status = TS_STATUS_OTA_CHECKSUM;
          break;
        }
        if (esp_ota_end(s_otaHandle) != ESP_OK || esp_ota_set_boot_partition(s_otaPartition) != ESP_OK) {
          s_otaHandle = 0;
          abortOtaSession();
          status = TS_STATUS_OTA_FLASH;
          break;
        }
        s_otaHandle = 0;
        s_otaState = OtaState::RebootPending;
        s_otaRebootScheduled = true;
        s_otaRebootAtMs = nowMs + 800u;
        break;
      }
      case TS_OP_OTA_ABORT: {
        abortOtaSession();
        break;
      }
      case TS_OP_OTA_CONFIRM: {
        if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
          status = TS_STATUS_OTA_FLASH;
        }
        break;
      }
      default:
        status = TS_STATUS_UNSUPPORTED;
        break;
    }

    if (changed) {
      ++cfg.configRevision;
      if (onConfigApplied) onConfigApplied(cfg);
      publishSnapshotAndCaps(cfg);
    }
    sendResult(op, counter, status, cfg.configRevision);
  }

  const uint16_t conn = s_connHandle.load(std::memory_order_acquire);
  if (conn == BLE_HS_CONN_HANDLE_NONE) return;

  if (nowMs - s_lastLiveMs >= 100u) {
    s_lastLiveMs = nowMs;
    TwinSignalLiveStatePacket pkt{};
    pkt.version = 1;
    pkt.inputFlags = (brakeActive ? 0x01 : 0x00) |
                     (leftActive ? 0x02 : 0x00) |
                     (rightActive ? 0x04 : 0x00) |
                     ((leftActive && rightActive) ? 0x08 : 0x00) |
                     (indicatorPulse ? 0x10 : 0x00) |
                     ((startupPhase < 4) ? 0x20 : 0x00) |
                     0x40 | // BLE connected
                     (s_nvsLoaded ? 0x80 : 0x00);
    pkt.startupPhase = startupPhase;
    pkt.activeBrightness = cfg.brightness;
    pkt.sequence = ++s_liveSeq;
    pkt.uptimeMs = nowMs;
    pkt.leftPixelCount = cfg.leftPixelCount;
    pkt.rightPixelCount = cfg.rightPixelCount;
    pkt.indicatorPeriodMs = cfg.indicatorPeriodMs;
    pkt.indicatorOnMs = cfg.indicatorOnMs;
    pkt.configRevisionLo = static_cast<uint8_t>(cfg.configRevision & 0xFFu);
    if (s_liveChar) {
      s_liveChar->setValue(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
      if (s_liveSub.load(std::memory_order_acquire)) {
        s_liveChar->notify(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt), conn);
      }
    }
  }

  if (nowMs - s_lastDiagMs >= 1000u) {
    s_lastDiagMs = nowMs;
    TwinSignalDiagnosticsPacket diag{};
    diag.version = 1;
    diag.resetReason = static_cast<uint8_t>(esp_reset_reason());
    diag.sequence = ++s_diagSeq;
    diag.brakeEdgeCount = brakeEdges;
    diag.leftEdgeCount = leftEdges;
    diag.rightEdgeCount = rightEdges;
    diag.nvsSaveCount = s_nvsSaveCount;
    diag.nvsErrorCount = s_nvsErrorCount;
    diag.otaActiveSlot = activeOtaSlot();
    diag.otaFlags = computeOtaFlags();
    if (s_diagChar) {
      s_diagChar->setValue(reinterpret_cast<const uint8_t*>(&diag), sizeof(diag));
      if (s_diagSub.load(std::memory_order_acquire)) {
        s_diagChar->notify(reinterpret_cast<const uint8_t*>(&diag), sizeof(diag), conn);
      }
    }
  }
}

} // namespace TwinSignalBle

#endif // ARDUINO_ARCH_ESP32
