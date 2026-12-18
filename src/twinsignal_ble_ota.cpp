// TwinSignal TSOT dual-slot OTA engine with anti-rollback and signature policy
// SPDX-License-Identifier: Apache-2.0

#if defined(ARDUINO_ARCH_ESP32)

#include "twinsignal_ble_internal.h"
#include "twinsignal_crc.h"
#include <esp_app_desc.h>
#include <esp_system.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <stddef.h>
#include <string.h>

namespace TwinSignalBle {
namespace detail {

std::atomic<bool> s_otaAbortPending{false};
std::atomic<bool> s_otaRebootScheduled{false};

namespace {

// The firmware OtaState and the host-testable policy enum must stay in
// lockstep; isOtaConfirmAllowed() and isOtaSessionStalled() below decide the
// recovery contract for both.
static_assert(static_cast<uint8_t>(OtaState::Idle) ==
                  static_cast<uint8_t>(twinsignal_ota::OtaSessionState::Idle) &&
              static_cast<uint8_t>(OtaState::Active) ==
                  static_cast<uint8_t>(twinsignal_ota::OtaSessionState::Active) &&
              static_cast<uint8_t>(OtaState::RebootPending) ==
                  static_cast<uint8_t>(twinsignal_ota::OtaSessionState::RebootPending),
              "OtaState must mirror twinsignal_ota::OtaSessionState values");

OtaState s_otaState = OtaState::Idle;
uint32_t s_otaTotalSize = 0;
uint32_t s_otaBytesWritten = 0;
uint32_t s_otaFailMarkerMs = 0;  // millis() of a mid-transfer abort, for the LED fail window
uint32_t s_otaLastChunkMs = 0;   // millis() of the last accepted DATA chunk, for stall detection
uint16_t s_otaExpectedChunk = 0;
uint32_t s_otaRunningCrc32 = 0xFFFFFFFFu;
uint8_t s_otaTrailerBuf[sizeof(TwinSignalOtaTrailer)] = {0};
size_t s_otaTrailerLen = 0;
uint8_t s_otaHeaderBuf[OTA_HEADER_VERIFY_BYTES] = {0};
size_t s_otaHeaderLen = 0;
bool s_otaImageHeaderChecked = false;
bool s_otaAppDescChecked = false;
uint32_t s_otaRebootAtMs = 0;
esp_ota_handle_t s_otaHandle = 0;
const esp_partition_t* s_otaPartition = nullptr;
mbedtls_sha256_context s_shaCtx;
bool s_shaActive = false;

bool verifyTsotSignature(const uint8_t sha256[32], const uint8_t sig64[64]) {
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

uint32_t minAllowedSecureVersion() {
  const esp_app_desc_t* runningDesc = esp_app_get_description();
  const uint32_t runningSecVer = runningDesc ? runningDesc->secure_version : 0u;
  const uint32_t persistedSecVer = loadMinOtaSecureVersionFromNvs();
  return (runningSecVer > persistedSecVer) ? runningSecVer : persistedSecVer;
}

} // namespace

void abortOtaSession() {
  if (s_otaState == OtaState::RebootPending) {
    return;
  }
  if (s_otaBytesWritten > 0u) {
    s_otaFailMarkerMs = millis();
  }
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
  s_otaLastChunkMs = 0;
  s_otaExpectedChunk = 0;
  s_otaRunningCrc32 = 0xFFFFFFFFu;
  memset(s_otaTrailerBuf, 0, sizeof(s_otaTrailerBuf));
  s_otaTrailerLen = 0;
  memset(s_otaHeaderBuf, 0, sizeof(s_otaHeaderBuf));
  s_otaHeaderLen = 0;
  s_otaImageHeaderChecked = false;
  s_otaAppDescChecked = false;
  s_otaPartition = nullptr;
}

void requestOtaAbortFromDisconnect() {
  s_otaAbortPending.store(true, std::memory_order_release);
}

void pollOtaMaintenance(uint32_t nowMs) {
  if (s_otaAbortPending.exchange(false, std::memory_order_acq_rel)) {
    abortOtaSession();
  }
  // An Active session whose client stopped sending chunks is abandoned (the
  // client crashed, or the link died without a disconnect event). Free it so
  // the next OTA can BEGIN and the LED progress bar cannot stick forever.
  if (s_otaState == OtaState::Active && s_otaLastChunkMs != 0u &&
      twinsignal_ota::isOtaSessionStalled(nowMs, s_otaLastChunkMs)) {
    abortOtaSession();
  }
  if (s_otaRebootScheduled.load(std::memory_order_acquire) &&
      static_cast<int32_t>(nowMs - s_otaRebootAtMs) >= 0) {
    esp_restart();
  }
}

// Main-loop view of the OTA transfer for the LED progress indication. State
// and counters are written by the NimBLE host task; the aligned 32-bit loads
// here are single instructions on RISC-V, matching the existing cross-task
// read pattern used for preview state.
OtaLedStatus otaLedStatusImpl() {
  const OtaState state = s_otaState;
  if (state == OtaState::Active) {
    const uint32_t total = s_otaTotalSize;
    const uint32_t written = s_otaBytesWritten;
    uint8_t percent = 0;
    if (total > 0u) {
      percent = (written >= total) ? 100u
                                   : static_cast<uint8_t>((written * 100u) / total);
    }
    return {OtaLedPhase::Progress, percent};
  }
  if (state == OtaState::RebootPending) {
    return {OtaLedPhase::Success, 100u};
  }
  const uint32_t failAt = s_otaFailMarkerMs;
  if (failAt != 0u && static_cast<int32_t>(millis() - failAt) >= 0 &&
      static_cast<uint32_t>(millis() - failAt) < 2000u) {
    return {OtaLedPhase::Failed, 0u};
  }
  return {OtaLedPhase::None, 0u};
}

void scheduleDeviceRestart(uint32_t nowMs) {
  if (!s_otaRebootScheduled.load(std::memory_order_acquire)) {
    s_otaRebootAtMs = nowMs + 300u;
    s_otaRebootScheduled.store(true, std::memory_order_release);
  }
}

uint8_t activeOtaSlot() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (!running) return 0xFF;
  if (running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return 0;
  if (running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return 1;
  return 0xFF;
}

uint8_t computeOtaFlags() {
  uint8_t flags = 0;
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  if (next != nullptr && next->size >= TWINSIGNAL_OTA_MAX_PACKAGE_BYTES) {
    flags |= 0x03;
  }
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (running && esp_ota_get_state_partition(running, &state) == ESP_OK) {
    if (state == ESP_OTA_IMG_PENDING_VERIFY) flags |= 0x04;
  }
  return flags;
}

uint8_t handleCmdRestartDevice(const uint8_t*, uint16_t, CommandContext& ctx) {
  scheduleDeviceRestart(ctx.nowMs);
  return TS_STATUS_OK;
}

uint8_t handleCmdOtaBegin(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  if (s_otaState != OtaState::Idle) return TS_STATUS_BUSY;

  const esp_partition_t* running = esp_ota_get_running_partition();
  esp_ota_img_states_t runningState = ESP_OTA_IMG_UNDEFINED;
  if (running && esp_ota_get_state_partition(running, &runningState) == ESP_OK &&
      runningState == ESP_OTA_IMG_PENDING_VERIFY) {
    return TS_STATUS_INVALID_STATE;
  }

  TwinSignalOtaBeginPayload req{};
  memcpy(&req, payload, sizeof(req));
  if (req.totalSize < 65536u || req.totalSize > TWINSIGNAL_OTA_MAX_PACKAGE_BYTES) {
    return TS_STATUS_INVALID_PARAM;
  }

  s_otaPartition = esp_ota_get_next_update_partition(nullptr);
  if (!s_otaPartition || s_otaPartition->size < req.totalSize) {
    return TS_STATUS_UNSUPPORTED;
  }

  if (esp_ota_begin(s_otaPartition, OTA_WITH_SEQUENTIAL_WRITES, &s_otaHandle) != ESP_OK) {
    s_otaHandle = 0;
    s_otaPartition = nullptr;
    return TS_STATUS_OTA_FLASH;
  }

  s_otaTotalSize = req.totalSize;
  s_otaBytesWritten = 0;
  s_otaLastChunkMs = ctx.nowMs;
  // A fresh transfer supersedes the failure blink of an earlier aborted one.
  s_otaFailMarkerMs = 0;
  s_otaExpectedChunk = 0;
  s_otaRunningCrc32 = 0xFFFFFFFFu;
  memset(s_otaTrailerBuf, 0, sizeof(s_otaTrailerBuf));
  s_otaTrailerLen = 0;
  memset(s_otaHeaderBuf, 0, sizeof(s_otaHeaderBuf));
  s_otaHeaderLen = 0;
  s_otaImageHeaderChecked = false;
  s_otaAppDescChecked = false;
  mbedtls_sha256_init(&s_shaCtx);
  mbedtls_sha256_starts(&s_shaCtx, 0);
  s_shaActive = true;
  s_otaState = OtaState::Active;
  return TS_STATUS_OK;
}

uint8_t handleCmdOtaData(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  if (s_otaState != OtaState::Active || s_otaBytesWritten >= s_otaTotalSize) {
    return TS_STATUS_INVALID_STATE;
  }
  // Any received DATA chunk is transfer activity, even a rejected one: only a
  // fully silent client counts as stalled.
  s_otaLastChunkMs = ctx.nowMs;
  if (plen <= sizeof(TwinSignalOtaDataHeader)) {
    return TS_STATUS_INVALID_PARAM;
  }

  TwinSignalOtaDataHeader hdr{};
  memcpy(&hdr, payload, sizeof(hdr));
  if (hdr.chunkIndex != s_otaExpectedChunk) {
    return TS_STATUS_INVALID_PARAM;
  }

  const uint8_t* chunkData = payload + sizeof(hdr);
  const size_t chunkLen = plen - sizeof(hdr);
  if (s_otaBytesWritten + chunkLen > s_otaTotalSize) {
    abortOtaSession();
    return TS_STATUS_INVALID_PARAM;
  }

  const bool isFinalChunk = (s_otaBytesWritten + chunkLen == s_otaTotalSize);
  if (!isFinalChunk && chunkLen < OTA_MIN_CHUNK_BYTES) {
    return TS_STATUS_INVALID_PARAM;
  }
  if (!isFinalChunk && s_otaExpectedChunk == 0xFFFFu) {
    abortOtaSession();
    return TS_STATUS_INVALID_PARAM;
  }

  const uint32_t appSize = s_otaTotalSize - static_cast<uint32_t>(sizeof(TwinSignalOtaTrailer));
  size_t offset = 0;
  if (s_otaBytesWritten < appSize) {
    const size_t remainingApp = static_cast<size_t>(appSize - s_otaBytesWritten);
    const size_t toApp = (chunkLen < remainingApp) ? chunkLen : remainingApp;

    if (!s_otaAppDescChecked) {
      const size_t room = sizeof(s_otaHeaderBuf) - s_otaHeaderLen;
      const size_t toCopy = (room < toApp) ? room : toApp;
      memcpy(s_otaHeaderBuf + s_otaHeaderLen, chunkData, toCopy);
      s_otaHeaderLen += toCopy;

      if (!s_otaImageHeaderChecked && s_otaHeaderLen >= TWINSIGNAL_OTA_IMAGE_CHIP_ID_OFFSET + 2u) {
        s_otaImageHeaderChecked = true;
        if (s_otaHeaderBuf[0] != TWINSIGNAL_OTA_IMAGE_MAGIC ||
            readU16(&s_otaHeaderBuf[TWINSIGNAL_OTA_IMAGE_CHIP_ID_OFFSET]) != TWINSIGNAL_OTA_IMAGE_CHIP_ID) {
          abortOtaSession();
          return TS_STATUS_OTA_CHECKSUM;
        }
      }

      if (s_otaHeaderLen >= OTA_HEADER_VERIFY_BYTES) {
        s_otaAppDescChecked = true;
        const uint32_t appDescMagic = readU32(&s_otaHeaderBuf[OTA_APP_DESC_OFFSET]);
        const uint32_t pkgSecVer = readU32(
            &s_otaHeaderBuf[OTA_APP_DESC_OFFSET + offsetof(esp_app_desc_t, secure_version)]
        );
        if (appDescMagic != ESP_APP_DESC_MAGIC_WORD || pkgSecVer < minAllowedSecureVersion()) {
          abortOtaSession();
          return TS_STATUS_OTA_CHECKSUM;
        }
      }
    }

    s_otaRunningCrc32 = TwinSignalCrc::crc32Update(s_otaRunningCrc32, chunkData, toApp);
    mbedtls_sha256_update(&s_shaCtx, chunkData, toApp);
    if (esp_ota_write(s_otaHandle, chunkData, toApp) != ESP_OK) {
      abortOtaSession();
      return TS_STATUS_OTA_FLASH;
    }
    offset += toApp;
  }

  if (offset < chunkLen) {
    const size_t toTrailer = chunkLen - offset;
    if (s_otaTrailerLen + toTrailer > sizeof(s_otaTrailerBuf)) {
      abortOtaSession();
      return TS_STATUS_INVALID_PARAM;
    }
    memcpy(s_otaTrailerBuf + s_otaTrailerLen, chunkData + offset, toTrailer);
    s_otaTrailerLen += toTrailer;
  }

  s_otaBytesWritten += static_cast<uint32_t>(chunkLen);
  if (!isFinalChunk) {
    ++s_otaExpectedChunk;
  }
  return TS_STATUS_OK;
}

uint8_t handleCmdOtaEnd(const uint8_t*, uint16_t, CommandContext& ctx) {
  if (s_otaState != OtaState::Active ||
      s_otaBytesWritten != s_otaTotalSize ||
      s_otaTrailerLen != sizeof(TwinSignalOtaTrailer) ||
      !s_otaImageHeaderChecked ||
      !s_otaAppDescChecked) {
    abortOtaSession();
    return TS_STATUS_INVALID_STATE;
  }

  uint8_t sha256[32]{};
  mbedtls_sha256_finish(&s_shaCtx, sha256);
  mbedtls_sha256_free(&s_shaCtx);
  s_shaActive = false;

  const uint32_t crc = s_otaRunningCrc32 ^ 0xFFFFFFFFu;
  TwinSignalOtaTrailer trailer{};
  memcpy(&trailer, s_otaTrailerBuf, sizeof(trailer));
  const bool magicOk = (memcmp(trailer.magic, "TSOT", 4) == 0) && (trailer.version == 1u);
  const auto sigMode = twinsignal_ota::classifyTrailer(trailer.flags, trailer.sigLen, trailer.signature);

  if (!magicOk ||
      !twinsignal_ota::isSignatureModeAllowed(sigMode) ||
      trailer.appCrc32 != crc ||
      (sigMode == twinsignal_ota::SignatureMode::Signed &&
       !verifyTsotSignature(sha256, trailer.signature))) {
    abortOtaSession();
    return TS_STATUS_OTA_CHECKSUM;
  }

  if (esp_ota_end(s_otaHandle) != ESP_OK || esp_ota_set_boot_partition(s_otaPartition) != ESP_OK) {
    s_otaHandle = 0;
    abortOtaSession();
    return TS_STATUS_OTA_FLASH;
  }

  s_otaHandle = 0;
  s_otaState = OtaState::RebootPending;
  s_otaRebootAtMs = ctx.nowMs + 800u;
  s_otaRebootScheduled.store(true, std::memory_order_release);
  return TS_STATUS_OK;
}

uint8_t handleCmdOtaAbort(const uint8_t*, uint16_t, CommandContext&) {
  if (s_otaState == OtaState::RebootPending) {
    return TS_STATUS_INVALID_STATE;
  }
  abortOtaSession();
  return TS_STATUS_OK;
}

uint8_t handleCmdOtaConfirm(const uint8_t*, uint16_t, CommandContext&) {
  // CONFIRM finalizes the RUNNING image (see twinsignal_ota_policy.h). It is
  // only meaningful once the transferred image has rebooted: during an Active
  // transfer it would mark the old firmware valid, and during RebootPending
  // the new image has not started yet. Rejections are safe for clients to
  // retry after the reboot; in Idle the command is idempotent.
  if (!twinsignal_ota::isOtaConfirmAllowed(
          static_cast<twinsignal_ota::OtaSessionState>(s_otaState))) {
    return TS_STATUS_INVALID_STATE;
  }
  if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
    return TS_STATUS_OTA_FLASH;
  }
  const esp_app_desc_t* runningDesc = esp_app_get_description();
  const uint32_t runningSecVer = runningDesc ? runningDesc->secure_version : 0u;
  const uint32_t persistedSecVer = loadMinOtaSecureVersionFromNvs();
  if (runningSecVer > persistedSecVer) {
    if (!saveMinOtaSecureVersionToNvs(runningSecVer)) {
      return TS_STATUS_STORAGE_ERROR;
    }
  }
  return TS_STATUS_OK;
}

} // namespace detail

OtaLedStatus otaLedStatus() {
  return detail::otaLedStatusImpl();
}
} // namespace TwinSignalBle

#endif
