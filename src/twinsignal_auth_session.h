// TwinSignal BLE owner claim, cryptographic key recovery, throttling, and session MAC (protocol v3.1).
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "twinsignal_ble_protocol.h"

namespace TwinSignalSecurity {

static constexpr size_t KEY_BYTES = TWINSIGNAL_AUTH_KEY_BYTES;
static constexpr size_t SALT_BYTES = TWINSIGNAL_AUTH_SALT_BYTES;
static constexpr size_t NONCE_BYTES = TWINSIGNAL_AUTH_NONCE_BYTES;
static constexpr size_t CLIENT_ID_BYTES = TWINSIGNAL_AUTH_CLIENT_ID_BYTES;
static constexpr size_t DEVICE_ID_BYTES = 6;
static constexpr size_t PUBKEY_BYTES = TWINSIGNAL_AUTH_PUBKEY_BYTES;
static constexpr size_t PROOF_BYTES = TWINSIGNAL_AUTH_PROOF_BYTES;
static constexpr size_t RECOVERY_SECRET_BYTES = TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES;
static constexpr size_t CMD_MAC_BYTES = TWINSIGNAL_AUTH_CMD_MAC_BYTES;
static constexpr size_t LABEL_MAX_BYTES = TWINSIGNAL_AUTH_LABEL_MAX_BYTES;
static constexpr size_t PIN_LENGTH = TWINSIGNAL_AUTH_PIN_LENGTH;
static constexpr uint32_t PIN_PBKDF2_ITERS = TWINSIGNAL_AUTH_PBKDF2_ITERS;
static constexpr size_t MAX_DEVICES = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;
static constexpr uint32_t CHALLENGE_TTL_MS = 30000u;
static constexpr uint32_t ENROLLMENT_WINDOW_MS = 60000u;
static constexpr uint32_t THROTTLE_FREE_ATTEMPTS = 3u;

using HmacSha256Fn = bool (*)(
    const uint8_t* key,
    size_t keyLen,
    const uint8_t* message,
    size_t messageLen,
    uint8_t out[PROOF_BYTES]
);

using Sha256Fn = bool (*)(
    const uint8_t* data,
    size_t dataLen,
    uint8_t out[PROOF_BYTES]
);

inline void writeLe32(uint8_t* dst, uint32_t v) {
  dst[0] = static_cast<uint8_t>(v);
  dst[1] = static_cast<uint8_t>(v >> 8);
  dst[2] = static_cast<uint8_t>(v >> 16);
  dst[3] = static_cast<uint8_t>(v >> 24);
}

inline uint32_t readLe32(const uint8_t* src) {
  return static_cast<uint32_t>(src[0]) |
         (static_cast<uint32_t>(src[1]) << 8) |
         (static_cast<uint32_t>(src[2]) << 16) |
         (static_cast<uint32_t>(src[3]) << 24);
}

inline uint16_t readLe16(const uint8_t* src) {
  return static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8);
}

inline bool constantTimeEquals(const uint8_t* a, const uint8_t* b, size_t len) {
  if (a == nullptr || b == nullptr) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < len; ++i) {
    diff |= static_cast<uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

inline bool isNonZero(const uint8_t* data, size_t len) {
  if (data == nullptr) return false;
  uint8_t acc = 0;
  for (size_t i = 0; i < len; ++i) acc |= data[i];
  return acc != 0;
}

inline bool isValidPinDigits(const uint8_t* pin, size_t len) {
  if (pin == nullptr || len != PIN_LENGTH) return false;
  for (size_t i = 0; i < PIN_LENGTH; ++i) {
    if (pin[i] < static_cast<uint8_t>('0') || pin[i] > static_cast<uint8_t>('9')) {
      return false;
    }
  }
  return true;
}

inline uint8_t sanitizeLabel(const uint8_t* raw, size_t rawLen, uint8_t out[LABEL_MAX_BYTES]) {
  memset(out, 0, LABEL_MAX_BYTES);
  if (raw == nullptr || rawLen == 0) return 0;
  const size_t clamped = rawLen > LABEL_MAX_BYTES ? LABEL_MAX_BYTES : rawLen;
  size_t outLen = 0;
  for (size_t i = 0; i < clamped; ++i) {
    const uint8_t c = raw[i];
    if (c == 0) break;
    if (c >= 0x20 && c != 0x7F) {
      out[outLen++] = c;
    }
  }
  return static_cast<uint8_t>(outLen);
}

// Incremental RFC 8018 PBKDF2-HMAC-SHA256 (32-byte derived key, block index 1)
// so single-core ESP32-C3 can execute it across short non-blocking slices.
struct Pbkdf2Job {
  uint8_t password[PIN_LENGTH]{};
  uint8_t u[PROOF_BYTES]{};
  uint8_t t[PROOF_BYTES]{};
  uint32_t completedIters = 0;
  uint32_t totalIters = PIN_PBKDF2_ITERS;
  bool initialized = false;
  bool finished = false;

  void reset() {
    memset(password, 0, sizeof(password));
    memset(u, 0, sizeof(u));
    memset(t, 0, sizeof(t));
    completedIters = 0;
    totalIters = PIN_PBKDF2_ITERS;
    initialized = false;
    finished = false;
  }

  bool start(const uint8_t pin[PIN_LENGTH], const uint8_t salt[SALT_BYTES], uint32_t iterations, HmacSha256Fn hmac) {
    reset();
    if (!isValidPinDigits(pin, PIN_LENGTH) || salt == nullptr || iterations == 0 || hmac == nullptr) {
      return false;
    }
    memcpy(password, pin, PIN_LENGTH);
    totalIters = iterations;

    uint8_t blockInput[SALT_BYTES + 4]{};
    memcpy(blockInput, salt, SALT_BYTES);
    blockInput[SALT_BYTES] = 0x00;
    blockInput[SALT_BYTES + 1] = 0x00;
    blockInput[SALT_BYTES + 2] = 0x00;
    blockInput[SALT_BYTES + 3] = 0x01; // big-endian block index 1

    if (!hmac(password, PIN_LENGTH, blockInput, sizeof(blockInput), u)) {
      reset();
      return false;
    }
    memcpy(t, u, PROOF_BYTES);
    completedIters = 1;
    initialized = true;
    finished = (completedIters >= totalIters);
    if (finished) {
      memset(password, 0, sizeof(password));
      memset(u, 0, sizeof(u));
    }
    return true;
  }

  bool step(uint32_t maxIters, HmacSha256Fn hmac) {
    if (!initialized || hmac == nullptr) return false;
    if (finished) return true;
    uint32_t doneThisSlice = 0;
    while (completedIters < totalIters && doneThisSlice < maxIters) {
      uint8_t nextU[PROOF_BYTES]{};
      if (!hmac(password, PIN_LENGTH, u, PROOF_BYTES, nextU)) {
        reset();
        return false;
      }
      memcpy(u, nextU, PROOF_BYTES);
      for (size_t i = 0; i < PROOF_BYTES; ++i) {
        t[i] ^= u[i];
      }
      ++completedIters;
      ++doneThisSlice;
    }
    if (completedIters >= totalIters) {
      finished = true;
      memset(password, 0, sizeof(password));
      memset(u, 0, sizeof(u));
    }
    return true;
  }
};

inline bool pbkdf2HmacSha256(
    const uint8_t pin[PIN_LENGTH],
    const uint8_t salt[SALT_BYTES],
    uint32_t iterations,
    HmacSha256Fn hmac,
    uint8_t out[KEY_BYTES]
) {
  if (out == nullptr) return false;
  Pbkdf2Job job;
  if (!job.start(pin, salt, iterations, hmac)) return false;
  if (!job.finished && !job.step(iterations, hmac)) return false;
  if (!job.finished) {
    job.reset();
    return false;
  }
  memcpy(out, job.t, KEY_BYTES);
  job.reset();
  return true;
}

inline size_t buildTokenAuthMessage(
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t clientId[CLIENT_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    uint32_t firstCounter,
    uint8_t out[83]
) {
  static constexpr char kDomainSep[] = "TwinSignal Token Auth v3";
  size_t off = 0;
  memcpy(out + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 25 incl NUL
  memcpy(out + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(out + off, clientId, CLIENT_ID_BYTES); off += CLIENT_ID_BYTES;
  memcpy(out + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  writeLe32(out + off, firstCounter); off += 4;
  return off;
}

inline size_t buildPinPairMessage(
    const uint8_t sharedSecret[KEY_BYTES],
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t serverPub[PUBKEY_BYTES],
    const uint8_t clientPub[PUBKEY_BYTES],
    const uint8_t clientId[CLIENT_ID_BYTES],
    uint8_t labelLen,
    const uint8_t label[LABEL_MAX_BYTES],
    uint32_t firstCounter,
    uint8_t out[268]
) {
  static constexpr char kDomainSep[] = "TwinSignal PIN Pair v3";
  size_t off = 0;
  memcpy(out + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 23 incl NUL
  memcpy(out + off, sharedSecret, KEY_BYTES); off += KEY_BYTES;
  memcpy(out + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(out + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, serverPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, clientPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, clientId, CLIENT_ID_BYTES); off += CLIENT_ID_BYTES;
  out[off++] = labelLen;
  memcpy(out + off, label, LABEL_MAX_BYTES); off += LABEL_MAX_BYTES;
  writeLe32(out + off, firstCounter); off += 4;
  return off;
}

inline bool deriveClaimWrapKey(
    const uint8_t sharedSecret[KEY_BYTES],
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t serverPub[PUBKEY_BYTES],
    const uint8_t clientPub[PUBKEY_BYTES],
    HmacSha256Fn hmac,
    uint8_t out[KEY_BYTES]
) {
  static constexpr char kDomainSep[] = "TwinSignal Wrap Claim v3";
  uint8_t msg[193]{};
  size_t off = 0;
  memcpy(msg + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 25 incl NUL
  memcpy(msg + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(msg + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(msg + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(msg + off, serverPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(msg + off, clientPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  const bool ok = hmac(sharedSecret, KEY_BYTES, msg, off, out);
  memset(msg, 0, sizeof(msg));
  return ok;
}

inline size_t buildClaimTagMessage(
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t serverPub[PUBKEY_BYTES],
    const uint8_t clientPub[PUBKEY_BYTES],
    const uint8_t clientId[CLIENT_ID_BYTES],
    uint8_t labelLen,
    const uint8_t label[LABEL_MAX_BYTES],
    uint32_t firstCounter,
    const uint8_t wrappedPin[PIN_LENGTH],
    const uint8_t wrappedRecoverySecret[RECOVERY_SECRET_BYTES],
    uint8_t out[259]
) {
  static constexpr char kDomainSep[] = "TwinSignal Claim Tag v3";
  size_t off = 0;
  memcpy(out + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 24 incl NUL
  memcpy(out + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(out + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, serverPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, clientPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, clientId, CLIENT_ID_BYTES); off += CLIENT_ID_BYTES;
  out[off++] = labelLen;
  memcpy(out + off, label, LABEL_MAX_BYTES); off += LABEL_MAX_BYTES;
  writeLe32(out + off, firstCounter); off += 4;
  memcpy(out + off, wrappedPin, PIN_LENGTH); off += PIN_LENGTH;
  memcpy(out + off, wrappedRecoverySecret, RECOVERY_SECRET_BYTES); off += RECOVERY_SECRET_BYTES;
  return off;
}

inline bool deriveRecoveryKey(
    const uint8_t recoverySecret[RECOVERY_SECRET_BYTES],
    const uint8_t recoverySalt[SALT_BYTES],
    HmacSha256Fn hmac,
    uint8_t outKey[KEY_BYTES]
) {
  if (recoverySecret == nullptr || recoverySalt == nullptr || hmac == nullptr || outKey == nullptr) return false;
  if (!isNonZero(recoverySecret, RECOVERY_SECRET_BYTES)) return false;
  static constexpr char kDomainSep[] = "TwinSignal Recovery Key v3";
  uint8_t msg[43]{};
  memcpy(msg, kDomainSep, sizeof(kDomainSep)); // 27 incl NUL
  memcpy(msg + sizeof(kDomainSep), recoverySalt, SALT_BYTES);
  const bool ok = hmac(recoverySecret, RECOVERY_SECRET_BYTES, msg, sizeof(msg), outKey);
  memset(msg, 0, sizeof(msg));
  return ok;
}

inline bool computeRecoveryVerifier(
    const uint8_t recoveryKey[KEY_BYTES],
    Sha256Fn sha256,
    uint8_t outVerifier[KEY_BYTES]
) {
  if (recoveryKey == nullptr || sha256 == nullptr || outVerifier == nullptr) return false;
  static constexpr char kDomainSep[] = "TwinSignal Recovery Store v3";
  uint8_t msg[61]{};
  memcpy(msg, kDomainSep, sizeof(kDomainSep)); // 29 incl NUL
  memcpy(msg + sizeof(kDomainSep), recoveryKey, KEY_BYTES);
  const bool ok = sha256(msg, sizeof(msg), outVerifier);
  memset(msg, 0, sizeof(msg));
  return ok;
}

inline bool deriveRecoveryWrapMasks(
    const uint8_t sharedSecret[KEY_BYTES],
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t serverPub[PUBKEY_BYTES],
    const uint8_t clientPub[PUBKEY_BYTES],
    HmacSha256Fn hmac,
    uint8_t outMask1[KEY_BYTES],
    uint8_t outMask2[KEY_BYTES]
) {
  static constexpr char kDomain1[] = "TwinSignal RecWrap1 v3";
  static constexpr char kDomain2[] = "TwinSignal RecWrap2 v3";
  uint8_t msg[191]{};
  size_t off = sizeof(kDomain1);
  memcpy(msg + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(msg + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(msg + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(msg + off, serverPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(msg + off, clientPub, PUBKEY_BYTES); off += PUBKEY_BYTES;

  memcpy(msg, kDomain1, sizeof(kDomain1));
  bool ok = hmac(sharedSecret, KEY_BYTES, msg, off, outMask1);
  if (ok) {
    memcpy(msg, kDomain2, sizeof(kDomain2));
    ok = hmac(sharedSecret, KEY_BYTES, msg, off, outMask2);
  }
  memset(msg, 0, sizeof(msg));
  return ok;
}

inline size_t buildRecoveryTagMessage(
    const uint8_t sharedSecret[KEY_BYTES],
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t serverPub[PUBKEY_BYTES],
    const uint8_t clientPub[PUBKEY_BYTES],
    const uint8_t clientId[CLIENT_ID_BYTES],
    uint8_t labelLen,
    const uint8_t label[LABEL_MAX_BYTES],
    uint32_t firstCounter,
    const uint8_t wrappedRecoveryKey[KEY_BYTES],
    const uint8_t wrappedNewPin[PIN_LENGTH],
    const uint8_t wrappedNewRecoverySecret[RECOVERY_SECRET_BYTES],
    uint8_t out[326]
) {
  static constexpr char kDomainSep[] = "TwinSignal Recovery Tag v3";
  size_t off = 0;
  memcpy(out + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 27 incl NUL
  memcpy(out + off, sharedSecret, KEY_BYTES); off += KEY_BYTES;
  memcpy(out + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(out + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, serverPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, clientPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, clientId, CLIENT_ID_BYTES); off += CLIENT_ID_BYTES;
  out[off++] = labelLen;
  memcpy(out + off, label, LABEL_MAX_BYTES); off += LABEL_MAX_BYTES;
  writeLe32(out + off, firstCounter); off += 4;
  memcpy(out + off, wrappedRecoveryKey, KEY_BYTES); off += KEY_BYTES;
  memcpy(out + off, wrappedNewPin, PIN_LENGTH); off += PIN_LENGTH;
  memcpy(out + off, wrappedNewRecoverySecret, RECOVERY_SECRET_BYTES); off += RECOVERY_SECRET_BYTES;
  return off;
}

inline bool deriveChangePinKeystream(
    const uint8_t sharedSecret[KEY_BYTES],
    const uint8_t sessionMacKey[KEY_BYTES],
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t serverPub[PUBKEY_BYTES],
    const uint8_t clientPub[PUBKEY_BYTES],
    HmacSha256Fn hmac,
    uint8_t out[KEY_BYTES]
) {
  static constexpr char kDomainSep[] = "TwinSignal Change PIN v3";
  uint8_t msg[225]{};
  size_t off = 0;
  memcpy(msg + off, sessionMacKey, KEY_BYTES); off += KEY_BYTES;
  memcpy(msg + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 25 incl NUL
  memcpy(msg + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(msg + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(msg + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(msg + off, serverPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(msg + off, clientPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  const bool ok = hmac(sharedSecret, KEY_BYTES, msg, off, out);
  memset(msg, 0, sizeof(msg));
  return ok;
}

inline size_t buildChangeTagMessage(
    const uint8_t sharedSecret[KEY_BYTES],
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t serverPub[PUBKEY_BYTES],
    const uint8_t clientPub[PUBKEY_BYTES],
    const uint8_t wrappedCurrentPin[PIN_LENGTH],
    const uint8_t wrappedNewPin[PIN_LENGTH],
    uint8_t out[237]
) {
  static constexpr char kDomainSep[] = "TwinSignal Change Tag v3";
  size_t off = 0;
  memcpy(out + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 25 incl NUL
  memcpy(out + off, sharedSecret, KEY_BYTES); off += KEY_BYTES;
  memcpy(out + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(out + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(out + off, serverPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, clientPub, PUBKEY_BYTES); off += PUBKEY_BYTES;
  memcpy(out + off, wrappedCurrentPin, PIN_LENGTH); off += PIN_LENGTH;
  memcpy(out + off, wrappedNewPin, PIN_LENGTH); off += PIN_LENGTH;
  return off;
}

inline bool deriveDeviceKeyWrapAndTag(
    const uint8_t sharedSecret[KEY_BYTES],
    const uint8_t pinKey[KEY_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    const uint8_t deviceKey[KEY_BYTES],
    HmacSha256Fn hmac,
    uint8_t wrappedDeviceKeyOut[KEY_BYTES],
    uint8_t wrapTagOut[PROOF_BYTES]
) {
  uint8_t wrapMsg[68]{};
  size_t off = 0;
  memcpy(wrapMsg + off, pinKey, KEY_BYTES); off += KEY_BYTES;
  memcpy(wrapMsg + off, "wrap", 4); off += 4;
  memcpy(wrapMsg + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(wrapMsg + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;

  uint8_t wrapMask[KEY_BYTES]{};
  if (!hmac(sharedSecret, KEY_BYTES, wrapMsg, off, wrapMask)) {
    memset(wrapMsg, 0, sizeof(wrapMsg));
    return false;
  }
  memset(wrapMsg, 0, sizeof(wrapMsg));

  for (size_t i = 0; i < KEY_BYTES; ++i) {
    wrappedDeviceKeyOut[i] = static_cast<uint8_t>(deviceKey[i] ^ wrapMask[i]);
  }
  memset(wrapMask, 0, sizeof(wrapMask));

  uint8_t ackMsg[67]{};
  memcpy(ackMsg, "ack", 3);
  memcpy(ackMsg + 3, wrappedDeviceKeyOut, KEY_BYTES);
  memcpy(ackMsg + 3 + KEY_BYTES, deviceKey, KEY_BYTES);
  const bool ok = hmac(pinKey, KEY_BYTES, ackMsg, sizeof(ackMsg), wrapTagOut);
  memset(ackMsg, 0, sizeof(ackMsg));
  return ok;
}

inline bool deriveSessionMacKey(
    const uint8_t deviceKey[KEY_BYTES],
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t clientId[CLIENT_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    uint32_t firstCounter,
    HmacSha256Fn hmac,
    uint8_t out[KEY_BYTES]
) {
  static constexpr char kDomainSep[] = "TwinSignal Session v3";
  uint8_t msg[80]{};
  size_t off = 0;
  memcpy(msg + off, kDomainSep, sizeof(kDomainSep)); off += sizeof(kDomainSep); // 22 incl NUL
  memcpy(msg + off, deviceId, DEVICE_ID_BYTES); off += DEVICE_ID_BYTES;
  memcpy(msg + off, clientId, CLIENT_ID_BYTES); off += CLIENT_ID_BYTES;
  memcpy(msg + off, serverNonce, NONCE_BYTES); off += NONCE_BYTES;
  memcpy(msg + off, clientNonce, NONCE_BYTES); off += NONCE_BYTES;
  writeLe32(msg + off, firstCounter); off += 4;
  const bool ok = hmac(deviceKey, KEY_BYTES, msg, off, out);
  memset(msg, 0, sizeof(msg));
  return ok;
}

inline bool verifyCommandMac(
    const uint8_t sessionMacKey[KEY_BYTES],
    const uint8_t* frameBytes,
    size_t bodyLen,
    const uint8_t macTag[CMD_MAC_BYTES],
    HmacSha256Fn hmac
) {
  if (sessionMacKey == nullptr || frameBytes == nullptr || macTag == nullptr || hmac == nullptr) {
    return false;
  }
  uint8_t fullMac[PROOF_BYTES]{};
  const bool computed = hmac(sessionMacKey, KEY_BYTES, frameBytes, bodyLen, fullMac);
  const bool matched = computed && constantTimeEquals(fullMac, macTag, CMD_MAC_BYTES);
  memset(fullMac, 0, sizeof(fullMac));
  return matched;
}

class PinThrottleState {
public:
  static uint32_t cooldownMsForFailures(uint32_t fails) {
    if (fails <= THROTTLE_FREE_ATTEMPTS) return 0u;
    const uint32_t shift = (fails - 4u) > 5u ? 5u : (fails - 4u);
    const uint32_t ms = 15000u << shift;
    return ms > 300000u ? 300000u : ms;
  }

  void armOnBoot(uint32_t persistedFailures, uint32_t nowMs) {
    failedAttempts_ = persistedFailures;
    const uint32_t cd = cooldownMsForFailures(failedAttempts_);
    if (cd > 0u) {
      lockedOut_ = true;
      lockoutStartMs_ = nowMs;
      lockoutDurationMs_ = cd;
    } else {
      lockedOut_ = false;
      lockoutStartMs_ = 0u;
      lockoutDurationMs_ = 0u;
    }
  }

  bool refresh(uint32_t nowMs) {
    if (!lockedOut_) return false;
    if (static_cast<uint32_t>(nowMs - lockoutStartMs_) >= lockoutDurationMs_) {
      lockedOut_ = false;
      lockoutStartMs_ = 0u;
      lockoutDurationMs_ = 0u;
      return true;
    }
    return false;
  }

  bool isLockedOut(uint32_t nowMs) const {
    if (!lockedOut_) return false;
    return static_cast<uint32_t>(nowMs - lockoutStartMs_) < lockoutDurationMs_;
  }

  uint16_t remainingSec(uint32_t nowMs) const {
    if (!isLockedOut(nowMs)) return 0u;
    const uint32_t elapsed = static_cast<uint32_t>(nowMs - lockoutStartMs_);
    const uint32_t remMs = lockoutDurationMs_ - elapsed;
    const uint32_t sec = (remMs + 999u) / 1000u;
    return sec > 65535u ? 65535u : static_cast<uint16_t>(sec);
  }

  uint32_t recordFailure(uint32_t nowMs) {
    refresh(nowMs);
    if (failedAttempts_ < 255u) ++failedAttempts_;
    const uint32_t cd = cooldownMsForFailures(failedAttempts_);
    if (cd > 0u) {
      lockedOut_ = true;
      lockoutStartMs_ = nowMs;
      lockoutDurationMs_ = cd;
    }
    return failedAttempts_;
  }

  void recordSuccess() {
    failedAttempts_ = 0u;
    lockedOut_ = false;
    lockoutStartMs_ = 0u;
    lockoutDurationMs_ = 0u;
  }

  void reset() { recordSuccess(); }

  uint32_t failedAttempts() const { return failedAttempts_; }
  uint8_t failedAttemptsClamped() const {
    return failedAttempts_ > 255u ? 255u : static_cast<uint8_t>(failedAttempts_);
  }

private:
  uint32_t failedAttempts_ = 0u;
  bool lockedOut_ = false;
  uint32_t lockoutStartMs_ = 0u;
  uint32_t lockoutDurationMs_ = 0u;
};

struct AuthorizedDeviceRecord {
  bool occupied = false;
  uint8_t role = TS_ROLE_DEVICE;
  uint8_t clientId[CLIENT_ID_BYTES]{};
  uint8_t labelLen = 0;
  uint8_t label[LABEL_MAX_BYTES]{};
  uint8_t deviceKey[KEY_BYTES]{};

  void reset() {
    occupied = false;
    role = TS_ROLE_DEVICE;
    memset(clientId, 0, sizeof(clientId));
    labelLen = 0;
    memset(label, 0, sizeof(label));
    memset(deviceKey, 0, sizeof(deviceKey));
  }
};

class AuthorizedDeviceTable {
public:
  void clear() {
    for (size_t i = 0; i < MAX_DEVICES; ++i) {
      slots_[i].reset();
    }
  }

  uint8_t count() const {
    uint8_t n = 0;
    for (size_t i = 0; i < MAX_DEVICES; ++i) {
      if (slots_[i].occupied) ++n;
    }
    return n;
  }

  int ownerSlot() const {
    for (size_t i = 0; i < MAX_DEVICES; ++i) {
      if (slots_[i].occupied && slots_[i].role == TS_ROLE_OWNER) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  bool hasOwner() const { return ownerSlot() >= 0; }

  int findSlot(const uint8_t clientId[CLIENT_ID_BYTES]) const {
    if (clientId == nullptr || !isNonZero(clientId, CLIENT_ID_BYTES)) return -1;
    for (size_t i = 0; i < MAX_DEVICES; ++i) {
      if (slots_[i].occupied && constantTimeEquals(slots_[i].clientId, clientId, CLIENT_ID_BYTES)) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  const AuthorizedDeviceRecord* getSlot(size_t index) const {
    if (index >= MAX_DEVICES || !slots_[index].occupied) return nullptr;
    return &slots_[index];
  }

  bool setSlotDirect(size_t index, const AuthorizedDeviceRecord& rec) {
    if (index >= MAX_DEVICES) return false;
    if (!rec.occupied || !isNonZero(rec.clientId, CLIENT_ID_BYTES) || !isNonZero(rec.deviceKey, KEY_BYTES)) {
      return false;
    }
    if (rec.role != TS_ROLE_OWNER && rec.role != TS_ROLE_DEVICE) return false;
    if (rec.role == TS_ROLE_OWNER) {
      const int existingOwner = ownerSlot();
      if (existingOwner >= 0 && existingOwner != static_cast<int>(index)) return false;
    }
    slots_[index] = rec;
    if (slots_[index].labelLen > LABEL_MAX_BYTES) slots_[index].labelLen = LABEL_MAX_BYTES;
    return true;
  }

  // Establishes initial (or recovered) exclusive OWNER in slot 0 when empty.
  bool claimOwner(
      const uint8_t clientId[CLIENT_ID_BYTES],
      uint8_t rawLabelLen,
      const uint8_t* rawLabel,
      const uint8_t deviceKey[KEY_BYTES],
      int* outSlot = nullptr
  ) {
    if (hasOwner() || count() > 0u) return false;
    if (clientId == nullptr || !isNonZero(clientId, CLIENT_ID_BYTES) ||
        deviceKey == nullptr || !isNonZero(deviceKey, KEY_BYTES)) {
      return false;
    }
    slots_[0].occupied = true;
    slots_[0].role = TS_ROLE_OWNER;
    memcpy(slots_[0].clientId, clientId, CLIENT_ID_BYTES);
    slots_[0].labelLen = sanitizeLabel(rawLabel, rawLabelLen, slots_[0].label);
    memcpy(slots_[0].deviceKey, deviceKey, KEY_BYTES);
    if (outSlot) *outSlot = 0;
    return true;
  }

  // Enrolls or refreshes a non-owner TS_ROLE_DEVICE. Refuses if unclaimed or if clientId belongs to OWNER.
  bool upsertPairedDevice(
      const uint8_t clientId[CLIENT_ID_BYTES],
      uint8_t rawLabelLen,
      const uint8_t* rawLabel,
      const uint8_t deviceKey[KEY_BYTES],
      int* outSlot = nullptr
  ) {
    if (!hasOwner()) return false;
    if (clientId == nullptr || !isNonZero(clientId, CLIENT_ID_BYTES) ||
        deviceKey == nullptr || !isNonZero(deviceKey, KEY_BYTES)) {
      return false;
    }
    int slot = findSlot(clientId);
    if (slot >= 0) {
      if (slots_[slot].role == TS_ROLE_OWNER) return false;
    } else {
      for (size_t i = 0; i < MAX_DEVICES; ++i) {
        if (!slots_[i].occupied) {
          slot = static_cast<int>(i);
          break;
        }
      }
    }
    if (slot < 0) return false;
    slots_[slot].occupied = true;
    slots_[slot].role = TS_ROLE_DEVICE;
    memcpy(slots_[slot].clientId, clientId, CLIENT_ID_BYTES);
    slots_[slot].labelLen = sanitizeLabel(rawLabel, rawLabelLen, slots_[slot].label);
    memcpy(slots_[slot].deviceKey, deviceKey, KEY_BYTES);
    if (outSlot) *outSlot = slot;
    return true;
  }

  bool rename(
      const uint8_t clientId[CLIENT_ID_BYTES],
      uint8_t rawLabelLen,
      const uint8_t* rawLabel,
      int* outSlot = nullptr
  ) {
    const int slot = findSlot(clientId);
    if (slot < 0) return false;
    uint8_t sanitized[LABEL_MAX_BYTES]{};
    const uint8_t newLen = sanitizeLabel(rawLabel, rawLabelLen, sanitized);
    if (newLen == 0) return false;
    slots_[slot].labelLen = newLen;
    memcpy(slots_[slot].label, sanitized, LABEL_MAX_BYTES);
    if (outSlot) *outSlot = slot;
    return true;
  }

  // Revokes a non-owner device. Refuses to revoke an OWNER slot so the controller cannot be orphaned.
  bool revokeDevice(const uint8_t clientId[CLIENT_ID_BYTES], int* outClearedSlot = nullptr) {
    const int slot = findSlot(clientId);
    if (slot < 0) return false;
    if (slots_[slot].role == TS_ROLE_OWNER) return false;
    slots_[slot].reset();
    if (outClearedSlot) *outClearedSlot = slot;
    return true;
  }

  size_t revokeNonOwners() {
    size_t removed = 0;
    for (size_t i = 0; i < MAX_DEVICES; ++i) {
      if (slots_[i].occupied && slots_[i].role != TS_ROLE_OWNER) {
        slots_[i].reset();
        ++removed;
      }
    }
    return removed;
  }

private:
  AuthorizedDeviceRecord slots_[MAX_DEVICES]{};
};

class AuthSession {
public:
  static constexpr uint16_t INVALID_CONN = 0xFFFFu;

  struct ChallengeSnapshot {
    uint8_t serverNonce[NONCE_BYTES]{};
    uint8_t serverPub[PUBKEY_BYTES]{};
    uint32_t issuedAtMs = 0;
    uint16_t connHandle = INVALID_CONN;

    void reset() {
      memset(serverNonce, 0, sizeof(serverNonce));
      memset(serverPub, 0, sizeof(serverPub));
      issuedAtMs = 0;
      connHandle = INVALID_CONN;
    }
  };

  bool issueChallenge(
      uint16_t connHandle,
      const uint8_t nonce[NONCE_BYTES],
      const uint8_t serverPub[PUBKEY_BYTES],
      uint32_t nowMs
  ) {
    clearChallenge();
    if (connHandle == INVALID_CONN || nonce == nullptr || serverPub == nullptr) return false;
    if (!isNonZero(nonce, NONCE_BYTES) || serverPub[0] != 0x04 ||
        !isNonZero(serverPub + 1, PUBKEY_BYTES - 1)) {
      return false;
    }
    if (authorized_ && authorizedConn_ != connHandle) {
      clearAuthorization();
    }
    pending_ = true;
    pendingConn_ = connHandle;
    pendingAtMs_ = nowMs;
    memcpy(serverNonce_, nonce, NONCE_BYTES);
    memcpy(serverPub_, serverPub, PUBKEY_BYTES);
    return true;
  }

  bool consumeChallenge(uint16_t connHandle, uint32_t nowMs, ChallengeSnapshot& out, bool& outExpired) {
    outExpired = false;
    if (connHandle == INVALID_CONN || !pending_ || pendingConn_ != connHandle) return false;
    outExpired = static_cast<uint32_t>(nowMs - pendingAtMs_) > CHALLENGE_TTL_MS;
    if (outExpired) {
      out.reset();
      clearChallenge();
      return false;
    }
    out.connHandle = pendingConn_;
    out.issuedAtMs = pendingAtMs_;
    memcpy(out.serverNonce, serverNonce_, NONCE_BYTES);
    memcpy(out.serverPub, serverPub_, PUBKEY_BYTES);
    clearChallenge();
    return true;
  }

  bool authenticateToken(
      uint16_t connHandle,
      const uint8_t deviceId[DEVICE_ID_BYTES],
      const uint8_t clientId[CLIENT_ID_BYTES],
      uint8_t role,
      const uint8_t clientNonce[NONCE_BYTES],
      uint32_t firstCounter,
      const uint8_t proof[PROOF_BYTES],
      const uint8_t deviceKey[KEY_BYTES],
      uint32_t nowMs,
      HmacSha256Fn hmac,
      uint8_t& outFailureStatus
  ) {
    outFailureStatus = TS_AUTH_BAD_PROOF;
    ChallengeSnapshot ch{};
    bool expired = false;
    if (!consumeChallenge(connHandle, nowMs, ch, expired)) {
      outFailureStatus = expired ? TS_AUTH_EXPIRED : TS_AUTH_REPLAY;
      return false;
    }
    if (clientId == nullptr || !isNonZero(clientId, CLIENT_ID_BYTES) ||
        (role != TS_ROLE_OWNER && role != TS_ROLE_DEVICE) ||
        clientNonce == nullptr || deviceKey == nullptr || !isNonZero(deviceKey, KEY_BYTES) ||
        hmac == nullptr || firstCounter == UINT32_MAX) {
      ch.reset();
      outFailureStatus = TS_AUTH_INVALID_FRAME;
      return false;
    }

    uint8_t msg[83]{};
    const size_t msgLen = buildTokenAuthMessage(deviceId, clientId, ch.serverNonce, clientNonce, firstCounter, msg);
    uint8_t expected[PROOF_BYTES]{};
    const bool hmacOk = hmac(deviceKey, KEY_BYTES, msg, msgLen, expected);
    const bool valid = hmacOk && constantTimeEquals(expected, proof, PROOF_BYTES);
    memset(msg, 0, sizeof(msg));
    memset(expected, 0, sizeof(expected));
    if (!valid) {
      ch.reset();
      outFailureStatus = TS_AUTH_BAD_PROOF;
      return false;
    }

    const bool established = establishSession(
        connHandle, deviceId, clientId, role, ch.serverNonce, clientNonce, firstCounter, deviceKey, hmac
    );
    ch.reset();
    if (!established) {
      outFailureStatus = TS_AUTH_INVALID_FRAME;
      return false;
    }
    outFailureStatus = TS_AUTH_OK;
    return true;
  }

  bool establishSession(
      uint16_t connHandle,
      const uint8_t deviceId[DEVICE_ID_BYTES],
      const uint8_t clientId[CLIENT_ID_BYTES],
      uint8_t role,
      const uint8_t serverNonce[NONCE_BYTES],
      const uint8_t clientNonce[NONCE_BYTES],
      uint32_t firstCounter,
      const uint8_t deviceKey[KEY_BYTES],
      HmacSha256Fn hmac
  ) {
    if (connHandle == INVALID_CONN || firstCounter == UINT32_MAX || hmac == nullptr) return false;
    if (deviceId == nullptr || clientId == nullptr || serverNonce == nullptr ||
        clientNonce == nullptr || deviceKey == nullptr) {
      return false;
    }
    if (!isNonZero(clientId, CLIENT_ID_BYTES) || !isNonZero(deviceKey, KEY_BYTES)) return false;
    if (role != TS_ROLE_OWNER && role != TS_ROLE_DEVICE) return false;
    uint8_t macKey[KEY_BYTES]{};
    if (!deriveSessionMacKey(deviceKey, deviceId, clientId, serverNonce, clientNonce, firstCounter, hmac, macKey)) {
      memset(macKey, 0, sizeof(macKey));
      return false;
    }
    authorized_ = true;
    authorizedConn_ = connHandle;
    authorizedRole_ = role;
    expectedCounter_ = firstCounter;
    memcpy(authorizedClientId_, clientId, CLIENT_ID_BYTES);
    memcpy(sessionMacKey_, macKey, KEY_BYTES);
    memset(macKey, 0, sizeof(macKey));
    return true;
  }

  bool verifyAndConsumeCommand(
      uint16_t connHandle,
      uint32_t counter,
      const uint8_t* frameBytes,
      size_t bodyLen,
      const uint8_t macTag[CMD_MAC_BYTES],
      HmacSha256Fn hmac,
      uint8_t& outRejectStatus
  ) {
    if (!isAuthorized(connHandle)) {
      outRejectStatus = TS_STATUS_UNAUTHORIZED;
      return false;
    }
    if (!verifyCommandMac(sessionMacKey_, frameBytes, bodyLen, macTag, hmac)) {
      outRejectStatus = TS_STATUS_UNAUTHORIZED;
      return false;
    }
    if (!expectsCommand(connHandle, counter)) {
      outRejectStatus = TS_STATUS_REPLAY;
      return false;
    }
    ++expectedCounter_;
    outRejectStatus = TS_STATUS_OK;
    return true;
  }

  bool expectsCommand(uint16_t connHandle, uint32_t counter) const {
    return authorized_ && authorizedConn_ == connHandle && expectedCounter_ != UINT32_MAX &&
           counter == expectedCounter_;
  }

  bool isAuthorized(uint16_t connHandle) const {
    return authorized_ && authorizedConn_ == connHandle;
  }

  bool isOwner(uint16_t connHandle) const {
    return isAuthorized(connHandle) && authorizedRole_ == TS_ROLE_OWNER;
  }

  uint8_t authorizedRole() const {
    return authorized_ ? authorizedRole_ : static_cast<uint8_t>(TS_ROLE_NONE);
  }

  bool isAuthorizedClient(const uint8_t clientId[CLIENT_ID_BYTES]) const {
    return authorized_ && clientId != nullptr && isNonZero(clientId, CLIENT_ID_BYTES) &&
           constantTimeEquals(authorizedClientId_, clientId, CLIENT_ID_BYTES);
  }

  const uint8_t* authorizedClientId() const { return authorizedClientId_; }
  const uint8_t* sessionMacKey() const { return sessionMacKey_; }
  bool hasPendingChallenge(uint16_t connHandle) const {
    return pending_ && pendingConn_ == connHandle;
  }

  void clearChallenge() {
    pending_ = false;
    pendingConn_ = INVALID_CONN;
    pendingAtMs_ = 0;
    memset(serverNonce_, 0, sizeof(serverNonce_));
    memset(serverPub_, 0, sizeof(serverPub_));
  }

  void clearAuthorization() {
    authorized_ = false;
    authorizedConn_ = INVALID_CONN;
    authorizedRole_ = TS_ROLE_NONE;
    expectedCounter_ = 0;
    memset(authorizedClientId_, 0, sizeof(authorizedClientId_));
    memset(sessionMacKey_, 0, sizeof(sessionMacKey_));
  }

  void reset() {
    clearChallenge();
    clearAuthorization();
  }

private:
  bool pending_ = false;
  uint16_t pendingConn_ = INVALID_CONN;
  uint32_t pendingAtMs_ = 0;
  uint8_t serverNonce_[NONCE_BYTES]{};
  uint8_t serverPub_[PUBKEY_BYTES]{};

  bool authorized_ = false;
  uint16_t authorizedConn_ = INVALID_CONN;
  uint8_t authorizedRole_ = TS_ROLE_NONE;
  uint32_t expectedCounter_ = 0;
  uint8_t authorizedClientId_[CLIENT_ID_BYTES]{};
  uint8_t sessionMacKey_[KEY_BYTES]{};
};

} // namespace TwinSignalSecurity
