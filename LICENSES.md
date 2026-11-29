# Licensing

TwinSignal is fully open source. Copyright (c) 2026 Aritra Saha.

| Content | License | Files |
|---|---|---|
| Firmware & software | [Apache-2.0](LICENSE) | `TwinSignal.ino`, `diagram.json`, `libraries.txt`, `wokwi.toml`, `test/` |
| Hardware designs | [CERN-OHL-S-2.0](LICENSES/CERN-OHL-S-2.0.txt) | Future schematic/PCB/enclosure files (none published yet) |
| Documentation | [CC BY 4.0](LICENSES/CC-BY-4.0.txt) | `README.md`, `LICENSES.md`, `wiring-diagram.svg` |

Notes:

- **Apache-2.0** covers the firmware source, the Wokwi simulation definition and the
  host-side test harness. A `SPDX-License-Identifier: Apache-2.0` header appears in
  `TwinSignal.ino`.
- **CERN-OHL-S-2.0** (strongly reciprocal) is designated for hardware design files —
  schematics, PCB layouts, enclosures — when they are added to this repository. The
  current `wiring-diagram.svg` is an illustrative documentation drawing and is licensed
  CC BY 4.0 with the documentation.
- **CC BY 4.0** covers prose and drawings intended for humans.
- **Third-party dependency:** the firmware uses the
  [Adafruit NeoPixel](https://github.com/adafruit/Adafruit_NeoPixel) library, which is
  licensed under LGPL-3.0. It is used as an unmodified external Arduino library
  dependency; its own license terms apply to that library.

If you contribute, you agree your contributions are licensed under the same terms as the
content they modify.
