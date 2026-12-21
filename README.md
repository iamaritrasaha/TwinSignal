# TwinSignal

A standalone dual-strip brake + turn-indicator firmware and Wokwi simulation for the **ESP32-C3**. It is independent of PulseShift.

TwinSignal is intended to *read* a motorcycle's original brake and indicator signal circuits and drive two independent WS2812B strips: amber sequential indicators and a red brake strobe / dim running tail light (~14% cap, `TAIL_BRIGHTNESS_LEVEL = 36`). The original lighting keeps working untouched — TwinSignal only senses, and never drives anything back into the bike's circuits.

## Official hardware target

| Item | Value |
|---|---|
| MCU | ESP32-C3 — single-core RISC-V @ 160 MHz, 2.4 GHz Wi-Fi + BLE 5 |
| Board | ESP32-C3 Super Mini (Aitewin SuperMini and compatible clones) |
| LED outputs | 2 × WS2812B addressable RGB strips, independently controlled |
| Inputs | Brake, left indicator, right indicator (3.3 V logic, read-only) |
| Arduino FQBN | `esp32:esp32:esp32c3` |
| Wokwi board part | `board-aitewinrobot-esp32c3-supermini` |

> **Board variance warning:** not every "ESP32-C3 Mini/Super Mini" has an identical
> pinout or silkscreen. The pin map below deliberately uses only GPIO0/1/3/4/5, which
> are broken out on every known Super Mini revision. Always check your board's
> silkscreen and documentation before wiring. See
> *Limitations and hardware uncertainties* for what is confirmed vs assumed.

## GPIO assignments (ESP32-C3 Super Mini)

| Function | GPIO | Direction | Idle level / pull | Why it is safe |
|---|---|---|---|---|
| Left strip data | **GPIO4** | output | — | Broken out on all Super Mini revisions; no strapping or boot role. (Also muxes wired JTAG MTMS; USB-Serial-JTAG via the USB connector remains available.) |
| Right strip data | **GPIO5** | output | — | As GPIO4 (muxes MTDI). |
| Brake input | **GPIO3** | input | HIGH, internal pull-up (plus external `4.7 kΩ` pull-up when `TWIN_ENABLE_BRAKE_INPUT=true` on hardware), active LOW | No reset-time role; disabled by default (`TWIN_ENABLE_BRAKE_INPUT=false`) so an unconnected pin cannot lock brake mode. When enabled with conditioning wiring, idles at its inactive level. |
| Left indicator input | **GPIO0** | input | LOW, internal pull-down, active HIGH | Has **no strapping role on ESP32-C3** (unlike classic ESP32), so idling LOW at reset cannot affect boot. |
| Right indicator input | **GPIO1** | input | LOW, internal pull-down, active HIGH | As GPIO0. |

Reserved pins — do not use:

| GPIO | Reason |
|---|---|
| GPIO2 | Strapping pin: must be HIGH at reset for SPI-flash boot. An active-HIGH indicator input idling LOW here could put the board into a bad boot mode. |
| GPIO8 | Strapping pin; drives the onboard blue LED on Super Minis. |
| GPIO9 | Strapping pin wired to the onboard ESP32-C3 `BOOT` button; kept exclusively for ROM bootloader firmware flashing and never polled by TwinSignal runtime logic. |
| GPIO6, GPIO7 | Broken out on some revisions but constrained (wired JTAG / flash-adjacent); treated as reserved. |
| GPIO20, GPIO21 | UART0 (`TX`=GPIO21, `RX`=GPIO20) — the serial console and the Wokwi serial monitor. |
| GPIO10 | Free and safe; deliberately left as spare for expansion (status LED, buzzer, future inputs). |
| GPIO18/19 | Native USB pads (USB-C connector, not on the header) — flashing and USB-Serial-JTAG. |

All pins are **3.3 V logic**. Never wire motorcycle 12 V signals directly to any GPIO — see *Physical integration requirements*. Pin assignments are centralized in the `Pins` namespace at the top of `TwinSignal.ino` so another ESP32-C3 board variant can be supported by remapping that one block; a compile-time check rejects duplicate pin assignments.

## Components in the simulation

- ESP32-C3 Super Mini (Wokwi board part, FQBN `esp32:esp32:esp32c3`)
- Two WS2812-compatible LED strips, 12 pixels each by default (matching Wokwi `diagram.json`; configurable 12–24 even pixels over BLE or via `TWIN_LEFT_PIXELS` / `TWIN_RIGHT_PIXELS`)
- One momentary BRAKE pushbutton
- One latched LEFT indicator slide switch
- One latched RIGHT indicator slide switch

## Controls & Key Mapping

- Hold the red **BRAKE** button (or press **`B`**) to activate the brake input.
- Move **LEFT INDICATOR** switch to the right to turn the left signal on.
- Move **RIGHT INDICATOR** switch to the right to turn the right signal on.
- Turn both indicator switches on for hazard mode.

The slide switches represent the motorcycle's indicator selector. The sketch generates a simulated 500 ms ON / 500 ms OFF flasher cycle so the full animation and brake/indicator overlap can be tested.

> **Brake input build flag:** `TWIN_ENABLE_BRAKE_INPUT` defaults to `false` in `src/twinsignal_config.h` to prevent floating-pin brake lock on unconfigured bench hardware. For verified conditioned motorcycle hardware (`0 V` released / `~2.76 V` pressed), use the reproducible production build documented in [docs/PRODUCTION_BUILD.md](docs/PRODUCTION_BUILD.md) (`tools\build_production.ps1`, `-DTWIN_PRODUCTION_BUILD=1 -DTWIN_ENABLE_BRAKE_INPUT=true -DTWIN_BRAKE_ACTIVE_LEVEL=HIGH`). For Wokwi or bench active-LOW button tests, compile with `-DTWIN_ENABLE_BRAKE_INPUT=true` (and fit an external `4.7 kΩ` pull-up to `3V3` on `GPIO3` when enabled on physical active-LOW hardware).

## Circuit Diagram & Key Mapping

![TwinSignal Wiring Diagram](wiring-diagram.svg?raw=true)

## Expected behaviour

On power-up, both strips run a non-blocking startup greeting. Startup effect IDs 0-2 (`Comet Fill`, `Center Expand`, `Pulse Wave`) keep the original 4-stage 1550 ms window (`CometOut` -> `CometIn` -> `Fill` -> `Settle` to the dim running tail light at ~14% cap, `TAIL_BRIGHTNESS_LEVEL = 36`). IDs 3-29 are the Panigale port: `Energy Spin-Up` runs TwinSignal's own 6000 ms timeline, and IDs 4-29 are one function per style with the sketch's own durations (2400-6000 ms, see [docs/STARTUP-EFFECTS.md](docs/STARTUP-EFFECTS.md)). **Braking always has immediate priority over startup and indicators:**

- The input debouncer samples `GPIO3`, `GPIO0`, and `GPIO1` on every `loop()` iteration (independent of the 16 ms render frame gate), timestamping `brakeEpoch` immediately on debounced activation.
- Even when `skipStartupOnBrake = false`, active braking suppresses startup frames immediately and renders the brake strobe -> solid red sequence without dropping `brakeEpoch`. When `skipStartupOnBrake = true` (default), a debounced brake press finishes startup permanently and transitions directly to braking.
- Startup cancellation **latches**. The first brake press (with `skipStartupOnBrake`), the first indicator signal or a hazard ends the greeting for good; it never resumes. In particular it does not resume during the OFF phase of a blinking indicator, so a cancelled greeting can never flash back on between indicator pulses. Startup also never delays or dims brake output: a brake press at any moment of a 6000 ms greeting shows full brake in the same loop pass, and the brake bytes are identical to brake from idle (regression tests 10g/10h/10j/10k).
- During simultaneous braking and turning/hazards, TwinSignal uses **dual-zone brake priority** on every multi-pixel strip: inner LEDs (`0 .. floor(N/2) - 1`, or the single pixel when `N == 1`) continuously display brake red (strobe -> solid), while outer LEDs (`floor(N/2) .. N - 1`) sweep amber during the indicator ON pulse and return to full-strip brake red during the indicator OFF interval.

| Input | Left strip | Right strip |
|---|---|---|
| No input | Dim running tail light (~14% cap, `TAIL_BRIGHTNESS_LEVEL = 36`) | Dim running tail light (~14% cap, `TAIL_BRIGHTNESS_LEVEL = 36`) |
| Brake | 3 crisp red pulses, then solid 100% red | 3 crisp red pulses, then solid 100% red |
| Left indicator | Sequential amber sweep, then off | Dim tail light (~14% cap) |
| Right indicator | Dim tail light (~14% cap) | Sequential amber sweep, then off |
| Hazards (both switches) | Synchronized sequential amber sweep, then off | Synchronized sequential amber sweep, then off |
| Brake + left | Inner half: brake strobe/solid red continuously; outer half: amber sweep (ON) / red (OFF) | Brake pulses, then solid 100% red |
| Brake + right | Brake pulses, then solid 100% red | Inner half: brake strobe/solid red continuously; outer half: amber sweep (ON) / red (OFF) |
| Brake + hazards | Inner half: brake red continuously; outer half: amber sweep (ON) / red (OFF) | Inner half: brake red continuously; outer half: amber sweep (ON) / red (OFF) |

The amber sweep assumes pixel 0 is mounted at the inner edge and the last pixel at the outer edge. If a strip is installed the other way around, set `reverseSweep: true` in its `StripConfig` — no code changes needed.

## Configuring

All tunables live in the `Configuration` section at the top of `TwinSignal.ino`:

| Knob | Purpose |
|---|---|
| `LEFT_STRIP_CONFIG` / `RIGHT_STRIP_CONFIG` | Per-strip pin, pixel count, `reverseSweep` direction and colour order. The two strips may have different pixel counts. |
| `BRAKE_ACTIVE_LEVEL` / `SWITCH_ACTIVE_LEVEL` | Pin level that counts as active (`LOW` = input pulls to GND, `HIGH` = input fed 3V3); pull-up/pull-down pin modes follow automatically. |
| `INDICATOR_PERIOD_MS` / `INDICATOR_ON_MS` | Flasher cycle length and its ON window. |
| `SWEEP_DURATION_MS` / `INDICATOR_FADE_MS` | Amber sweep travel time and fade-out. |
| `BRAKE_STROBE_MS` / `BRAKE_STROBE_STEP_MS` | Brake strobe length and half-pulse width. |
| `DEBOUNCE_MS` | Non-blocking input debounce window; `0` disables it (Wokwi switches are bounce-free, real hardware is not). |
| `COLOR_RED` / `COLOR_TAIL` / `COLOR_AMBER` / `COLOR_BRAKE_LOW` | Palette — sweep, strobe, tail and startup animation all derive from these. |
| `BRIGHTNESS`, `FRAME_INTERVAL_MS`, `COMET_TAIL_FRACTION` | Output level, frame rate, comet tail length. |

Every numeric default is also overridable at build time with a `-D TWIN_*` flag (used by the test harness; see the guard blocks in the sketch) without editing the file.

These compile-time values are only the factory defaults: the effective runtime configuration can be changed over BLE (see *BLE control & OTA updates* below), persisted in NVS with the save command, and restored to these defaults at any time.

Invalid configurations (a fade longer than the ON window, a sweep that no longer fits inside its ON window, zero-valued divisors that would hard-fault, zero-pixel strips, duplicate pin assignments) are rejected at compile time with `static_assert` messages. If you change a strip's pixel count, also update the matching strip's `pixels` attribute in `diagram.json` for Wokwi.

## Testing

The host-side test suite compiles **the real `TwinSignal.ino`** and security modules (`src/twinsignal_auth_session.h`, `src/twinsignal_ota_policy.h`) against minimal Arduino/NeoPixel shims (`test/host/`) and drives `setup()`/`loop()` on a virtual clock. It covers existing input-priority, startup, diagnostics, authentication, and configuration regressions. A second host suite validates animation packages, playback modes/timing, atomic replacement, transfer chunk behavior, owner authorization policy, memory limits, and safety-output gating. Neither suite exercises the BLE radio or WS2812B electrical timing; those require Wokwi/physical verification.

Run it (Windows, MSVC BuildTools or any g++):

```powershell
powershell -ExecutionPolicy Bypass -File test\run-host-tests.ps1
```

On Linux/macOS with g++, the same checks reduce to:

```bash
g++ -std=c++17 -Wall -I test/host -o /tmp/twinsignal_tests test/host/test_main.cpp && /tmp/twinsignal_tests
```

The runner additionally builds `TWIN_RUN_STARTUP_ANIMATION=false` (boot-straight-to-tail), the `TWINSIGNAL_DEBUG_LIGHTING` diagnostics variant, the 12/14/22/24-pixel boundary variants, the production configuration, and a `TWINSIGNAL_DEBUG_STARTUP_PROBE`/`..._CYCLE` variant for the bench tools, and asserts that deliberately invalid configurations **fail to compile**. A `0` exit code means everything passed. The tests exercise firmware logic, not peripherals: strip timing, RMT output, BLE MTU negotiation, and electrical behavior still need Wokwi/hardware verification.

The startup-effect contract (ID, name, duration, renderer) plus the bench sheet for the 30 startup styles is in [docs/STARTUP-EFFECTS.md](docs/STARTUP-EFFECTS.md).

## Brake safety and regression

This section consolidates the brake subsystem invariants that every firmware change must preserve. Passing builds and host tests are necessary but not sufficient: physical validation on the qualified motorcycle interface remains a separate, pending requirement (see [docs/HARDWARE_VERIFICATION.md](docs/HARDWARE_VERIFICATION.md)).

**Required GPIO and polarity (production).** Brake input is `GPIO3` on the ESP32-C3 Super Mini. The qualified production interface is active HIGH: released = `0 V` (LOW), pressed = `~2.76 V` (HIGH). Production builds compile with `-DTWIN_ENABLE_BRAKE_INPUT=true -DTWIN_BRAKE_ACTIVE_LEVEL=HIGH`, which configures `INPUT_PULLDOWN` so an unconditioned or disconnected line reads inactive. Two `static_assert` checks in `src/twinsignal_config.h` refuse to compile a `-DTWIN_PRODUCTION_BUILD=1` image without brake input enabled or with inverted polarity, and `tools/build_production.ps1` verifies the `TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH` binary marker after linking. Active-LOW bench variants remain available for non-production builds only.

**Input-conditioning assumption.** The firmware treats GPIO3 as a conditioned 0-3.3 V logic signal. It cannot protect the pin from raw 12 V. The conditioner (optocoupler or precision divider + Schottky clamp + TVS + RC filter, per [docs/HARDWARE_VERIFICATION.md](docs/HARDWARE_VERIFICATION.md)) is a hardware qualification requirement; no software configuration makes a 12 V motorcycle signal safe for the GPIO.

**State handling.** `loop()` samples all three inputs on every iteration, independent of the 16 ms render gate, through a bounded symmetric leaky-integrator debouncer (`src/twinsignal_inputs.h`, `TWIN_DEBOUNCE_MS = 30`, wrap-safe, non-blocking). Debounced activation timestamps `brakeEpoch` immediately, and raw-vs-debounced divergence is reported in `BRAKE_DIAG` serial output and in the live-state diagnostic flags. Brake sampling disabled (`TWIN_ENABLE_BRAKE_INPUT=false`) never reports an active brake and never fabricates a pin level on the wire.

**Output priority.** Safety priority is: brake > indicators/hazard > hardware preview > startup animation > custom animations. Decorative rendering (startup, preview, custom animation frames) is gated by `TwinSignalAnimation::canRenderDecorative(brake, left, right, startup, preview)`, which permits decoration only when every safety input is inactive; the main loop and the BLE animation commit paths all route through this gate, so an uploaded or looping animation can never overwrite a brake or indicator frame. Among decorative modes, an active hardware-preview session renders in place of the startup animation (preview commands are owner-gated and preview ends on any safety input), and custom animation frames render only after startup completes with no preview active. Overlapping brake and indicator output uses dual-zone rendering: the inner half of each strip holds brake red continuously while the outer half sweeps amber.

**Pass condition.** The canonical truth rule is `twinsignalIsPassActive(left, right, brake) = left && right && brake` (`src/twinsignal_ble_protocol.h`), mirrored on Android by `TwinSignalPreviewRenderer.isPassActive`. The pass lamp renders through hardware-preview scenario `8` and the `passEffect`/`passColor` configuration; brake+left+right simultaneously renders the dual-zone brake output.

**Regression coverage.** `test/run-host-tests.ps1` compiles the real sketch and enforces the brake scenario matrix: brake activation/release (`sc_brake`), brake + left/right/hazard (`sc_brake_left`, `sc_brake_right`, `sc_brake_hazard`), rapid and simultaneous transitions (`sc_rapid_transitions`, `sc_simultaneous_changes`), startup interaction (`sc_startup_interrupt`, `sc_brake_during_startup_noskip`), EMI chatter recovery and boot-active diagnostics (`sc_brake_chatter_and_boot_diag`), disabled-input safety (`sc_brake_input_disabled`), byte-level BLE telemetry and polarity parity (`sc_brake_ble_telemetry_and_polarity_regression`), and brake/indicator preemption of custom animations across all playback phases (`sc_custom_animation_safety_and_lifecycle`). Compile-fail cases assert that production builds reject brake-disabled and inverted-polarity configurations. Any change that alters input pins, polarity, debouncing, or the `canRenderDecorative` gate must extend this matrix.

**Hardware validation status.** NOT PERFORMED on motorcycle hardware. Bench-only verification procedures are in [docs/HARDWARE_VERIFICATION.md](docs/HARDWARE_VERIFICATION.md); vehicle integration and the 12 V conditioner qualification are deferred to a later OTA update qualification.

## Hardware verification

Use the staged, bench-only procedure in [docs/HARDWARE_VERIFICATION.md](docs/HARDWARE_VERIFICATION.md). It keeps chip identification, safe GPIO checks, and a short WS2812B strip test as separate stages. No stage connects TwinSignal to a motorcycle; motorcycle 12 V signals must never be connected directly to ESP32 GPIO.

## Load into Wokwi

### Wokwi for VS Code

1. Open this folder in VS Code and install the ESP32 Arduino core and `Adafruit NeoPixel` library.
2. Compile the sketch for the ESP32-C3 using Arduino CLI (enable `-DTWIN_ENABLE_BRAKE_INPUT=true` so the Wokwi `BRAKE` button on `GPIO3` is sampled):
   `arduino-cli compile --fqbn esp32:esp32:esp32c3 --build-property "compiler.cpp.extra_flags=-DTWIN_ENABLE_BRAKE_INPUT=true" --output-dir build .`
3. Start the simulator with **Wokwi: Start Simulator**. The `wokwi.toml` file points to the generated firmware and ELF files.

### Wokwi web editor

1. Create a new ESP32-C3 project in Wokwi (or open any project using the *Aitewin Robot ESP32-C3 SuperMini* board part).
2. Replace the generated `sketch.ino` with this folder's `TwinSignal.ino`.
3. Replace `diagram.json` with this folder's `diagram.json`.
4. Add `libraries.txt` containing `Adafruit NeoPixel` and `NimBLE-Arduino`.
5. Start the simulation and test the combinations above.

The Wokwi board is the official *Aitewin Robot ESP32-C3 SuperMini* part. It models the same GPIO map as the physical target; it does not model the BOOT/RESET buttons or USB-CDC serial behaviour of a physical board.

## Build and flash (ESP32-C3 hardware)

### Arduino IDE setup and dependencies

Install **esp32 by Espressif Systems** from Boards Manager. Select **ESP32C3 Dev Module** (`esp32:esp32:esp32c3`), set **CPU Frequency** to `160MHz`, and enable **USB CDC On Boot** to use the Super Mini's USB connection for the Serial Monitor. The tested target uses a 4 MB flash setting; confirm the physical flash size with the identification sketch before using the production partition table.

Install **Adafruit NeoPixel** and **NimBLE-Arduino** from Library Manager. Both names are declared in `libraries.txt`; Arduino IDE does not install them automatically from that file. Adafruit NeoPixel is used for the WS2812B strips. NimBLE-Arduino is required by the main firmware's BLE/OTA layer. The build in this repository was checked with Arduino-ESP32 3.3.12, Adafruit NeoPixel 1.12.3, and NimBLE-Arduino 2.3.8.

Arduino CLI:

```bash
# build (OTA needs the dual-slot partition table from partitions.csv)
arduino-cli compile --fqbn "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M,PartitionScheme=custom" --output-dir build .

# flash (adjust the port; on Windows e.g. COM7)
arduino-cli upload -p COM7 --fqbn "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M,PartitionScheme=custom" --input-dir build

# serial monitor
arduino-cli monitor -p COM7 -c baudrate=115200
```

In the Arduino IDE select the *ESP32C3 Dev Module* board and the **Custom** partition scheme for the main firmware; the repository `partitions.csv` provides two 1.25 MiB OTA slots plus NVS. The default 4 MB layouts do not match this OTA table. The verification sketches use the ordinary board partition setting and do not need the OTA table.

Serial output notes:

- The `esp32:esp32:esp32c3` default has **USB CDC On Boot disabled**, so `Serial` goes to UART0 on GPIO21 (TX) / GPIO20 (RX) — that is what the Wokwi simulation wires to its serial monitor.
- To read `Serial` over the same USB-C cable used for flashing on the physical board, enable **USB CDC On Boot: Enabled** (CLI: `--fqbn "esp32:esp32:esp32c3:CDCOnBoot=cdc"`). The firmware code is identical either way.
- If uploads fail, enter the bootloader manually: hold **BOOT** (GPIO9), tap **RESET**, release **BOOT**, then upload.

## BLE control & OTA updates

The firmware runs a BLE GATT server (NimBLE-Arduino, protocol v3.7, firmware `1.6.2`) alongside the lighting engine. **Autonomous tail, brake, and indicator lighting operates completely independently of Bluetooth and phone authentication** — if no phone is paired or BLE is disconnected, all lighting works identically. Owner-uploaded TSAN animations may run in RAM or persist in the controller's custom-animation library; they do not stream frames from Android.

Advertised device name: **TwinSignal**.

### Ownership, 6-digit Owner PIN & zero-button recovery

No onboard physical buttons are used for ownership setup, adding devices, or owner recovery (`GPIO9`/`BOOT` remains solely the ESP32-C3 ROM bootloader pin for flashing).

1. **First-time Owner Claim (direct BLE, zero-button):** On an unclaimed controller (`OWNER_CLAIMED = 0`), the first phone initiates ownership enrollment directly over BLE using ephemeral `ECDH P-256` key exchange (`TS_AUTH_OP_CLAIM_OWNER`). The owner creates and confirms a 6-digit Owner PIN (`000000`–`999999`), while PulseShift generates a 128-bit high-entropy Recovery Key (`16` bytes), displays it **once** for offline backup, and sends both wrapped over the ECDH session. The controller atomically stores only a salted `PBKDF2-HMAC-SHA256` (4096 iterations) PIN verifier, a salted SHA-256 Recovery Key verifier (`NVS "tsauth"`), and slot 0 with `role = TS_ROLE_OWNER` + a 256-bit per-device token. Simultaneous competing claims from a second BLE client are rejected cleanly (`TS_AUTH_ALREADY_CLAIMED` / `CLAIM_IN_PROGRESS`).
2. **Owner vs paired-device sessions & automatic restore:** Every phone stores its own `clientId + role + deviceKey` inside Android Keystore AES-GCM and silently authenticates on reconnect or after OTA/power cycles via `TS_AUTH_OP_TOKEN_AUTH` without re-entering a PIN. Slot 0 holds the single `OWNER` role; ordinary paired phones receive `DEVICE` role (`TS_ROLE_DEVICE`) with distinct revocable 256-bit keys and never receive the owner's credential. Plaintext PINs, Recovery Keys, device tokens, and session MAC keys are never logged or persisted in plaintext.
3. **Additional device authorization:** Only an authenticated `OWNER` session can open the temporary 60-second Add-Device window (`TS_OP_SET_ENROLLMENT_WIN`, `0x30`). Once opened, a second phone verifies the 6-digit Owner PIN (`TS_AUTH_OP_PIN_PAIR`), receives its own `TS_ROLE_DEVICE` credential, and closes the window automatically. Unauthenticated or closed enrollment attempts are rejected (`TS_AUTH_PAIRING_CLOSED`).
4. **Owner management:** Authenticated `OWNER` sessions can change the Owner PIN (`TS_AUTH_OP_CHANGE_PIN`), list paired phones (`…001d`, showing owner and current-session flags), rename devices (`0x33`), revoke any secondary device (`0x31`), or revoke all secondary devices at once (`0x32`). Secondary `DEVICE` sessions can read status/config and manage lighting/OTA settings but receive `TS_STATUS_UNAUTHORIZED` / `TS_AUTH_OWNER_REQUIRED` on owner-only actions. Failed PIN or Recovery Key attempts share NVS-persisted exponential cooldowns (`15s, 30s, 60s, 120s, 240s, 300s cap` after 3 free attempts), while already-paired phones can still restore sessions via token auth.
5. **Owner recovery without physical buttons (and service recovery fallback):** If the Owner PIN is forgotten or the owner switches phones, the owner authenticates directly over BLE (`TS_AUTH_OP_RECOVER_OWNER`) using `ECDH P-256` plus a proof derived from the 128-bit Recovery Key, atomically rotating the Owner PIN, Recovery Key verifier, and slot 0 Owner token while invalidating **all** previous owner and paired-device credentials. An unauthenticated nearby BLE client without the Recovery Key cannot claim ownership or reset the controller. If **both** the Owner PIN and the 128-bit Recovery Key are lost, there is intentionally no insecure BLE factory reset — run the physical wired USB service command while BLE is disconnected (`TSAUTH SERVICE_RESET CONFIRM` or `python tools/provision_pin.py --port COM7 --service-reset --confirm`) or re-flash erasing NVS (`esptool erase_flash`).

### GATT layout

Service UUID: `fe13d210-3d4f-4b9d-a21c-92782ecb4000` (characteristic UUIDs share the prefix, suffixes `0011`–`0021`).

| Characteristic | Suffix | Properties | Content |
|---|---|---|---|
| Live state | `…0011` | read, notify | 20 bytes @ 10 Hz: brake/left/right/hazard flags, indicator pulse phase, startup state, active brightness, sequence, uptime, per-strip pixel counts, indicator timing, config revision, raw vs debounced brake diagnostics (`diagInputFlags`) |
| Diagnostics | `…0012` | read, notify | 20 bytes: reset reason, brake/left/right edge counters, NVS save/error counts, active OTA slot and state flags |
| Config command | `…0015` | write | Protocol v3 authenticated + 16-byte HMAC-SHA256 command frames (or Normal-mode open basic config frames) |
| Config result | `…0016` | read, notify | 20-byte command status/ack (version `3`) |
| Config snapshot | `…0017` | read | 28 bytes: full effective runtime configuration |
| Capabilities | `…0018` | read | 20 bytes (version `3`): hardware family, feature mask (`TS_FEATURE_MASK_V3_7`), revision, firmware version `1.6.2`, OTA flags, max pixels, `securityFlags` (`AUTH_REQUIRED`, `OWNER_CLAIMED`, `ENROLLMENT_OPEN`, `LOCKED_OUT`, `HAS_PAIRED_DEVICES`, `RECOVERY_SET`, `OTA_OWNER_ONLY`, `OPTIONAL_AUTH`), `pairedDeviceCount`, `maxPairedDevices` |
| Device identity | `…0019` | read | 16 bytes: schema, product id (`0x0002` = TwinSignal), hardware family (`0x02` = ESP32-C3), protocol `3.7`, firmware `1.6.2` |
| Auth challenge | `…001a` | read | 127 bytes: flags, lockout status, `deviceId[6]`, `serverNonce[16]`, `pinSalt[16]`, `recoverySalt[16]`, ephemeral P-256 `serverPub[65]` |
| Auth proof | `…001b` | write | `TOKEN_AUTH` (69B), `CLAIM_OWNER` (181B), `PIN_PAIR` (159B), `CHANGE_PIN` (126B), or `RECOVER_OWNER` (213B) request frames |
| Auth status | `…001c` | read, notify | 76 bytes: handshake status, `sessionRole`, throttle counters, and wrapped `deviceKey` confirmation |
| Authorized devices | `…001d` | read | Authenticated-only list of up to 8 paired devices (`clientId`, flags `isCurrentSession`/`isOwner`, label; 42B per record after 4B header) |
| Lighting ext | `…001e` | read | 32 bytes: animation speed %, indicator/brake/startup/pass effect styles, and custom RGB colors |
| Preview state | `…001f` | read, notify | 12 bytes: hardware preview state, active scenario, end reason, elapsed time, and brake-input safety flags |
| Animation capabilities | `…0020` | read | 20 bytes: engine/package versions, supported operations and playback modes, and firmware memory/timing/hardware limits |
| Animation state | `…0021` | read, notify | 20 bytes: playback/transfer state, sequence/instruction IDs, elapsed time, and last error |

### Command protocol

Protocol v3.7 command frames (all little-endian): `version=3(1) · opcode(1) · counter(4) · payloadLen(2, <=219) · flags(1) · payload · hmacTag(16)`. In Protected mode, commands require an active authenticated session, monotonic `counter`, and valid truncated HMAC-SHA256 under the connection's `sessionMacKey`. In Normal mode, basic lighting/config/preview commands are accepted without a PIN session, while security management, OTA, device restart, and animation changes remain gated.

Opcodes: `0x10`–`0x16` lighting config · `0x20` save config to NVS · `0x21` restore defaults · `0x30`–`0x34` owner/device management · `0x40` hardware preview · `0x51` restart device · `0x60`–`0x64` OTA begin/data/end/abort/confirm · `0x70` begin animation upload · `0x71` numbered animation chunk · `0x72` validate and atomically replace sequence · `0x73` start sequence · `0x74` stop · `0x75` playback status. Animation mutations require an authenticated Owner session in either auth mode; v3.4 and older firmware remains compatible with its existing commands.

Every command is answered on the result characteristic. Values are validated before being applied (brightness clamped to 0–255, timing invariants such as "sweep + fade must fit inside the indicator ON window" enforced) and malformed frames are rejected with a status code — the device never applies a partially valid command.

Settings changed over BLE take effect immediately and, after a `0x20` save, persist in NVS across reboots; they override the compile-time defaults from the Configuration section until defaults are restored (`0x21`).

### Autonomous animation sequences

PulseShift compiles and owns the preset catalog; the ESP32 receives and validates one complete binary package, then plays it locally without continuous BLE frame streaming. Package v1 supports set color/brightness, channel on/off, directional sweep, progressive/reverse fill, pulse, fade, hold, wait, reset, bounded repeat, and end, with ONCE and LOOP modes. Upload and playback-changing commands (`0x70`–`0x74`) require an authenticated Owner session. Playback pauses during brake, left/right indicator, hazard, startup, or hardware preview output and resumes afterward; those existing physical-signal renderers remain authoritative.

The package format, exact opcode parameters, CRC, versioned capability/state packets, transfer acknowledgements, MTU-aware chunk sizing, memory limits, and complete ONCE/LOOP byte examples are specified in [docs/BLE-PROTOCOL-V3.3.md](docs/BLE-PROTOCOL-V3.3.md#6-autonomous-animation-engine-v2-protocol-v35). Android must discover `ANIMATION_CAPABILITIES` and verify `TS_FEATURE_AUTONOMOUS_ANIMATION` before sending anything. It must use the negotiated ATT MTU to choose chunk data size (`<= min(213, MTU - 34)`), send numbered chunks, handle duplicate/out-of-order acknowledgements, COMMIT only after all chunks are present, then START by the committed sequence ID. Transfer staging expires after 30 seconds or is discarded on disconnect; loaded sequences are not persisted across reboot.

Protocol v3.7 additionally adds a persistent animation library in controller flash (16 slots, opcodes `0x76`-`0x81`, specified in [section 8](docs/BLE-PROTOCOL-V3.3.md#8-permanent-custom-animation-library-protocol-v37) of the protocol reference): an uploaded sequence can be committed to flash with an explicit save and readback verification and then survives reboots and power loss. The PulseShift companion keeps a phone-side backup of every animation it saves to the flash library, keyed by a stable 16-byte animation ID, so the phone backup survives controller-side deletion and controller replacement. PulseShift offers one-tap restore for phone-backup-only entries: Restore to Controller restages the exact stored package bytes in controller RAM, saves them to flash under the same stable ID, and reports restored only after the controller confirms the flash save (including its readback-verified flag) and the flash readback/CRC verification; a failed or unconfirmed stage is surfaced as an error, never as restored. A restore also starts the restored animation immediately: it plays, loops, and is set to play after controller reboot. Restoring requires an authenticated Owner session and a custom-animation-library-capable controller.

Protocol v3.8 (firmware 1.7.0) is additive: the `startupEffect` byte keeps its offset but accepts `0..29`, and `TS_FEATURE_STARTUP_EFFECTS_30` (`0x00040000`) advertises the new range. **Release note - startup durations changed:** effect IDs `3..9` used to be clamped to the 1550 ms startup window and now play their own duration (up to 6000 ms), and IDs `10..29` are new. IDs `0..2` are unchanged, a brake press at any moment still shows full brake in the same loop pass, and an older app that only knows `0..9` keeps working because those IDs keep their meaning and frames. Full table in [docs/STARTUP-EFFECTS.md](docs/STARTUP-EFFECTS.md).

### OTA updates (TSOT format)

Updates stream over the same service: `0x60` begin (total size) → `0x61` data chunks → `0x62` end → reboot → `0x64` confirm. `0x63` aborts a transfer in progress.

Packages use the **TSOT** container: ESP32 application image + 76-byte trailer (`"TSOT"` magic · format version 1 · flags byte · CRC32 of the image · signature length · ECDSA-P-256/SHA-256 signature, raw `r||s`). The device validates the package independently of the client: as the first data chunks arrive it checks the ESP image header magic (`0xE9`) and the chip id in the image header (must be ESP32-C3) before continuing flash writes; at `0x62` end it checks the trailer magic, the CRC32, and the trailer's declared signature mode against the public key compiled into the firmware (`TWINSIGNAL_OTA_PUBLIC_KEY` in `src/twinsignal_ble_protocol.h`), and `esp_ota_end()` re-verifies the complete image before the boot slot is switched.

Production firmware requires ECDSA-P-256 signed packages (`flags = 0x00`, `sigLen = 64`) and **rejects unsigned OTA packages (`flags = 0x01`) unless compiled with `-DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1`** (disabled by default in production). The trailer flags byte declares the mode explicitly (never inferred from payload bytes): flags `0x00` means signed (`sigLen 64`, ECDSA verified against the pinned key), while flags `0x01` means unsigned (`sigLen 0`, all 64 signature bytes zero, no ECDSA; accepted only in `-DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1` dev/bench builds). Even when unsigned OTA is enabled at compile time, unsigned packages still pass every integrity and structure check: CRC32 over the image, image header, chip target, and the full `esp_ota_end()` verification before the boot slot switches. Any other flag combination, a stray nonzero signature byte in an unsigned package, or a missing signature on a declared-signed package is rejected (`0x09` checksum status), so a missing signature is never treated as a valid one. `tools/sign_firmware.py sign --unsigned` builds unsigned packages for such dev/bench builds. OTA eligibility is deliberately independent of the vehicle's electrical state: TwinSignal has no CAN interface, and no input (brake, indicator, hazard) or animation state ever gates an update. A new transfer is refused only while an unconfirmed *pending-verify* image is running, so the rollback slot is never overwritten before the client confirmed the previous update. The signature key is fully independent of the PulseShift trust root, so a PulseShift package is rejected at the chip-id/trailer checks.

OTA requires the dual-slot partition table (see *Build and flash* above). After the update reboots into the new slot, the image is in the bootloader's *pending-verify* state: the client must send `0x64` confirm (the PulseShift Android app does this automatically on the next connection) to mark it valid. Until then a reset rolls back to the previous slot.

## Physical integration requirements

TwinSignal is a **read-only add-on**. The motorcycle's original brake and indicator lights must continue to operate completely independently; TwinSignal only senses the existing signal circuits and must never feed current back into them.

- **Never connect a motorcycle 12 V signal directly to an ESP32 GPIO.** The ESP32-C3 is a 3.3 V device; 12 V destroys it instantly. Sense each signal through proper conditioning — e.g. an optocoupler, or a resistive divider with a clamping diode and series resistor — with a common ground reference and high input impedance so the original circuit is unloaded.
- Power the strips from a clean regulated 5 V rail with adequate current (a 20-pixel WS2812B strip can draw up to ~1.2 A at full white) fused appropriately; do not power them from the board's 3V3 pin.
- WS2812B datasheet VIH is ~3.5 V at 5 V supply, so 3.3 V data is out of spec (usually works, but marginal). Prefer a level shifter such as 74AHCT125, or the "sacrificial pixel" trick, on each strip's data line.
- Use automotive-grade practice for the install: fusing, strain relief, sealed connectors, and grounding to the bike's chassis/ground reference.

## Current limitations and hardware uncertainties

- This simulation validates the LED logic and input combinations only. It does **not** model a motorcycle's 12 V electrical system, voltage spikes, load-dump events, grounding faults, waterproofing, or legal lighting requirements.
- Wokwi compiles the exact firmware, but its peripheral models are idealized: WS2812B timing, RMT behaviour, LED brightness at real currents, and electrical noise are not faithfully represented. Do not claim physical compatibility from a passing simulation alone — verify on the real board.
- The physical GPIO map (GPIO0/1/3/4/5) is derived from published Super Mini documentation (sudo.is, espboards.dev, the Wokwi board definition) and is deliberately restricted to pins present on all known revisions; the exact board revision in hand has not been electrically verified yet. Confirm your board's silkscreen before wiring.
- Wokwi's ESP32-C3 Super Mini part does not model the BOOT/RESET buttons or USB CDC; serial output in the simulation always appears via the wired `TX`/`RX` pins.
- Internal pull resistors (~45 kΩ) are fine for bench switches but too weak for an automotive harness; the physical build should use proper conditioning circuits (see above) rather than relying on the internal pulls.
- The `loop()` frame gate idles without sleeping between 16 ms frames; fine on the ESP32 RTOS, but a future power-optimization pass (light sleep) is worthwhile for battery-powered installs.

## Future compatibility

The BLE/OTA integration was layered on without restructuring the lighting engine, exactly as this section anticipated:

- **Input → animation engine → output** remains a clean pipeline; BLE runtime configuration feeds the same `StripConfig`/palette/timing values the compile-time defaults initialise.
- Standalone behaviour is fully preserved: no BLE connection is required for any lighting feature, and the device behaves identically with BLE disabled.
- Product identity, capabilities and protocol version are exposed over GATT so future clients can gate features by protocol level.
- OTA uses an independent trust root and container format (TSOT) so the TwinSignal ecosystem evolves independently of PulseShift.

Remaining for future stages: the Android-side experience ships in the PulseShift app repository; multi-page GATT or Wi-Fi based diagnostics could extend the current protocol without breaking it (protocol version byte in identity/live frames guards this).

## License

TwinSignal is open source under a per-content license structure — see [LICENSES.md](LICENSES.md):

- Firmware & software: [Apache-2.0](LICENSE)
- Hardware designs: CERN-OHL-S-2.0 (for future design files)
- Documentation (including this file and the wiring diagram): CC BY 4.0

Copyright (c) 2026 Aritra Saha. The Adafruit NeoPixel library remains under its own LGPL-3.0 license.


## Panigale V4-inspired animation package (introduced in v1.6.5)

A Panigale V4-inspired TSAN package ships at
`examples/panigale_v4/twinsignal_panigale_package.h`. It uses the existing
custom-animation upload and persistent library selection protocol (BLE protocol
3.7); it does not replace startup, brake, indicator, hazard, pass, authentication,
or OTA behavior and introduces no new BLE opcode.

Upload the package through the PulseShift/TwinSignal owner-authenticated custom
animation flow, save it to a library slot, then select that slot for playback.
The sequence is a looping decorative animation; brake and indicator safety
rendering retains priority. The host regression runner now also decodes this
bundled package with the firmware's `SequenceEngine`.

Firmware source version is 1.7.1. A signed production OTA binary is not part of
this source branch yet: it must be built with the repository production build
process and signed using the authorized release key. Physical ESP32-C3, BLE,
LED timing, and motorcycle validation remain required before release.
