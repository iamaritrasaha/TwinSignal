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

} // namespace twinsignal_ota
