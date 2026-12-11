# Unified BLE Authentication Architecture — Comparison of PulseShift and TwinSignal

**Status:** Audit baseline for the unified protocol specification (`UNIFIED-BLE-AUTH-SPEC.md`).
**Scope:** PulseShift firmware 2.8.0 (BLE protocol v1 telemetry / v2 config) and TwinSignal firmware 1.2.0 (BLE protocol v3.1), plus their Android integrations.
**Date:** 2026-11-28 (audit)

---

## 1. Executive summary

TwinSignal already implements the target authentication model (Protocol v3.1):
app-controlled owner claim, six-digit PIN, P-256 ECDH, PBKDF2-HMAC-SHA256,
per-device 256-bit keys, HMAC-authenticated commands with monotonic counters,
device table with roles, PIN change, revocation, and zero-BOOT recovery.

PulseShift predates that model. Its "security" layer (config protocol v2) is a
single-owner challenge/response over a raw 12-byte secret with no per-device
credentials, no command integrity, no recovery, and enrollment gated on a
physical BOOT button press. The Android app reflects this asymmetry: a complete
v3.1 client for TwinSignal and a legacy BOOT-window flow for PulseShift.

The unification direction is therefore: **port the TwinSignal v3.1 session
architecture to PulseShift under PulseShift identities and domain separation**,
tighten the few TwinSignal gaps found in the audit, and share one specification,
one test matrix, and one Android experience.

## 2. Side-by-side comparison

| Dimension | PulseShift (2.8.0) | TwinSignal (1.2.0, v3.1) | Unified decision |
|---|---|---|---|
| BLE stack | Bluedroid (`BLEDevice`) | NimBLE-Arduino | Keep per-product stack; spec is stack-agnostic |
| Service UUID | `fe12d210-…` | `fe13d210-…` | Keep; documented per product |
| Identity concept | None (name + caps only) | Identity characteristic, product id 0x0002 | Both expose identity char; PulseShift product id 0x0001 |
| Enrollment | `ENROLL_OWNER` (0x24), 12-byte raw secret, **requires physical BOOT window** | `CLAIM_OWNER` auth op, app-controlled, no button | Adopt v3 claim; BOOT-gated enrollment retired |
| PIN | None | 6-digit, PBKDF2-HMAC-SHA256 (4096 iters, 16B salt), verifier-only storage | Adopt |
| Key exchange | None | Ephemeral P-256 ECDH per auth attempt | Adopt |
| Per-device credentials | None (one owner secret) | 32-bit… 256-bit device key per authorized phone, 8-slot table, OWNER/DEVICE roles | Adopt |
| Reconnect | Re-run challenge/response (secret needed) | `TOKEN_AUTH` with stored device key; automatic | Adopt |
| Command integrity | None (session bound to conn handle + 5-min inactivity) | 16-byte truncated HMAC over frame + monotonic counter | Adopt |
| Replay protection | None | Strict counter == expected; REPLAY status | Adopt |
| PIN throttling | 5 failures → 3 s cooldown (RAM only) | Exponential 15 s→300 s, persisted across reboot | Adopt |
| PIN change | None | `CHANGE_PIN` (owner-only, ECDH-wrapped) | Adopt |
| Device management | None | List / rename / revoke / revoke-others (owner-only) | Adopt |
| Recovery | None (lost secret = re-flash) | 128-bit recovery secret, zero-BOOT recovery, rotates PIN + secret + keys, clears other devices | Adopt |
| OTA authorization | Any authorized session (incl. BOOT window era) | Any authorized session; owner-only for enrollment/revocation ops | **Tighten both: OTA begin/confirm = owner-only** |
| OTA integrity | TSOT-style trailer, signed or explicit-unsigned, ECDSA P-256 / CRC+SHA-256 | Same policy (`twinsignal_ota_policy.h`) | Keep trailer policy; authorization only |
| Telemetry auth | Unauthenticated notify (RPM/health/logs/fast/slow) | Unauthenticated notify (live/diag) | Keep unauthenticated reads; mutations require v3 session |
| Safety independence | CAN passive/listen-only, autonomous startup, BLE never gates CAN RX | Brake/indicator/tail lighting hard-wired, BLE/auth never gates lighting | Preserve both verbatim |
| Android storage | `OwnerCredentialManager`: Keystore AES-GCM per-device 12-byte secret | `TwinSignalCredentialVault`: Keystore AES-GCM, per-device v3 records | Two vaults, two Keystore aliases, two prefs files — never shared |
| Android auth UX | BOOT_AUTHORIZATION_REQUIRED ("press BOOT to enroll") | Claim / PIN / recovery-secret-once / pair phone / manage / recover | One UX for both products |

## 3. Legacy PulseShift weaknesses (why v2 auth is not the target)

1. **Single owner secret, shared by every phone** that imports it; no way to
   revoke one phone, and the secret must be copied manually to pair another.
2. **64-bit truncated proof** (`SHA-256(secret‖challenge‖seq)[0..8]`): fast to
   brute-force a weak secret and no message integrity for commands.
3. **No command MAC or counters:** once a session is bound to a connection,
   every frame on it is trusted; a compromised link can inject arbitrary
   mutations until the 5-minute inactivity timeout.
4. **Enrollment requires physical BOOT access**, so a paired phone cannot
   re-provision a bike it cannot physically reach.
5. **No recovery path** short of re-flashing or BOOT access.
6. **Throttle is 3 seconds after 5 failures and lives in RAM** — negligible
   online-guessing cost and it resets on reboot.

## 4. TwinSignal v3.1 findings (audit of the reference)

Strengths carried into the unified spec: complete packet set with
`static_assert` size locks; incremental (sliceable) PBKDF2 so a single-core C3
never blocks the lighting loop; domain-separated HMAC transcripts for every
derivation; constant-time compares; persisted throttle; owner slot protected
from revocation; recovery clears all other devices; explicit signed/unsigned
OTA trailer classification shared by firmware and host tests.

Gaps to close in v3.2 (all small, all behavioral):

1. **OTA begin/confirm are not owner-gated** — any DEVICE-role session can
   flash firmware. Unified spec requires owner role for OTA begin and confirm.
2. **No explicit unsupported-version signal on the auth path** — the challenge
   packet carries `protocolMajor` only; add minor and a security flag bit for
   owner-gated OTA so clients can feature-detect rather than version-guess.
3. **`RESTART_DEVICE` is available to any authorized session** — keep, but
   document it (restart is not destructive; rollback and NVS survive).

## 5. Android app gap analysis

| Flow | TwinSignal | PulseShift today | After unification |
|---|---|---|---|
| Claim device | Yes (v3 claim, generated PIN, confirm) | BOOT-window + random 12-byte secret | v3 claim on PulseShift |
| Recovery secret shown once | Yes | N/A | Both |
| Pair another phone | Yes (enrollment window + PIN pair) | Manual secret copy | Both (window + PIN pair) |
| Automatic reconnect | Yes (token auth) | Challenge/response with stored secret | Both (token auth) |
| Manage devices | Yes | None | Both |
| Change PIN | Yes | None | Both |
| Recover ownership | Yes | None | Both |

The legacy PulseShift client is retained for pre-update firmware (migration),
clearly separated from the v3 client, and never shares credential storage with
the v3 vault or with TwinSignal.

## 6. Cross-device isolation guarantees (to be tested)

- Distinct 128-bit UUID bases (`fe12d2xx` vs `fe13d2xx`).
- Distinct product IDs in the identity packet (0x0001 vs 0x0002).
- Distinct HMAC domain strings ("PulseShift … v3" vs "TwinSignal … v3").
- Distinct wrap/ack short tags ("pswrap"/"psack" vs "wrap"/"ack").
- Distinct NVS namespaces (`psauth` vs `tsauth`) and magic words.
- Distinct Android Keystore aliases and SharedPreferences files.
- A PIN verifier, device token, recovery secret, or session key derived for one
  product must never verify or authenticate against the other; host tests
  assert cross-derivation failure for identical inputs.
