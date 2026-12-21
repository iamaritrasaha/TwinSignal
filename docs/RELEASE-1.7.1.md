# TwinSignal Firmware v1.7.1 (BLE Protocol v3.8)

## What was wrong

Firmware 1.7.0 introduced the twenty new startup effects (IDs 10 to 29) and
correctly reported BLE protocol minor 8 in its device identity, but its
CAPABILITIES packet still published the older v3.7 feature mask (`0x0003FFFF`)
instead of the v3.8 mask (`0x0007FFFF`). The new capability bit
`TS_FEATURE_STARTUP_EFFECTS_30` (`0x00040000`) was therefore never advertised,
and the companion app - which correctly refuses effect IDs above 9 unless the
controller advertises that bit - kept all twenty new effects disabled. The
effects worked on the controller itself; the phone simply never unlocked them.

The root cause was a stale constant in the runtime packet builder. The
protocol header, the documentation and the tests all carried the correct v3.8
value; only the runtime publication lagged behind, and no test executed the
runtime packet construction.

## What 1.7.1 changes

- The CAPABILITIES packet now publishes `TS_FEATURE_MASK_V3_8` (`0x0007FFFF`).
  This is the only behavioural change. The packet is byte-for-byte identical to
  1.7.0 except one wire byte (the feature-mask high half changes from `0x03` to
  `0x07`).
- The published mask now comes from one shared constant
  (`TWINSIGNAL_PUBLISHED_FEATURE_MASK`) that the header, the runtime packet and
  the host tests all read, with compile-time checks that forbid unknown bits
  and forbid reporting protocol minor 8 or newer without the extended-startup
  bit. The capability and identity packets are built by pure shared encoders,
  and a host golden test pins their exact bytes (`test/fixtures/*.hex`), which
  the app's contract test parses the way a BLE client does.
- Firmware version is now 1.7.1. The BLE protocol minor stays 8; no opcode,
  packet layout, UUID, authentication, OTA or NVS change.

## Who is affected

Every controller running 1.7.0 when used with the 1.7.0 companion app or later:
the twenty new startup effects cannot be selected or saved from the phone.
Controllers on 1.6.4 or earlier are not affected by this defect (they do not
have the new effects).

**Firmware 1.7.0 has been withdrawn from distribution.** Install 1.7.1 instead.

## How to update

1. Open the TwinSignal screen in the PulseShift app and sign in as Owner.
2. Install 1.7.1 over OTA from the firmware card (Check for updates), or pick
   the signed `TwinSignal.signed.bin` package from the phone with the file
   picker and install it.
3. After the controller reboots and reconnects, confirm the image from the
   firmware card. Until you confirm, the controller still runs the new image
   as pending verification and the previous version is restored by a power
   cycle - this is the deliberate confirm policy and it is unchanged.
4. After confirming, the startup-effect picker offers all thirty effects.

## How to go back

Install the signed 1.6.4 package over OTA from the phone (or by USB flashing)
and confirm it. Keep a copy of the signed 1.6.4 package on the phone before
updating: a controller that has lost its Bluetooth connection cannot be
recovered over the air.

## What was verified

- Full host suite at the published source commit: ALL HOST TESTS PASSED across
  every build variant (main 6872 checks; brake-enabled, debug-diagnostic,
  12-pixel, active-high brake and production configuration 7070 each; 14/22
  asymmetric pixels 8137; 14/22 without brake 7941; 24 pixels 9458; startup
  disabled 3259; startup debug tools 7082; animation suite 163; custom
  animation suite 676; signing regression 6 tests OK), plus 18
  invalid-configuration builds that must fail to compile, all rejected.
- New golden test: the 1.7.1 capability packet differs from the 1.7.0 packet in
  exactly one byte, and the identity packet reports protocol minor 8 next to a
  capability mask that contains `0x00040000`.
- Production ESP32-C3 build: 755792-byte payload, 755868-byte signed package,
  payload SHA-256 `c5a2f6b0b22ed9fe02411e7cfd5997ed00ab85e98045cf4c44e9536828a05182`,
  package SHA-256 `c116fe50fd76a4f2c05855ad8caaea9229bdc52773da606585f1c7bd0d41edca`.
- Disassembly of the release image confirms the published mask constant is now
  `0x0007FFFF` (the 1.7.0 image showed `0x0003FFFF` at the same instruction).
- The signed package was re-verified with `tools/sign_firmware.py verify`
  against the public key, and the release manifest
  (`TwinSignal-ota.json` plus signature) was generated with
  `tools/sign_release_manifest.py`.
- NOT verified on hardware for this release: there was no bench session, so the
  capability change was verified at the byte, host-test and binary level only.

## Doing this safely

Read the on-bike bench guide (`docs/BENCH-ONBIKE-1.7.0.md` on the main
development branch) before you ride. The short version: keep the signed 1.6.4
package on the phone, leave the image unconfirmed until brake and indicator
tests pass with the bike parked, and turn the ignition off to go back.

Firmware source commit: `093933dd84e8d79743e932b9dc87d23ec09f633d`.
