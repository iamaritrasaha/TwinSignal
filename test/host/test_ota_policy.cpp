// TwinSignal OTA trailer signature-mode policy tests (host build).
// SPDX-License-Identifier: Apache-2.0
//
// Compiles the exact twinsignal_ota_policy.h used by the firmware and asserts
// the signed/unsigned acceptance policy: signed and unsigned packages are both
// well-formed, every mixed or incomplete signature layout is malformed, and a
// missing signature is never treated as a valid one. This is the same policy
// the PulseShift firmware enforces (PSOT flags 0x01 with sigLen 0 and zeroed
// signature fields), so both ecosystems accept and reject identically.

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../src/twinsignal_ota_policy.h"

using twinsignal_ota::SignatureMode;

static const uint8_t ZERO_SIG[64] = {0};
static const uint8_t STRAY_SIG[64] = {0x5C}; // single stray byte, rest zero

int main() {
  // Well-formed signed trailer: ECDSA verification happens firmware-side.
  assert(twinsignal_ota::classifyTrailer(0x00, 64, ZERO_SIG) == SignatureMode::Signed);
  assert(twinsignal_ota::classifyTrailer(0x00, 64, STRAY_SIG) == SignatureMode::Signed);

  // Well-formed unsigned trailer: explicitly empty signature fields.
  assert(twinsignal_ota::classifyTrailer(0x01, 0, ZERO_SIG) == SignatureMode::Unsigned);
  assert(twinsignal_ota::classifyTrailer(TWINSIGNAL_OTA_TRAILER_FLAG_UNSIGNED, 0, ZERO_SIG) ==
         SignatureMode::Unsigned);

  // A missing signature on a declared-signed trailer is malformed, never valid.
  assert(twinsignal_ota::classifyTrailer(0x00, 0, ZERO_SIG) == SignatureMode::Malformed);

  // Unsigned trailer with signature data or a wrong length is malformed.
  assert(twinsignal_ota::classifyTrailer(0x01, 0, STRAY_SIG) == SignatureMode::Malformed);
  assert(twinsignal_ota::classifyTrailer(0x01, 64, ZERO_SIG) == SignatureMode::Malformed);
  assert(twinsignal_ota::classifyTrailer(0x01, 64, STRAY_SIG) == SignatureMode::Malformed);

  // Unknown flag bits are rejected outright.
  assert(twinsignal_ota::classifyTrailer(0x02, 64, ZERO_SIG) == SignatureMode::Malformed);
  assert(twinsignal_ota::classifyTrailer(0x03, 0, ZERO_SIG) == SignatureMode::Malformed);
  assert(twinsignal_ota::classifyTrailer(0x80, 64, ZERO_SIG) == SignatureMode::Malformed);

  // The flags contract matches the PulseShift PSOT policy bit-for-bit.
  static_assert(TWINSIGNAL_OTA_TRAILER_FLAG_UNSIGNED == 0x01,
                "TwinSignal unsigned flag must match the PulseShift OTA_TRAILER_FLAG_UNSIGNED");
  static_assert(TWINSIGNAL_OTA_TRAILER_FLAG_KNOWN_MASK == 0x01,
                "TwinSignal known-flag mask must match the PulseShift OTA_TRAILER_FLAG_KNOWN_MASK");
  static_assert(sizeof(TwinSignalOtaTrailer) == 76, "trailer must stay 76 bytes");

  // Signature acceptance policy: signed always allowed, malformed always rejected,
  // unsigned allowed only when TWINSIGNAL_ALLOW_UNSIGNED_OTA != 0.
  assert(twinsignal_ota::isSignatureModeAllowed(SignatureMode::Signed));
  assert(!twinsignal_ota::isSignatureModeAllowed(SignatureMode::Malformed));
#if TWINSIGNAL_ALLOW_UNSIGNED_OTA != 0
  assert(twinsignal_ota::isSignatureModeAllowed(SignatureMode::Unsigned));
  printf("PASS: TSOT trailer policy (unsigned explicitly enabled for dev/bench)\n");
#else
  assert(!twinsignal_ota::isSignatureModeAllowed(SignatureMode::Unsigned));
  printf("PASS: TSOT trailer policy (signed-only enforced in production; unsigned rejected)\n");
#endif
  return 0;
}
