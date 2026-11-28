# TwinSignal

A standalone dual-strip brake + turn indicator ESP32 Wokwi simulation. It is independent of PulseShift.

## Components in the simulation

- ESP32 DevKit C V4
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

Invalid timing combinations (a fade longer than the ON window, a sweep that no longer fits inside its ON window, zero-valued divisors that would hard-fault) are rejected at compile time with `static_assert` messages. If you change a strip's pixel count, also update the matching strip's `pixels` attribute in `diagram.json` for Wokwi.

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

## Load into Wokwi

### Wokwi for VS Code

1. Open this folder in VS Code and install the ESP32 Arduino core and `Adafruit NeoPixel` library.
2. Compile the sketch for the ESP32 DevKit using Arduino CLI:
   `arduino-cli compile --fqbn esp32:esp32:esp32 --output-dir build .`
3. Start the simulator with **Wokwi: Start Simulator**. The `wokwi.toml` file points to the generated firmware and ELF files.

### Wokwi web editor

1. Create a new **ESP32** project in Wokwi.
2. Replace the generated `sketch.ino` with this folder's `TwinSignal.ino`.
3. Replace `diagram.json` with this folder's `diagram.json`.
4. Add `libraries.txt` containing `Adafruit NeoPixel`.
5. Start the simulation and test the combinations above.

## Scope and physical-build warning

This simulation validates the LED logic and input combinations only. It does **not** model a motorcycle's 12 V electrical system, voltage spikes, load-dump events, grounding faults, waterproofing, or legal lighting requirements. Do not connect an ESP32 GPIO directly to a motorcycle's 12 V brake or indicator wire. A real build needs automotive-rated power conditioning and protected input interfaces, and the original brake/indicator lights must remain fully functional.

## Copyright

Copyright (c) 2026 Aritra Saha. All rights reserved.
