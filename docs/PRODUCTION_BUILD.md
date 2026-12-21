# TwinSignal Production ESP32-C3 Build & Release Guide

This document defines the reproducible production ESP32-C3 build configuration for TwinSignal and the safeguards that prevent releasing firmware with brake input sampling disabled.

## Safe Defaults vs. Production Configuration

To protect bench and unconditioned ESP32-C3 boards from floating-pin brake lock, `src/twinsignal_config.h` keeps safe compile-time defaults:

- `TWIN_ENABLE_BRAKE_INPUT = false` (GPIO3 is unconfigured and never sampled unless explicitly enabled)
- `TWIN_BRAKE_ACTIVE_LEVEL = LOW`

For the verified motorcycle hardware interface, the protected 12 V-to-3.3 V brake conditioner produces:

- **Released:** GPIO3 `LOW` (`0 V`)
- **Pressed:** GPIO3 `HIGH` (`~2.76 V`)

Production builds therefore enable GPIO3 sampling with `INPUT_PULLDOWN` and active-HIGH polarity via explicit compiler flags rather than modifying the unconfigured defaults globally:

```text
-DTWIN_PRODUCTION_BUILD=1
-DTWIN_ENABLE_BRAKE_INPUT=true
-DTWIN_BRAKE_ACTIVE_LEVEL=HIGH
```

Other conditioned hardware variants (such as verified active-LOW circuits) remain supported for bench and development builds with `-DTWIN_BRAKE_ACTIVE_LEVEL=LOW` and `-DTWIN_ENABLE_BRAKE_INPUT=true`. Production builds do not accept an inverted polarity: `-DTWIN_PRODUCTION_BUILD=1` additionally pins `TWIN_BRAKE_ACTIVE_LEVEL` to `HIGH` at compile time so a development configuration can never be mistaken for a production build.

## Reproducible Production Build Command

Run the production build helper from the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File tools\build_production.ps1
```

Equivalent direct `arduino-cli` invocation:

```powershell
arduino-cli compile `
  --fqbn "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M,PartitionScheme=custom" `
  --build-property "compiler.cpp.extra_flags=-DTWIN_PRODUCTION_BUILD=1 -DTWIN_ENABLE_BRAKE_INPUT=true -DTWIN_BRAKE_ACTIVE_LEVEL=HIGH" `
  --output-dir build\production `
  .
```

To build and sign a production `TSOT` OTA image in one step (never commit private keys):

```powershell
powershell -ExecutionPolicy Bypass -File tools\build_production.ps1 `
  -KeyPath D:\Development\TwinSignal-Keystore\twinsignal-ota-private.pem
```

## Release Safeguards Against Shipping Brake-Disabled Firmware

Three independent checks prevent a release binary from shipping with brake input disabled:

1. **Compile-time guard (`src/twinsignal_config.h`):** Defining `-DTWIN_PRODUCTION_BUILD=1` triggers two `static_assert` checks that abort compilation: `static_assert(ENABLE_BRAKE_INPUT, ...)` rejects a build with `TWIN_ENABLE_BRAKE_INPUT=false`, and `static_assert(BRAKE_ACTIVE_LEVEL == HIGH, ...)` rejects a production build compiled with inverted brake polarity. The host test suite exercises both rejections as compile-fail cases (`test/run-host-tests.ps1`: "production build with brake input disabled" and "production build with inverted brake polarity").
2. **Embedded binary marker verification (`TwinSignal.ino` + `tools/build_production.ps1`):** `setup()` emits `TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH` (or `LOW` / `brk_en=0`), and `build_production.ps1` verifies the exact `TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=...` marker in `TwinSignal.ino.bin` and rejects `brk_en=0` or insecure dev flags (`TWINSIGNAL_ALLOW_UNSIGNED_OTA=1`, `TWINSIGNAL_ALLOW_OPEN_RESTART=1`).
3. **OTA signing gate (`tools/sign_firmware.py`):** Signed TSOT packages (`sign` without `--unsigned`) inspect the ESP32 binary image and refuse to sign if `TWINSIGNAL_BUILD_CFG:brk_en=1` is absent or `brk_en=0` is present, unless `--allow-brake-disabled` is explicitly passed for a bench-only build.

## Confirm Policy (decided): When the App Confirms an Image

TwinSignal firmware keeps the documented rule that only an explicit
`TS_OP_OTA_CONFIRM` marks the running image valid, and that any reset before
that call rolls the bootloader back to the previous slot
(`src/twinsignal_ble_ota.cpp`, `esp_ota_mark_app_valid_cancel_rollback`).

The companion app does not confirm automatically. Since the 1.7.0 app work,
the app confirms only when the Owner presses Confirm in the firmware card and
accepts the dialog: the previous automatic confirm on reconnect, and the
automatic confirm after the post-install reboot, were both removed on purpose
so the pending state can be inspected and rollback stays available until the
Owner decides.

**Decision (recorded for firmware 1.7.1): Option A - keep the deliberate-only
confirm rule.** That is a product decision, not a protocol one, and its cost is
accepted: an Owner who installs an update and never opens the app never
confirms it, so the next power cycle restores the previous firmware. Release
notes and the firmware card must keep stating this plainly. The same decision
is recorded on the app side (PulseShift-Android README, "Firmware Update
Confirm Policy") and pinned there by `TwinSignalOtaConfirmPolicyTest`, which
asserts that a rollback-capable pending image, a reconnect and a fresh
authentication never send the confirm command on their own.

Whatever is decided in the future, `TS_OP_OTA_CONFIRM`, its Owner gating and
the rollback behaviour must not change.

## Production Release Checklist

For firmware `1.7.1` / BLE protocol `3.8` release preparation:

- [ ] Confirm repository branch and HEAD have been reviewed.
- [ ] Confirm firmware constants report `1.7.1` and protocol `3.8`.
- [ ] Confirm the active partition table has 1,280 KiB OTA slots and the reserved SPIFFS partition.
- [ ] Confirm no signing key or secret is staged in Git.
- [ ] Run `test\run-host-tests.ps1`.
- [ ] Run `tools\build_production.ps1`.
- [ ] Verify the production binary marker is `TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH`.
- [ ] Record the binary size and SHA-256 from the build helper.
- [ ] Verify `Pass` activates only with left, right, and brake simultaneously.
- [ ] Verify brake, indicators, hazards, startup, preview, and custom animations preserve safety priority.
- [ ] Verify persistent library tests cover save, verify, reboot recovery, deletion, rename, and interrupted writes.
- [ ] Perform physical ESP32-C3 power-cycle, BLE library, LED, brake-priority, and OTA validation before release publication.
