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

![TwinSignal Wiring Diagram](wiring-diagram.svg)

```mermaid
flowchart LR
    subgraph Inputs ["Inputs & Key Mapping"]
        BTN["BRAKE Pushbutton<br/>Key: B (Active LOW)"]
        LSW["LEFT Slide Switch<br/>Left=GND (OFF) | Right=3V3 (ON)"]
        RSW["RIGHT Slide Switch<br/>Left=GND (OFF) | Right=3V3 (ON)"]
    end

    subgraph ESP ["ESP32 DevKit C V4"]
        G25["GPIO 25 (INPUT_PULLUP)"]
        G26["GPIO 26 (INPUT_PULLDOWN)"]
        G27["GPIO 27 (INPUT_PULLDOWN)"]
        G18["GPIO 18 (TX Data)"]
        G19["GPIO 19 (TX Data)"]
        PWR["5V / 3V3 / GND"]
    end

    subgraph Outputs ["LED Strips (20 WS2812 Pixels Each)"]
        LS["Left Strip (DIN)<br/>VDD=5V, VSS=GND"]
        RS["Right Strip (DIN)<br/>VDD=5V, VSS=GND"]
    end

    BTN -->|"1.l -> GPIO 25, 2.l -> GND"| G25
    LSW -->|"Common (2) -> GPIO 26"| G26
    RSW -->|"Common (2) -> GPIO 27"| G27
    G18 -->|"DIN"| LS
    G19 -->|"DIN"| RS
```

## Expected behaviour

On power-up, both strips run a 4-stage startup animation: an outward red comet (`0 → 19`), an inward bounce (`19 → 0`), a smooth outward fill to `100%` red, and a smooth settle down to `50%` red.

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

The amber sweep assumes pixel 0 is mounted at the inner edge and pixel 19 at the outer edge. Reverse the pixel order in `setAmberSweep()` if the strips are installed the other way around.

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
