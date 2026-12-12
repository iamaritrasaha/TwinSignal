# TwinSignal BLE hardware preview protocol v1

This note defines the transient Lighting Studio preview added in BLE protocol v3.4. It extends the existing TwinSignal BLE service and command queue. It does not add a service, persist preview data, or send LED pixels over BLE.

## Compatibility and BLE attributes

- BLE protocol identity: major `3`, minor `4`.
- Minimum compatible firmware built with this change: `1.3.0`, advertising BLE protocol `3.4` and the preview feature bit. Android uses the protocol identity and feature bit, not the firmware version string alone, to decide compatibility.
- Capability feature bit: `TS_FEATURE_HARDWARE_PREVIEW` (`0x4000`).
- Existing service: `fe13d210-3d4f-4b9d-a21c-92782ecb4000`.
- Existing command and result characteristics remain `fe13d215-...` and `fe13d216-...`.
- New preview-state characteristic: `fe13d21f-3d4f-4b9d-a21c-92782ecb4000`, read and notify.
- Android sends no preview command unless the identity reports protocol `3.4+`, the feature bit is present, the preview-state characteristic is discovered, the device is TwinSignal, the connection is ready, and the current security mode permits the write.
- The 71-byte framed command needs an ATT MTU of at least 74 bytes (71-byte value plus the 3-byte ATT write overhead). Android keeps local simulation available and disables hardware preview if the link does not negotiate that MTU.

Preview uses opcode `0x40` inside the existing v3 command frame: 9-byte header (protocol major, opcode, 32-bit command counter, 16-bit payload length, flags), payload, and the existing 16-byte MAC slot. Authenticated writes retain the session HMAC and replay-counter checks. Normal mode uses the existing open-normal flag and authorization allowlist. The v3 command frame has no separate CRC field; this feature does not introduce one.

## Command payload v1 (46 bytes)

All multi-byte integers are unsigned little-endian. Color bytes are RGB. Values are validated by the existing TwinSignal runtime-configuration validator before state changes.

| Offset | Size | Field |
| ---: | ---: | --- |
| 0 | 1 | Preview schema version (`1`) |
| 1 | 1 | Action (`0..7`) |
| 2 | 1 | Scenario (`0..9`) |
| 3 | 2 | Per-connection preview sequence |
| 5 | 1 | Master brightness |
| 6 | 2 | Left strip pixel count |
| 8 | 2 | Right strip pixel count |
| 10 | 1 | Flags: left reverse `0x01`, right reverse `0x02`, startup enabled `0x04`; other bits rejected |
| 11 | 2 | Indicator period, ms |
| 13 | 2 | Indicator on window, ms |
| 15 | 2 | Indicator sweep duration, ms |
| 17 | 2 | Indicator fade duration, ms |
| 19 | 2 | Brake strobe duration, ms |
| 21 | 2 | Brake strobe step, ms |
| 23 | 1 | Animation speed percent |
| 24 | 1 | Indicator effect (`0` sweep, `1` solid, `2` pulse) |
| 25 | 1 | Brake effect (`0` strobe then solid, `1` solid, `2` pulse hold) |
| 26 | 1 | Startup effect (`0` comet fill, `1` center expand, `2` pulse wave) |
| 27 | 1 | Pass effect (`0` double flash, `1` sweep flash, `2` solid flash) |
| 28 | 18 | Tail, brake, left indicator, right indicator, pass, and startup RGB triplets |

Actions: `0 ENTER`, `1 SELECT`, `2 PLAY`, `3 PAUSE`, `4 REPLAY`, `5 EXIT`, `6 UPDATE`, `7 KEEPALIVE`. Scenario IDs follow the Android renderer exactly: `0 Idle/Tail`, `1 Left`, `2 Right`, `3 Hazard`, `4 Brake`, `5 Brake+Left`, `6 Brake+Right`, `7 Brake+Hazard`, `8 Pass`, `9 Startup`.

`ENTER` creates one RAM-only session in READY. `SELECT` changes the scenario and resets elapsed time. Before Play it remains READY; while playing it starts the selected scenario from the beginning; while paused it remains PAUSED. Idle/Tail remains READY. `PLAY` resumes elapsed time, `PAUSE` freezes it, `REPLAY` resets it to zero and plays, `UPDATE` changes RAM-only parameters without resetting elapsed time, `KEEPALIVE` refreshes inactivity, and `EXIT` restores the stored runtime configuration. Invalid state transitions are rejected.

The 16-bit preview sequence is independent of the existing authenticated 32-bit command counter. Same-sequence duplicates return the current state without applying the command again. New commands must be forward in the modulo-16-bit half range; stale commands are rejected. Preview sequence state resets on a new BLE connection. A queued ENTER received before the preceding session's end time is rejected so an old queued request cannot restart an interrupted preview.

## Acknowledgement and state

Every opcode `0x40` result uses the existing 20-byte Config Result V2 packet. Its normal status byte reports acceptance or rejection. The result's 8-byte payload is:

| Offset | Field |
| ---: | --- |
| 0 | Preview schema version (`1`) |
| 1 | State (`0` inactive, `1` ready, `2` playing, `3` paused) |
| 2 | Current scenario ID |
| 3 | End reason (`0` none, `1` user exit, `2` disconnect, `3` timeout, `4` brake, `5` left, `6` right, `7` hazard) |
| 4 | Last accepted preview sequence, little-endian u16 |
| 6 | Safety flags: brake input enabled `0x01`, road-ready-for-brake-signaling `0x02` |
| 7 | Reserved, zero |

The read/notify state characteristic contains the same fields in a 12-byte packet, with a 32-bit elapsed-millisecond value inserted at offset 6 and safety flags/reserved at offsets 10/11. Android only reports a physical state after the command result acknowledges it; state notifications also carry safety termination and current elapsed time. Live diagnostics set bit `0x40` in input diagnostic flags and bit `0x08` in diagnostic OTA flags while preview is active.

## Timing contract and rendering

Android and ESP32 clocks are not synchronized. The ESP32 starts scenario-relative time when it accepts SELECT while PLAYING, PLAY from READY/PAUSED, or REPLAY; it records elapsed time on PAUSE. SELECT in READY or PAUSED leaves the scenario at its first frame. Resume continues from the frozen elapsed value. Android does not stream frames or periodically restart the clock. The controller advances a non-blocking `millis()`-based renderer on its existing 16 ms LED frame cadence. Animation speed scales scenario elapsed time before effect evaluation, matching `TwinSignalPreviewRenderer`.

The controller renders using GPIO4 (left) and GPIO5 (right), each configured strip length and direction, current preview RGB values, and master brightness. The output renderer reuses the existing NeoPixel objects and changed-frame `show()` deduplication. Preview parameters never update the normal lighting configuration or NVS.

## Lifecycle, safety, and timeout

Android lifecycle: `INACTIVE -> ENTERING -> READY -> PLAYING <-> PAUSED -> EXITING -> INACTIVE`, with FAILED and INTERRUPTED outcomes. Commands are serialized and acknowledged; a lost acknowledgement triggers an EXIT attempt, and no session automatically resumes after reconnect.

The main loop arbitrates physical inputs before preview rendering. A debounced actual brake ends preview first when brake input is enabled; both actual indicators end it as hazard; individual actual indicators also end it. Firmware then renders normal vehicle lighting. Releasing an input never resumes preview. BLE disconnect, 30 seconds without an accepted preview command/keepalive, and controller reboot terminate preview and restore the stored runtime configuration. Android sends keepalive every 8 seconds and treats a command with no acknowledgement within 3 seconds as failed. The connection is not treated as a substitute for the firmware timeout.

When brake input is compiled out (`TWIN_ENABLE_BRAKE_INPUT=false`), the state safety flags say brake input disabled and not road-ready for brake signaling. The firmware also prints the existing bench-safety warning at boot. A preview is for stationary bench use and is never interpreted as a real vehicle signal.
