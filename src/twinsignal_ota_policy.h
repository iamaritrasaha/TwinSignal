// TwinSignal OTA package signature-mode policy.
// SPDX-License-Identifier: Apache-2.0
//
// Single source of truth for deciding whether a TSOT trailer describes a
// signed or an unsigned package. The firmware (twinsignal_ble.cpp) and the
// host test suite (test/host/test_ota_policy.cpp) both evaluate this exact
// function, so the acceptance policy cannot drift between them. The header is
// dependency-free (standard C++) so it compiles on the ESP32 and on the host.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "twinsignal_ble_protocol.h"

namespace twinsignal_ota {

// Result of classifying a received TSOT trailer.
enum class SignatureMode : uint8_t {
  Signed = 0,     // flags 0x00, sigLen 64: ECDSA verification required
  Unsigned = 1,   // flags 0x01, sigLen 0, zeroed signature: ECDSA skipped
  Malformed = 0xFF // reject: unknown flags, or signature fields disagree
};

inline bool isAllZero(const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    if (data[i] != 0) return false;
  }
  return true;
}

// Classify a TSOT trailer from its declared fields. The mode comes from the
// flags byte only; payload bytes are never guessed at. An unsigned trailer
// must carry explicitly empty signature fields, and a signed trailer must
// carry a 64-byte signature: anything else is Malformed, so a missing
// signature can never be treated as a valid one.
inline SignatureMode classifyTrailer(uint8_t flags, uint16_t sigLen,
                                     const uint8_t* signature64) {
  if ((flags & ~TWINSIGNAL_OTA_TRAILER_FLAG_KNOWN_MASK) != 0) {
    return SignatureMode::Malformed;
  }
  if (flags & TWINSIGNAL_OTA_TRAILER_FLAG_UNSIGNED) {
    if (sigLen == 0 && isAllZero(signature64, 64)) {
      return SignatureMode::Unsigned;
    }
    return SignatureMode::Malformed;
  }
  return sigLen == 64 ? SignatureMode::Signed : SignatureMode::Malformed;
}

#ifndef TWINSIGNAL_ALLOW_UNSIGNED_OTA
#define TWINSIGNAL_ALLOW_UNSIGNED_OTA 0
#endif

// Unsigned OTA images are rejected in production builds unless explicitly enabled
// at compile time for local bench testing.
inline bool isSignatureModeAllowed(SignatureMode mode) {
  if (mode == SignatureMode::Signed) return true;
#if TWINSIGNAL_ALLOW_UNSIGNED_OTA != 0
  if (mode == SignatureMode::Unsigned) return true;
#endif
  return false;
}

// ---------------------------------------------------------------------------
// OTA session lifecycle policy (recovery and confirmation rules).
//
// The firmware's OtaState (twinsignal_ble_internal.h, ESP32-only) mirrors this
// enum value-for-value; the static_assert in twinsignal_ble_ota.cpp keeps them
// in lockstep. Keeping the decisions here makes them host-testable, so the
// recovery contract cannot drift between the firmware, the Android app and the
// bench tooling.
// ---------------------------------------------------------------------------

enum class OtaSessionState : uint8_t {
  Idle = 0,           // no transfer; safe to BEGIN and safe to CONFIRM
  Active = 1,         // a transfer is in progress on the inactive slot
  RebootPending = 2   // END accepted; the device restarts momentarily
};

// CONFIRM finalizes the image that is currently RUNNING (esp_ota_mark_app_
// valid_cancel_rollback acts on the running partition only). It is therefore
// only meaningful once the transferred image has rebooted and the session is
// back to Idle: during an Active transfer the running image is still the old
// firmware, and while RebootPending the new image has not started yet.
// Confirming in either state would mark the wrong image valid, so the handler
// rejects it instead. In Idle the command is idempotent: repeated CONFIRM (a
// lost acknowledgement retried, a client recovering after its own restart)
// simply re-marks the running image valid and re-persists the anti-rollback
// floor, with no harmful side effect.
inline bool isOtaConfirmAllowed(OtaSessionState state) {
  return state == OtaSessionState::Idle;
}

// An Active session that has not received a DATA chunk for this long has been
// abandoned (client crash, or a silent link loss that never produced a
// disconnect event). The firmware auto-aborts it so the next OTA can start
// and the LED progress indication cannot stick forever.
inline constexpr uint32_t OTA_STALL_TIMEOUT_MS = 30000u;

// Wraparound-safe "no activity for at least the stall timeout" check.
inline bool isOtaSessionStalled(uint32_t nowMs, uint32_t lastActivityMs) {
  return static_cast<uint32_t>(nowMs - lastActivityMs) >= OTA_STALL_TIMEOUT_MS;
}

} // namespace twinsignal_ota
