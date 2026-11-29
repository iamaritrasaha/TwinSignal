# TwinSignal

A standalone dual-strip brake + turn-indicator firmware and Wokwi simulation for the **ESP32-C3**. It is independent of PulseShift.

TwinSignal is intended to *read* a motorcycle's original brake and indicator signal circuits and drive two independent WS2812B strips: amber sequential indicators and a red brake strobe / 50% tail light. The original lighting keeps working untouched — TwinSignal only senses, and never drives anything back into the bike's circuits.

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
| Brake input | **GPIO3** | input | HIGH, internal pull-up, active LOW | No reset-time role; idles at its inactive level (brake released) even unpowered-switch. |
| Left indicator input | **GPIO0** | input | LOW, internal pull-down, active HIGH | Has **no strapping role on ESP32-C3** (unlike classic ESP32), so idling LOW at reset cannot affect boot. |
| Right indicator input | **GPIO1** | input | LOW, internal pull-down, active HIGH | As GPIO0. |

Reserved pins — do not use:

| GPIO | Reason |
|---|---|
| GPIO2 | Strapping pin: must be HIGH at reset for SPI-flash boot. An active-HIGH indicator input idling LOW here could put the board into a bad boot mode. |
| GPIO8 | Strapping pin; drives the onboard blue LED on Super Minis. |
| GPIO9 | Strapping pin; wired to the BOOT button (internal pull-up). |
| GPIO6, GPIO7 | Broken out on some revisions but constrained (wired JTAG / flash-adjacent); treated as reserved. |
| GPIO20, GPIO21 | UART0 (`TX`=GPIO21, `RX`=GPIO20) — the serial console and the Wokwi serial monitor. |
| GPIO10 | Free and safe; deliberately left as spare for expansion (status LED, buzzer, future inputs). |
| GPIO18/19 | Native USB pads (USB-C connector, not on the header) — flashing and USB-Serial-JTAG. |

All pins are **3.3 V logic**. Never wire motorcycle 12 V signals directly to any GPIO — see *Physical integration requirements*. Pin assignments are centralized in the `Pins` namespace at the top of `TwinSignal.ino` so another ESP32-C3 board variant can be supported by remapping that one block; a compile-time check rejects duplicate pin assignments.

## Components in the simulation

- ESP32-C3 Super Mini (Wokwi board part, FQBN `esp32:esp32:esp32c3`)
- Two WS2812-compatible LED strips, 20 pixels each
- One momentary BRAKE pushbutton
- One latched LEFT indicator slide switch
- One latched RIGHT indicator slide switch

## Controls & Key Mapping

- Hold the red **BRAKE** button (or press **`B`**) to activate the brake input.
- Move **LEFT INDICATOR** switch to the right to turn the left signal on.
- Move **RIGHT INDICATOR** switch to the right to turn the right signal on.
- Turn both indicator switches on for hazard mode.

The slide switches represent the motorcycle's indicator selector. The sketch generates a simulated 500 ms ON / 500 ms OFF flasher cycle so the full animation and brake/indicator overlap can be tested.

## Circuit Diagram & Key Mapping

![TwinSignal Wiring Diagram](wiring-diagram.svg?raw=true)

## Expected behaviour

On power-up, both strips run a 4-stage startup animation: an outward red comet (`0 → 19`), an inward bounce (`19 → 0`), a smooth outward fill to `100%` red, and a smooth settle down to `50%` red. Hold **BRAKE** during the animation to skip straight to the tail light, or set `RUN_STARTUP_ANIMATION = false` in the sketch to boot directly to the tail light.

The startup animation is a **non-blocking state machine**: input monitoring, debouncing and animation advance together from `loop()`, and a brake press aborts the animation on the next animation frame.

| Input | Left strip | Right strip |
|---|---|---|
| No input | 50% red (always-on tail light) | 50% red (always-on tail light) |
| Brake | 3 crisp red pulses, then solid 100% red | 3 crisp red pulses, then solid 100% red |
| Left indicator | Sequential amber sweep, then off | 50% red |
| Right indicator | 50% red | Sequential amber sweep, then off |
| Hazards (both switches) | Synchronized sequential amber sweep, then off | Synchronized sequential amber sweep, then off |
| Brake + left | Amber sweep during indicator ON; brake red during OFF | Brake pulses, then solid 100% red |
| Brake + right | Brake pulses, then solid 100% red | Amber sweep during indicator ON; brake red during OFF |
| Brake + hazards | Both amber during indicator ON; brake red during OFF | Both amber during indicator ON; brake red during OFF |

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

Invalid configurations (a fade longer than the ON window, a sweep that no longer fits inside its ON window, zero-valued divisors that would hard-fault, zero-pixel strips, duplicate pin assignments) are rejected at compile time with `static_assert` messages. If you change a strip's pixel count, also update the matching strip's `pixels` attribute in `diagram.json` for Wokwi.

## Testing

The host-side test suite compiles **the real `TwinSignal.ino`** against minimal Arduino/NeoPixel shims (`test/host/`) and drives `setup()`/`loop()` on a virtual clock. It covers brake activation/release, both indicators, hazards, all brake+indicator priority combinations, rapid input transitions, simultaneous input changes, startup completion/interruption, invalid configuration values (compile-time) and LED count boundaries (1, 7/33 and 60-pixel variants).

Run it (Windows, MSVC BuildTools or any g++):

```powershell
powershell -ExecutionPolicy Bypass -File test\run-host-tests.ps1
```

On Linux/macOS with g++, the same checks reduce to:

```bash
g++ -std=c++17 -Wall -I test/host -o /tmp/twinsignal_tests test/host/test_main.cpp && /tmp/twinsignal_tests
```

The runner additionally builds `TWIN_RUN_STARTUP_ANIMATION=false` (boot-straight-to-tail) and asserts that nine deliberately invalid configurations **fail to compile**. A `0` exit code means everything passed. The tests exercise the logic, not the peripherals: strip timing, RMT output and electrical behaviour still need the Wokwi simulation and a real board.

## Load into Wokwi

### Wokwi for VS Code

1. Open this folder in VS Code and install the ESP32 Arduino core and `Adafruit NeoPixel` library.
2. Compile the sketch for the ESP32-C3 using Arduino CLI:
   `arduino-cli compile --fqbn esp32:esp32:esp32c3 --output-dir build .`
3. Start the simulator with **Wokwi: Start Simulator**. The `wokwi.toml` file points to the generated firmware and ELF files.

### Wokwi web editor

1. Create a new ESP32-C3 project in Wokwi (or open any project using the *Aitewin Robot ESP32-C3 SuperMini* board part).
2. Replace the generated `sketch.ino` with this folder's `TwinSignal.ino`.
3. Replace `diagram.json` with this folder's `diagram.json`.
4. Add `libraries.txt` containing `Adafruit NeoPixel`.
5. Start the simulation and test the combinations above.

The Wokwi board is the official *Aitewin Robot ESP32-C3 SuperMini* part. It models the same GPIO map as the physical target; it does not model the BOOT/RESET buttons or USB-CDC serial behaviour of a physical board.

## Build and flash (ESP32-C3 hardware)

Arduino CLI:

```bash
# build
arduino-cli compile --fqbn esp32:esp32:esp32c3 --output-dir build .

# flash (adjust the port; on Windows e.g. COM7)
arduino-cli upload -p /dev/ttyACM0 --fqbn esp32:esp32:esp32c3 .

# serial monitor
arduino-cli monitor -p /dev/ttyACM0 -c baudrate=115200
```

In the Arduino IDE select the *ESP32C3 Dev Module* board and default options; the sketch needs no board-specific settings.

Serial output notes:

- The `esp32:esp32:esp32c3` default has **USB CDC On Boot disabled**, so `Serial` goes to UART0 on GPIO21 (TX) / GPIO20 (RX) — that is what the Wokwi simulation wires to its serial monitor.
- To read `Serial` over the same USB-C cable used for flashing on the physical board, enable **USB CDC On Boot: Enabled** (CLI: `--fqbn "esp32:esp32:esp32c3:CDCOnBoot=cdc"`). The firmware code is identical either way.
- If uploads fail, enter the bootloader manually: hold **BOOT** (GPIO9), tap **RESET**, release **BOOT**, then upload.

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

The firmware is structured so the planned ecosystem can be added without touching the lighting engine:

- **Input → animation engine → output** is already a clean pipeline with debounced logical inputs and per-strip renderers, so BLE configuration, presets and animation customization can layer on top as a settings source feeding `StripConfig`/palette/timing values.
- Numeric configuration is centralized and compile-time-checked; runtime (persistent) configuration can shadow the same values later (NVS-backed).
- No wireless, Android or internet dependency exists today — the firmware is fully functional standalone, and BLE/Wi-Fi/OTA can be introduced without restructuring.

Not implemented in this stage (by design): the Android app, the BLE protocol, persistent configuration storage, firmware diagnostics beyond the serial state log, and OTA updates.

## License

TwinSignal is open source under a per-content license structure — see [LICENSES.md](LICENSES.md):

- Firmware & software: [Apache-2.0](LICENSE)
- Hardware designs: CERN-OHL-S-2.0 (for future design files)
- Documentation (including this file and the wiring diagram): CC BY 4.0

Copyright (c) 2026 Aritra Saha. The Adafruit NeoPixel library remains under its own LGPL-3.0 license.
