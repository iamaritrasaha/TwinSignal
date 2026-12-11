// TwinSignal BLE, NVS Persistence, PIN Pairing, and TSOT Dual-Slot OTA Implementation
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
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include "twinsignal_auth_session.h"
#include "twinsignal_ota_policy.h"
#include <atomic>
#include <stdio.h>
#include <string.h>

namespace TwinSignalBle {

namespace {

static constexpr const char* NVS_NAMESPACE = "twinsignal";
static constexpr const char* AUTH_NVS_NAMESPACE = "tsauth";
static constexpr uint32_t NVS_MAGIC = 0x54534331u;      // "TSC1"
static constexpr uint32_t AUTH_NVS_MAGIC = 0x54534133u; // "TSA3"
static constexpr size_t CMD_QUEUE_CAP = 16;
static constexpr uint8_t DEFAULT_BRIGHTNESS = 220;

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
NimBLECharacteristic* s_authDevicesChar = nullptr;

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

SemaphoreHandle_t s_authMux = nullptr;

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
uint8_t s_otaHeaderBuf[16] = {0};
size_t s_otaHeaderLen = 0;
bool s_otaHeaderChecked = false;
uint32_t s_otaRebootAtMs = 0;
bool s_otaRebootScheduled = false;
esp_ota_handle_t s_otaHandle = 0;
const esp_partition_t* s_otaPartition = nullptr;
mbedtls_sha256_context s_shaCtx;
bool s_shaActive = false;

// --- PIN Auth & Device Management State -------------------------------------
TwinSignalSecurity::AuthSession s_authSession;
TwinSignalSecurity::PinThrottleState s_throttle;
TwinSignalSecurity::AuthorizedDeviceTable s_deviceTable;
bool s_pinConfigured = false;
uint8_t s_pinSalt[TWINSIGNAL_AUTH_SALT_BYTES] = {0};
uint8_t s_pinVerifier[TWINSIGNAL_AUTH_KEY_BYTES] = {0};
uint8_t s_pendingSetupSalt[TWINSIGNAL_AUTH_SALT_BYTES] = {0};
uint8_t s_deviceId[6] = {0};

bool s_setupWindowOpen = false;
uint32_t s_setupWindowUntilMs = 0;

// Ephemeral ECDH server keypair for the active AUTH_CHALLENGE
bool s_ecdhKeyValid = false;
mbedtls_mpi s_ecdhPriv;
uint8_t s_ecdhPub[TWINSIGNAL_AUTH_PUBKEY_BYTES] = {0};

// Physical BOOT button (GPIO9) recovery/setup state
bool s_bootSawIdle = false;
bool s_bootWasPressed = false;
bool s_bootLongHandled = false;
uint32_t s_bootPressStartMs = 0;

// Serial console command buffer
static char s_serialLine[96] = {0};
static size_t s_serialLineLen = 0;
static bool s_authConfigChanged = false;

// Pending non-blocking auth operation queued from GATT write to poll()
enum class PendingAuthStage : uint8_t { None = 0, Queued = 1, RunningPbkdf2 = 2 };
struct PendingAuthWork {
  PendingAuthStage stage = PendingAuthStage::None;
  uint8_t authOp = 0;
  uint16_t connHandle = BLE_HS_CONN_HANDLE_NONE;
  uint32_t receivedMs = 0;
  uint32_t firstCounter = 0;
  uint8_t clientId[TWINSIGNAL_AUTH_CLIENT_ID_BYTES]{};
  uint8_t labelLen = 0;
  uint8_t label[TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  uint8_t clientNonce[TWINSIGNAL_AUTH_NONCE_BYTES]{};
  uint8_t clientPub[TWINSIGNAL_AUTH_PUBKEY_BYTES]{};
  uint8_t proofOrTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
  uint8_t wrappedPin1[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t wrappedPin2[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  // Server-side context captured when job begins in poll()
  uint8_t sharedSecret[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t serverNonce[TWINSIGNAL_AUTH_NONCE_BYTES]{};
  uint8_t serverPub[TWINSIGNAL_AUTH_PUBKEY_BYTES]{};
  uint8_t newSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t newPinPlain[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  TwinSignalSecurity::Pbkdf2Job pbkdf2Job;
};

PendingAuthWork s_pendingAuth;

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

static int mbedtlsEspRng(void*, unsigned char* buf, size_t len) {
  esp_fill_random(buf, len);
  return 0;
}

static bool hmacSha256Mbedtls(
    const uint8_t* key,
    size_t keyLen,
    const uint8_t* message,
    size_t messageLen,
    uint8_t out[TWINSIGNAL_AUTH_PROOF_BYTES]
) {
  if (key == nullptr || message == nullptr || out == nullptr) return false;
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (info == nullptr) return false;
  return mbedtls_md_hmac(info, key, keyLen, message, messageLen, out) == 0;
}

static void clearEphemeralKeyLocked() {
  if (s_ecdhKeyValid) {
    mbedtls_mpi_free(&s_ecdhPriv);
    s_ecdhKeyValid = false;
  }
  memset(s_ecdhPub, 0, sizeof(s_ecdhPub));
}

static bool generateEphemeralKeyLocked() {
  clearEphemeralKeyLocked();
  mbedtls_ecp_group grp;
  mbedtls_ecp_point pub;
  mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point_init(&pub);
  mbedtls_mpi_init(&s_ecdhPriv);

  size_t olen = 0;
  const bool ok =
      mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
      mbedtls_ecp_gen_keypair(&grp, &s_ecdhPriv, &pub, mbedtlsEspRng, nullptr) == 0 &&
      mbedtls_ecp_point_write_binary(
          &grp, &pub, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, s_ecdhPub, sizeof(s_ecdhPub)
      ) == 0 &&
      olen == TWINSIGNAL_AUTH_PUBKEY_BYTES;

  mbedtls_ecp_point_free(&pub);
  mbedtls_ecp_group_free(&grp);
  if (!ok) {
    mbedtls_mpi_free(&s_ecdhPriv);
    memset(s_ecdhPub, 0, sizeof(s_ecdhPub));
    return false;
  }
  s_ecdhKeyValid = true;
  return true;
}

static bool computeEcdhSharedSecretLocked(
    const uint8_t peerPub[TWINSIGNAL_AUTH_PUBKEY_BYTES],
    uint8_t outSecret[TWINSIGNAL_AUTH_KEY_BYTES]
) {
  if (!s_ecdhKeyValid || peerPub == nullptr || peerPub[0] != 0x04) return false;
  mbedtls_ecp_group grp;
  mbedtls_ecp_point q;
  mbedtls_mpi z;
  mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point_init(&q);
  mbedtls_mpi_init(&z);

  const bool ok =
      mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
      mbedtls_ecp_point_read_binary(&grp, &q, peerPub, TWINSIGNAL_AUTH_PUBKEY_BYTES) == 0 &&
      mbedtls_ecp_check_pubkey(&grp, &q) == 0 &&
      mbedtls_ecdh_compute_shared(&grp, &z, &q, &s_ecdhPriv, mbedtlsEspRng, nullptr) == 0 &&
      mbedtls_mpi_write_binary(&z, outSecret, TWINSIGNAL_AUTH_KEY_BYTES) == 0;

  mbedtls_mpi_free(&z);
  mbedtls_ecp_point_free(&q);
  mbedtls_ecp_group_free(&grp);
  if (!ok) memset(outSecret, 0, TWINSIGNAL_AUTH_KEY_BYTES);
  return ok;
}

static void wipePendingAuthWork(PendingAuthWork& work) {
  work.pbkdf2Job.reset();
  memset(work.sharedSecret, 0, sizeof(work.sharedSecret));
  memset(work.serverNonce, 0, sizeof(work.serverNonce));
  memset(work.serverPub, 0, sizeof(work.serverPub));
  memset(work.newSalt, 0, sizeof(work.newSalt));
  memset(work.newPinPlain, 0, sizeof(work.newPinPlain));
  memset(work.wrappedPin1, 0, sizeof(work.wrappedPin1));
  memset(work.wrappedPin2, 0, sizeof(work.wrappedPin2));
  memset(work.proofOrTag, 0, sizeof(work.proofOrTag));
  work.stage = PendingAuthStage::None;
}

static void slotKeyName(char out[8], const char* prefix, size_t idx) {
  snprintf(out, 8, "%s%u", prefix, static_cast<unsigned>(idx));
}

static void loadAuthStateFromNvs(uint32_t nowMs) {
  s_pinConfigured = false;
  memset(s_pinSalt, 0, sizeof(s_pinSalt));
  memset(s_pinVerifier, 0, sizeof(s_pinVerifier));
  s_deviceTable.clear();
  s_throttle.reset();

  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, true)) return;
  const uint32_t magic = authPrefs.getUInt("magic", 0);
  if (magic != AUTH_NVS_MAGIC) {
    authPrefs.end();
    return;
  }

  const bool pinSet = authPrefs.getBool("pinset", false);
  const uint32_t fails = authPrefs.getUInt("fails", 0);
  uint8_t salt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t ver[TWINSIGNAL_AUTH_KEY_BYTES]{};
  const bool saltOk = authPrefs.getBytesLength("salt") == sizeof(salt) &&
                      authPrefs.getBytes("salt", salt, sizeof(salt)) == sizeof(salt);
  const bool verOk = authPrefs.getBytesLength("ver") == sizeof(ver) &&
                     authPrefs.getBytes("ver", ver, sizeof(ver)) == sizeof(ver);
  if (pinSet && saltOk && verOk && TwinSignalSecurity::isNonZero(ver, sizeof(ver))) {
    s_pinConfigured = true;
    memcpy(s_pinSalt, salt, sizeof(s_pinSalt));
    memcpy(s_pinVerifier, ver, sizeof(s_pinVerifier));
  }
  memset(salt, 0, sizeof(salt));
  memset(ver, 0, sizeof(ver));

  for (size_t i = 0; i < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++i) {
    char kOcc[8], kCid[8], kKey[8], kLbl[8];
    slotKeyName(kOcc, "occ", i);
    slotKeyName(kCid, "cid", i);
    slotKeyName(kKey, "key", i);
    slotKeyName(kLbl, "lbl", i);
    if (!authPrefs.getBool(kOcc, false)) continue;
    TwinSignalSecurity::AuthorizedDeviceRecord rec{};
    rec.occupied = true;
    uint8_t lblBuf[1 + TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
    const bool okCid = authPrefs.getBytesLength(kCid) == sizeof(rec.clientId) &&
                       authPrefs.getBytes(kCid, rec.clientId, sizeof(rec.clientId)) == sizeof(rec.clientId);
    const bool okKey = authPrefs.getBytesLength(kKey) == sizeof(rec.deviceKey) &&
                       authPrefs.getBytes(kKey, rec.deviceKey, sizeof(rec.deviceKey)) == sizeof(rec.deviceKey);
    const size_t lblBytes = authPrefs.getBytesLength(kLbl);
    if (okCid && okKey && lblBytes == sizeof(lblBuf) && authPrefs.getBytes(kLbl, lblBuf, sizeof(lblBuf)) == sizeof(lblBuf)) {
      rec.labelLen = lblBuf[0];
      memcpy(rec.label, lblBuf + 1, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
    }
    if (okCid && okKey) {
      s_deviceTable.setSlotDirect(i, rec);
    }
    memset(&rec, 0, sizeof(rec));
  }
  authPrefs.end();

  s_throttle.armOnBoot(fails, nowMs);
}

static bool savePinThrottleToNvs(uint32_t fails) {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) return false;
  const bool ok = authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
                  authPrefs.putUInt("fails", fails) == sizeof(uint32_t);
  authPrefs.end();
  return ok;
}

static bool savePinVerifierToNvs(
    const uint8_t salt[TWINSIGNAL_AUTH_SALT_BYTES],
    const uint8_t verifier[TWINSIGNAL_AUTH_KEY_BYTES]
) {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) return false;
  // Remove legacy TSA2 keys if present
  authPrefs.remove("key");
  authPrefs.remove("pin");
  const bool ok =
      authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
      authPrefs.putBool("pinset", true) == sizeof(bool) &&
      authPrefs.putBytes("salt", salt, TWINSIGNAL_AUTH_SALT_BYTES) == TWINSIGNAL_AUTH_SALT_BYTES &&
      authPrefs.putBytes("ver", verifier, TWINSIGNAL_AUTH_KEY_BYTES) == TWINSIGNAL_AUTH_KEY_BYTES &&
      authPrefs.putUInt("fails", 0u) == sizeof(uint32_t);
  authPrefs.end();
  return ok;
}

static bool saveAuthSlotToNvs(size_t idx, const TwinSignalSecurity::AuthorizedDeviceRecord& rec) {
  if (idx >= TWINSIGNAL_MAX_AUTHORIZED_DEVICES) return false;
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) return false;
  char kOcc[8], kCid[8], kKey[8], kLbl[8];
  slotKeyName(kOcc, "occ", idx);
  slotKeyName(kCid, "cid", idx);
  slotKeyName(kKey, "key", idx);
  slotKeyName(kLbl, "lbl", idx);
  uint8_t lblBuf[1 + TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  lblBuf[0] = rec.labelLen;
  memcpy(lblBuf + 1, rec.label, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
  const bool ok =
      authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
      authPrefs.putBool(kOcc, true) == sizeof(bool) &&
      authPrefs.putBytes(kCid, rec.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES) == TWINSIGNAL_AUTH_CLIENT_ID_BYTES &&
      authPrefs.putBytes(kKey, rec.deviceKey, TWINSIGNAL_AUTH_KEY_BYTES) == TWINSIGNAL_AUTH_KEY_BYTES &&
      authPrefs.putBytes(kLbl, lblBuf, sizeof(lblBuf)) == sizeof(lblBuf);
  authPrefs.end();
  return ok;
}

static bool clearAuthSlotInNvs(size_t idx) {
  if (idx >= TWINSIGNAL_MAX_AUTHORIZED_DEVICES) return false;
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) return false;
  char kOcc[8], kCid[8], kKey[8], kLbl[8];
  slotKeyName(kOcc, "occ", idx);
  slotKeyName(kCid, "cid", idx);
  slotKeyName(kKey, "key", idx);
  slotKeyName(kLbl, "lbl", idx);
  authPrefs.remove(kOcc);
  authPrefs.remove(kCid);
  authPrefs.remove(kKey);
  authPrefs.remove(kLbl);
  authPrefs.end();
  return true;
}

static bool clearAllAuthInNvs() {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) return false;
  const bool ok = authPrefs.clear();
  authPrefs.end();
  return ok;
}

static void refreshSetupWindow(uint32_t nowMs) {
  if (s_setupWindowOpen && static_cast<int32_t>(nowMs - s_setupWindowUntilMs) >= 0) {
    s_setupWindowOpen = false;
    s_authConfigChanged = true;
  }
}

static void resetAllAuthToFactory(uint32_t nowMs) {
  clearAllAuthInNvs();
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  s_pinConfigured = false;
  memset(s_pinSalt, 0, sizeof(s_pinSalt));
  memset(s_pinVerifier, 0, sizeof(s_pinVerifier));
  s_deviceTable.clear();
  s_throttle.reset();
  s_authSession.reset();
  clearEphemeralKeyLocked();
  wipePendingAuthWork(s_pendingAuth);
  s_setupWindowOpen = true;
  s_setupWindowUntilMs = nowMs + TwinSignalSecurity::SETUP_WINDOW_MS;
  if (s_authMux) xSemaphoreGive(s_authMux);
  s_authConfigChanged = true;
}

static void sendAuthStatus(
    uint16_t connHandle,
    uint8_t authOp,
    uint8_t status,
    uint8_t failedAttempts,
    uint16_t lockoutRemainingSec,
    uint32_t firstCounter,
    bool hasWrappedKey = false,
    const uint8_t* wrappedDeviceKey = nullptr,
    const uint8_t* wrapTag = nullptr
) {
  TwinSignalAuthStatusPacket res{};
  res.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  res.authOp = authOp;
  res.status = status;
  res.failedAttempts = failedAttempts;
  res.lockoutRemainingSec = lockoutRemainingSec;
  res.firstCounter = firstCounter;
  res.hasWrappedKey = hasWrappedKey ? 1u : 0u;
  if (hasWrappedKey && wrappedDeviceKey && wrapTag) {
    memcpy(res.wrappedDeviceKey, wrappedDeviceKey, TWINSIGNAL_AUTH_KEY_BYTES);
    memcpy(res.wrapTag, wrapTag, TWINSIGNAL_AUTH_PROOF_BYTES);
  }
  if (!s_authStatusChar) return;
  s_authStatusChar->setValue(reinterpret_cast<const uint8_t*>(&res), sizeof(res));
  if (s_authSub.load(std::memory_order_acquire) && connHandle != BLE_HS_CONN_HANDLE_NONE) {
    s_authStatusChar->notify(reinterpret_cast<const uint8_t*>(&res), sizeof(res), connHandle);
  }
}

static void processSerialAuthLine(const char* line, uint32_t nowMs) {
  if (strcmp(line, "TSAUTH STATUS") == 0) {
    refreshSetupWindow(nowMs);
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    const bool pinSet = s_pinConfigured;
    const uint8_t paired = s_deviceTable.count();
    const bool setupOpen = s_setupWindowOpen;
    const uint16_t lockSec = s_throttle.remainingSec(nowMs);
    if (s_authMux) xSemaphoreGive(s_authMux);
    Serial.printf(
        "TSAUTH STATUS PIN_SET=%u PAIRED=%u SETUP_OPEN=%u LOCKOUT_S=%u\n",
        pinSet ? 1u : 0u,
        static_cast<unsigned>(paired),
        setupOpen ? 1u : 0u,
        static_cast<unsigned>(lockSec)
    );
    return;
  }
  if (strcmp(line, "TSAUTH OPEN_SETUP") == 0) {
    if (s_connected.load(std::memory_order_acquire) || s_pinConfigured) {
      Serial.println("TSAUTH OPEN_SETUP DENIED");
      return;
    }
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    s_setupWindowOpen = true;
    s_setupWindowUntilMs = nowMs + TwinSignalSecurity::SETUP_WINDOW_MS;
    if (s_authMux) xSemaphoreGive(s_authMux);
    s_authConfigChanged = true;
    Serial.println("TSAUTH SETUP WINDOW OPEN (60s)");
    return;
  }
  if (strcmp(line, "TSAUTH RESET") == 0) {
    if (s_connected.load(std::memory_order_acquire)) {
      Serial.println("TSAUTH RESET DENIED: disconnect BLE first");
      return;
    }
    resetAllAuthToFactory(nowMs);
    Serial.println("TSAUTH RESET OK");
    return;
  }
  static constexpr const char* SET_PIN_PREFIX = "TSAUTH SET_PIN ";
  if (strncmp(line, SET_PIN_PREFIX, strlen(SET_PIN_PREFIX)) == 0) {
    if (s_connected.load(std::memory_order_acquire)) {
      Serial.println("TSAUTH SET_PIN DENIED: disconnect BLE first");
      return;
    }
    const char* pinStr = line + strlen(SET_PIN_PREFIX);
    if (!TwinSignalSecurity::isValidPinDigits(reinterpret_cast<const uint8_t*>(pinStr), strlen(pinStr))) {
      Serial.println("TSAUTH SET_PIN INVALID");
      return;
    }
    uint8_t salt[TWINSIGNAL_AUTH_SALT_BYTES]{};
    uint8_t ver[TWINSIGNAL_AUTH_KEY_BYTES]{};
    esp_fill_random(salt, sizeof(salt));
    const bool hashed = TwinSignalSecurity::pbkdf2HmacSha256(
        reinterpret_cast<const uint8_t*>(pinStr),
        salt,
        TWINSIGNAL_AUTH_PBKDF2_ITERS,
        hmacSha256Mbedtls,
        ver
    );
    const bool saved = hashed && savePinVerifierToNvs(salt, ver);
    if (saved) {
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      memcpy(s_pinSalt, salt, sizeof(s_pinSalt));
      memcpy(s_pinVerifier, ver, sizeof(s_pinVerifier));
      s_pinConfigured = true;
      s_setupWindowOpen = false;
      s_throttle.recordSuccess();
      if (s_authMux) xSemaphoreGive(s_authMux);
      s_authConfigChanged = true;
    }
    memset(salt, 0, sizeof(salt));
    memset(ver, 0, sizeof(ver));
    Serial.println(saved ? "TSAUTH SET_PIN OK" : "TSAUTH SET_PIN STORAGE_ERROR");
    return;
  }
  Serial.println("TSAUTH ERROR: unknown command");
}

static void pollSerialAuth(uint32_t nowMs) {
  while (Serial.available() > 0) {
    const int readValue = Serial.read();
    if (readValue < 0) break;
    const char c = static_cast<char>(readValue);
    if (c == '\r') continue;
    if (c == '\n') {
      s_serialLine[s_serialLineLen] = '\0';
      if (s_serialLineLen > 0) processSerialAuthLine(s_serialLine, nowMs);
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
    const uint32_t nowMs = millis();
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    const bool pinSet = s_pinConfigured;
    const bool setupOpen = s_setupWindowOpen && static_cast<int32_t>(nowMs - s_setupWindowUntilMs) < 0;
    const bool lockedOut = s_throttle.isLockedOut(nowMs);
    const uint8_t pairedCount = s_deviceTable.count();
    if (s_authMux) xSemaphoreGive(s_authMux);

    TwinSignalCapabilitiesPacket caps{};
    caps.version = 3;
    caps.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
    caps.featureMask = 0x000003FFu;
    caps.configRevision = cfg.configRevision;
    caps.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
    caps.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
    caps.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
    caps.otaActiveSlot = activeOtaSlot();
    caps.otaFlags = computeOtaFlags();
    caps.maxPixelsPerStrip = 120;
    caps.securityFlags = TS_SECURITY_AUTH_REQUIRED |
                         (pinSet ? TS_SECURITY_PIN_SET : 0) |
                         (setupOpen ? TS_SECURITY_SETUP_WINDOW_OPEN : 0) |
                         (lockedOut ? TS_SECURITY_LOCKED_OUT : 0) |
                         (pairedCount > 0 ? TS_SECURITY_HAS_PAIRED_DEVICES : 0);
    caps.pairedDeviceCount = pairedCount;
    caps.maxPairedDevices = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;
    s_capsChar->setValue(reinterpret_cast<const uint8_t*>(&caps), sizeof(caps));
  }
}

static void sendResult(uint8_t opcode, uint32_t counter, uint8_t status, uint32_t rev) {
  TwinSignalConfigResultPacketV2 res{};
  res.version = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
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

class ServerCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    s_authSession.reset();
    clearEphemeralKeyLocked();
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);

    s_authSub.store(false, std::memory_order_release);
    portENTER_CRITICAL(&s_queueMux);
    s_qHead = s_qTail = s_qCount = 0;
    portEXIT_CRITICAL(&s_queueMux);
    s_connHandle.store(connInfo.getConnHandle(), std::memory_order_release);
    s_connected.store(true, std::memory_order_release);
    pServer->updateConnParams(connInfo.getConnHandle(), 16, 32, 0, 200);
  }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int) override {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    s_authSession.reset();
    clearEphemeralKeyLocked();
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);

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
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(val.data());
    const uint8_t ver = bytes[0];
    const uint32_t counter = val.size() >= 6 ? readU32(bytes + 2) : 0;

    uint8_t rejectionStatus = TS_STATUS_OK;
    if (ver != TWINSIGNAL_BLE_PROTOCOL_MAJOR ||
        val.size() < TWINSIGNAL_CMD_V3_HEADER_BYTES + TWINSIGNAL_AUTH_CMD_MAC_BYTES) {
      rejectionStatus = TS_STATUS_VERSION_MISMATCH;
    } else {
      const uint16_t payloadLen = readU16(bytes + 6);
      const size_t expectedSize = static_cast<size_t>(TWINSIGNAL_CMD_V3_HEADER_BYTES) +
                                  payloadLen + TWINSIGNAL_AUTH_CMD_MAC_BYTES;
      if (payloadLen > TWINSIGNAL_CMD_V3_MAX_PAYLOAD || expectedSize != val.size()) {
        rejectionStatus = TS_STATUS_INVALID_PARAM;
      } else {
        bool queueFull = false;
        portENTER_CRITICAL(&s_queueMux);
        queueFull = (s_qCount >= CMD_QUEUE_CAP);
        portEXIT_CRITICAL(&s_queueMux);
        if (queueFull) {
          rejectionStatus = TS_STATUS_BUSY;
        } else {
          if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
          s_authSession.verifyAndConsumeCommand(
              conn,
              counter,
              bytes,
              TWINSIGNAL_CMD_V3_HEADER_BYTES + payloadLen,
              bytes + TWINSIGNAL_CMD_V3_HEADER_BYTES + payloadLen,
              hmacSha256Mbedtls,
              rejectionStatus
          );
          if (s_authMux) xSemaphoreGive(s_authMux);
        }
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
      s_qTail = (s_qTail + 1) % CMD_QUEUE_CAP;
      ++s_qCount;
    }
    portEXIT_CRITICAL(&s_queueMux);
  }
};

class AuthChallengeCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    const uint32_t nowMs = millis();
    refreshSetupWindow(nowMs);
    TwinSignalAuthChallengePacket packet{};
    packet.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    packet.maxPairedDevices = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;
    memcpy(packet.deviceId, s_deviceId, sizeof(packet.deviceId));

    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    const bool pinSet = s_pinConfigured;
    const bool setupOpen = s_setupWindowOpen;
    const bool lockedOut = s_throttle.isLockedOut(nowMs);
    const uint16_t lockSec = s_throttle.remainingSec(nowMs);
    packet.failedAttempts = s_throttle.failedAttemptsClamped();
    packet.lockoutRemainingSec = lockSec;
    packet.pairedDeviceCount = s_deviceTable.count();
    packet.flags = (pinSet ? TS_CHALLENGE_PIN_SET : 0) |
                   (setupOpen ? TS_CHALLENGE_SETUP_WINDOW_OPEN : 0) |
                   (lockedOut ? TS_CHALLENGE_LOCKED_OUT : 0);

    const bool canIssueEcdh = pinSet || setupOpen;
    if (!pinSet && !setupOpen) {
      packet.status = TS_AUTH_PIN_NOT_SET;
    } else if (canIssueEcdh) {
      esp_fill_random(packet.serverNonce, sizeof(packet.serverNonce));
      if (pinSet) {
        memcpy(packet.pinSalt, s_pinSalt, sizeof(packet.pinSalt));
      } else {
        esp_fill_random(s_pendingSetupSalt, sizeof(s_pendingSetupSalt));
        memcpy(packet.pinSalt, s_pendingSetupSalt, sizeof(packet.pinSalt));
      }
      if (generateEphemeralKeyLocked() &&
          s_authSession.issueChallenge(connInfo.getConnHandle(), packet.serverNonce, s_ecdhPub, nowMs)) {
        memcpy(packet.serverPub, s_ecdhPub, sizeof(packet.serverPub));
        packet.status = lockedOut ? TS_AUTH_LOCKED_OUT : (pinSet ? TS_AUTH_OK : TS_AUTH_PIN_NOT_SET);
      } else {
        clearEphemeralKeyLocked();
        memset(packet.serverNonce, 0, sizeof(packet.serverNonce));
        memset(packet.serverPub, 0, sizeof(packet.serverPub));
        packet.status = TS_AUTH_INVALID_FRAME;
      }
    }
    if (s_authMux) xSemaphoreGive(s_authMux);

    pChar->setValue(reinterpret_cast<const uint8_t*>(&packet), sizeof(packet));
  }
};

class AuthProofCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    const std::string value = pChar->getValue();
    if (value.empty()) {
      sendAuthStatus(connInfo.getConnHandle(), 0, TS_AUTH_INVALID_FRAME, 0, 0, 0);
      return;
    }
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(value.data());
    const uint8_t authOp = bytes[0];
    const uint16_t conn = connInfo.getConnHandle();
    const uint32_t nowMs = millis();

    if (authOp == TS_AUTH_OP_TOKEN_AUTH) {
      if (value.size() != sizeof(TwinSignalTokenAuthRequestPacket)) {
        sendAuthStatus(conn, authOp, TS_AUTH_INVALID_FRAME, 0, 0, 0);
        return;
      }
      const auto* req = reinterpret_cast<const TwinSignalTokenAuthRequestPacket*>(bytes);
      const uint32_t firstCounter = readU32(bytes + 1);
      uint8_t status = TS_AUTH_BAD_PROOF;
      uint8_t fails = 0;
      uint16_t lockSec = 0;

      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      fails = s_throttle.failedAttemptsClamped();
      lockSec = s_throttle.remainingSec(nowMs);
      if (!s_pinConfigured) {
        s_authSession.clearChallenge();
        clearEphemeralKeyLocked();
        status = TS_AUTH_PIN_NOT_SET;
      } else {
        const int slot = s_deviceTable.findSlot(req->clientId);
        if (slot < 0) {
          s_authSession.clearChallenge();
          clearEphemeralKeyLocked();
          status = TS_AUTH_UNKNOWN_TOKEN;
        } else {
          const auto* rec = s_deviceTable.getSlot(static_cast<size_t>(slot));
          s_authSession.authenticateToken(
              conn, s_deviceId, req->clientId, req->clientNonce, firstCounter,
              req->proof, rec->deviceKey, nowMs, hmacSha256Mbedtls, status
          );
          clearEphemeralKeyLocked();
        }
      }
      if (s_authMux) xSemaphoreGive(s_authMux);

      sendAuthStatus(conn, authOp, status, fails, lockSec, firstCounter);
      return;
    }

    if (authOp == TS_AUTH_OP_PIN_PAIR) {
      if (value.size() != sizeof(TwinSignalPinPairRequestPacket)) {
        sendAuthStatus(conn, authOp, TS_AUTH_INVALID_FRAME, 0, 0, 0);
        return;
      }
      const auto* req = reinterpret_cast<const TwinSignalPinPairRequestPacket*>(bytes);
      const uint32_t firstCounter = readU32(bytes + 1);
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      if (s_pendingAuth.stage != PendingAuthStage::None) {
        const uint8_t fails = s_throttle.failedAttemptsClamped();
        const uint16_t lockSec = s_throttle.remainingSec(nowMs);
        if (s_authMux) xSemaphoreGive(s_authMux);
        sendAuthStatus(conn, authOp, TS_AUTH_PENDING, fails, lockSec, firstCounter);
        return;
      }
      s_pendingAuth.stage = PendingAuthStage::Queued;
      s_pendingAuth.authOp = authOp;
      s_pendingAuth.connHandle = conn;
      s_pendingAuth.receivedMs = nowMs;
      s_pendingAuth.firstCounter = firstCounter;
      memcpy(s_pendingAuth.clientId, req->clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES);
      s_pendingAuth.labelLen = req->labelLen;
      memcpy(s_pendingAuth.label, req->label, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
      memcpy(s_pendingAuth.clientNonce, req->clientNonce, TWINSIGNAL_AUTH_NONCE_BYTES);
      memcpy(s_pendingAuth.clientPub, req->clientPub, TWINSIGNAL_AUTH_PUBKEY_BYTES);
      memcpy(s_pendingAuth.proofOrTag, req->pinProof, TWINSIGNAL_AUTH_PROOF_BYTES);
      if (s_authMux) xSemaphoreGive(s_authMux);
      return;
    }

    if (authOp == TS_AUTH_OP_SETUP_PIN) {
      if (value.size() != sizeof(TwinSignalSetupPinRequestPacket)) {
        sendAuthStatus(conn, authOp, TS_AUTH_INVALID_FRAME, 0, 0, 0);
        return;
      }
      const auto* req = reinterpret_cast<const TwinSignalSetupPinRequestPacket*>(bytes);
      const uint32_t firstCounter = readU32(bytes + 1);
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      if (s_pendingAuth.stage != PendingAuthStage::None) {
        const uint8_t fails = s_throttle.failedAttemptsClamped();
        const uint16_t lockSec = s_throttle.remainingSec(nowMs);
        if (s_authMux) xSemaphoreGive(s_authMux);
        sendAuthStatus(conn, authOp, TS_AUTH_PENDING, fails, lockSec, firstCounter);
        return;
      }
      s_pendingAuth.stage = PendingAuthStage::Queued;
      s_pendingAuth.authOp = authOp;
      s_pendingAuth.connHandle = conn;
      s_pendingAuth.receivedMs = nowMs;
      s_pendingAuth.firstCounter = firstCounter;
      memcpy(s_pendingAuth.clientId, req->clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES);
      s_pendingAuth.labelLen = req->labelLen;
      memcpy(s_pendingAuth.label, req->label, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
      memcpy(s_pendingAuth.clientNonce, req->clientNonce, TWINSIGNAL_AUTH_NONCE_BYTES);
      memcpy(s_pendingAuth.clientPub, req->clientPub, TWINSIGNAL_AUTH_PUBKEY_BYTES);
      memcpy(s_pendingAuth.wrappedPin1, req->wrappedPin, TWINSIGNAL_AUTH_PIN_LENGTH);
      memcpy(s_pendingAuth.proofOrTag, req->setupTag, TWINSIGNAL_AUTH_PROOF_BYTES);
      if (s_authMux) xSemaphoreGive(s_authMux);
      return;
    }

    if (authOp == TS_AUTH_OP_CHANGE_PIN) {
      if (value.size() != sizeof(TwinSignalChangePinRequestPacket)) {
        sendAuthStatus(conn, authOp, TS_AUTH_INVALID_FRAME, 0, 0, 0);
        return;
      }
      const auto* req = reinterpret_cast<const TwinSignalChangePinRequestPacket*>(bytes);
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      if (s_pendingAuth.stage != PendingAuthStage::None) {
        const uint8_t fails = s_throttle.failedAttemptsClamped();
        const uint16_t lockSec = s_throttle.remainingSec(nowMs);
        if (s_authMux) xSemaphoreGive(s_authMux);
        sendAuthStatus(conn, authOp, TS_AUTH_PENDING, fails, lockSec, 0);
        return;
      }
      s_pendingAuth.stage = PendingAuthStage::Queued;
      s_pendingAuth.authOp = authOp;
      s_pendingAuth.connHandle = conn;
      s_pendingAuth.receivedMs = nowMs;
      s_pendingAuth.firstCounter = 0;
      memcpy(s_pendingAuth.clientNonce, req->clientNonce, TWINSIGNAL_AUTH_NONCE_BYTES);
      memcpy(s_pendingAuth.clientPub, req->clientPub, TWINSIGNAL_AUTH_PUBKEY_BYTES);
      memcpy(s_pendingAuth.wrappedPin1, req->wrappedCurrentPin, TWINSIGNAL_AUTH_PIN_LENGTH);
      memcpy(s_pendingAuth.wrappedPin2, req->wrappedNewPin, TWINSIGNAL_AUTH_PIN_LENGTH);
      memcpy(s_pendingAuth.proofOrTag, req->changeTag, TWINSIGNAL_AUTH_PROOF_BYTES);
      if (s_authMux) xSemaphoreGive(s_authMux);
      return;
    }

    sendAuthStatus(conn, authOp, TS_AUTH_INVALID_FRAME, 0, 0, 0);
  }
};

class AuthDevicesCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    uint8_t buf[sizeof(TwinSignalAuthorizedDevicesHeader) +
                TWINSIGNAL_MAX_AUTHORIZED_DEVICES * sizeof(TwinSignalAuthorizedDeviceEntry)]{};
    auto* hdr = reinterpret_cast<TwinSignalAuthorizedDevicesHeader*>(buf);
    hdr->version = 1;
    hdr->maxCount = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;

    size_t totalLen = sizeof(TwinSignalAuthorizedDevicesHeader);
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (!s_authSession.isAuthorized(connInfo.getConnHandle())) {
      hdr->status = TS_AUTH_UNAUTHORIZED;
      hdr->count = 0;
    } else {
      hdr->status = TS_AUTH_OK;
      uint8_t outCount = 0;
      auto* entries = reinterpret_cast<TwinSignalAuthorizedDeviceEntry*>(buf + sizeof(TwinSignalAuthorizedDevicesHeader));
      for (size_t i = 0; i < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++i) {
        const auto* rec = s_deviceTable.getSlot(i);
        if (!rec) continue;
        memcpy(entries[outCount].clientId, rec->clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES);
        entries[outCount].flags = s_authSession.isAuthorizedClient(rec->clientId) ? 0x01u : 0x00u;
        entries[outCount].labelLen = rec->labelLen;
        memcpy(entries[outCount].label, rec->label, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
        ++outCount;
      }
      hdr->count = outCount;
      totalLen += static_cast<size_t>(outCount) * sizeof(TwinSignalAuthorizedDeviceEntry);
    }
    if (s_authMux) xSemaphoreGive(s_authMux);

    pChar->setValue(buf, totalLen);
  }
};

ServerCb s_serverCb;
SubCb s_liveCb(s_liveSub);
SubCb s_diagCb(s_diagSub);
SubCb s_resCb(s_resSub);
SubCb s_authCb(s_authSub);
CmdCb s_cmdCb;
AuthChallengeCb s_authChallengeCb;
AuthProofCb s_authProofCb;
AuthDevicesCb s_authDevicesCb;

static void processPendingAuth(uint32_t nowMs, const TwinSignalRuntimeConfig& cfg) {
  // Handle queued request initialization under lock (without holding lock during NVS/PBKDF2)
  PendingAuthWork local{};
  bool haveQueued = false;
  bool runningPbkdf2 = false;

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (s_pendingAuth.stage == PendingAuthStage::Queued) {
    local = s_pendingAuth;
    haveQueued = true;
  } else if (s_pendingAuth.stage == PendingAuthStage::RunningPbkdf2) {
    runningPbkdf2 = true;
  }
  if (s_authMux) xSemaphoreGive(s_authMux);

  if (haveQueued) {
    TwinSignalSecurity::AuthSession::ChallengeSnapshot ch{};
    bool expired = false;
    bool ecdhOk = false;
    bool pinSet = false;
    bool setupOpen = false;
    bool lockedOut = false;
    uint8_t fails = 0;
    uint16_t lockSec = 0;
    uint8_t curPinVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
    uint8_t setupSaltCopy[TWINSIGNAL_AUTH_SALT_BYTES]{};
    bool sessionAuthorized = false;
    uint8_t sessionMacCopy[TWINSIGNAL_AUTH_KEY_BYTES]{};
    uint8_t sanitizedLabel[TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
    const uint8_t sanitizedLabelLen = TwinSignalSecurity::sanitizeLabel(
        local.label, local.labelLen, sanitizedLabel
    );

    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    const bool challengeOk = s_authSession.consumeChallenge(local.connHandle, local.receivedMs, ch, expired);
    ecdhOk = challengeOk && computeEcdhSharedSecretLocked(local.clientPub, local.sharedSecret);
    clearEphemeralKeyLocked();
    pinSet = s_pinConfigured;
    setupOpen = s_setupWindowOpen;
    lockedOut = s_throttle.isLockedOut(nowMs);
    fails = s_throttle.failedAttemptsClamped();
    lockSec = s_throttle.remainingSec(nowMs);
    memcpy(curPinVerifier, s_pinVerifier, sizeof(curPinVerifier));
    memcpy(setupSaltCopy, s_pendingSetupSalt, sizeof(setupSaltCopy));
    sessionAuthorized = s_authSession.isAuthorized(local.connHandle);
    memcpy(sessionMacCopy, s_authSession.sessionMacKey(), sizeof(sessionMacCopy));
    if (!challengeOk || !ecdhOk) {
      wipePendingAuthWork(s_pendingAuth);
    }
    if (s_authMux) xSemaphoreGive(s_authMux);

    if (!challengeOk) {
      sendAuthStatus(local.connHandle, local.authOp, expired ? TS_AUTH_EXPIRED : TS_AUTH_REPLAY,
                     fails, lockSec, local.firstCounter);
      wipePendingAuthWork(local);
      return;
    }
    if (!ecdhOk) {
      sendAuthStatus(local.connHandle, local.authOp, TS_AUTH_INVALID_FRAME, fails, lockSec, local.firstCounter);
      wipePendingAuthWork(local);
      return;
    }

    if (local.authOp == TS_AUTH_OP_PIN_PAIR) {
      uint8_t outStatus = TS_AUTH_BAD_PIN;
      bool pairedOk = false;
      uint8_t newDeviceKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
      uint8_t wrappedKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
      uint8_t wrapTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
      uint8_t newFails = fails;
      uint16_t newLockSec = lockSec;

      if (!pinSet) {
        outStatus = TS_AUTH_PIN_NOT_SET;
      } else if (lockedOut) {
        outStatus = TS_AUTH_LOCKED_OUT;
      } else if (!TwinSignalSecurity::isNonZero(local.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES) ||
                 local.firstCounter == UINT32_MAX) {
        outStatus = TS_AUTH_INVALID_FRAME;
      } else {
        uint8_t msg[268]{};
        const size_t msgLen = TwinSignalSecurity::buildPinPairMessage(
            local.sharedSecret, s_deviceId, ch.serverNonce, local.clientNonce,
            ch.serverPub, local.clientPub, local.clientId, sanitizedLabelLen,
            sanitizedLabel, local.firstCounter, msg
        );
        uint8_t expected[TWINSIGNAL_AUTH_PROOF_BYTES]{};
        const bool macOk = hmacSha256Mbedtls(curPinVerifier, sizeof(curPinVerifier), msg, msgLen, expected);
        const bool match = macOk && TwinSignalSecurity::constantTimeEquals(expected, local.proofOrTag, sizeof(expected));
        memset(msg, 0, sizeof(msg));
        memset(expected, 0, sizeof(expected));

        if (!match) {
          if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
          const uint32_t updatedFails = s_throttle.recordFailure(nowMs);
          newFails = s_throttle.failedAttemptsClamped();
          newLockSec = s_throttle.remainingSec(nowMs);
          outStatus = s_throttle.isLockedOut(nowMs) ? TS_AUTH_LOCKED_OUT : TS_AUTH_BAD_PIN;
          if (s_authMux) xSemaphoreGive(s_authMux);
          savePinThrottleToNvs(updatedFails);
          s_authConfigChanged = true;
        } else {
          esp_fill_random(newDeviceKey, sizeof(newDeviceKey));
          int slot = -1;
          TwinSignalSecurity::AuthorizedDeviceRecord rec{};
          bool tableOk = false;
          if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
          tableOk = s_deviceTable.upsert(local.clientId, sanitizedLabelLen, sanitizedLabel, newDeviceKey, &slot);
          if (tableOk && slot >= 0) {
            rec = *s_deviceTable.getSlot(static_cast<size_t>(slot));
          }
          if (s_authMux) xSemaphoreGive(s_authMux);

          if (!tableOk) {
            outStatus = TS_AUTH_DEVICE_LIMIT;
          } else if (!saveAuthSlotToNvs(static_cast<size_t>(slot), rec) || !savePinThrottleToNvs(0u)) {
            if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
            s_deviceTable.revoke(local.clientId);
            if (s_authMux) xSemaphoreGive(s_authMux);
            outStatus = TS_AUTH_STORAGE_ERROR;
          } else {
            TwinSignalSecurity::deriveDeviceKeyWrapAndTag(
                local.sharedSecret, curPinVerifier, ch.serverNonce, local.clientNonce,
                newDeviceKey, hmacSha256Mbedtls, wrappedKey, wrapTag
            );
            if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
            s_throttle.recordSuccess();
            s_authSession.establishSession(
                local.connHandle, s_deviceId, local.clientId, ch.serverNonce,
                local.clientNonce, local.firstCounter, newDeviceKey, hmacSha256Mbedtls
            );
            newFails = 0;
            newLockSec = 0;
            if (s_authMux) xSemaphoreGive(s_authMux);
            pairedOk = true;
            outStatus = TS_AUTH_OK;
            s_authConfigChanged = true;
          }
          memset(&rec, 0, sizeof(rec));
        }
      }

      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);

      memset(curPinVerifier, 0, sizeof(curPinVerifier));
      memset(newDeviceKey, 0, sizeof(newDeviceKey));
      sendAuthStatus(local.connHandle, local.authOp, outStatus, newFails, newLockSec,
                     local.firstCounter, pairedOk, wrappedKey, wrapTag);
      memset(wrappedKey, 0, sizeof(wrappedKey));
      memset(wrapTag, 0, sizeof(wrapTag));
      wipePendingAuthWork(local);
      if (s_authConfigChanged) {
        s_authConfigChanged = false;
        publishSnapshotAndCaps(cfg);
      }
      return;
    }

    if (local.authOp == TS_AUTH_OP_SETUP_PIN) {
      uint8_t failStatus = TS_AUTH_OK;
      if (pinSet) {
        failStatus = TS_AUTH_SETUP_REQUIRED;
      } else if (!setupOpen) {
        failStatus = TS_AUTH_SETUP_REQUIRED;
      } else if (!TwinSignalSecurity::isNonZero(local.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES) ||
                 local.firstCounter == UINT32_MAX) {
        failStatus = TS_AUTH_INVALID_FRAME;
      } else {
        uint8_t tagMsg[243]{};
        const size_t tagLen = TwinSignalSecurity::buildSetupTagMessage(
            s_deviceId, ch.serverNonce, local.clientNonce, ch.serverPub, local.clientPub,
            local.clientId, sanitizedLabelLen, sanitizedLabel, local.firstCounter,
            local.wrappedPin1, tagMsg
        );
        uint8_t expectedTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
        const bool tagOk = hmacSha256Mbedtls(local.sharedSecret, sizeof(local.sharedSecret), tagMsg, tagLen, expectedTag) &&
                           TwinSignalSecurity::constantTimeEquals(expectedTag, local.proofOrTag, sizeof(expectedTag));
        memset(tagMsg, 0, sizeof(tagMsg));
        memset(expectedTag, 0, sizeof(expectedTag));

        uint8_t pinMask[TWINSIGNAL_AUTH_KEY_BYTES]{};
        const bool maskOk = tagOk && TwinSignalSecurity::derivePinWrapKey(
            local.sharedSecret, s_deviceId, ch.serverNonce, local.clientNonce,
            ch.serverPub, local.clientPub, hmacSha256Mbedtls, pinMask
        );
        uint8_t plainPin[TWINSIGNAL_AUTH_PIN_LENGTH]{};
        if (maskOk) {
          for (size_t i = 0; i < TWINSIGNAL_AUTH_PIN_LENGTH; ++i) {
            plainPin[i] = static_cast<uint8_t>(local.wrappedPin1[i] ^ pinMask[i]);
          }
        }
        memset(pinMask, 0, sizeof(pinMask));

        if (!tagOk || !maskOk || !TwinSignalSecurity::isValidPinDigits(plainPin, sizeof(plainPin))) {
          failStatus = TS_AUTH_INVALID_FRAME;
        } else {
          if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
          s_pendingAuth.stage = PendingAuthStage::RunningPbkdf2;
          memcpy(s_pendingAuth.sharedSecret, local.sharedSecret, sizeof(local.sharedSecret));
          memcpy(s_pendingAuth.serverNonce, ch.serverNonce, sizeof(ch.serverNonce));
          memcpy(s_pendingAuth.serverPub, ch.serverPub, sizeof(ch.serverPub));
          memcpy(s_pendingAuth.newSalt, setupSaltCopy, sizeof(setupSaltCopy));
          memcpy(s_pendingAuth.newPinPlain, plainPin, sizeof(plainPin));
          s_pendingAuth.labelLen = sanitizedLabelLen;
          memcpy(s_pendingAuth.label, sanitizedLabel, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
          s_pendingAuth.pbkdf2Job.start(plainPin, setupSaltCopy, TWINSIGNAL_AUTH_PBKDF2_ITERS, hmacSha256Mbedtls);
          if (s_authMux) xSemaphoreGive(s_authMux);
        }
        memset(plainPin, 0, sizeof(plainPin));
      }

      memset(curPinVerifier, 0, sizeof(curPinVerifier));
      memset(sessionMacCopy, 0, sizeof(sessionMacCopy));
      if (failStatus != TS_AUTH_OK) {
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        wipePendingAuthWork(s_pendingAuth);
        if (s_authMux) xSemaphoreGive(s_authMux);
        sendAuthStatus(local.connHandle, local.authOp, failStatus, fails, lockSec, local.firstCounter);
      }
      wipePendingAuthWork(local);
      return;
    }

    if (local.authOp == TS_AUTH_OP_CHANGE_PIN) {
      uint8_t failStatus = TS_AUTH_OK;
      if (!sessionAuthorized) {
        failStatus = TS_AUTH_UNAUTHORIZED;
      } else if (!pinSet) {
        failStatus = TS_AUTH_PIN_NOT_SET;
      } else if (lockedOut) {
        failStatus = TS_AUTH_LOCKED_OUT;
      } else {
        uint8_t tagMsg[237]{};
        const size_t tagLen = TwinSignalSecurity::buildChangeTagMessage(
            local.sharedSecret, s_deviceId, ch.serverNonce, local.clientNonce,
            ch.serverPub, local.clientPub, local.wrappedPin1, local.wrappedPin2, tagMsg
        );
        uint8_t expectedTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
        const bool tagOk = hmacSha256Mbedtls(sessionMacCopy, sizeof(sessionMacCopy), tagMsg, tagLen, expectedTag) &&
                           TwinSignalSecurity::constantTimeEquals(expectedTag, local.proofOrTag, sizeof(expectedTag));
        memset(tagMsg, 0, sizeof(tagMsg));
        memset(expectedTag, 0, sizeof(expectedTag));

        uint8_t ks[TWINSIGNAL_AUTH_KEY_BYTES]{};
        const bool ksOk = tagOk && TwinSignalSecurity::deriveChangePinKeystream(
            local.sharedSecret, sessionMacCopy, s_deviceId, ch.serverNonce,
            local.clientNonce, ch.serverPub, local.clientPub, hmacSha256Mbedtls, ks
        );
        uint8_t curPin[TWINSIGNAL_AUTH_PIN_LENGTH]{};
        uint8_t newPin[TWINSIGNAL_AUTH_PIN_LENGTH]{};
        if (ksOk) {
          for (size_t i = 0; i < TWINSIGNAL_AUTH_PIN_LENGTH; ++i) {
            curPin[i] = static_cast<uint8_t>(local.wrappedPin1[i] ^ ks[i]);
            newPin[i] = static_cast<uint8_t>(local.wrappedPin2[i] ^ ks[TWINSIGNAL_AUTH_PIN_LENGTH + i]);
          }
        }
        memset(ks, 0, sizeof(ks));

        if (!tagOk || !ksOk ||
            !TwinSignalSecurity::isValidPinDigits(curPin, sizeof(curPin)) ||
            !TwinSignalSecurity::isValidPinDigits(newPin, sizeof(newPin))) {
          failStatus = TS_AUTH_INVALID_FRAME;
        } else {
          // Verify current PIN synchronously under existing pinSalt (fast check, 4096 iters ~15ms, rare action)
          uint8_t curVerCheck[TWINSIGNAL_AUTH_KEY_BYTES]{};
          uint8_t saltCopy[TWINSIGNAL_AUTH_SALT_BYTES]{};
          if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
          memcpy(saltCopy, s_pinSalt, sizeof(saltCopy));
          if (s_authMux) xSemaphoreGive(s_authMux);

          const bool curOk = TwinSignalSecurity::pbkdf2HmacSha256(
              curPin, saltCopy, TWINSIGNAL_AUTH_PBKDF2_ITERS, hmacSha256Mbedtls, curVerCheck
          ) && TwinSignalSecurity::constantTimeEquals(curVerCheck, curPinVerifier, sizeof(curVerCheck));
          memset(curVerCheck, 0, sizeof(curVerCheck));
          memset(saltCopy, 0, sizeof(saltCopy));

          if (!curOk) {
            if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
            const uint32_t updatedFails = s_throttle.recordFailure(nowMs);
            fails = s_throttle.failedAttemptsClamped();
            lockSec = s_throttle.remainingSec(nowMs);
            failStatus = s_throttle.isLockedOut(nowMs) ? TS_AUTH_LOCKED_OUT : TS_AUTH_BAD_PIN;
            if (s_authMux) xSemaphoreGive(s_authMux);
            savePinThrottleToNvs(updatedFails);
            s_authConfigChanged = true;
          } else {
            uint8_t freshSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
            esp_fill_random(freshSalt, sizeof(freshSalt));
            if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
            s_pendingAuth.stage = PendingAuthStage::RunningPbkdf2;
            memcpy(s_pendingAuth.serverNonce, ch.serverNonce, sizeof(ch.serverNonce));
            memcpy(s_pendingAuth.newSalt, freshSalt, sizeof(freshSalt));
            memcpy(s_pendingAuth.newPinPlain, newPin, sizeof(newPin));
            s_pendingAuth.pbkdf2Job.start(newPin, freshSalt, TWINSIGNAL_AUTH_PBKDF2_ITERS, hmacSha256Mbedtls);
            if (s_authMux) xSemaphoreGive(s_authMux);
            memset(freshSalt, 0, sizeof(freshSalt));
          }
        }
        memset(curPin, 0, sizeof(curPin));
        memset(newPin, 0, sizeof(newPin));
      }

      memset(curPinVerifier, 0, sizeof(curPinVerifier));
      memset(sessionMacCopy, 0, sizeof(sessionMacCopy));
      if (failStatus != TS_AUTH_OK) {
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        wipePendingAuthWork(s_pendingAuth);
        if (s_authMux) xSemaphoreGive(s_authMux);
        sendAuthStatus(local.connHandle, local.authOp, failStatus, fails, lockSec, 0);
      }
      wipePendingAuthWork(local);
      return;
    }
  }

  if (runningPbkdf2) {
    // Advance PBKDF2 in bounded ~4 ms slices so loop() never blocks lighting.
    s_pendingAuth.pbkdf2Job.step(1024u, hmacSha256Mbedtls);
    if (!s_pendingAuth.pbkdf2Job.finished) return;

    uint8_t newVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
    memcpy(newVerifier, s_pendingAuth.pbkdf2Job.t, sizeof(newVerifier));

    if (s_pendingAuth.authOp == TS_AUTH_OP_SETUP_PIN) {
      uint8_t newDeviceKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
      uint8_t wrappedKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
      uint8_t wrapTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
      esp_fill_random(newDeviceKey, sizeof(newDeviceKey));

      int slot = -1;
      TwinSignalSecurity::AuthorizedDeviceRecord rec{};
      bool tableOk = false;
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      tableOk = s_deviceTable.upsert(
          s_pendingAuth.clientId, s_pendingAuth.labelLen, s_pendingAuth.label, newDeviceKey, &slot
      );
      if (tableOk && slot >= 0) {
        rec = *s_deviceTable.getSlot(static_cast<size_t>(slot));
      }
      if (s_authMux) xSemaphoreGive(s_authMux);

      uint8_t status = TS_AUTH_STORAGE_ERROR;
      bool wrappedOk = false;
      if (!tableOk) {
        status = TS_AUTH_DEVICE_LIMIT;
      } else if (savePinVerifierToNvs(s_pendingAuth.newSalt, newVerifier) &&
                 saveAuthSlotToNvs(static_cast<size_t>(slot), rec)) {
        TwinSignalSecurity::deriveDeviceKeyWrapAndTag(
            s_pendingAuth.sharedSecret, newVerifier, s_pendingAuth.serverNonce,
            s_pendingAuth.clientNonce, newDeviceKey, hmacSha256Mbedtls, wrappedKey, wrapTag
        );
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        memcpy(s_pinSalt, s_pendingAuth.newSalt, sizeof(s_pinSalt));
        memcpy(s_pinVerifier, newVerifier, sizeof(s_pinVerifier));
        s_pinConfigured = true;
        s_setupWindowOpen = false;
        s_throttle.recordSuccess();
        s_authSession.establishSession(
            s_pendingAuth.connHandle, s_deviceId, s_pendingAuth.clientId,
            s_pendingAuth.serverNonce, s_pendingAuth.clientNonce,
            s_pendingAuth.firstCounter, newDeviceKey, hmacSha256Mbedtls
        );
        if (s_authMux) xSemaphoreGive(s_authMux);
        wrappedOk = true;
        status = TS_AUTH_OK;
        s_authConfigChanged = true;
      } else {
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        s_deviceTable.revoke(s_pendingAuth.clientId);
        if (s_authMux) xSemaphoreGive(s_authMux);
      }

      const uint16_t conn = s_pendingAuth.connHandle;
      const uint8_t op = s_pendingAuth.authOp;
      const uint32_t counter = s_pendingAuth.firstCounter;
      memset(&rec, 0, sizeof(rec));
      memset(newDeviceKey, 0, sizeof(newDeviceKey));
      memset(newVerifier, 0, sizeof(newVerifier));
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);

      sendAuthStatus(conn, op, status, 0, 0, counter, wrappedOk, wrappedKey, wrapTag);
      memset(wrappedKey, 0, sizeof(wrappedKey));
      memset(wrapTag, 0, sizeof(wrapTag));
    } else if (s_pendingAuth.authOp == TS_AUTH_OP_CHANGE_PIN) {
      uint8_t status = TS_AUTH_STORAGE_ERROR;
      if (savePinVerifierToNvs(s_pendingAuth.newSalt, newVerifier)) {
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        memcpy(s_pinSalt, s_pendingAuth.newSalt, sizeof(s_pinSalt));
        memcpy(s_pinVerifier, newVerifier, sizeof(s_pinVerifier));
        s_pinConfigured = true;
        s_throttle.recordSuccess();
        if (s_authMux) xSemaphoreGive(s_authMux);
        status = TS_AUTH_OK;
        s_authConfigChanged = true;
      }
      const uint16_t conn = s_pendingAuth.connHandle;
      const uint8_t op = s_pendingAuth.authOp;
      memset(newVerifier, 0, sizeof(newVerifier));
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      sendAuthStatus(conn, op, status, 0, 0, 0);
    }

    if (s_authConfigChanged) {
      s_authConfigChanged = false;
      publishSnapshotAndCaps(cfg);
    }
  }
}

static void pollBootButton(uint32_t nowMs, bool bootButtonPressed) {
  if (!bootButtonPressed) {
    if (s_bootWasPressed && !s_bootLongHandled) {
      const uint32_t heldMs = static_cast<uint32_t>(nowMs - s_bootPressStartMs);
      if (heldMs >= 60u && heldMs < 5000u && !s_pinConfigured) {
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        s_setupWindowOpen = true;
        s_setupWindowUntilMs = nowMs + TwinSignalSecurity::SETUP_WINDOW_MS;
        if (s_authMux) xSemaphoreGive(s_authMux);
        s_authConfigChanged = true;
        Serial.println("TSAUTH SETUP WINDOW OPEN (60s)");
      }
    }
    s_bootSawIdle = true;
    s_bootWasPressed = false;
    s_bootLongHandled = false;
    return;
  }

  if (!s_bootSawIdle) return;

  if (!s_bootWasPressed) {
    s_bootWasPressed = true;
    s_bootLongHandled = false;
    s_bootPressStartMs = nowMs;
    return;
  }

  if (!s_bootLongHandled && static_cast<uint32_t>(nowMs - s_bootPressStartMs) >= 5000u) {
    s_bootLongHandled = true;
    resetAllAuthToFactory(nowMs);
    Serial.println("TSAUTH RECOVERY RESET OK");
  }
}

} // namespace

void begin(TwinSignalRuntimeConfig& cfg, ConfigApplyFn onConfigApplied) {
  if (s_authMux == nullptr) {
    s_authMux = xSemaphoreCreateMutex();
  }
  s_nvsLoaded = loadConfigFromNvs(cfg);
  if (s_nvsLoaded && onConfigApplied) {
    onConfigApplied(cfg);
  }

  loadAuthStateFromNvs(millis());
  if (esp_read_mac(s_deviceId, ESP_MAC_BT) != ESP_OK) memset(s_deviceId, 0, sizeof(s_deviceId));

  if (!NimBLEDevice::init(TWINSIGNAL_BLE_DEVICE_NAME)) return;
  NimBLEDevice::setMTU(512);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEDevice::setSecurityAuth(false, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  s_server = NimBLEDevice::createServer();
  s_server->setCallbacks(&s_serverCb);
  s_server->advertiseOnDisconnect(false);

  NimBLEService* svc = s_server->createService(TWINSIGNAL_BLE_SERVICE_UUID);
  if (!svc) return;

  s_liveChar = svc->createCharacteristic(TWINSIGNAL_CHAR_LIVE_STATE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_liveChar) s_liveChar->setCallbacks(&s_liveCb);

  s_diagChar = svc->createCharacteristic(TWINSIGNAL_CHAR_DIAGNOSTICS_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_diagChar) s_diagChar->setCallbacks(&s_diagCb);

  s_cmdChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_CMD_UUID, NIMBLE_PROPERTY::WRITE);
  if (s_cmdChar) s_cmdChar->setCallbacks(&s_cmdCb);

  s_resChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_RESULT_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_resChar) s_resChar->setCallbacks(&s_resCb);

  s_snapChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_SNAPSHOT_UUID, NIMBLE_PROPERTY::READ);
  s_capsChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CAPABILITIES_UUID, NIMBLE_PROPERTY::READ);
  s_identChar = svc->createCharacteristic(TWINSIGNAL_CHAR_DEVICE_IDENTITY_UUID, NIMBLE_PROPERTY::READ);
  s_authChallengeChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_CHALLENGE_UUID, NIMBLE_PROPERTY::READ);
  s_authProofChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_PROOF_UUID, NIMBLE_PROPERTY::WRITE);
  s_authStatusChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_STATUS_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  s_authDevicesChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_DEVICES_UUID, NIMBLE_PROPERTY::READ);
  if (s_authChallengeChar) s_authChallengeChar->setCallbacks(&s_authChallengeCb);
  if (s_authProofChar) s_authProofChar->setCallbacks(&s_authProofCb);
  if (s_authStatusChar) s_authStatusChar->setCallbacks(&s_authCb);
  if (s_authDevicesChar) s_authDevicesChar->setCallbacks(&s_authDevicesCb);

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
    bool brakeRawActive,
    bool brakePinHigh,
    bool brakeActiveLevelHigh,
    bool leftActive,
    bool leftRawActive,
    bool rightActive,
    bool rightRawActive,
    bool indicatorPulse,
    uint8_t startupPhase,
    uint32_t brakeEdges,
    uint32_t leftEdges,
    uint32_t rightEdges,
    bool bootButtonPressed,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
) {
  refreshSetupWindow(nowMs);
  pollBootButton(nowMs, bootButtonPressed);
  pollSerialAuth(nowMs);
  processPendingAuth(nowMs, cfg);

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
    const uint16_t plen = item.len >= TWINSIGNAL_CMD_V3_HEADER_BYTES ? readU16(&item.data[6]) : 0xFFFFu;
    const uint8_t* p = &item.data[TWINSIGNAL_CMD_V3_HEADER_BYTES];

    if (item.rejectionStatus != TS_STATUS_OK) {
      sendResult(op, counter, item.rejectionStatus, cfg.configRevision);
      continue;
    }

    if (ver != TWINSIGNAL_BLE_PROTOCOL_MAJOR ||
        plen > TWINSIGNAL_CMD_V3_MAX_PAYLOAD ||
        static_cast<size_t>(TWINSIGNAL_CMD_V3_HEADER_BYTES + plen + TWINSIGNAL_AUTH_CMD_MAC_BYTES) != item.len) {
      sendResult(op, counter, TS_STATUS_VERSION_MISMATCH, cfg.configRevision);
      continue;
    }

    uint8_t status = TS_STATUS_OK;
    bool changed = false;
    bool revokeSelf = false;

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
        cfg.brightness = DEFAULT_BRIGHTNESS;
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
      case TS_OP_REVOKE_DEVICE: {
        if (plen != TWINSIGNAL_AUTH_CLIENT_ID_BYTES) {
          status = TS_STATUS_INVALID_PARAM;
          break;
        }
        int clearedSlot = -1;
        bool isSelf = false;
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        isSelf = s_authSession.isAuthorizedClient(p);
        const bool removed = s_deviceTable.revoke(p, &clearedSlot);
        if (s_authMux) xSemaphoreGive(s_authMux);

        if (!removed || clearedSlot < 0) {
          status = TS_STATUS_INVALID_PARAM;
        } else {
          clearAuthSlotInNvs(static_cast<size_t>(clearedSlot));
          s_authConfigChanged = true;
          revokeSelf = isSelf;
        }
        break;
      }
      case TS_OP_REVOKE_OTHER_DEVICES: {
        if (plen != 0) {
          status = TS_STATUS_INVALID_PARAM;
          break;
        }
        uint8_t keepId[TWINSIGNAL_AUTH_CLIENT_ID_BYTES]{};
        bool keepOccupied[TWINSIGNAL_MAX_AUTHORIZED_DEVICES]{};
        if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
        memcpy(keepId, s_authSession.authorizedClientId(), sizeof(keepId));
        s_deviceTable.revokeOthers(keepId);
        for (size_t s = 0; s < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++s) {
          keepOccupied[s] = (s_deviceTable.getSlot(s) != nullptr);
        }
        if (s_authMux) xSemaphoreGive(s_authMux);
        for (size_t s = 0; s < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++s) {
          if (!keepOccupied[s]) clearAuthSlotInNvs(s);
        }
        s_authConfigChanged = true;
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
    } else if (s_authConfigChanged) {
      s_authConfigChanged = false;
      publishSnapshotAndCaps(cfg);
    }
    sendResult(op, counter, status, cfg.configRevision);
    if (revokeSelf) {
      if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
      s_authSession.clearAuthorization();
      if (s_authMux) xSemaphoreGive(s_authMux);
    }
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
    pkt.diagInputFlags = TS_LIVE_DIAG_VALID |
                         (brakeRawActive ? TS_LIVE_DIAG_BRAKE_RAW_ACTIVE : 0x00) |
                         (brakeActive ? TS_LIVE_DIAG_BRAKE_DEB_ACTIVE : 0x00) |
                         (brakePinHigh ? TS_LIVE_DIAG_BRAKE_PIN_HIGH : 0x00) |
                         (brakeActiveLevelHigh ? TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH : 0x00) |
                         (leftRawActive ? TS_LIVE_DIAG_LEFT_RAW_ACTIVE : 0x00) |
                         (rightRawActive ? TS_LIVE_DIAG_RIGHT_RAW_ACTIVE : 0x00);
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

#endif
