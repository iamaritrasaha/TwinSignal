// TwinSignal BLE owner claim, recovery, device management, and ECDH/PBKDF2 auth
// SPDX-License-Identifier: Apache-2.0

#if defined(ARDUINO_ARCH_ESP32)

#include "twinsignal_ble_internal.h"
#include <esp_mac.h>
#include <esp_random.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <string.h>

namespace TwinSignalBle {
namespace detail {

SemaphoreHandle_t s_authMux = nullptr;
std::atomic<bool> s_authConfigChanged{false};

namespace {

TwinSignalSecurity::AuthSession s_authSession;
TwinSignalSecurity::PinThrottleState s_throttle;
TwinSignalSecurity::AuthorizedDeviceTable s_deviceTable;

bool s_ownerClaimed = false;
uint8_t s_authMode = TS_AUTH_MODE_NORMAL;
uint8_t s_pinSalt[TWINSIGNAL_AUTH_SALT_BYTES] = {0};
uint8_t s_pinVerifier[TWINSIGNAL_AUTH_KEY_BYTES] = {0};

bool s_recoveryConfigured = false;
uint8_t s_recoverySalt[TWINSIGNAL_AUTH_SALT_BYTES] = {0};
uint8_t s_recoveryVerifier[TWINSIGNAL_AUTH_KEY_BYTES] = {0};

uint8_t s_pendingSetupPinSalt[TWINSIGNAL_AUTH_SALT_BYTES] = {0};
uint8_t s_pendingSetupRecoverySalt[TWINSIGNAL_AUTH_SALT_BYTES] = {0};
uint8_t s_deviceId[6] = {0};

bool s_enrollmentWindowOpen = false;
uint32_t s_enrollmentWindowUntilMs = 0;

bool s_ecdhKeyValid = false;
bool s_ecdhKeyUsed = false;
mbedtls_mpi s_ecdhPriv;
uint8_t s_ecdhPub[TWINSIGNAL_AUTH_PUBKEY_BYTES] = {0};

char s_serialLine[96] = {0};
size_t s_serialLineLen = 0;

PendingAuthWork s_pendingAuth;
uint32_t s_nextAuthJobId = 0;

int mbedtlsEspRng(void*, unsigned char* buf, size_t len) {
  esp_fill_random(buf, len);
  return 0;
}

bool sha256Mbedtls(const uint8_t* data, size_t len, uint8_t out[TWINSIGNAL_AUTH_KEY_BYTES]) {
  if (data == nullptr || out == nullptr) return false;
  return mbedtls_sha256(data, len, out, 0) == 0;
}

bool hmacSha256Mbedtls(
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

void clearEphemeralKeyLocked() {
  if (s_ecdhKeyValid) {
    mbedtls_mpi_free(&s_ecdhPriv);
    s_ecdhKeyValid = false;
  }
  s_ecdhKeyUsed = false;
  memset(s_ecdhPub, 0, sizeof(s_ecdhPub));
}

bool generateEcdhKeypair(mbedtls_mpi& outPriv, uint8_t outPub[TWINSIGNAL_AUTH_PUBKEY_BYTES]) {
  mbedtls_ecp_group grp;
  mbedtls_ecp_point pub;
  mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point_init(&pub);
  mbedtls_mpi_init(&outPriv);

  size_t olen = 0;
  const bool ok =
      mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
      mbedtls_ecp_gen_keypair(&grp, &outPriv, &pub, mbedtlsEspRng, nullptr) == 0 &&
      mbedtls_ecp_point_write_binary(
          &grp, &pub, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, outPub, TWINSIGNAL_AUTH_PUBKEY_BYTES
      ) == 0 &&
      olen == TWINSIGNAL_AUTH_PUBKEY_BYTES;

  mbedtls_ecp_point_free(&pub);
  mbedtls_ecp_group_free(&grp);
  if (!ok) {
    mbedtls_mpi_free(&outPriv);
    memset(outPub, 0, TWINSIGNAL_AUTH_PUBKEY_BYTES);
    return false;
  }
  return true;
}

bool generateEphemeralKeyLocked() {
  clearEphemeralKeyLocked();
  mbedtls_mpi_init(&s_ecdhPriv);
  if (!generateEcdhKeypair(s_ecdhPriv, s_ecdhPub)) {
    memset(s_ecdhPub, 0, sizeof(s_ecdhPub));
    return false;
  }
  s_ecdhKeyValid = true;
  s_ecdhKeyUsed = false;
  return true;
}

bool computeEcdhSharedSecretLocked(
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

void wipePendingAuthWork(PendingAuthWork& work) {
  work.pbkdf2Job.reset();
  memset(work.clientId, 0, sizeof(work.clientId));
  memset(work.label, 0, sizeof(work.label));
  memset(work.clientNonce, 0, sizeof(work.clientNonce));
  memset(work.clientPub, 0, sizeof(work.clientPub));
  memset(work.sharedSecret, 0, sizeof(work.sharedSecret));
  memset(work.serverNonce, 0, sizeof(work.serverNonce));
  memset(work.serverPub, 0, sizeof(work.serverPub));
  memset(work.newPinSalt, 0, sizeof(work.newPinSalt));
  memset(work.newRecoverySalt, 0, sizeof(work.newRecoverySalt));
  memset(work.newPinPlain, 0, sizeof(work.newPinPlain));
  memset(work.newRecoverySecretPlain, 0, sizeof(work.newRecoverySecretPlain));
  memset(work.recoveryWrapKey, 0, sizeof(work.recoveryWrapKey));
  memset(work.wrappedPin1, 0, sizeof(work.wrappedPin1));
  memset(work.wrappedPin2, 0, sizeof(work.wrappedPin2));
  memset(work.wrappedRecoveryKey, 0, sizeof(work.wrappedRecoveryKey));
  memset(work.wrappedRecoverySecret, 0, sizeof(work.wrappedRecoverySecret));
  memset(work.proofOrTag, 0, sizeof(work.proofOrTag));
  work.stage = PendingAuthStage::None;
  work.jobId = 0;
  work.authOp = 0;
  work.connHandle = BLE_HS_CONN_HANDLE_NONE;
  work.receivedMs = 0;
  work.firstCounter = 0;
  work.labelLen = 0;
}

uint32_t allocateAuthJobIdLocked() {
  ++s_nextAuthJobId;
  if (s_nextAuthJobId == 0u) ++s_nextAuthJobId;
  return s_nextAuthJobId;
}

void refreshEnrollmentWindowLocked(uint32_t nowMs) {
  if (s_enrollmentWindowOpen && static_cast<int32_t>(nowMs - s_enrollmentWindowUntilMs) >= 0) {
    s_enrollmentWindowOpen = false;
    s_enrollmentWindowUntilMs = 0;
    s_authConfigChanged.store(true, std::memory_order_release);
  }
}

bool isValidStrictLabel(
    uint8_t rawLen,
    const uint8_t rawLabel[TWINSIGNAL_AUTH_LABEL_MAX_BYTES],
    uint8_t sanitizedOut[TWINSIGNAL_AUTH_LABEL_MAX_BYTES],
    uint8_t& sanitizedLenOut
) {
  sanitizedLenOut = 0;
  memset(sanitizedOut, 0, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
  if (rawLen < 1u || rawLen > TWINSIGNAL_AUTH_LABEL_MAX_BYTES) return false;
  sanitizedLenOut = TwinSignalSecurity::sanitizeLabel(rawLabel, rawLen, sanitizedOut);
  return sanitizedLenOut == rawLen;
}

void sendAuthStatus(
    uint16_t connHandle,
    uint8_t authOp,
    uint8_t status,
    uint8_t sessionRole,
    uint8_t failedAttempts,
    uint16_t lockoutRemainingSec,
    uint32_t firstCounter,
    bool hasWrappedKey = false,
    const uint8_t* wrappedDeviceKey = nullptr,
    const uint8_t* wrapTag = nullptr
) {
  if (!s_authStatusChar) return;
  if (!s_connected.load(std::memory_order_acquire) ||
      connHandle == BLE_HS_CONN_HANDLE_NONE ||
      connHandle != s_connHandle.load(std::memory_order_acquire)) {
    return;
  }
  TwinSignalAuthStatusPacket res{};
  res.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  res.authOp = authOp;
  res.status = status;
  res.sessionRole = sessionRole;
  res.failedAttempts = failedAttempts;
  res.lockoutRemainingSec = lockoutRemainingSec;
  res.firstCounter = firstCounter;
  res.hasWrappedKey = hasWrappedKey ? 1u : 0u;
  if (hasWrappedKey && wrappedDeviceKey && wrapTag) {
    memcpy(res.wrappedDeviceKey, wrappedDeviceKey, TWINSIGNAL_AUTH_KEY_BYTES);
    memcpy(res.wrapTag, wrapTag, TWINSIGNAL_AUTH_PROOF_BYTES);
  }
  s_authStatusChar->setValue(reinterpret_cast<const uint8_t*>(&res), sizeof(res));
  if (s_authSub.load(std::memory_order_acquire)) {
    s_authStatusChar->notify(reinterpret_cast<const uint8_t*>(&res), sizeof(res), connHandle);
  }
}

void persistThrottleFailureLocked(uint32_t nowMs, uint8_t& outFails, uint16_t& outLockSec, uint32_t& outRawFails) {
  outRawFails = s_throttle.recordFailure(nowMs);
  outFails = s_throttle.failedAttemptsClamped();
  outLockSec = s_throttle.remainingSec(nowMs);
  s_authConfigChanged.store(true, std::memory_order_release);
}

void commitThrottleFailureToNvs(uint32_t rawFails) {
  if (!savePinThrottleToNvs(rawFails)) {
    Serial.println("TSAUTH NVS throttle save failed");
  }
}

void serviceResetAuthToUnclaimed() {
  clearAllAuthInNvs();
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  s_ownerClaimed = false;
  s_authMode = TS_AUTH_MODE_NORMAL;
  s_recoveryConfigured = false;
  s_enrollmentWindowOpen = false;
  s_enrollmentWindowUntilMs = 0;
  memset(s_pinSalt, 0, sizeof(s_pinSalt));
  memset(s_pinVerifier, 0, sizeof(s_pinVerifier));
  memset(s_recoverySalt, 0, sizeof(s_recoverySalt));
  memset(s_recoveryVerifier, 0, sizeof(s_recoveryVerifier));
  s_deviceTable.clear();
  s_throttle.reset();
  s_authSession.reset();
  clearEphemeralKeyLocked();
  wipePendingAuthWork(s_pendingAuth);
  if (s_authMux) xSemaphoreGive(s_authMux);
  s_authConfigChanged.store(true, std::memory_order_release);
}

void processSerialAuthLine(const char* line, uint32_t nowMs) {
  if (strcmp(line, "TSAUTH STATUS") == 0) {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_throttle.refresh(nowMs)) {
      s_authConfigChanged.store(true, std::memory_order_release);
    }
    refreshEnrollmentWindowLocked(nowMs);
    const bool claimed = s_ownerClaimed;
    const uint8_t authMode = s_authMode;
    const uint8_t paired = s_deviceTable.count();
    const bool enrollOpen = s_enrollmentWindowOpen;
    const bool recSet = s_recoveryConfigured;
    const uint16_t lockSec = s_throttle.remainingSec(nowMs);
    if (s_authMux) xSemaphoreGive(s_authMux);
    Serial.printf(
        "TSAUTH STATUS MODE=%s CLAIMED=%u PAIRED=%u ENROLL_OPEN=%u RECOVERY_SET=%u LOCKOUT_S=%u\n",
        (authMode == TS_AUTH_MODE_PROTECTED) ? "PROTECTED" : "NORMAL",
        claimed ? 1u : 0u,
        static_cast<unsigned>(paired),
        enrollOpen ? 1u : 0u,
        recSet ? 1u : 0u,
        static_cast<unsigned>(lockSec)
    );
    return;
  }
  if (strcmp(line, "TSAUTH SERVICE_RESET CONFIRM") == 0) {
    if (s_connected.load(std::memory_order_acquire)) {
      Serial.println("TSAUTH SERVICE_RESET DENIED: disconnect BLE first");
      return;
    }
    serviceResetAuthToUnclaimed();
    Serial.println("TSAUTH SERVICE_RESET OK");
    return;
  }
  Serial.println("TSAUTH ERROR: unsupported command (use TSAUTH STATUS or TSAUTH SERVICE_RESET CONFIRM)");
}

struct AuthQueueRequest {
  uint8_t authOp = 0;
  uint32_t firstCounter = 0;
  uint8_t clientId[TWINSIGNAL_AUTH_CLIENT_ID_BYTES]{};
  uint8_t labelLen = 0;
  uint8_t label[TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  uint8_t clientNonce[TWINSIGNAL_AUTH_NONCE_BYTES]{};
  uint8_t clientPub[TWINSIGNAL_AUTH_PUBKEY_BYTES]{};
  uint8_t proofOrTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
  uint8_t wrappedPin1[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t wrappedPin2[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t wrappedRecoveryKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t wrappedRecoverySecret[TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES]{};
};

void wipeAuthQueueRequest(AuthQueueRequest& req) {
  memset(req.clientId, 0, sizeof(req.clientId));
  memset(req.label, 0, sizeof(req.label));
  memset(req.clientNonce, 0, sizeof(req.clientNonce));
  memset(req.clientPub, 0, sizeof(req.clientPub));
  memset(req.proofOrTag, 0, sizeof(req.proofOrTag));
  memset(req.wrappedPin1, 0, sizeof(req.wrappedPin1));
  memset(req.wrappedPin2, 0, sizeof(req.wrappedPin2));
  memset(req.wrappedRecoveryKey, 0, sizeof(req.wrappedRecoveryKey));
  memset(req.wrappedRecoverySecret, 0, sizeof(req.wrappedRecoverySecret));
  req = AuthQueueRequest{};
}

bool parseAuthQueueRequest(uint8_t authOp, const uint8_t* bytes, size_t len, AuthQueueRequest& out) {
  wipeAuthQueueRequest(out);
  out.authOp = authOp;

  switch (authOp) {
    case TS_AUTH_OP_CLAIM_OWNER: {
      if (len != sizeof(TwinSignalClaimOwnerRequestPacket)) return false;
      TwinSignalClaimOwnerRequestPacket pkt{};
      memcpy(&pkt, bytes, sizeof(pkt));
      out.firstCounter = pkt.firstCounter;
      memcpy(out.clientId, pkt.clientId, sizeof(out.clientId));
      out.labelLen = pkt.labelLen;
      memcpy(out.label, pkt.label, sizeof(out.label));
      memcpy(out.clientNonce, pkt.clientNonce, sizeof(out.clientNonce));
      memcpy(out.clientPub, pkt.clientPub, sizeof(out.clientPub));
      memcpy(out.wrappedPin1, pkt.wrappedPin, sizeof(out.wrappedPin1));
      memcpy(out.wrappedRecoverySecret, pkt.wrappedRecoverySecret, sizeof(out.wrappedRecoverySecret));
      memcpy(out.proofOrTag, pkt.claimTag, sizeof(out.proofOrTag));
      memset(&pkt, 0, sizeof(pkt));
      return true;
    }
    case TS_AUTH_OP_PIN_PAIR: {
      if (len != sizeof(TwinSignalPinPairRequestPacket)) return false;
      TwinSignalPinPairRequestPacket pkt{};
      memcpy(&pkt, bytes, sizeof(pkt));
      out.firstCounter = pkt.firstCounter;
      memcpy(out.clientId, pkt.clientId, sizeof(out.clientId));
      out.labelLen = pkt.labelLen;
      memcpy(out.label, pkt.label, sizeof(out.label));
      memcpy(out.clientNonce, pkt.clientNonce, sizeof(out.clientNonce));
      memcpy(out.clientPub, pkt.clientPub, sizeof(out.clientPub));
      memcpy(out.proofOrTag, pkt.pinProof, sizeof(out.proofOrTag));
      memset(&pkt, 0, sizeof(pkt));
      return true;
    }
    case TS_AUTH_OP_CHANGE_PIN: {
      if (len != sizeof(TwinSignalChangePinRequestPacket)) return false;
      TwinSignalChangePinRequestPacket pkt{};
      memcpy(&pkt, bytes, sizeof(pkt));
      out.firstCounter = 0;
      memcpy(out.clientNonce, pkt.clientNonce, sizeof(out.clientNonce));
      memcpy(out.clientPub, pkt.clientPub, sizeof(out.clientPub));
      memcpy(out.wrappedPin1, pkt.wrappedCurrentPin, sizeof(out.wrappedPin1));
      memcpy(out.wrappedPin2, pkt.wrappedNewPin, sizeof(out.wrappedPin2));
      memcpy(out.proofOrTag, pkt.changeTag, sizeof(out.proofOrTag));
      memset(&pkt, 0, sizeof(pkt));
      return true;
    }
    case TS_AUTH_OP_RECOVER_OWNER: {
      if (len != sizeof(TwinSignalRecoverOwnerRequestPacket)) return false;
      TwinSignalRecoverOwnerRequestPacket pkt{};
      memcpy(&pkt, bytes, sizeof(pkt));
      out.firstCounter = pkt.firstCounter;
      memcpy(out.clientId, pkt.clientId, sizeof(out.clientId));
      out.labelLen = pkt.labelLen;
      memcpy(out.label, pkt.label, sizeof(out.label));
      memcpy(out.clientNonce, pkt.clientNonce, sizeof(out.clientNonce));
      memcpy(out.clientPub, pkt.clientPub, sizeof(out.clientPub));
      memcpy(out.wrappedRecoveryKey, pkt.wrappedRecoveryKey, sizeof(out.wrappedRecoveryKey));
      memcpy(out.wrappedPin1, pkt.wrappedNewPin, sizeof(out.wrappedPin1));
      memcpy(out.wrappedRecoverySecret, pkt.wrappedNewRecoverySecret, sizeof(out.wrappedRecoverySecret));
      memcpy(out.proofOrTag, pkt.recoveryTag, sizeof(out.proofOrTag));
      memset(&pkt, 0, sizeof(pkt));
      return true;
    }
    default:
      return false;
  }
}

void enqueuePendingAuthWork(uint16_t connHandle, uint32_t nowMs, const AuthQueueRequest& req) {
  uint8_t immediateStatus = TS_AUTH_OK;
  uint8_t fails = 0;
  uint16_t lockSec = 0;

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (!s_connected.load(std::memory_order_acquire) ||
      connHandle != s_connHandle.load(std::memory_order_acquire)) {
    if (s_authMux) xSemaphoreGive(s_authMux);
    return;
  }
  if (s_throttle.refresh(nowMs)) {
    s_authConfigChanged.store(true, std::memory_order_release);
  }
  refreshEnrollmentWindowLocked(nowMs);
  fails = s_throttle.failedAttemptsClamped();
  lockSec = s_throttle.remainingSec(nowMs);

  if (req.authOp == TS_AUTH_OP_CLAIM_OWNER && s_ownerClaimed) {
    immediateStatus = TS_AUTH_ALREADY_CLAIMED;
  } else if (s_pendingAuth.stage != PendingAuthStage::None) {
    immediateStatus = TS_AUTH_PENDING;
  } else {
    wipePendingAuthWork(s_pendingAuth);
    s_pendingAuth.stage = PendingAuthStage::Queued;
    s_pendingAuth.jobId = allocateAuthJobIdLocked();
    s_pendingAuth.authOp = req.authOp;
    s_pendingAuth.connHandle = connHandle;
    s_pendingAuth.receivedMs = nowMs;
    s_pendingAuth.firstCounter = req.firstCounter;
    memcpy(s_pendingAuth.clientId, req.clientId, sizeof(s_pendingAuth.clientId));
    s_pendingAuth.labelLen = req.labelLen;
    memcpy(s_pendingAuth.label, req.label, sizeof(s_pendingAuth.label));
    memcpy(s_pendingAuth.clientNonce, req.clientNonce, sizeof(s_pendingAuth.clientNonce));
    memcpy(s_pendingAuth.clientPub, req.clientPub, sizeof(s_pendingAuth.clientPub));
    memcpy(s_pendingAuth.proofOrTag, req.proofOrTag, sizeof(s_pendingAuth.proofOrTag));
    memcpy(s_pendingAuth.wrappedPin1, req.wrappedPin1, sizeof(s_pendingAuth.wrappedPin1));
    memcpy(s_pendingAuth.wrappedPin2, req.wrappedPin2, sizeof(s_pendingAuth.wrappedPin2));
    memcpy(s_pendingAuth.wrappedRecoveryKey, req.wrappedRecoveryKey, sizeof(s_pendingAuth.wrappedRecoveryKey));
    memcpy(s_pendingAuth.wrappedRecoverySecret, req.wrappedRecoverySecret, sizeof(s_pendingAuth.wrappedRecoverySecret));
  }
  if (s_authMux) xSemaphoreGive(s_authMux);

  if (immediateStatus != TS_AUTH_OK) {
    const uint8_t claimFails = (req.authOp == TS_AUTH_OP_CLAIM_OWNER && immediateStatus == TS_AUTH_ALREADY_CLAIMED) ? 0u : fails;
    const uint16_t claimLock = (req.authOp == TS_AUTH_OP_CLAIM_OWNER && immediateStatus == TS_AUTH_ALREADY_CLAIMED) ? 0u : lockSec;
    sendAuthStatus(connHandle, req.authOp, immediateStatus, TS_ROLE_NONE, claimFails, claimLock, req.firstCounter);
  }
}

uint8_t validateQueuedPreconditions(
    const PendingAuthWork& local,
    bool claimed,
    bool enrollOpen,
    bool lockedOut,
    bool recSet,
    bool sessionAuthorized,
    bool sessionIsOwner,
    uint8_t sanitizedLabel[TWINSIGNAL_AUTH_LABEL_MAX_BYTES],
    uint8_t& sanitizedLabelLen
) {
  sanitizedLabelLen = 0;
  memset(sanitizedLabel, 0, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);

  switch (local.authOp) {
    case TS_AUTH_OP_CLAIM_OWNER:
      if (claimed) return TS_AUTH_ALREADY_CLAIMED;
      if (!TwinSignalSecurity::isNonZero(local.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES) ||
          !isValidStrictLabel(local.labelLen, local.label, sanitizedLabel, sanitizedLabelLen) ||
          local.firstCounter == UINT32_MAX) {
        return TS_AUTH_INVALID_FRAME;
      }
      return TS_AUTH_OK;

    case TS_AUTH_OP_PIN_PAIR:
      if (!claimed) return TS_AUTH_UNCLAIMED;
      if (!enrollOpen) return TS_AUTH_PAIRING_CLOSED;
      if (lockedOut) return TS_AUTH_LOCKED_OUT;
      if (!TwinSignalSecurity::isNonZero(local.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES) ||
          !isValidStrictLabel(local.labelLen, local.label, sanitizedLabel, sanitizedLabelLen) ||
          local.firstCounter == UINT32_MAX) {
        return TS_AUTH_INVALID_FRAME;
      }
      return TS_AUTH_OK;

    case TS_AUTH_OP_CHANGE_PIN:
      if (!sessionAuthorized) return TS_AUTH_UNAUTHORIZED;
      if (!sessionIsOwner) return TS_AUTH_OWNER_REQUIRED;
      if (!claimed) return TS_AUTH_UNCLAIMED;
      if (lockedOut) return TS_AUTH_LOCKED_OUT;
      return TS_AUTH_OK;

    case TS_AUTH_OP_RECOVER_OWNER:
      if (!claimed || !recSet) return TS_AUTH_UNCLAIMED;
      if (lockedOut) return TS_AUTH_LOCKED_OUT;
      if (!TwinSignalSecurity::isNonZero(local.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES) ||
          !isValidStrictLabel(local.labelLen, local.label, sanitizedLabel, sanitizedLabelLen) ||
          local.firstCounter == UINT32_MAX) {
        return TS_AUTH_INVALID_FRAME;
      }
      return TS_AUTH_OK;

    default:
      return TS_AUTH_INVALID_FRAME;
  }
}

// Shared state for one dequeued auth operation, after the common
// precondition, challenge-consumption, and ECDH steps have succeeded. Each
// operation handler receives it by reference; clearTempLocals() zeroes every
// copied key/salt buffer and the challenge snapshot, and must run on every
// exit path exactly as before the shell/handler split.
struct QueuedAuthOp {
  PendingAuthWork local{};
  TwinSignalSecurity::AuthSession::ChallengeSnapshot ch{};
  uint32_t nowMs = 0;
  const TwinSignalRuntimeConfig* cfg = nullptr;
  uint8_t fails = 0;
  uint16_t lockSec = 0;
  uint8_t sanitizedLabel[TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  uint8_t sanitizedLabelLen = 0;
  uint8_t curPinSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t curPinVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t curRecVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t sessionMacCopy[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t setupPinSaltCopy[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t setupRecSaltCopy[TWINSIGNAL_AUTH_SALT_BYTES]{};

  void clearTempLocals() {
    memset(curPinSalt, 0, sizeof(curPinSalt));
    memset(curPinVerifier, 0, sizeof(curPinVerifier));
    memset(curRecVerifier, 0, sizeof(curRecVerifier));
    memset(setupPinSaltCopy, 0, sizeof(setupPinSaltCopy));
    memset(setupRecSaltCopy, 0, sizeof(setupRecSaltCopy));
    memset(sessionMacCopy, 0, sizeof(sessionMacCopy));
    ch.reset();
  }
};

void authOpClaimOwner(QueuedAuthOp& op);
void authOpPinPair(QueuedAuthOp& op);
void authOpChangePin(QueuedAuthOp& op);
void authOpRecoverOwner(QueuedAuthOp& op);

void processQueuedAuthWork(uint32_t nowMs, const TwinSignalRuntimeConfig& cfg) {
  PendingAuthWork local{};
  TwinSignalSecurity::AuthSession::ChallengeSnapshot ch{};
  bool expired = false;
  bool challengeOk = false;
  bool ecdhOk = false;
  bool claimed = false;
  bool enrollOpen = false;
  bool lockedOut = false;
  bool recSet = false;
  uint8_t fails = 0;
  uint16_t lockSec = 0;
  uint8_t curPinSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t curPinVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t curRecVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t setupPinSaltCopy[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t setupRecSaltCopy[TWINSIGNAL_AUTH_SALT_BYTES]{};
  bool sessionAuthorized = false;
  bool sessionIsOwner = false;
  uint8_t sessionMacCopy[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t sanitizedLabel[TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  uint8_t sanitizedLabelLen = 0;
  uint8_t precheckStatus = TS_AUTH_OK;

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (s_pendingAuth.stage != PendingAuthStage::Queued) {
    if (s_authMux) xSemaphoreGive(s_authMux);
    return;
  }
  if (!s_connected.load(std::memory_order_acquire) ||
      s_pendingAuth.connHandle != s_connHandle.load(std::memory_order_acquire)) {
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    return;
  }

  local = s_pendingAuth;
  if (s_throttle.refresh(nowMs)) {
    s_authConfigChanged.store(true, std::memory_order_release);
  }
  refreshEnrollmentWindowLocked(nowMs);

  claimed = s_ownerClaimed;
  enrollOpen = s_enrollmentWindowOpen && static_cast<int32_t>(nowMs - s_enrollmentWindowUntilMs) < 0;
  lockedOut = s_throttle.isLockedOut(nowMs);
  recSet = s_recoveryConfigured;
  fails = s_throttle.failedAttemptsClamped();
  lockSec = s_throttle.remainingSec(nowMs);
  sessionAuthorized = s_authSession.isAuthorized(local.connHandle);
  sessionIsOwner = s_authSession.isOwner(local.connHandle);

  // H4 + M1: validate all preconditions & strict label before consuming challenge or running ECDH!
  precheckStatus = validateQueuedPreconditions(
      local, claimed, enrollOpen, lockedOut, recSet,
      sessionAuthorized, sessionIsOwner, sanitizedLabel, sanitizedLabelLen
  );
  if (precheckStatus != TS_AUTH_OK) {
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    const uint8_t role = (local.authOp == TS_AUTH_OP_CHANGE_PIN && sessionIsOwner) ? TS_ROLE_OWNER : TS_ROLE_NONE;
    sendAuthStatus(local.connHandle, local.authOp, precheckStatus, role, fails, lockSec, local.firstCounter);
    wipePendingAuthWork(local);
    return;
  }

  memcpy(curPinSalt, s_pinSalt, sizeof(curPinSalt));
  memcpy(curPinVerifier, s_pinVerifier, sizeof(curPinVerifier));
  memcpy(curRecVerifier, s_recoveryVerifier, sizeof(curRecVerifier));
  memcpy(setupPinSaltCopy, s_pendingSetupPinSalt, sizeof(setupPinSaltCopy));
  memcpy(setupRecSaltCopy, s_pendingSetupRecoverySalt, sizeof(setupRecSaltCopy));
  memcpy(sessionMacCopy, s_authSession.sessionMacKey(), sizeof(sessionMacCopy));

  challengeOk = s_authSession.consumeChallenge(local.connHandle, local.receivedMs, ch, expired);
  ecdhOk = challengeOk && computeEcdhSharedSecretLocked(local.clientPub, local.sharedSecret);
  clearEphemeralKeyLocked();
  if (!challengeOk || !ecdhOk) {
    wipePendingAuthWork(s_pendingAuth);
  }
  if (s_authMux) xSemaphoreGive(s_authMux);

  auto clearTempLocals = [&]() {
    memset(curPinSalt, 0, sizeof(curPinSalt));
    memset(curPinVerifier, 0, sizeof(curPinVerifier));
    memset(curRecVerifier, 0, sizeof(curRecVerifier));
    memset(setupPinSaltCopy, 0, sizeof(setupPinSaltCopy));
    memset(setupRecSaltCopy, 0, sizeof(setupRecSaltCopy));
    memset(sessionMacCopy, 0, sizeof(sessionMacCopy));
    ch.reset();
  };

  if (!challengeOk) {
    clearTempLocals();
    sendAuthStatus(local.connHandle, local.authOp, expired ? TS_AUTH_EXPIRED : TS_AUTH_REPLAY,
                   TS_ROLE_NONE, fails, lockSec, local.firstCounter);
    wipePendingAuthWork(local);
    return;
  }
  if (!ecdhOk) {
    clearTempLocals();
    sendAuthStatus(local.connHandle, local.authOp, TS_AUTH_INVALID_FRAME,
                   TS_ROLE_NONE, fails, lockSec, local.firstCounter);
    wipePendingAuthWork(local);
    return;
  }

  // Hand the validated, challenge-verified operation to its handler with the
  // shared key-material copies; the shell's copies are wiped immediately and
  // each handler wipes its own on every exit path.
  QueuedAuthOp op;
  op.local = local;
  op.ch = ch;
  op.nowMs = nowMs;
  op.cfg = &cfg;
  op.fails = fails;
  op.lockSec = lockSec;
  op.sanitizedLabelLen = sanitizedLabelLen;
  memcpy(op.sanitizedLabel, sanitizedLabel, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
  memcpy(op.curPinSalt, curPinSalt, sizeof(op.curPinSalt));
  memcpy(op.curPinVerifier, curPinVerifier, sizeof(op.curPinVerifier));
  memcpy(op.curRecVerifier, curRecVerifier, sizeof(op.curRecVerifier));
  memcpy(op.sessionMacCopy, sessionMacCopy, sizeof(op.sessionMacCopy));
  memcpy(op.setupPinSaltCopy, setupPinSaltCopy, sizeof(op.setupPinSaltCopy));
  memcpy(op.setupRecSaltCopy, setupRecSaltCopy, sizeof(op.setupRecSaltCopy));
  clearTempLocals();

  switch (local.authOp) {
    case TS_AUTH_OP_CLAIM_OWNER:
      authOpClaimOwner(op);
      return;
    case TS_AUTH_OP_PIN_PAIR:
      authOpPinPair(op);
      return;
    case TS_AUTH_OP_CHANGE_PIN:
      authOpChangePin(op);
      return;
    case TS_AUTH_OP_RECOVER_OWNER:
      authOpRecoverOwner(op);
      return;
    default:
      break;
  }
  // validateQueuedPreconditions rejects every other authOp; defensive only.
  wipePendingAuthWork(op.local);
  op.clearTempLocals();
}

// Owner-claim operation: verify the claim tag, unwrap the new Owner PIN and
// recovery secret, and hand off to the asynchronous PBKDF2 stage.
void authOpClaimOwner(QueuedAuthOp& op) {
  PendingAuthWork& local = op.local;
  TwinSignalSecurity::AuthSession::ChallengeSnapshot& ch = op.ch;
  const uint32_t nowMs = op.nowMs;
  uint8_t& fails = op.fails;
  uint16_t& lockSec = op.lockSec;
  uint8_t (&sanitizedLabel)[TWINSIGNAL_AUTH_LABEL_MAX_BYTES] = op.sanitizedLabel;
  const uint8_t sanitizedLabelLen = op.sanitizedLabelLen;
  uint8_t (&setupPinSaltCopy)[TWINSIGNAL_AUTH_SALT_BYTES] = op.setupPinSaltCopy;
  uint8_t (&setupRecSaltCopy)[TWINSIGNAL_AUTH_SALT_BYTES] = op.setupRecSaltCopy;

  uint8_t failStatus = TS_AUTH_OK;
  uint8_t tagMsg[259]{};
  const size_t tagLen = TwinSignalSecurity::buildClaimTagMessage(
      s_deviceId, ch.serverNonce, local.clientNonce, ch.serverPub, local.clientPub,
      local.clientId, sanitizedLabelLen, sanitizedLabel, local.firstCounter,
      local.wrappedPin1, local.wrappedRecoverySecret, tagMsg
  );
  uint8_t expectedTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
  const bool tagOk = hmacSha256Mbedtls(local.sharedSecret, sizeof(local.sharedSecret), tagMsg, tagLen, expectedTag) &&
                     TwinSignalSecurity::constantTimeEquals(expectedTag, local.proofOrTag, sizeof(expectedTag));
  memset(tagMsg, 0, sizeof(tagMsg));
  memset(expectedTag, 0, sizeof(expectedTag));

  uint8_t claimMask[TWINSIGNAL_AUTH_KEY_BYTES]{};
  const bool maskOk = tagOk && TwinSignalSecurity::deriveClaimWrapKey(
      local.sharedSecret, s_deviceId, ch.serverNonce, local.clientNonce,
      ch.serverPub, local.clientPub, hmacSha256Mbedtls, claimMask
  );
  uint8_t plainPin[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t plainRecSecret[TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES]{};
  if (maskOk) {
    for (size_t i = 0; i < TWINSIGNAL_AUTH_PIN_LENGTH; ++i) {
      plainPin[i] = static_cast<uint8_t>(local.wrappedPin1[i] ^ claimMask[i]);
    }
    for (size_t i = 0; i < TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES; ++i) {
      plainRecSecret[i] = static_cast<uint8_t>(local.wrappedRecoverySecret[i] ^ claimMask[TWINSIGNAL_AUTH_PIN_LENGTH + i]);
    }
  }
  memset(claimMask, 0, sizeof(claimMask));

  if (!tagOk || !maskOk ||
      !TwinSignalSecurity::isValidPinDigits(plainPin, sizeof(plainPin)) ||
      !TwinSignalSecurity::isNonZero(plainRecSecret, sizeof(plainRecSecret))) {
    failStatus = TS_AUTH_INVALID_FRAME;
  } else {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_pendingAuth.jobId != local.jobId ||
        !s_connected.load(std::memory_order_acquire) ||
        s_connHandle.load(std::memory_order_acquire) != local.connHandle) {
      if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      memset(plainPin, 0, sizeof(plainPin));
      memset(plainRecSecret, 0, sizeof(plainRecSecret));
      op.clearTempLocals();
      wipePendingAuthWork(local);
      return;
    }
    if (s_ownerClaimed) {
      failStatus = TS_AUTH_ALREADY_CLAIMED;
    } else {
      s_pendingAuth.stage = PendingAuthStage::RunningPbkdf2;
      memcpy(s_pendingAuth.sharedSecret, local.sharedSecret, sizeof(local.sharedSecret));
      memcpy(s_pendingAuth.serverNonce, ch.serverNonce, sizeof(ch.serverNonce));
      memcpy(s_pendingAuth.serverPub, ch.serverPub, sizeof(ch.serverPub));
      memcpy(s_pendingAuth.newPinSalt, setupPinSaltCopy, sizeof(setupPinSaltCopy));
      memcpy(s_pendingAuth.newRecoverySalt, setupRecSaltCopy, sizeof(setupRecSaltCopy));
      memcpy(s_pendingAuth.newPinPlain, plainPin, sizeof(plainPin));
      memcpy(s_pendingAuth.newRecoverySecretPlain, plainRecSecret, sizeof(plainRecSecret));
      s_pendingAuth.labelLen = sanitizedLabelLen;
      memcpy(s_pendingAuth.label, sanitizedLabel, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
      if (!s_pendingAuth.pbkdf2Job.start(plainPin, setupPinSaltCopy, TWINSIGNAL_AUTH_PBKDF2_ITERS, hmacSha256Mbedtls)) {
        failStatus = TS_AUTH_INVALID_FRAME;
      }
    }
    if (s_authMux) xSemaphoreGive(s_authMux);
  }
  memset(plainPin, 0, sizeof(plainPin));
  memset(plainRecSecret, 0, sizeof(plainRecSecret));
  op.clearTempLocals();
  if (failStatus != TS_AUTH_OK) {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    sendAuthStatus(local.connHandle, local.authOp, failStatus, TS_ROLE_NONE, fails, lockSec, local.firstCounter);
  }
  wipePendingAuthWork(local);
}

// PIN pairing operation: verify the pair MAC against the current PIN
// verifier, register the device, and establish a DEVICE-role session.
void authOpPinPair(QueuedAuthOp& op) {
  PendingAuthWork& local = op.local;
  TwinSignalSecurity::AuthSession::ChallengeSnapshot& ch = op.ch;
  const uint32_t nowMs = op.nowMs;
  const TwinSignalRuntimeConfig* cfg = op.cfg;
  const uint8_t fails = op.fails;
  const uint16_t lockSec = op.lockSec;
  uint8_t (&sanitizedLabel)[TWINSIGNAL_AUTH_LABEL_MAX_BYTES] = op.sanitizedLabel;
  const uint8_t sanitizedLabelLen = op.sanitizedLabelLen;
  uint8_t (&curPinVerifier)[TWINSIGNAL_AUTH_KEY_BYTES] = op.curPinVerifier;

  uint8_t outStatus = TS_AUTH_BAD_PIN;
  bool pairedOk = false;
  uint8_t outRole = TS_ROLE_NONE;
  uint8_t newDeviceKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t wrappedKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t wrapTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
  uint8_t newFails = fails;
  uint16_t newLockSec = lockSec;
  bool shouldSend = true;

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
    uint32_t rawFails = 0;
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    persistThrottleFailureLocked(nowMs, newFails, newLockSec, rawFails);
    outStatus = s_throttle.isLockedOut(nowMs) ? TS_AUTH_LOCKED_OUT : TS_AUTH_BAD_PIN;
    if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    commitThrottleFailureToNvs(rawFails);
  } else {
    esp_fill_random(newDeviceKey, sizeof(newDeviceKey));
    int slot = -1;
    TwinSignalSecurity::AuthorizedDeviceRecord rec{};
    bool tableOk = false;
    bool connStillValid = false;

    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    connStillValid = (s_pendingAuth.jobId == local.jobId &&
                      s_connected.load(std::memory_order_acquire) &&
                      s_connHandle.load(std::memory_order_acquire) == local.connHandle);
    if (connStillValid) {
      tableOk = s_deviceTable.upsertPairedDevice(local.clientId, sanitizedLabelLen, sanitizedLabel, newDeviceKey, &slot);
      if (tableOk && slot >= 0) {
        rec = *s_deviceTable.getSlot(static_cast<size_t>(slot));
      }
    }
    if (!connStillValid) {
      if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      shouldSend = false;
    } else if (!tableOk) {
      if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      outStatus = TS_AUTH_DEVICE_LIMIT;
    } else {
      if (!saveAuthSlotToNvs(static_cast<size_t>(slot), rec) || !savePinThrottleToNvs(0u)) {
        s_deviceTable.revokeDevice(local.clientId);
        if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
        if (s_authMux) xSemaphoreGive(s_authMux);
        outStatus = TS_AUTH_STORAGE_ERROR;
      } else {
        TwinSignalSecurity::deriveDeviceKeyWrapAndTag(
            local.sharedSecret, curPinVerifier, ch.serverNonce, local.clientNonce,
            newDeviceKey, hmacSha256Mbedtls, wrappedKey, wrapTag
        );
        s_throttle.recordSuccess();
        s_enrollmentWindowOpen = false;
        s_enrollmentWindowUntilMs = 0;
        s_authSession.establishSession(
            local.connHandle, s_deviceId, local.clientId, TS_ROLE_DEVICE,
            ch.serverNonce, local.clientNonce, local.firstCounter, newDeviceKey, hmacSha256Mbedtls
        );
        if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
        if (s_authMux) xSemaphoreGive(s_authMux);
        outRole = TS_ROLE_DEVICE;
        newFails = 0;
        newLockSec = 0;
        pairedOk = true;
        outStatus = TS_AUTH_OK;
        s_authConfigChanged.store(true, std::memory_order_release);
      }
    }
    rec.reset();
  }

  op.clearTempLocals();
  memset(newDeviceKey, 0, sizeof(newDeviceKey));
  if (shouldSend) {
    sendAuthStatus(local.connHandle, local.authOp, outStatus, outRole, newFails, newLockSec,
                   local.firstCounter, pairedOk, wrappedKey, wrapTag);
  }
  memset(wrappedKey, 0, sizeof(wrappedKey));
  memset(wrapTag, 0, sizeof(wrapTag));
  wipePendingAuthWork(local);
  if (s_authConfigChanged.exchange(false, std::memory_order_acq_rel)) {
    publishSnapshotAndCaps(*cfg);
  }
}

// Owner PIN change operation: verify the change tag against the session MAC,
// unwrap current and new PINs, and hand off to the verifying-current-pin
// PBKDF2 stage.
void authOpChangePin(QueuedAuthOp& op) {
  PendingAuthWork& local = op.local;
  TwinSignalSecurity::AuthSession::ChallengeSnapshot& ch = op.ch;
  uint8_t& fails = op.fails;
  uint16_t& lockSec = op.lockSec;
  uint8_t (&curPinSalt)[TWINSIGNAL_AUTH_SALT_BYTES] = op.curPinSalt;
  uint8_t (&sessionMacCopy)[TWINSIGNAL_AUTH_KEY_BYTES] = op.sessionMacCopy;

  uint8_t failStatus = TS_AUTH_OK;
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
    // H2: transition to non-blocking VerifyingCurrentPin stage (1024-iteration slices).
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_pendingAuth.jobId != local.jobId ||
        !s_connected.load(std::memory_order_acquire) ||
        s_connHandle.load(std::memory_order_acquire) != local.connHandle) {
      if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      memset(curPin, 0, sizeof(curPin));
      memset(newPin, 0, sizeof(newPin));
      op.clearTempLocals();
      wipePendingAuthWork(local);
      return;
    }
    if (!s_ownerClaimed) {
      failStatus = TS_AUTH_UNCLAIMED;
    } else if (!s_authSession.isOwner(local.connHandle)) {
      failStatus = TS_AUTH_OWNER_REQUIRED;
    } else {
      s_pendingAuth.stage = PendingAuthStage::VerifyingCurrentPin;
      memcpy(s_pendingAuth.serverNonce, ch.serverNonce, sizeof(ch.serverNonce));
      memcpy(s_pendingAuth.newPinPlain, newPin, sizeof(newPin));
      if (!s_pendingAuth.pbkdf2Job.start(curPin, curPinSalt, TWINSIGNAL_AUTH_PBKDF2_ITERS, hmacSha256Mbedtls)) {
        failStatus = TS_AUTH_INVALID_FRAME;
      }
    }
    if (s_authMux) xSemaphoreGive(s_authMux);
  }

  memset(curPin, 0, sizeof(curPin));
  memset(newPin, 0, sizeof(newPin));
  op.clearTempLocals();
  if (failStatus != TS_AUTH_OK) {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    sendAuthStatus(local.connHandle, local.authOp, failStatus, TS_ROLE_OWNER, fails, lockSec, 0);
  }
  wipePendingAuthWork(local);
}

// Owner recovery operation: derive the recovery wrap masks, verify the
// recovery tag and verifier, and hand off to the asynchronous PBKDF2 stage
// with fresh salts.
void authOpRecoverOwner(QueuedAuthOp& op) {
  PendingAuthWork& local = op.local;
  TwinSignalSecurity::AuthSession::ChallengeSnapshot& ch = op.ch;
  const uint32_t nowMs = op.nowMs;
  uint8_t& fails = op.fails;
  uint16_t& lockSec = op.lockSec;
  uint8_t (&curRecVerifier)[TWINSIGNAL_AUTH_KEY_BYTES] = op.curRecVerifier;
  uint8_t (&sanitizedLabel)[TWINSIGNAL_AUTH_LABEL_MAX_BYTES] = op.sanitizedLabel;
  const uint8_t sanitizedLabelLen = op.sanitizedLabelLen;

  uint8_t failStatus = TS_AUTH_OK;
  uint8_t mask1[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t mask2[TWINSIGNAL_AUTH_KEY_BYTES]{};
  const bool masksOk = TwinSignalSecurity::deriveRecoveryWrapMasks(
      local.sharedSecret, s_deviceId, ch.serverNonce, local.clientNonce,
      ch.serverPub, local.clientPub, hmacSha256Mbedtls, mask1, mask2
  );
  uint8_t candKRec[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t newPin[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t newRecSecret[TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES]{};
  if (masksOk) {
    for (size_t i = 0; i < TWINSIGNAL_AUTH_KEY_BYTES; ++i) {
      candKRec[i] = static_cast<uint8_t>(local.wrappedRecoveryKey[i] ^ mask1[i]);
    }
    for (size_t i = 0; i < TWINSIGNAL_AUTH_PIN_LENGTH; ++i) {
      newPin[i] = static_cast<uint8_t>(local.wrappedPin1[i] ^ mask2[i]);
    }
    for (size_t i = 0; i < TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES; ++i) {
      newRecSecret[i] = static_cast<uint8_t>(local.wrappedRecoverySecret[i] ^ mask2[TWINSIGNAL_AUTH_PIN_LENGTH + i]);
    }
  }
  memset(mask1, 0, sizeof(mask1));
  memset(mask2, 0, sizeof(mask2));

  uint8_t tagMsg[326]{};
  const size_t tagLen = TwinSignalSecurity::buildRecoveryTagMessage(
      local.sharedSecret, s_deviceId, ch.serverNonce, local.clientNonce,
      ch.serverPub, local.clientPub, local.clientId, sanitizedLabelLen,
      sanitizedLabel, local.firstCounter, local.wrappedRecoveryKey,
      local.wrappedPin1, local.wrappedRecoverySecret, tagMsg
  );
  uint8_t expectedTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
  uint8_t candVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
  const bool tagOk = masksOk &&
                     hmacSha256Mbedtls(candKRec, sizeof(candKRec), tagMsg, tagLen, expectedTag) &&
                     TwinSignalSecurity::constantTimeEquals(expectedTag, local.proofOrTag, sizeof(expectedTag));
  const bool recMatch = tagOk &&
                        TwinSignalSecurity::computeRecoveryVerifier(candKRec, sha256Mbedtls, candVerifier) &&
                        TwinSignalSecurity::constantTimeEquals(candVerifier, curRecVerifier, sizeof(candVerifier));
  memset(tagMsg, 0, sizeof(tagMsg));
  memset(expectedTag, 0, sizeof(expectedTag));
  memset(candVerifier, 0, sizeof(candVerifier));

  if (!masksOk) {
    failStatus = TS_AUTH_INVALID_FRAME;
  } else if (!recMatch) {
    uint32_t rawFails = 0;
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    persistThrottleFailureLocked(nowMs, fails, lockSec, rawFails);
    failStatus = s_throttle.isLockedOut(nowMs) ? TS_AUTH_LOCKED_OUT : TS_AUTH_BAD_RECOVERY;
    if (s_authMux) xSemaphoreGive(s_authMux);
    commitThrottleFailureToNvs(rawFails);
  } else if (!TwinSignalSecurity::isValidPinDigits(newPin, sizeof(newPin)) ||
             !TwinSignalSecurity::isNonZero(newRecSecret, sizeof(newRecSecret))) {
    failStatus = TS_AUTH_INVALID_FRAME;
  } else {
    uint8_t freshPinSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
    uint8_t freshRecSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
    esp_fill_random(freshPinSalt, sizeof(freshPinSalt));
    esp_fill_random(freshRecSalt, sizeof(freshRecSalt));
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_pendingAuth.jobId != local.jobId ||
        !s_connected.load(std::memory_order_acquire) ||
        s_connHandle.load(std::memory_order_acquire) != local.connHandle) {
      if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      memset(freshPinSalt, 0, sizeof(freshPinSalt));
      memset(freshRecSalt, 0, sizeof(freshRecSalt));
      memset(candKRec, 0, sizeof(candKRec));
      memset(newPin, 0, sizeof(newPin));
      memset(newRecSecret, 0, sizeof(newRecSecret));
      op.clearTempLocals();
      wipePendingAuthWork(local);
      return;
    }
    s_pendingAuth.stage = PendingAuthStage::RunningPbkdf2;
    memcpy(s_pendingAuth.sharedSecret, local.sharedSecret, sizeof(local.sharedSecret));
    memcpy(s_pendingAuth.serverNonce, ch.serverNonce, sizeof(ch.serverNonce));
    memcpy(s_pendingAuth.serverPub, ch.serverPub, sizeof(ch.serverPub));
    memcpy(s_pendingAuth.newPinSalt, freshPinSalt, sizeof(freshPinSalt));
    memcpy(s_pendingAuth.newRecoverySalt, freshRecSalt, sizeof(freshRecSalt));
    memcpy(s_pendingAuth.newPinPlain, newPin, sizeof(newPin));
    memcpy(s_pendingAuth.newRecoverySecretPlain, newRecSecret, sizeof(newRecSecret));
    memcpy(s_pendingAuth.recoveryWrapKey, candKRec, sizeof(candKRec));
    s_pendingAuth.labelLen = sanitizedLabelLen;
    memcpy(s_pendingAuth.label, sanitizedLabel, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
    if (!s_pendingAuth.pbkdf2Job.start(newPin, freshPinSalt, TWINSIGNAL_AUTH_PBKDF2_ITERS, hmacSha256Mbedtls)) {
      failStatus = TS_AUTH_INVALID_FRAME;
    }
    if (s_authMux) xSemaphoreGive(s_authMux);
    memset(freshPinSalt, 0, sizeof(freshPinSalt));
    memset(freshRecSalt, 0, sizeof(freshRecSalt));
  }

  memset(candKRec, 0, sizeof(candKRec));
  memset(newPin, 0, sizeof(newPin));
  memset(newRecSecret, 0, sizeof(newRecSecret));
  op.clearTempLocals();
  if (failStatus != TS_AUTH_OK) {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_pendingAuth.jobId == local.jobId) wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    sendAuthStatus(local.connHandle, local.authOp, failStatus, TS_ROLE_NONE, fails, lockSec, local.firstCounter);
  }
  wipePendingAuthWork(local);
}

void processPbkdf2AuthWork(uint32_t nowMs, const TwinSignalRuntimeConfig& cfg) {
  PendingAuthStage localStage = PendingAuthStage::None;
  uint32_t localJobId = 0;
  uint16_t localConn = BLE_HS_CONN_HANDLE_NONE;
  uint8_t localOp = 0;
  TwinSignalSecurity::Pbkdf2Job jobCopy{};

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  localStage = s_pendingAuth.stage;
  if (localStage != PendingAuthStage::VerifyingCurrentPin &&
      localStage != PendingAuthStage::RunningPbkdf2) {
    if (s_authMux) xSemaphoreGive(s_authMux);
    return;
  }
  if (!s_connected.load(std::memory_order_acquire) ||
      s_pendingAuth.connHandle != s_connHandle.load(std::memory_order_acquire)) {
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    return;
  }
  localJobId = s_pendingAuth.jobId;
  localConn = s_pendingAuth.connHandle;
  localOp = s_pendingAuth.authOp;
  jobCopy = s_pendingAuth.pbkdf2Job;
  if (s_authMux) xSemaphoreGive(s_authMux);

  // Run 1024-iteration slice outside s_authMux so NimBLE callbacks never stall.
  const bool stepOk = jobCopy.step(1024u, hmacSha256Mbedtls);

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (s_pendingAuth.jobId != localJobId ||
      s_pendingAuth.stage != localStage ||
      !s_connected.load(std::memory_order_acquire) ||
      s_connHandle.load(std::memory_order_acquire) != localConn) {
    if (s_authMux) xSemaphoreGive(s_authMux);
    jobCopy.reset();
    return;
  }

  if (!stepOk) {
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    jobCopy.reset();
    sendAuthStatus(localConn, localOp, TS_AUTH_INVALID_FRAME, TS_ROLE_NONE, 0, 0, 0);
    return;
  }

  if (!jobCopy.finished) {
    s_pendingAuth.pbkdf2Job = jobCopy;
    if (s_authMux) xSemaphoreGive(s_authMux);
    jobCopy.reset();
    return;
  }

  // Stage 1 of TS_AUTH_OP_CHANGE_PIN: current PIN verifier check finished.
  if (localStage == PendingAuthStage::VerifyingCurrentPin) {
    const bool curOk = TwinSignalSecurity::constantTimeEquals(
        jobCopy.t, s_pinVerifier, sizeof(s_pinVerifier));
    jobCopy.reset();

    if (!curOk) {
      uint8_t fails = 0;
      uint16_t lockSec = 0;
      uint32_t rawFails = 0;
      persistThrottleFailureLocked(nowMs, fails, lockSec, rawFails);
      const uint8_t outStatus = s_throttle.isLockedOut(nowMs) ? TS_AUTH_LOCKED_OUT : TS_AUTH_BAD_PIN;
      wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      commitThrottleFailureToNvs(rawFails);
      sendAuthStatus(localConn, localOp, outStatus, TS_ROLE_OWNER, fails, lockSec, 0);
      if (s_authConfigChanged.exchange(false, std::memory_order_acq_rel)) {
        publishSnapshotAndCaps(cfg);
      }
      return;
    }

    uint8_t freshSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
    esp_fill_random(freshSalt, sizeof(freshSalt));
    memcpy(s_pendingAuth.newPinSalt, freshSalt, sizeof(freshSalt));
    const bool started = s_pendingAuth.pbkdf2Job.start(
        s_pendingAuth.newPinPlain, freshSalt, TWINSIGNAL_AUTH_PBKDF2_ITERS, hmacSha256Mbedtls);
    memset(s_pendingAuth.newPinPlain, 0, sizeof(s_pendingAuth.newPinPlain));
    memset(freshSalt, 0, sizeof(freshSalt));

    if (!started) {
      wipePendingAuthWork(s_pendingAuth);
      if (s_authMux) xSemaphoreGive(s_authMux);
      sendAuthStatus(localConn, localOp, TS_AUTH_INVALID_FRAME, TS_ROLE_OWNER, 0, 0, 0);
      return;
    }
    s_pendingAuth.stage = PendingAuthStage::RunningPbkdf2;
    if (s_authMux) xSemaphoreGive(s_authMux);
    return;
  }

  // Stage 2 / RunningPbkdf2 finished: extract derived verifier and commit atomically.
  uint8_t newPinVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
  memcpy(newPinVerifier, jobCopy.t, sizeof(newPinVerifier));
  jobCopy.reset();

  if (s_pendingAuth.authOp == TS_AUTH_OP_CLAIM_OWNER ||
      s_pendingAuth.authOp == TS_AUTH_OP_RECOVER_OWNER) {
    PendingAuthWork commitWork = s_pendingAuth;
    const bool isRecovery = (commitWork.authOp == TS_AUTH_OP_RECOVER_OWNER);

    uint8_t newRecKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
    uint8_t newRecVerifier[TWINSIGNAL_AUTH_KEY_BYTES]{};
    uint8_t newOwnerKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
    uint8_t wrappedKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
    uint8_t wrapTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
    esp_fill_random(newOwnerKey, sizeof(newOwnerKey));

    const bool recOk = TwinSignalSecurity::deriveRecoveryKey(
                           commitWork.newRecoverySecretPlain,
                           commitWork.newRecoverySalt,
                           hmacSha256Mbedtls,
                           newRecKey
                       ) &&
                       TwinSignalSecurity::computeRecoveryVerifier(
                           newRecKey, sha256Mbedtls, newRecVerifier
                       );
    memset(newRecKey, 0, sizeof(newRecKey));

    TwinSignalSecurity::AuthorizedDeviceRecord ownerRec{};
    ownerRec.occupied = true;
    ownerRec.role = TS_ROLE_OWNER;
    memcpy(ownerRec.clientId, commitWork.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES);
    ownerRec.labelLen = commitWork.labelLen;
    memcpy(ownerRec.label, commitWork.label, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
    memcpy(ownerRec.deviceKey, newOwnerKey, TWINSIGNAL_AUTH_KEY_BYTES);

    uint8_t status = TS_AUTH_STORAGE_ERROR;
    uint8_t outRole = TS_ROLE_NONE;
    bool wrappedOk = false;

    if (!recOk) {
      status = TS_AUTH_INVALID_FRAME;
    } else if (!isRecovery && s_ownerClaimed) {
      status = TS_AUTH_ALREADY_CLAIMED;
    } else if (!s_connected.load(std::memory_order_acquire) ||
               s_connHandle.load(std::memory_order_acquire) != localConn) {
      status = TS_AUTH_UNAUTHORIZED;
    } else if (saveOwnerEnrollmentToNvs(
                   commitWork.newPinSalt, newPinVerifier,
                   commitWork.newRecoverySalt, newRecVerifier, ownerRec)) {
      const uint8_t* const wrapAuthKey = isRecovery ? commitWork.recoveryWrapKey : newPinVerifier;
      TwinSignalSecurity::deriveDeviceKeyWrapAndTag(
          commitWork.sharedSecret, wrapAuthKey, commitWork.serverNonce,
          commitWork.clientNonce, newOwnerKey, hmacSha256Mbedtls, wrappedKey, wrapTag
      );
      s_deviceTable.clear();
      s_deviceTable.claimOwner(
          commitWork.clientId, commitWork.labelLen, commitWork.label, newOwnerKey
      );
      memcpy(s_pinSalt, commitWork.newPinSalt, sizeof(s_pinSalt));
      memcpy(s_pinVerifier, newPinVerifier, sizeof(s_pinVerifier));
      memcpy(s_recoverySalt, commitWork.newRecoverySalt, sizeof(s_recoverySalt));
      memcpy(s_recoveryVerifier, newRecVerifier, sizeof(s_recoveryVerifier));
      s_ownerClaimed = true;
      s_authMode = TS_AUTH_MODE_PROTECTED;
      s_recoveryConfigured = true;
      s_enrollmentWindowOpen = false;
      s_enrollmentWindowUntilMs = 0;
      s_throttle.recordSuccess();
      s_authSession.establishSession(
          localConn, s_deviceId, commitWork.clientId, TS_ROLE_OWNER,
          commitWork.serverNonce, commitWork.clientNonce,
          commitWork.firstCounter, newOwnerKey, hmacSha256Mbedtls
      );
      wrappedOk = true;
      outRole = TS_ROLE_OWNER;
      status = TS_AUTH_OK;
      s_authConfigChanged.store(true, std::memory_order_release);
    }

    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);

    ownerRec.reset();
    memset(newOwnerKey, 0, sizeof(newOwnerKey));
    memset(newPinVerifier, 0, sizeof(newPinVerifier));
    memset(newRecVerifier, 0, sizeof(newRecVerifier));
    const uint32_t commitFirstCounter = commitWork.firstCounter;
    wipePendingAuthWork(commitWork);

    sendAuthStatus(localConn, localOp, status, outRole, 0, 0, commitFirstCounter, wrappedOk, wrappedKey, wrapTag);
    memset(wrappedKey, 0, sizeof(wrappedKey));
    memset(wrapTag, 0, sizeof(wrapTag));
  } else if (s_pendingAuth.authOp == TS_AUTH_OP_CHANGE_PIN) {
    uint8_t status = TS_AUTH_STORAGE_ERROR;
    if (!s_ownerClaimed) {
      status = TS_AUTH_UNCLAIMED;
    } else if (!s_authSession.isOwner(localConn)) {
      status = TS_AUTH_OWNER_REQUIRED;
    } else if (s_connected.load(std::memory_order_acquire) &&
               s_connHandle.load(std::memory_order_acquire) == localConn &&
               savePinVerifierToNvs(s_pendingAuth.newPinSalt, newPinVerifier)) {
      memcpy(s_pinSalt, s_pendingAuth.newPinSalt, sizeof(s_pinSalt));
      memcpy(s_pinVerifier, newPinVerifier, sizeof(s_pinVerifier));
      s_throttle.recordSuccess();
      status = TS_AUTH_OK;
      s_authConfigChanged.store(true, std::memory_order_release);
    }
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    memset(newPinVerifier, 0, sizeof(newPinVerifier));
    sendAuthStatus(localConn, localOp, status, TS_ROLE_OWNER, 0, 0, 0);
  } else {
    wipePendingAuthWork(s_pendingAuth);
    if (s_authMux) xSemaphoreGive(s_authMux);
    memset(newPinVerifier, 0, sizeof(newPinVerifier));
  }

  if (s_authConfigChanged.exchange(false, std::memory_order_acq_rel)) {
    publishSnapshotAndCaps(cfg);
  }
}

} // namespace

void initAuthState(uint32_t nowMs) {
  if (s_authMux == nullptr) {
    s_authMux = xSemaphoreCreateMutex();
  }
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  uint32_t fails = 0;
  const bool loaded = loadAuthFromNvsStore(
      s_ownerClaimed,
      s_authMode,
      s_pinSalt,
      s_pinVerifier,
      s_recoveryConfigured,
      s_recoverySalt,
      s_recoveryVerifier,
      fails,
      s_deviceTable
  );
  s_throttle.reset();
  if (loaded) {
    s_throttle.armOnBoot(fails, nowMs);
    s_throttle.refresh(nowMs);
  }
  s_authSession.reset();
  clearEphemeralKeyLocked();
  wipePendingAuthWork(s_pendingAuth);
  if (s_authMux) xSemaphoreGive(s_authMux);
  if (esp_read_mac(s_deviceId, ESP_MAC_BT) != ESP_OK) {
    memset(s_deviceId, 0, sizeof(s_deviceId));
  }
}

void onBleConnectAuth(uint16_t) {
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  s_authSession.reset();
  clearEphemeralKeyLocked();
  wipePendingAuthWork(s_pendingAuth);
  if (s_authMux) xSemaphoreGive(s_authMux);
}

void onBleDisconnectAuth() {
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  s_authSession.reset();
  clearEphemeralKeyLocked();
  wipePendingAuthWork(s_pendingAuth);
  if (s_authMux) xSemaphoreGive(s_authMux);
}

bool authorizeIncomingCommand(
    uint16_t connHandle,
    uint32_t counter,
    const TwinSignalCmdHeaderV3& hdr,
    const uint8_t* frameBytes,
    size_t bodyLen,
    const uint8_t* macTag,
    uint8_t& outRejectionStatus
) {
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  const bool sessionAuth = s_authSession.isAuthorized(connHandle);
  const uint8_t authMode = s_authMode;
  bool ok = false;
  if (sessionAuth) {
    ok = s_authSession.verifyAndConsumeCommand(
        connHandle, counter, frameBytes, bodyLen, macTag, hmacSha256Mbedtls, outRejectionStatus
    );
  } else if (authMode == TS_AUTH_MODE_NORMAL &&
             (hdr.flags & TS_CMD_FLAG_OPEN_NORMAL) != 0 &&
             twinsignalOpAllowedWithoutAuthInNormalMode(hdr.opcode)) {
    outRejectionStatus = TS_STATUS_OK;
    ok = true;
  } else {
    outRejectionStatus = TS_STATUS_UNAUTHORIZED;
    ok = false;
  }
  if (s_authMux) xSemaphoreGive(s_authMux);
  return ok;
}

void querySessionAuthSnapshot(
    uint16_t connHandle,
    uint8_t& outAuthMode,
    bool& outSessionAuthorized,
    bool& outIsOwner
) {
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  outAuthMode = s_authMode;
  outSessionAuthorized = s_authSession.isAuthorized(connHandle);
  outIsOwner = s_authSession.isOwner(connHandle);
  if (s_authMux) xSemaphoreGive(s_authMux);
}

void querySecurityCapabilitiesSnapshot(
    uint32_t nowMs,
    bool& outClaimed,
    uint8_t& outAuthMode,
    bool& outEnrollOpen,
    bool& outLockedOut,
    bool& outRecSet,
    uint8_t& outPairedCount
) {
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (s_throttle.refresh(nowMs)) {
    s_authConfigChanged.store(true, std::memory_order_release);
  }
  refreshEnrollmentWindowLocked(nowMs);
  outClaimed = s_ownerClaimed;
  outAuthMode = s_authMode;
  outEnrollOpen = s_enrollmentWindowOpen;
  outLockedOut = s_throttle.isLockedOut(nowMs);
  outRecSet = s_recoveryConfigured;
  outPairedCount = s_deviceTable.count();
  if (s_authMux) xSemaphoreGive(s_authMux);
}

void refreshAuthTimers(uint32_t nowMs) {
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (s_throttle.refresh(nowMs)) {
    s_authConfigChanged.store(true, std::memory_order_release);
  }
  refreshEnrollmentWindowLocked(nowMs);
  if (s_authMux) xSemaphoreGive(s_authMux);
}

void pregenerateEphemeralKeyIfNeeded() {
  bool needKey = false;
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  needKey = s_connected.load(std::memory_order_acquire) &&
            !s_ecdhKeyValid &&
            s_pendingAuth.stage == PendingAuthStage::None;
  if (s_authMux) xSemaphoreGive(s_authMux);
  if (!needKey) return;

  mbedtls_mpi tmpPriv;
  uint8_t tmpPub[TWINSIGNAL_AUTH_PUBKEY_BYTES]{};
  if (!generateEcdhKeypair(tmpPriv, tmpPub)) return;

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (s_connected.load(std::memory_order_acquire) &&
      !s_ecdhKeyValid &&
      s_pendingAuth.stage == PendingAuthStage::None) {
    mbedtls_mpi_init(&s_ecdhPriv);
    if (mbedtls_mpi_copy(&s_ecdhPriv, &tmpPriv) == 0) {
      memcpy(s_ecdhPub, tmpPub, sizeof(s_ecdhPub));
      s_ecdhKeyValid = true;
      s_ecdhKeyUsed = false;
    } else {
      mbedtls_mpi_free(&s_ecdhPriv);
    }
  }
  if (s_authMux) xSemaphoreGive(s_authMux);

  mbedtls_mpi_free(&tmpPriv);
  memset(tmpPub, 0, sizeof(tmpPub));
}

void pollSerialAuth(uint32_t nowMs) {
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

void processPendingAuth(uint32_t nowMs, const TwinSignalRuntimeConfig& cfg) {
  PendingAuthStage stage = PendingAuthStage::None;
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  stage = s_pendingAuth.stage;
  if (s_authMux) xSemaphoreGive(s_authMux);

  if (stage == PendingAuthStage::Queued) {
    processQueuedAuthWork(nowMs, cfg);
  } else if (stage == PendingAuthStage::VerifyingCurrentPin ||
             stage == PendingAuthStage::RunningPbkdf2) {
    processPbkdf2AuthWork(nowMs, cfg);
  }
}

void handleAuthChallengeRead(NimBLECharacteristic* pChar, uint16_t connHandle, uint32_t nowMs) {
  TwinSignalAuthChallengePacket packet{};
  packet.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  packet.maxPairedDevices = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;
  memcpy(packet.deviceId, s_deviceId, sizeof(packet.deviceId));

  if (!s_connected.load(std::memory_order_acquire) ||
      connHandle == BLE_HS_CONN_HANDLE_NONE ||
      connHandle != s_connHandle.load(std::memory_order_acquire)) {
    packet.status = TS_AUTH_UNAUTHORIZED;
    pChar->setValue(reinterpret_cast<const uint8_t*>(&packet), sizeof(packet));
    return;
  }

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (s_throttle.refresh(nowMs)) {
    s_authConfigChanged.store(true, std::memory_order_release);
  }
  refreshEnrollmentWindowLocked(nowMs);
  const bool claimed = s_ownerClaimed;
  const bool enrollOpen = s_enrollmentWindowOpen;
  const bool lockedOut = s_throttle.isLockedOut(nowMs);
  const bool recSet = s_recoveryConfigured;
  const bool authBusy = (s_pendingAuth.stage != PendingAuthStage::None);
  const uint16_t lockSec = s_throttle.remainingSec(nowMs);
  packet.failedAttempts = s_throttle.failedAttemptsClamped();
  packet.lockoutRemainingSec = lockSec;
  packet.pairedDeviceCount = s_deviceTable.count();
  packet.flags = (claimed ? TS_CHALLENGE_OWNER_CLAIMED : 0) |
                 (enrollOpen ? TS_CHALLENGE_ENROLLMENT_OPEN : 0) |
                 (lockedOut ? TS_CHALLENGE_LOCKED_OUT : 0) |
                 ((!claimed && authBusy) ? TS_CHALLENGE_CLAIM_IN_PROGRESS : 0) |
                 (recSet ? TS_CHALLENGE_RECOVERY_SET : 0);

  if (authBusy) {
    packet.status = TS_AUTH_PENDING;
  } else {
    esp_fill_random(packet.serverNonce, sizeof(packet.serverNonce));
    if (claimed) {
      memcpy(packet.pinSalt, s_pinSalt, sizeof(packet.pinSalt));
      memcpy(packet.recoverySalt, s_recoverySalt, sizeof(packet.recoverySalt));
    } else {
      esp_fill_random(s_pendingSetupPinSalt, sizeof(s_pendingSetupPinSalt));
      esp_fill_random(s_pendingSetupRecoverySalt, sizeof(s_pendingSetupRecoverySalt));
      memcpy(packet.pinSalt, s_pendingSetupPinSalt, sizeof(packet.pinSalt));
      memcpy(packet.recoverySalt, s_pendingSetupRecoverySalt, sizeof(packet.recoverySalt));
    }
    if (!s_ecdhKeyValid || s_ecdhKeyUsed) {
      generateEphemeralKeyLocked();
    }
    if (s_ecdhKeyValid &&
        s_authSession.issueChallenge(connHandle, packet.serverNonce, s_ecdhPub, nowMs)) {
      s_ecdhKeyUsed = true;
      memcpy(packet.serverPub, s_ecdhPub, sizeof(packet.serverPub));
      packet.status = !claimed ? TS_AUTH_UNCLAIMED : (lockedOut ? TS_AUTH_LOCKED_OUT : TS_AUTH_OK);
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

void handleAuthProofWrite(NimBLECharacteristic* pChar, uint16_t connHandle, uint32_t nowMs) {
  if (!s_connected.load(std::memory_order_acquire) ||
      connHandle == BLE_HS_CONN_HANDLE_NONE ||
      connHandle != s_connHandle.load(std::memory_order_acquire)) {
    return;
  }

  const NimBLEAttValue& value = pChar->getValue();
  if (value.size() == 0) {
    sendAuthStatus(connHandle, 0, TS_AUTH_INVALID_FRAME, TS_ROLE_NONE, 0, 0, 0);
    return;
  }
  const uint8_t* bytes = value.data();
  const uint8_t authOp = bytes[0];

  if (authOp == TS_AUTH_OP_TOKEN_AUTH) {
    if (value.size() != sizeof(TwinSignalTokenAuthRequestPacket)) {
      sendAuthStatus(connHandle, authOp, TS_AUTH_INVALID_FRAME, TS_ROLE_NONE, 0, 0, 0);
      return;
    }
    TwinSignalTokenAuthRequestPacket req{};
    memcpy(&req, bytes, sizeof(req));
    uint8_t status = TS_AUTH_BAD_PROOF;
    uint8_t role = TS_ROLE_NONE;
    uint8_t fails = 0;
    uint16_t lockSec = 0;

    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (s_throttle.refresh(nowMs)) {
      s_authConfigChanged.store(true, std::memory_order_release);
    }
    fails = s_throttle.failedAttemptsClamped();
    lockSec = s_throttle.remainingSec(nowMs);
    if (s_pendingAuth.stage != PendingAuthStage::None) {
      status = TS_AUTH_PENDING;
    } else if (!s_ownerClaimed) {
      status = TS_AUTH_UNCLAIMED;
    } else {
      const int slot = s_deviceTable.findSlot(req.clientId);
      const TwinSignalSecurity::AuthorizedDeviceRecord* rec =
          slot >= 0 ? s_deviceTable.getSlot(static_cast<size_t>(slot)) : nullptr;
      if (rec == nullptr) {
        TwinSignalSecurity::AuthSession::ChallengeSnapshot dummy{};
        bool expired = false;
        const bool chOk = s_authSession.consumeChallenge(connHandle, nowMs, dummy, expired);
        clearEphemeralKeyLocked();
        status = chOk ? TS_AUTH_UNKNOWN_TOKEN : (expired ? TS_AUTH_EXPIRED : TS_AUTH_REPLAY);
      } else {
        const bool ok = s_authSession.authenticateToken(
            connHandle, s_deviceId, req.clientId, rec->role, req.clientNonce, req.firstCounter,
            req.proof, rec->deviceKey, nowMs, hmacSha256Mbedtls, status
        );
        if (ok) role = rec->role;
        clearEphemeralKeyLocked();
      }
    }
    if (s_authMux) xSemaphoreGive(s_authMux);

    sendAuthStatus(connHandle, authOp, status, role, fails, lockSec, req.firstCounter);
    memset(&req, 0, sizeof(req));
    return;
  }

  AuthQueueRequest req{};
  if (!parseAuthQueueRequest(authOp, bytes, value.size(), req)) {
    wipeAuthQueueRequest(req);
    sendAuthStatus(connHandle, authOp, TS_AUTH_INVALID_FRAME, TS_ROLE_NONE, 0, 0, 0);
    return;
  }
  enqueuePendingAuthWork(connHandle, nowMs, req);
  wipeAuthQueueRequest(req);
}

void handleAuthDevicesRead(NimBLECharacteristic* pChar, uint16_t connHandle) {
  uint8_t buf[sizeof(TwinSignalAuthorizedDevicesHeader) +
              TWINSIGNAL_MAX_AUTHORIZED_DEVICES * sizeof(TwinSignalAuthorizedDeviceEntry)]{};
  auto* hdr = reinterpret_cast<TwinSignalAuthorizedDevicesHeader*>(buf);
  hdr->version = 1;
  hdr->maxCount = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;

  size_t totalLen = sizeof(TwinSignalAuthorizedDevicesHeader);
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (!s_connected.load(std::memory_order_acquire) ||
      connHandle != s_connHandle.load(std::memory_order_acquire) ||
      !s_authSession.isOwner(connHandle)) {
    hdr->status = TS_AUTH_UNAUTHORIZED;
    hdr->count = 0;
  } else {
    hdr->status = TS_AUTH_OK;
    uint8_t outCount = 0;
    auto* entries = reinterpret_cast<TwinSignalAuthorizedDeviceEntry*>(
        buf + sizeof(TwinSignalAuthorizedDevicesHeader));
    for (size_t i = 0; i < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++i) {
      const auto* rec = s_deviceTable.getSlot(i);
      if (!rec) continue;
      memcpy(entries[outCount].clientId, rec->clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES);
      entries[outCount].flags = static_cast<uint8_t>(
          (s_authSession.isAuthorizedClient(rec->clientId)
               ? static_cast<uint8_t>(TS_DEVICE_FLAG_CURRENT_SESSION)
               : 0x00u) |
          (rec->role == TS_ROLE_OWNER
               ? static_cast<uint8_t>(TS_DEVICE_FLAG_IS_OWNER)
               : 0x00u));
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

uint8_t handleCmdSetAuthMode(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  if (!ctx.isOwnerSession) return TS_STATUS_UNAUTHORIZED;
  TwinSignalSetModePayload req{};
  memcpy(&req, payload, sizeof(req));
  if (req.value != TS_AUTH_MODE_NORMAL && req.value != TS_AUTH_MODE_PROTECTED) {
    return TS_STATUS_INVALID_PARAM;
  }

  bool claimed = false;
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  claimed = s_ownerClaimed;
  if (s_authMux) xSemaphoreGive(s_authMux);
  if (!claimed) return TS_STATUS_INVALID_STATE;
  if (!saveAuthModeToNvs(req.value)) return TS_STATUS_STORAGE_ERROR;

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  s_authMode = req.value;
  if (s_authMux) xSemaphoreGive(s_authMux);
  s_authConfigChanged.store(true, std::memory_order_release);
  return TS_STATUS_OK;
}

uint8_t handleCmdSetEnrollmentWindow(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  if (!ctx.isOwnerSession) return TS_STATUS_UNAUTHORIZED;
  TwinSignalSetModePayload req{};
  memcpy(&req, payload, sizeof(req));
  if (req.value != 0u && req.value != 1u) return TS_STATUS_INVALID_PARAM;

  uint8_t status = TS_STATUS_OK;
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  if (!s_ownerClaimed) {
    status = TS_STATUS_INVALID_STATE;
  } else if (req.value == 1u) {
    s_enrollmentWindowOpen = true;
    s_enrollmentWindowUntilMs = ctx.nowMs + TwinSignalSecurity::ENROLLMENT_WINDOW_MS;
  } else {
    s_enrollmentWindowOpen = false;
    s_enrollmentWindowUntilMs = 0;
  }
  if (s_authMux) xSemaphoreGive(s_authMux);
  if (status == TS_STATUS_OK) s_authConfigChanged.store(true, std::memory_order_release);
  return status;
}

uint8_t handleCmdRevokeDevice(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  if (!ctx.isOwnerSession) return TS_STATUS_UNAUTHORIZED;
  int clearedSlot = -1;
  bool isOwnerTarget = false;
  bool found = false;
  bool removed = false;

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  {
    const int slot = s_deviceTable.findSlot(payload);
    const auto* rec = slot >= 0 ? s_deviceTable.getSlot(static_cast<size_t>(slot)) : nullptr;
    if (rec != nullptr) {
      found = true;
      isOwnerTarget = (rec->role == TS_ROLE_OWNER);
    }
  }
  if (found && !isOwnerTarget) {
    removed = s_deviceTable.revokeDevice(payload, &clearedSlot);
  }
  if (s_authMux) xSemaphoreGive(s_authMux);

  if (!found) return TS_STATUS_INVALID_PARAM;
  if (isOwnerTarget || !removed || clearedSlot < 0) return TS_STATUS_INVALID_STATE;
  if (!clearAuthSlotInNvs(static_cast<size_t>(clearedSlot))) return TS_STATUS_STORAGE_ERROR;
  s_authConfigChanged.store(true, std::memory_order_release);
  return TS_STATUS_OK;
}

uint8_t handleCmdRevokeOtherDevices(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  if (!ctx.isOwnerSession) return TS_STATUS_UNAUTHORIZED;
  bool validPlen = (plen == 0);
  if (plen == TWINSIGNAL_AUTH_CLIENT_ID_BYTES) {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    validPlen = s_authSession.isAuthorizedClient(payload);
    if (s_authMux) xSemaphoreGive(s_authMux);
  } else if (plen != 0) {
    validPlen = false;
  }
  if (!validPlen) return TS_STATUS_INVALID_PARAM;

  bool wasOccupied[TWINSIGNAL_MAX_AUTHORIZED_DEVICES]{};
  bool keepOccupied[TWINSIGNAL_MAX_AUTHORIZED_DEVICES]{};
  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  for (size_t s = 0; s < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++s) {
    wasOccupied[s] = (s_deviceTable.getSlot(s) != nullptr);
  }
  s_deviceTable.revokeNonOwners();
  for (size_t s = 0; s < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++s) {
    keepOccupied[s] = (s_deviceTable.getSlot(s) != nullptr);
  }
  if (s_authMux) xSemaphoreGive(s_authMux);

  bool nvsOk = true;
  for (size_t s = 0; s < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++s) {
    if (wasOccupied[s] && !keepOccupied[s]) {
      nvsOk &= clearAuthSlotInNvs(s);
    }
  }
  s_authConfigChanged.store(true, std::memory_order_release);
  return nvsOk ? TS_STATUS_OK : TS_STATUS_STORAGE_ERROR;
}

uint8_t handleCmdRenameDevice(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  if (!ctx.isOwnerSession) return TS_STATUS_UNAUTHORIZED;
  TwinSignalRenameDevicePayload req{};
  memcpy(&req, payload, sizeof(req));

  uint8_t sanitized[TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  uint8_t sanitizedLen = 0;
  if (!isValidStrictLabel(req.labelLen, req.label, sanitized, sanitizedLen)) {
    return TS_STATUS_INVALID_PARAM;
  }

  int slotIdx = -1;
  TwinSignalSecurity::AuthorizedDeviceRecord updated{};
  TwinSignalSecurity::AuthorizedDeviceRecord previous{};
  bool renamed = false;

  if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
  {
    const int curSlot = s_deviceTable.findSlot(req.clientId);
    const auto* curRec = curSlot >= 0 ? s_deviceTable.getSlot(static_cast<size_t>(curSlot)) : nullptr;
    if (curRec != nullptr) previous = *curRec;
  }
  renamed = s_deviceTable.rename(req.clientId, sanitizedLen, sanitized, &slotIdx);
  if (renamed && slotIdx >= 0) {
    updated = *s_deviceTable.getSlot(static_cast<size_t>(slotIdx));
  }
  if (s_authMux) xSemaphoreGive(s_authMux);

  if (!renamed || slotIdx < 0) {
    updated.reset();
    previous.reset();
    return TS_STATUS_INVALID_PARAM;
  }
  if (!saveAuthSlotToNvs(static_cast<size_t>(slotIdx), updated)) {
    if (s_authMux) xSemaphoreTake(s_authMux, portMAX_DELAY);
    if (previous.occupied) {
      s_deviceTable.setSlotDirect(static_cast<size_t>(slotIdx), previous);
    }
    if (s_authMux) xSemaphoreGive(s_authMux);
    updated.reset();
    previous.reset();
    return TS_STATUS_STORAGE_ERROR;
  }

  updated.reset();
  previous.reset();
  s_authConfigChanged.store(true, std::memory_order_release);
  return TS_STATUS_OK;
}

} // namespace detail
} // namespace TwinSignalBle

#endif
