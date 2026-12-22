# TwinSignal Firmware v1.7.2 (BLE Protocol v3.8)

> **Status:** Built and signed locally on branch `release/v1.7.2`. **NOT published, NOT tagged, NOT pushed, and NOT flashed.**
> **Physical hardware validation: NOT PERFORMED.**

## Source & Base Verification

- **Branch base:** `v1.7.1^{commit}` = `093933dd84e8d79743e932b9dc87d23ec09f633d`
  - Verified against published `v1.7.1` payload SHA-256 `c5a2f6b0b22ed9fe02411e7cfd5997ed00ab85e98045cf4c44e9536828a05182` and signed package SHA-256 `c116fe50fd76a4f2c05855ad8caaea9229bdc52773da606585f1c7bd0d41edca`.
- **Firmware source commit:** `154531a0bc0bcf759b0a40c1b8bb1a4fc5ded827`
- **BLE protocol:** `3.8` unchanged (`TS_FEATURE_MASK_V3_8 = 0x0007FFFF`). No opcode, packet struct, UUID, auth, OTA, or NVS schema change.

## What Changes

1. **Built-in per-effect RGB palettes (IDs `3..29`)** in `src/twinsignal_startup_fx.h` (`TwinSignalStartupFx::paletteTable()` / `paletteFor()` / `Renderer::resolve()`) and `src/twinsignal_lighting.h` (`renderSpinUpStrip()`):
   - Each of the 27 effects `3..29` renders its own distinct `{primary, secondary, accent}` palette instead of sharing a single `startupColor` plus literal warm white/orange.
   - `paletteFor(effectId)` is looked up **once per frame** outside the per-LED loops; `resolve()` uses linear float blends only (no per-LED transcendental math).
   - Red-led palettes are preserved for Predator Hunt (`7`), Predator Slam (`10`), Lock-On (`25`), Sniper (`26`), and Corner Draw (`29`).
   - Legacy startup effects `0..2` remain byte-identical and continue using `cfg.startupColor`.
   - The stored `startupColor` field stays in NVS and the BLE protocol untouched; it is ignored during playback of IDs `3..29`.
   - Golden palette fixture exported from host tests: `test/fixtures/startup_palettes_v1_7_2.json`.
2. **Hardware preview cycle-wrap reset fix** in `src/twinsignal_lighting.h` (`renderPreviewStartupCycle()`):
   - Fixes the `v1.7.1` defect where `if (cycle < elapsedMs) TwinSignalStartupFx::renderer().reset();` fired on every frame after Cycle 1, erasing decay trails continuously.
   - Now resets only when `loopIndex = elapsedMs / totalMs` wraps, when `startupEffect` changes, or when preview restarts (`elapsedMs` decreases).
3. **Patch version bump:** `TWINSIGNAL_FW_VERSION_PATCH` bumped from `1` to `2` in `src/twinsignal_ble_protocol.h` (only changed line besides the comment).
4. **Tests & fixtures:**
   - Updated version/golden assertions in `test/host/test_main.cpp` (`1.7.1` -> `1.7.2`) and regenerated `capabilities_v3_8.hex` and `identity_v3_8.hex`.
   - Added scenario `10n` covering palette uniqueness/fidelity, `resolve()` stops, `startupColor` independence for IDs `3..29` vs responsiveness for IDs `0..2`, exact settle landing on `tailNeoColor()`, road-signal isolation, 3-cycle wrap reset counts, and golden JSON export.

## Byte-Identity Proof vs. `v1.7.1`

`git diff v1.7.1..154531a0bc0bcf759b0a40c1b8bb1a4fc5ded827 --stat`:
- Only `src/twinsignal_ble_protocol.h`, `src/twinsignal_lighting.h`, `src/twinsignal_startup_fx.h`, `test/host/test_main.cpp`, `test/fixtures/capabilities_v3_8.hex`, `test/fixtures/identity_v3_8.hex`, and `test/fixtures/startup_palettes_v1_7_2.json` were modified/added.
- Byte-identical (`git diff` empty, exit 0): `src/twinsignal_config.h` (including `STARTUP_GUARD_FRAME_US = 8000u` and `STARTUP_GUARD_SLOW_FRAMES = 3u`), `src/twinsignal_ble_auth.cpp`, `src/twinsignal_ble_ota.cpp`, `src/twinsignal_nvs.cpp`, `src/twinsignal_startup_guard.h`, `src/twinsignal_inputs.h`, `src/twinsignal_auth_session.h`, `src/twinsignal_ota_policy.h`, `src/twinsignal_custom_animation.h`, `src/twinsignal_custom_anim_store.h`, `src/twinsignal_ble.cpp`, `src/twinsignal_ble.h`, `src/twinsignal_ble_internal.h`, `src/twinsignal_preview.h`, and `TwinSignal.ino`.

## Build & Verification Artifacts (Staged Locally in `build/production-1.7.2/`)

| Gate | Result |
|---|---|
| **G1 Host tests** (`test\run-host-tests.ps1`) | `RESULT: ALL HOST TESTS PASSED` — `main`: `8215`, `brake_enabled`: `8413`, `debug_diag`: `8413`, `px12`: `8413`, `px14_22`: `9552`, `px14_22_nobrk`: `9356`, `px24`: `10945`, `nostartup`: `3259`, `brake_high`: `8413`, `production_cfg`: `8413`, `startup_debug_tools`: `8425`, `test_animation`: `163`, `test_custom_animation`: `676`, `test_sign_firmware.py`: `6/6`, invalid-config compile-fail: `18/18` |
| **G2 Production build** (`tools\build_production.ps1`) | ESP32-C3 (`esp32c3`, `TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH`), payload `756,656` bytes (max `1,310,644`), RAM `52,960` bytes (`274,720` free) |
| **G3 TSOT package** (`tools\sign_firmware.py sign`) | `756,732` bytes (`+76` B TSOT v1 trailer), CRC32 `0x5C85F3B5` |
| **G4 Verify** (`tools\sign_firmware.py verify`) | `VERIFICATION SUCCESS: Signature, CRC32, and SHA-256 are valid and trusted.` (against embedded `TWINSIGNAL_OTA_PUBLIC_KEY`) |
| **G5 Release manifest** (`tools\sign_release_manifest.py`) | Signed `TwinSignal-ota.json` + `TwinSignal-ota.json.sig` (`71` B ECDSA P-256 DER) + `SHA256SUMS.txt` |

### Checksums (SHA-256)

- `TwinSignal.ino.bin` (payload): `15e76ad48205ab609a054ca7c085ee11dbfb68b219631d3c53379d72c2882c2b` (`756,656` bytes)
- `TwinSignal.signed.bin`: `36aeba497dc30f649ef30a7b49552c33328503109d2de5250d31331988814817` (`756,732` bytes)
- `TwinSignal-ota.json`: `6b303bf7dc83bc89d5d495f784250d6521214cb1ff829220a45a6db441b56b03`
- `TwinSignal-ota.json.sig`: `6c29a4681b9474a2aae84700fcc4253974888af12bd7fde8dc77c64d9b5731da` (`71` bytes)

## How to Update (Once Published)

1. Connect to the TwinSignal controller in the PulseShift app with an authenticated **Owner** session.
2. Open **Diagnostics / Firmware Update** and install `1.7.2` from the verified release channel.
3. Keep power steady until the controller reboots into the alternate OTA slot and confirms the update.
4. No re-pairing or reconfiguration is required; existing NVS settings (including `startupColor`) are preserved.

## How to Go Back to `v1.7.1`

- Because `1.7.2` keeps protocol `3.8`, NVS schema, auth, and dual-slot OTA layout identical to `1.7.1`, you can roll back by flashing the signed `v1.7.1` `TwinSignal.signed.bin` (`c116fe50fd76a4f2c05855ad8caaea9229bdc52773da606585f1c7bd0d41edca`, payload `c5a2f6b0b22ed9fe02411e7cfd5997ed00ab85e98045cf4c44e9536828a05182`) via the Owner-gated OTA path (or USB flashing with `esptool`/`arduino-cli`).
- On `1.7.1`, IDs `3..29` revert to the single `startupColor` + warm-white/orange rendering; all saved settings remain intact.

## Not Verified on Physical Hardware

- Physical hardware validation was **NOT PERFORMED** for `v1.7.2`:
  - Actual ESP32-C3 (no FPU) per-frame execution time against the `8,000 us` guard across all 30 effects (`IDs 0..29`) and strip sizes (`12..24`).
  - Visual appearance, brightness balance, and colour accuracy on physical WS2812B strips through the 3.3 V -> 5 V level shifter.
  - Physical GPIO3 active-HIGH brake input conditioning, EMI immunity, and on-vehicle cancel latency during startup playback.
  - Dual-slot OTA install, reboot confirmation, and rollback on a physical ESP32-C3 board.
