# TwinSignal Firmware v1.7.0 (BLE Protocol v3.8)

- New startup effects 10 to 29: twenty new greeting animations ported from the original Panigale taillight sketch. Each one has its own renderer, its own timeline and its own decay, and runs for its own duration from the table below.
- Effects 3 to 9 now run their full length. Energy Spin-Up and the six long epics (Gatling Stretch, War Machine, Blade Storm, Predator Hunt, Glitch Storm, Thunder) used to play only their first 1550 ms; they now play for their whole duration, up to 6 seconds. Effects 0 to 2 are untouched and render exactly as they did in v1.6.4.
- Startup now cancels on any brake, indicator or hazard signal and stays cancelled. The cancellation latches on the first signal, so the greeting never comes back during the off phase of a blinking indicator. Brake output is rendered in the same loop pass, with no delay and no dimming.
- Smoothness changes: gamma 2.2 is applied to animated ramps, fades and startup effects only (the steady tail, the steady brake and full brightness output are unchanged); fades ease toward their target over several frames instead of jumping one 8-bit step at a time; the indicator fade-out is 150 ms instead of 80 ms, with the ON period, the flash period and the flash rate unchanged; the sweep effect draws a squared trail instead of a single moving pixel; animation progress is computed in 16 bits instead of permille; strobe steps are clamped to at least 32 ms; animation speed now scales the startup phase offsets as well as the durations, so startup effects no longer freeze at speeds other than 100 %.
- Crash-safe startup: the greeting is skipped for a boot that follows a panic, a watchdog reset or a brownout, so a decorative animation can never be the reason a board keeps rebooting. Nothing is stored, and the next clean boot plays normally.
- Frame-time guard: if three startup frames in a row each take longer than 8000 us, the greeting is cancelled for that boot and the strips fall back to their normal output. A single slow frame does not cancel an effect.
- Rollback and confirm: an installed image runs as pending verification until the companion app confirms it. Turning the controller off before confirming restores the previous version. The app reports both states honestly, shows the running version after a rollback, and never claims an update finished before it was confirmed.
- Going back to v1.6.4: install the signed v1.6.4 package the same way, over OTA from the phone, then confirm it. Download and keep that package before you update, because a controller that lost its Bluetooth connection cannot be recovered any other way.
- New effect names are selectable only in the new app version. Older app versions keep working unchanged and still offer effect IDs 0 to 9; an unknown ID is reported as unsupported and is never written.

## Startup effects and durations

Durations are at 100 % animation speed. The speed setting scales them: 50 % doubles the duration, 200 % halves it.

| ID | Effect | Duration |
| --- | --- | --- |
| 0 | Comet Fill | 1550 ms |
| 1 | Center Expand | 1550 ms |
| 2 | Pulse Wave | 1550 ms |
| 3 | Energy Spin-Up | 6000 ms |
| 4 | Gatling Stretch | 6000 ms |
| 5 | War Machine | 6000 ms |
| 6 | Blade Storm | 6000 ms |
| 7 | Predator Hunt | 6000 ms |
| 8 | Glitch Storm | 6000 ms |
| 9 | Thunder | 6000 ms |
| 10 | Predator Slam | 2400 ms |
| 11 | Glitch | 2700 ms |
| 12 | Volley Fire | 2900 ms |
| 13 | Rage Burst | 2400 ms |
| 14 | Hyper Scan | 2700 ms |
| 15 | Ignition Crank | 2900 ms |
| 16 | Blade Cross | 2500 ms |
| 17 | Lightning | 2500 ms |
| 18 | Piston | 2700 ms |
| 19 | Shutter Slam | 2500 ms |
| 20 | Crossfire | 2900 ms |
| 21 | Burst Fire | 3100 ms |
| 22 | Twin Barrel | 3000 ms |
| 23 | Ricochet | 2600 ms |
| 24 | Katana Strike | 2400 ms |
| 25 | Lock-On | 2650 ms |
| 26 | Sniper | 2600 ms |
| 27 | Caution Stripes | 2700 ms |
| 28 | Impact | 2500 ms |
| 29 | Corner Draw | 4700 ms |

## Compatibility

- Protocol v3.8 adds the capability bit `0x00040000` (`TS_FEATURE_STARTUP_EFFECTS_30`) and the per-effect duration table. Opcodes, UUIDs, authentication, OTA verification, the command header, the NVS layout of existing fields and the meaning of effect IDs 0 to 9 are unchanged.
- New app with old firmware: effect IDs above 9 are shown as unsupported and are never written.
- Old app with this firmware: effect IDs 0 to 9 keep their exact meaning, and an ID above 9 is rejected with `INVALID_PARAM` exactly as before.
- Custom animation library, brake behaviour, indicator timing, the tail light minimum level and the steady tail output are unchanged. The Phase 1 host tests compare steady tail and full brightness brake frames against the previous bytes and they match.

## What was verified, and what was not

- Full host suite at the published source commit: ALL HOST TESTS PASSED across every build variant (main 6820 checks; brake-enabled, debug-diagnostic, 12 pixel, active-high brake and production configuration 7018 each; 14/22 asymmetric pixels 8085; 14/22 without brake 7889; 24 pixels 9406; startup disabled 3207; startup debug tools 7030; animation suite 163; custom animation suite 676; signing regression 6 tests OK), plus 15 invalid-configuration builds that must fail to compile, all rejected.
- Production ESP32-C3 build: 755776 byte payload, 755852 byte signed package, 554944 bytes free in each 1310720 byte application slot. The signed payload was rebuilt from the published commit and matched byte for byte.
- NOT verified on hardware for this release: there was no serial connection and no bench session, so the on-target frame time was not measured (the 8000 us guard is the only bound), and the 3.3 V data line into a 5 V strip is not electrically qualified. Sections below describe what to watch for on a real strip.
- Physical brake input conditioning on a real motorcycle electrical system is NOT PERFORMED. TwinSignal is a hobby accessory, not a certified road product, and it does not replace a type approved brake light. Keep an independent brake light on the bike.

## Doing this safely

Read `docs/BENCH-ONBIKE-1.7.0.md` in the source repository before you update. The short version: keep the signed v1.6.4 package on the phone, install from the app, leave the image unconfirmed until brake and indicator tests pass with the bike parked, and turn the ignition off to go back to v1.6.4.

Firmware source commit: `d9367a8c68144d3c7771838cc94a79aa89afef18`.
