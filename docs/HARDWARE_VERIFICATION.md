# TwinSignal hardware verification

This guide covers isolated bench verification of an ESP32-C3 Super Mini and WS2812B LEDs. Perform the stages in order:

1. Identify the board.
2. Check GPIO inputs and outputs using low-voltage jumpers.
3. Test one short WS2812B strip.

**Stop after the LED bench test. Do not connect the board to a motorcycle, motorcycle battery, brake circuit, indicator circuit, or any vehicle harness. Never connect a motorcycle 12 V signal directly to an ESP32 GPIO.** ESP32-C3 GPIO is 3.3 V logic; 5 V is also unsafe on GPIO.

## Equipment

- ESP32-C3 Super Mini and a USB data cable.
- Arduino IDE with Espressif's ESP32 board package, or Arduino CLI.
- A multimeter and short jumper wires; 1 kΩ resistors for GPIO loopback/input checks.
- One short WS2812B strip or an 8-pixel section for Stage 3.
- A regulated external 5 V supply with current limiting and a fuse appropriate for the test strip.
- A 5 V logic-level shifter such as a 74AHCT125, a 330–470 Ω series resistor for the data line, and a 500–1000 µF capacitor rated at least 6.3 V across the LED supply near the strip.

Do not power the LED strip from the ESP32 3V3 pin. Keep the ESP32 powered by USB and the strip powered by the separate 5 V supply. Share ground between the ESP32, level shifter, and LED supply; do not connect the external supply's +5 V rail to the ESP32 board.

## Arduino setup and dependencies

1. In Boards Manager, install **esp32 by Espressif Systems**.
2. In Library Manager, install **Adafruit NeoPixel** and **NimBLE-Arduino**. These are the dependencies listed in the repository's libraries.txt. NeoPixel is needed by the firmware and LED bench sketch; NimBLE-Arduino is needed by the main firmware's BLE/OTA code. Arduino IDE does not install libraries simply because they appear in libraries.txt.
3. Select **ESP32C3 Dev Module** (esp32:esp32:esp32c3). Set CPU Frequency to **160 MHz** and USB CDC On Boot to **Enabled** so the Serial Monitor uses the Super Mini's USB connection.
4. Before using the production partition table, confirm Stage 1 reports **4 MiB** of flash. The production table in partitions.csv is for 4 MB flash and has two 1.25 MiB OTA application slots.

The repository was compiled with Arduino-ESP32 3.3.12, Adafruit NeoPixel 1.12.3, and NimBLE-Arduino 2.3.8. The requirements are not version-pinned in libraries.txt.

Arduino CLI installation, if needed:

    arduino-cli core update-index
    arduino-cli core install esp32:esp32
    arduino-cli lib install "Adafruit NeoPixel"
    arduino-cli lib install "NimBLE-Arduino"

The production sketch uses the custom OTA partition table:

    arduino-cli compile --fqbn "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M,PartitionScheme=custom" .

The three verification sketches do not need the production partition table. In Arduino IDE, open each sketch folder named below and use the same ESP32-C3 board, CPU, and USB CDC settings.

## Stage 1 — identify the board

1. Disconnect all jumpers, strips, and external supplies. Connect only the Super Mini by USB.
2. Open hardware-tests/TwinSignalHardwareInfo/TwinSignalHardwareInfo.ino.
3. Compile and upload. Open Serial Monitor at **115200 baud**.
4. Record chip model, revision, CPU frequency, and flash size. The model should identify as ESP32-C3; CPU frequency should match the selected 160 MHz setting. Confirm the reported flash size before using the production partition table.

Arduino CLI equivalent (replace COM7 with the connected port):

    $FQBN = "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M"
    arduino-cli compile --fqbn $FQBN --output-dir build\verify-identify hardware-tests\TwinSignalHardwareInfo
    arduino-cli upload -p COM7 --fqbn $FQBN --input-dir build\verify-identify

This sketch only reads chip information and does not configure or drive GPIO. A compile or upload success does not prove the physical board identity; use the serial output as the evidence.

## Stage 2 — safe GPIO checks

1. Keep all LED strips, vehicle wires, and external circuits disconnected. Open hardware-tests/TwinSignalGpioCheck/TwinSignalGpioCheck.ino, then compile and upload it.
2. With board power off, confirm the GPIO numbers on the board documentation/silkscreen. Connect GPIO4 to GPIO0 and GPIO5 to GPIO1, each through a 1 kΩ resistor. Do not connect the two output pins to each other.
3. Power the board by USB and open Serial Monitor at **115200 baud**. The sketch cycles GPIO4/GPIO5 outputs through LOW/LOW, HIGH/LOW, LOW/HIGH, HIGH/HIGH, one second per phase. The GPIO0/GPIO1 readings should mirror their paired outputs.
4. Power off and remove both loopbacks. Test inputs individually:
   - GPIO3 should report inactive while open and ACTIVE while connected to GND through 1 kΩ.
   - GPIO0 and GPIO1 should each report LOW while open and HIGH when connected to 3V3 through 1 kΩ.
5. Remove every jumper and power-cycle the board. If a pin does not follow the expected state, stop and recheck the board pin labels and wiring.

Arduino CLI equivalent:

    $FQBN = "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M"
    arduino-cli compile --fqbn $FQBN --output-dir build\verify-gpio hardware-tests\TwinSignalGpioCheck
    arduino-cli upload -p COM7 --fqbn $FQBN --input-dir build\verify-gpio

Only connect a GPIO input to board GND or 3V3 through the specified resistor. Never use 5 V on GPIO0/1/3/4/5. This stage does not test vehicle input conditioning.

## Stage 3 — WS2812B bench test

1. Use short 8-pixel strips/segments. Power everything off while wiring.
2. Wire the external regulated 5 V supply to the strip's 5 V and GND pads. Fit the fuse and set a conservative current limit for the chosen segment. Place the 500–1000 µF capacitor across 5 V/GND near the strip input, observing its polarity.
3. `TwinSignalWs2812Bench` drives **both `GPIO4` (left) and `GPIO5` (right)**. Wire `GPIO4` (and `GPIO5` to test the right channel or a second strip) to 74AHCT125 inputs; power the shifter from 5 V, tie its active-low output-enable pin(s) to GND, and connect each output through a 330–470 Ω series resistor to the strip's **DIN**. Tie the ESP32, level shifter, strip, and supply grounds together. Add the level shifter's local bypass capacitor per its data sheet. Leave the strip's +5 V disconnected from the ESP32 board.
4. Check polarity and DIN direction before applying power. Open hardware-tests/TwinSignalWs2812Bench/TwinSignalWs2812Bench.ino, compile, and upload with the ESP32 powered over USB.
5. Power the external 5 V strip supply and observe the repeating red, green, blue, amber, amber-chase, and off patterns on `GPIO4` and `GPIO5`. The sketch uses low bench brightness and does not display full white.
6. If the strip flickers, resets, or shows incorrect colors, switch both supplies off before checking ground continuity, power polarity, DIN versus DOUT, level-shifter wiring, and supply stability.

Arduino CLI equivalent:

    $FQBN = "esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M"
    arduino-cli compile --fqbn $FQBN --output-dir build\verify-ws2812 hardware-tests\TwinSignalWs2812Bench
    arduino-cli upload -p COM7 --fqbn $FQBN --input-dir build\verify-ws2812

A passing result applies only to this bench setup and these test strips. It does not verify vehicle compatibility, automotive transients, weatherproofing, or legal lighting requirements.

## Stage 4 — production firmware bench checks (brake diagnostics, lighting matrix & PIN auth)

Only after Stages 1–3 pass:

1. Compile and flash the root `TwinSignal.ino` sketch using the custom OTA partition scheme (`PartitionScheme=custom`). Note that `TWIN_ENABLE_BRAKE_INPUT` defaults to `false` to prevent floating-pin brake lock; for verified active-HIGH motorcycle hardware (`0 V` released / `~2.76 V` pressed), use the reproducible production configuration in [docs/PRODUCTION_BUILD.md](PRODUCTION_BUILD.md) (`tools\build_production.ps1`, `-DTWIN_PRODUCTION_BUILD=1 -DTWIN_ENABLE_BRAKE_INPUT=true -DTWIN_BRAKE_ACTIVE_LEVEL=HIGH`). For Wokwi or bench active-LOW `GPIO3` brake button tests, compile with `-DTWIN_ENABLE_BRAKE_INPUT=true` (and fit an external `4.7 kΩ` pull-up resistor from `GPIO3` to `3V3` on physical bench hardware).
2. Open Serial Monitor at **115200 baud** (`CDCOnBoot=cdc`) with 3.3 V test jumpers (via `1 kΩ` resistors, no 12 V!).
3. **Verify raw vs debounced brake diagnostics:**
   - Observe `BRAKE_DIAG raw_pin=... raw=... debounced=... active_level=... raw_edges=... debounced_edges=...` on boot and on every brake pin transition.
   - Touch `GPIO3` to `GND` for `< 15 ms` -> `raw_edges` increases and `BRAKE_DIAG raw=ACTIVE debounced=OFF` logs without triggering brake LEDs.
   - Hold `GPIO3` to `GND` (`> 30 ms`) -> `debounced_edges` increments (`BRAKE=ON | MODE=BRAKE`), and strips run brake strobe (`360 ms`) then solid red.
4. **Verify brake priority & indicator combinations on real WS2812B strips (default `12` pixels per strip, `12..24` even configurable over BLE, matching Wokwi `diagram.json`):**
   - Check idle tail (`~14%` cap, `TAIL_BRIGHTNESS_LEVEL = 36`), left/right sweep, hazard sync, brake during startup animation (both `skipStartupOnBrake = true` and `false`), brake + left, brake + right, brake + hazard (inner half brake red continuously, outer half sweeping amber on ON pulse and solid red during OFF interval), and brightness updates.
5. **Verify Owner Claim, Additional Device Authorization, Command Gating & Zero-Button Recovery (with Android companion app):**
   - Disconnect phone or confirm lighting continues identically with BLE off (including brake, indicators, hazards, and startup override).
   - On an unclaimed controller (`OWNER_CLAIMED=0`), launch PulseShift, create + confirm a 6-digit Owner PIN, record the one-time 128-bit Recovery Key displayed by the app, and confirm no secret appears on Serial. Verify a second phone cannot claim ownership once claimed (`ALREADY_CLAIMED`).
   - Kill/reopen or power-cycle the controller and verify silent owner session restoration (`TOKEN_AUTH`) works without re-entering the PIN.
   - As the Owner phone, open `"Authorize another phone"` (`OP_SET_ENROLLMENT_WIN`), pair a second phone (`role = DEVICE`), verify the second phone cannot change PIN, rename, revoke devices, or open enrollment (`OWNER_REQUIRED` / `UNAUTHORIZED`), and verify the owner can rename or revoke the secondary phone.
   - Verify production security defaults: `TS_OP_RESTART_DEVICE` (`0x51`) requires an authenticated session (`TWINSIGNAL_ALLOW_OPEN_RESTART=0` default), and production firmware rejects unsigned OTA packages (`flags = 0x01`) unless explicitly compiled with `-DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1`.
   - Test wrong PIN / wrong Recovery Key throttling (exponential cooldown after 4th failure persists across reboot) and verify an unauthenticated client cannot wipe or reset the controller over BLE.
   - Verify owner recovery via BLE using the saved 128-bit Recovery Key (`RECOVER_OWNER`): confirm old owner and paired-device tokens stop working and a rotated Recovery Key is issued once.
   - Test wired service recovery (only needed if both Owner PIN and Recovery Key are lost): run `python tools/provision_pin.py --port COM7 --service-reset --confirm` while BLE is disconnected and confirm `TSAUTH SERVICE_RESET OK`.

## Vehicle 12 V conditioning interface requirements

Before any future bench-to-vehicle integration review:

- All motorcycle signals (`12–14.8 V` switched brake and turn indicators plus inductive load-dump transients) MUST be isolated/conditioned down to `0–3.3 V`:
  - **Recommended (active-LOW, matches default `BRAKE_ACTIVE_LEVEL=LOW` on GPIO3):** Optocoupler (`PC817` or automotive-rated equivalent) with a series current-limiting resistor + reverse-polarity diode + TVS diode on the `12 V` LED side, collector wired to `GPIO3`, emitter to `GND`, and a `4.7 kΩ` external pull-up to `3V3`. When bike brakes turn on (12 V -> LED turns on -> optocoupler conducts -> `GPIO3` pulls `LOW`).
  - **Alternative (active-HIGH, e.g. `TWIN_BRAKE_ACTIVE_LEVEL=HIGH` as used by [docs/PRODUCTION_BUILD.md](PRODUCTION_BUILD.md)):** Precision resistor divider sized so `16 V` stays `<= 3.1 V`, Schottky clamping diode (`BAT54S`) to `3V3`/`GND`, TVS surge suppressor on the `12 V` input, and `10–100 nF` RC filter before the GPIO.
- Never connect 12 V or 5 V directly to `GPIO0`/`GPIO1`/`GPIO3`/`GPIO4`/`GPIO5`. Keep all sensing read-only so factory motorcycle lamps never rely on ESP32 power or firmware.

## GPIO3 brake input conditioner — hardware qualification checklist (release v1.6.2)

Status: **PENDING — hardware qualification has not been performed for release v1.6.2.** Firmware v1.6.2 pins the production brake interface to an active-HIGH, conditioned `GPIO3` signal (`BRAKE_ACTIVE_LEVEL=HIGH`, build marker `TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH`). The compile-time guards, the production build polarity pin, and the host test suite verify software configuration only; none of them qualifies electrical hardware. Every item below must be verified and recorded on the target hardware before release v1.6.2 may be considered hardware-qualified.

Requirements — each item is a pass/fail gate:

- [ ] **No raw 12 V on GPIO3.** `GPIO3` must never be exposed to raw 12 V, in any operating, transient, or fault condition. The conditioner must be the only connection between the motorcycle brake line and `GPIO3`, and the firmware cannot substitute for this isolation.
- [ ] **Absolute maximum ratings across the motorcycle supply range.** Across the full motorcycle supply range — nominal operation, over-voltage, load dump, and cranking transients — the conditioner must keep the voltage (and current) present at `GPIO3` within the ESP32-C3 absolute maximum ratings at all times, including load dump and cranking transients.
- [ ] **Logic level and polarity.** With the conditioner installed, the signal at `GPIO3` must be active HIGH, matching `BRAKE_ACTIVE_LEVEL=HIGH`: released brake reads LOW, pressed brake reads HIGH. `BRAKE_DIAG` serial output on the target must confirm that the observed idle and active pin levels agree with the compiled polarity, including the debounced transition direction.
- [ ] **Debounced behavior with real brake switch chatter.** On the target, with the real brake switch and its wiring, verify that debounced behavior is correct: contact chatter must appear as `raw_edges` activity in `BRAKE_DIAG` without spurious `debounced_edges` increments or unintended brake activation, and deliberate press/release must register exactly once per transition. Bench button tests do not substitute for real switch chatter.
- [ ] **Conditioner verified before road deployment.** The installed conditioner itself must have passed all items above on the vehicle before any road deployment. Road deployment of release v1.6.2 before this checklist is complete is prohibited.

Until every item above passes on physical hardware, release v1.6.2 remains **pending hardware qualification**, and only bench use per the stages of this document is authorized.

## Safety boundary

This guide intentionally ends with bench testing. Do not continue to motorcycle wiring or vehicle testing. **Never attach motorcycle 12 V brake or indicator wires directly to GPIO.** Any later vehicle-signal sensing requires a separately designed, protected interface and its own review; it is outside this verification procedure.
