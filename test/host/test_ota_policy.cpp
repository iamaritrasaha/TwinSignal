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

  // ------------------------------------------------------------------
  // OTA session lifecycle policy (recovery and confirmation rules).
  //
  // CONFIRM finalizes the RUNNING image, so it is only meaningful once the
  // transferred image has rebooted (session back to Idle). This is the exact
  // policy the firmware handler and the recovery tooling rely on: a lost
  // CONFIRM acknowledgement after a successful transfer must be recovered by
  // reconnecting and re-confirming, never by re-transferring the package.
  // ------------------------------------------------------------------
  using twinsignal_ota::OtaSessionState;
  static_assert(static_cast<uint8_t>(OtaSessionState::Idle) == 0 &&
                    static_cast<uint8_t>(OtaSessionState::Active) == 1 &&
                    static_cast<uint8_t>(OtaSessionState::RebootPending) == 2,
                "OtaSessionState values are part of the recovery contract");

  // Confirm allowed only in Idle.
  assert(twinsignal_ota::isOtaConfirmAllowed(OtaSessionState::Idle));
  assert(!twinsignal_ota::isOtaConfirmAllowed(OtaSessionState::Active));
  assert(!twinsignal_ota::isOtaConfirmAllowed(OtaSessionState::RebootPending));

  // Duplicate CONFIRM stays allowed: idempotent re-mark of the running image.
  assert(twinsignal_ota::isOtaConfirmAllowed(OtaSessionState::Idle));

  // Stall detection: exact boundary is inclusive, below it is not stalled.
  const uint32_t stall = twinsignal_ota::OTA_STALL_TIMEOUT_MS;
  assert(!twinsignal_ota::isOtaSessionStalled(0u + stall - 1u, 0u));
  assert(twinsignal_ota::isOtaSessionStalled(0u + stall, 0u));
  assert(twinsignal_ota::isOtaSessionStalled(0u + stall + 1u, 0u));
  assert(!twinsignal_ota::isOtaSessionStalled(1000u, 0u));
  assert(!twinsignal_ota::isOtaSessionStalled(40000u, 20000u));

  // Wraparound safety: millis() rollover must not break the comparison.
  // lastActivity = 0xFFFFFF00; 456 ms after it the counter has wrapped and the
  // elapsed time is 456 ms (not ~4 billion), and the stall threshold is hit at
  // exactly +30000 ms (which lands at 29744 after the wrap).
  const uint32_t nearWrap = 0xFFFFFF00u;
  assert(!twinsignal_ota::isOtaSessionStalled(nearWrap + 500u, nearWrap));
  assert(!twinsignal_ota::isOtaSessionStalled(200u, nearWrap));
  assert(twinsignal_ota::isOtaSessionStalled(29744u, nearWrap));

  printf("PASS: OTA session lifecycle policy (confirm gating, stall timeout, wraparound)\n");
  return 0;
}
