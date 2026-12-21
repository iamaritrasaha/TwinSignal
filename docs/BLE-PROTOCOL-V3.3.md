# TwinSignal BLE Protocol v3.3 / v3.4 / v3.5 / v3.6 / v3.7 / v3.8 Specification

**Firmware Version:** `1.7.0` (`TWINSIGNAL_FW_VERSION_MAJOR=1`, `MINOR=7`, `PATCH=0`)
**Protocol Version:** `3.8` (`TWINSIGNAL_BLE_PROTOCOL_MAJOR=3`, `TWINSIGNAL_BLE_PROTOCOL_MINOR=8`)
**Scope:** v3.3 lighting configuration and optional authentication, v3.4 transient hardware preview, v3.5 owner-authorized autonomous sequence engine v2, and v3.6 PulseShift TSAN custom multi-phase animation upload/playback. Protocol major remains 3; v3.1-v3.5 clients retain their existing command behavior.

---

## 1. GATT Services & Characteristics

Service UUID: `fe13d210-3d4f-4b9d-a21c-92782ecb4000` (characteristic UUIDs share `fe13d2xx-3d4f-4b9d-a21c-92782ecb4000`, suffixes `0011`–`0021`).

| Characteristic | UUID | Properties | Size | Notes |
|---|---|---|---|---|
| `LIVE_STATE` | `fe13d211-...` | READ \| NOTIFY | 20 B | 10 Hz live input/output state (`TwinSignalLiveStatePacket`). |
| `DIAGNOSTICS` | `fe13d212-...` | READ \| NOTIFY | 20 B | Reset reason, edge counters, NVS stats, OTA slot flags (`TwinSignalDiagnosticsPacket`). |
| `CONFIG_CMD` | `fe13d215-...` | WRITE | var (<=244 B) | v3 authenticated HMAC frames (and Normal-mode open frames `flags=0x01` for allowlisted basic ops); also carries OTA (`0x60`–`0x64`). |
| `CONFIG_RESULT` | `fe13d216-...` | READ \| NOTIFY | 20 B | Command ack/status (`TwinSignalConfigResultPacketV2`). |
| `CONFIG_SNAPSHOT` | `fe13d217-...` | READ | 28 B | Effective runtime configuration (`TwinSignalConfigSnapshotPacket`). |
| `CAPABILITIES` | `fe13d218-...` | READ | 20 B | Hardware family, `featureMask` (published value `TS_FEATURE_MASK_V3_8 = 0x0007FFFF` since firmware 1.7.1), revision, firmware `1.7.1`, OTA flags, `securityFlags`, device counts (`TwinSignalCapabilitiesPacket`). |
| `DEVICE_IDENTITY` | `fe13d219-...` | READ | 16 B | Reports `productId=0x0002`, `hardwareFamily=0x02`, `protocolMajor=3`, `protocolMinor=8`, `firmware=1.7.1`. |
| `AUTH_CHALLENGE` | `fe13d21a-...` | READ | 127 B | Per-read single-use server nonce + ephemeral P-256 `serverPub[65]` + salts (`TwinSignalAuthChallengePacket`). |
| `AUTH_PROOF` | `fe13d21b-...` | WRITE | var | `TOKEN_AUTH` (69 B), `CLAIM_OWNER` (181 B), `PIN_PAIR` (159 B), `CHANGE_PIN` (126 B), `RECOVER_OWNER` (213 B). |
| `AUTH_STATUS` | `fe13d21c-...` | READ \| NOTIFY | 76 B | Handshake status, `sessionRole`, throttle counters, wrapped `deviceKey` (`TwinSignalAuthStatusPacket`). |
| `AUTH_DEVICES` | `fe13d21d-...` | READ | 4 + 42*N B | Authenticated-only list of up to 8 paired devices (`TwinSignalAuthorizedDevicesHeader` + entries). |
| `LIGHTING_EXT` *(v3.3)* | `fe13d21e-...` | READ | 32 B | Extended lighting speed, effect styles, and custom RGB snapshot (`TwinSignalLightingExtPacket`). |
| `PREVIEW_STATE` *(v3.4)* | `fe13d21f-...` | READ \| NOTIFY | 12 B | Transient hardware preview state, active scenario, end reason, elapsed ms, safety flags (`TwinSignalPreviewStatePacket`). |
| `ANIMATION_CAPABILITIES` *(v3.5)* | `fe13d220-...` | READ | 20 B | Engine/package versions, package/instruction/time/chunk limits, supported opcodes/modes/channels, and LED/brightness limits. |
| `ANIMATION_STATE` *(v3.5)* | `fe13d221-...` | READ \| NOTIFY | 20 B | Playback/transfer state, sequence and instruction IDs, elapsed time, last error (`TwinSignalAnimationStatusPacket`). |

### Backward Compatibility Rule
Clients **must** discover newer characteristics optionally and check `Capabilities.featureMask` and `Capabilities.securityFlags` rather than assuming a protocol minor version or failing discovery when newer characteristics are absent. v3.1-v3.4 firmware does not expose the v3.5 animation characteristics or opcodes.

---

## 2. Capability & Security Flags (`TwinSignalCapabilitiesPacket`, 20 B)

### `featureMask` bits added in v3.3 / v3.4 / v3.5
- `0x0400` (`TS_FEATURE_CUSTOM_RGB`): Persistent RGB per lighting role (`0x15`).
- `0x0800` (`TS_FEATURE_ANIMATION_CONFIG`): Configurable speed & effect styles (`0x16`).
- `0x1000` (`TS_FEATURE_OPTIONAL_AUTH`): Supports Normal/Protected security mode switching (`0x34`).
- `0x2000` (`TS_FEATURE_LED_COUNT_12_24`): Enforces even LED counts `{12, 14, 16, 18, 20, 22, 24}`.
- `TS_FEATURE_MASK_V3_3 = 0x00003FFFu`.
- `0x4000` (`TS_FEATURE_HARDWARE_PREVIEW`, v3.4): Transient live hardware preview (`0x40`, `PREVIEW_STATE`).
- `TS_FEATURE_MASK_V3_4 = 0x00007FFFu`.
- `0x8000` (`TS_FEATURE_AUTONOMOUS_ANIMATION`, v3.5): validated animation package upload and autonomous execution.
- `TS_FEATURE_MASK_V3_5 = 0x0000FFFFu`.
- `0x00010000` (`TS_FEATURE_CUSTOM_ANIMATION`, v3.6): PulseShift TSAN v1 keyframe/volley custom animation upload (`0x76`–`0x79`) and local multi-phase playback.
- `TS_FEATURE_MASK_V3_6 = 0x0001FFFFu`.
- `0x00020000` (`TS_FEATURE_CUSTOM_ANIM_LIBRARY`, v3.7): persistent custom animation library (`0x7A`–`0x81`) and flash readback verification.
- `TS_FEATURE_MASK_V3_7 = 0x0003FFFFu`.
- `0x00040000` (`TS_FEATURE_STARTUP_EFFECTS_30`, v3.8): startup effect IDs 10-29 with per-effect durations (see section 9). `0x00020000` is already `TS_FEATURE_CUSTOM_ANIM_LIBRARY`, so the first free bit is `0x00040000`.
- `TS_FEATURE_MASK_V3_8 = 0x0007FFFFu`.

### `securityFlags` (`TwinSignalSecurityFlag`)
- `0x01` (`TS_SECURITY_AUTH_REQUIRED`): Set in **Protected** mode (`authMode == 1`); cleared in **Normal** mode (`authMode == 0`).
- `0x02` (`TS_SECURITY_OWNER_CLAIMED`): Set when an Owner PIN has been claimed.
- `0x04` (`TS_SECURITY_ENROLLMENT_OPEN`): Set during Owner-opened 60-second device pairing window.
- `0x08` (`TS_SECURITY_LOCKED_OUT`): Set while failed-PIN/recovery backoff is active.
- `0x10` (`TS_SECURITY_HAS_PAIRED_DEVICES`): Set when at least one device record is stored in the auth table.
- `0x20` (`TS_SECURITY_RECOVERY_SET`): Set when 128-bit recovery verifier is configured.
- `0x40` (`TS_SECURITY_OTA_OWNER_ONLY`): Set (`1`); OTA write path (`0x60`/`0x61`/`0x62`/`0x64`) requires an Owner session.
- `0x80` (`TS_SECURITY_OPTIONAL_AUTH`): Always set (`1`) on v3.3+ firmware to advertise Normal/Protected support.

---

## 3. `LIGHTING_EXT` Payload Layout (32 B Little-Endian)

| Offset | Type | Field | Constraints / Default |
|---|---|---|---|
| `0` | `u8` | `version` | `1` |
| `1` | `u8` | `animationSpeedPct` | `50..200` (default `100`) |
| `2` | `u8` | `indicatorEffect` | `0=Sweep`, `1=Solid`, `2=Pulse` (default `0`) |
| `3` | `u8` | `brakeEffect` | `0=StrobeThenSolid`, `1=Solid`, `2=PulseHold` (default `0`) |
| `4` | `u8` | `startupEffect` | `0=CometFill`, `1=CenterExpand`, `2=PulseWave`, `3=EnergySpinUp`, `4..29` = the v3.8 startup styles (default `0`). Values above `29` are rejected; unknown higher IDs from a future firmware are refused, never written. |
| `5` | `u8` | `passEffect` | `0=DoubleFlash`, `1=SweepFlash`, `2=SolidFlash` (default `0`) |
| `6..8` | `u8[3]` | `tailRgb` | Default `(128, 0, 0)`; safety: `r >= 40 && g <= r/3 && b <= r/3` |
| `9..11` | `u8[3]` | `brakeRgb` | Default `(255, 0, 0)`; safety: `r >= 128 && g <= r/3 && b <= r/3` |
| `12..14` | `u8[3]` | `leftIndicatorRgb` | Default `(255, 105, 0)`; safety: `r >= 128 && b <= 64` |
| `15..17` | `u8[3]` | `rightIndicatorRgb` | Default `(255, 105, 0)`; safety: `r >= 128 && b <= 64` |
| `18..20` | `u8[3]` | `passRgb` | Default `(255, 255, 255)`; safety: `r > 0 || g > 0 || b > 0` |
| `21..23` | `u8[3]` | `startupRgb` | Default `(255, 0, 0)`; safety: `r > 0 || g > 0 || b > 0` |
| `24..27` | `u32` | `configRevision` | Synchronized with `CONFIG_SNAPSHOT.configRevision` |
| `28..31` | `u8[4]` | `reserved` | Zero (`0`) |

---

## 4. Command Framing & Opcodes

v3 command frame header (9 bytes + payload + 16-byte MAC slot):
`protoMajor(3) | opcode | counter(u32 LE) | payloadLen(u16 LE) | flags | payload... | macOrZero16`

- **Authenticated HMAC frame (`flags = 0x00`)**: Always accepted when session HMAC + replay counter pass, in both Normal and Protected modes. Required for all commands in Protected mode and always required for security (`0x30`–`0x34`), device restart (`0x51`), and OTA (`0x60`–`0x64`) operations.
- **Normal-mode Open frame (`flags = 0x01`, `TS_CMD_FLAG_OPEN_NORMAL`)**: Accepted **only** when `authMode == Normal (0)` AND opcode is in the basic-configuration/preview allowlist (`0x10..0x16, 0x20, 0x21, 0x40`). Keeps the fixed 16-byte MAC slot zero-filled for uniform frame framing.

### Complete Command Behavior Matrix (Normal vs Protected Mode)

| Opcode | Name | Payload | Normal Mode (`authMode=0`) | Protected Mode (`authMode=1`) |
|---|---|---|---|---|
| `0x10` | `TS_OP_SET_BRIGHTNESS` | `u8 brightness (25..255)` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x11` | `TS_OP_SET_STRIP_CONFIG` | `u8 side (0=left, 1=right), u16 pixelCount (12..24 even), u8 reverseSweep` (4 B) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x12` | `TS_OP_SET_INDICATOR_TIME` | `u16 periodMs, u16 onMs, u16 sweepDurationMs, u16 fadeMs` (8 B) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x13` | `TS_OP_SET_BRAKE_STROBE` | `u16 strobeMs, u16 strobeStepMs` (4 B) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x14` | `TS_OP_SET_STARTUP_OPTIONS` | `u8 runStartup, u8 skipStartupOnBrake` (2 B) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x15` | `TS_OP_SET_RGB_CONFIG` | `18 B` (`tail[3], brake[3], left[3], right[3], pass[3], startup[3]`) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x16` | `TS_OP_SET_ANIMATION_CONFIG` | `5 B` (`speedPct, indEff, brakeEff, startupEff, passEff`) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x20` | `TS_OP_SAVE_CONFIG` | `0 B` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x21` | `TS_OP_RESTORE_DEFAULTS` | `0 B` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x30` | `TS_OP_SET_ENROLLMENT_WIN` | `u8 open` (`1=open 60s, 0=close`, 1 B) | **Owner session required** | **Owner session required** |
| `0x31` | `TS_OP_REVOKE_DEVICE` | `16 B clientId` (non-owner devices) | **Owner session required** | **Owner session required** |
| `0x32` | `TS_OP_REVOKE_OTHER_DEVICES` | `0 B` (or `16 B` current clientId) | **Owner session required** | **Owner session required** |
| `0x33` | `TS_OP_RENAME_DEVICE` | `16 B clientId + u8 labelLen + 24 B label` (41 B) | **Owner session required** | **Owner session required** |
| `0x34` | `TS_OP_SET_AUTH_MODE` | `u8 mode` (`0=Normal, 1=Protected`, 1 B) | **Owner session required** (requires claimed Owner) | **Owner session required** |
| `0x40` | `TS_OP_HARDWARE_PREVIEW` *(v3.4)* | `46 B` (`version=1, action, scenario, sequence(u16), previewConfig...`) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x51` | `TS_OP_RESTART_DEVICE` | `0 B` | **Authenticated session required** (`TWINSIGNAL_ALLOW_OPEN_RESTART=0` default) | Owner or Device session |
| `0x60` | `TS_OP_OTA_BEGIN` | `u32 totalSize` (4 B) | **Owner session required** | **Owner session required** |
| `0x61` | `TS_OP_OTA_DATA` | `u16 chunkIdx + chunkBytes` | **Owner session required** | **Owner session required** |
| `0x62` | `TS_OP_OTA_END` | `0 B` | **Owner session required** | **Owner session required** |
| `0x63` | `TS_OP_OTA_ABORT` | `0 B` | Owner or Device session | Owner or Device session |
| `0x64` | `TS_OP_OTA_CONFIRM` | `0 B` | **Owner session required** | **Owner session required** |
| `0x70` | `TS_OP_ANIMATION_BEGIN` | `u32 transferId, u16 totalLength, u16 chunkBytes` (8 B) | **Owner session required** | **Owner session required** |
| `0x71` | `TS_OP_ANIMATION_CHUNK` | `u32 transferId, u16 chunkIndex, data[1..213]` | **Owner session required** | **Owner session required** |
| `0x72` | `TS_OP_ANIMATION_COMMIT` (atomic replace) | `u32 transferId` (4 B) | **Owner session required** | **Owner session required** |
| `0x73` | `TS_OP_ANIMATION_START` | `u32 sequenceId` (4 B) | **Owner session required** | **Owner session required** |
| `0x74` | `TS_OP_ANIMATION_STOP` | `0 B` | **Owner session required** | **Owner session required** |
| `0x75` | `TS_OP_ANIMATION_STATUS` | `0 B` | Authenticated session required | Owner or Device session |
| `0x76` | `TS_OP_CUSTOM_ANIM_BEGIN` *(v3.6)* | `u16 transferId, u16 totalLength, u16 chunkBytes` (`6 B`) | **Owner session required** | **Owner session required** |
| `0x77` | `TS_OP_CUSTOM_ANIM_DATA` *(v3.6)* | `u16 transferId, u16 chunkIndex, data[1..215]` | **Owner session required** | **Owner session required** |
| `0x78` | `TS_OP_CUSTOM_ANIM_COMMIT` *(v3.6)* | `u16 transferId` (`2 B`) | **Owner session required** | **Owner session required** |
| `0x79` | `TS_OP_CUSTOM_ANIM_CANCEL` *(v3.6)* | `0 B` | **Owner session required** | **Owner session required** |
| `0x7A` | `TS_OP_CUSTOM_ANIM_LIB_CAPACITY` *(v3.7)* | `0 B` | **Owner session required** | **Owner session required** |
| `0x7B` | `TS_OP_CUSTOM_ANIM_LIB_LIST` *(v3.7)* | `u8 pageIndex` (`1 B`) | **Owner session required** | **Owner session required** |
| `0x7C` | `TS_OP_CUSTOM_ANIM_LIB_META` *(v3.7)* | `u8 slotIndex, u8 chunkIndex` (`2 B`) | **Owner session required** | **Owner session required** |
| `0x7D` | `TS_OP_CUSTOM_ANIM_LIB_SAVE` *(v3.7)* | `53 B` stable ID, name, slot, CRC32, flags and epoch | **Owner session required** | **Owner session required** |
| `0x7E` | `TS_OP_CUSTOM_ANIM_LIB_VERIFY` *(v3.7)* | `u8 slotIndex` (`1 B`) | **Owner session required** | **Owner session required** |
| `0x7F` | `TS_OP_CUSTOM_ANIM_LIB_SELECT` *(v3.7)* | `u8 slotIndex, u8 action, u8 playbackFlags` (`3 B`) | **Owner session required** | **Owner session required** |
| `0x80` | `TS_OP_CUSTOM_ANIM_LIB_DELETE` *(v3.7)* | `u8 slotIndex` (`1 B`) | **Owner session required** | **Owner session required** |
| `0x81` | `TS_OP_CUSTOM_ANIM_LIB_RENAME` *(v3.7)* | `u8 slotIndex, u8 nameLen, 24 B name, u32 epoch` (`30 B`) | **Owner session required** | **Owner session required** |

> Notes:
> - `0x51` (`TS_OP_RESTART_DEVICE`) requires an authenticated session (`TWINSIGNAL_ALLOW_OPEN_RESTART=0` default) even in Normal mode, preventing unauthenticated BLE peers from rebooting the controller.
> - Changing the Owner PIN uses `TS_AUTH_OP_CHANGE_PIN` (`authOp = 4`) on `AUTH_PROOF` (`fe13d21b-...`), not opcode `0x33`.
> - Production firmware rejects unsigned OTA packages (`flags = 0x01`) unless compiled with `-DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1`.
> - Autonomous lighting (tail, brake GPIO3, indicators GPIO0/1, startup sequence) runs continuously on the controller regardless of BLE connection or authentication state.
> - v3.5 animation mutation commands are never accepted as Normal-mode open frames. A paired Owner session is required even in Normal mode; authenticated Device sessions may query playback status only.

---

## 5. NVS Migration Rules

- **LED Configuration (`twinsignal` namespace, magic `TSC1`)**:
  - Defaults updated to `leftPixels = 12`, `rightPixels = 12`, `brightness = 220`.
  - Existing valid configs with `12..24` even counts load untouched.
  - Legacy out-of-range or odd counts (e.g., `6` -> `12`, `15` -> `16`, `40` -> `24`) normalize deterministically via `normalizeTwinSignalLedCount` in RAM on boot **without** erasing or overwriting NVS until the user explicitly sends `SAVE_CONFIG_NVS`.
  - Extended RGB and animation fields live in separate additive NVS keys so existing `TSC1` structs load cleanly with defaults preserved.
- **Security Mode (`tsauth` namespace, magic `TSA4`)**:
  - Unclaimed controllers boot into **Normal Mode (`0`)** by default (no mandatory PIN for basic configuration).
  - Existing claimed controllers upgraded from v3.1/v3.2 (where `"authmode"` key is absent and `claimed == true`) automatically migrate to **Protected Mode (`1`)** to preserve existing protection and paired-device authorization without requiring user re-setup.
  - Recovery (`AUTH_CHALLENGE` / `AUTH_PROOF` factory/PIN reset) remains enabled and functional in Protected Mode.

---

## 6. Autonomous Animation Engine v2 (Protocol v3.5)

### Compatibility and lifecycle

The protocol major remains `3`; firmware identity now reports protocol `3.5` and firmware `1.4.1`. Existing v3.4 commands, command framing, owner enrollment, ECDH P-256, token authentication, OTA behavior, configuration storage, and hardware pins are unchanged. The new UUIDs and `0x70..0x75` opcodes are additive. Older firmware does not advertise `TS_FEATURE_AUTONOMOUS_ANIMATION`; clients must not send animation commands unless that feature bit is present.

Animation package data is RAM-only and is cleared by reboot. A successful COMMIT atomically validates and replaces the previous sequence, leaving the new sequence stopped; START is a separate command. A failed/incomplete upload never changes the loaded or playing sequence. Replacing a running sequence stops it at commit. STOP captures the elapsed playback time and returns decorative output to the normal dim tail; a completed ONCE sequence reports its final elapsed time.

Playback advances from `loop()` without `delay()` calls. The engine is ticked every loop iteration, independent of BLE callbacks. Rendering remains on the existing main-loop LED path. A debounced brake, either indicator, hazard, startup animation, or active hardware preview suppresses and pauses sequence time/output. The existing safety renderer takes over unchanged; after the event ends, the sequence resumes at the paused position. Physical inputs are sampled continuously as before.

### Package v1 binary layout

All multibyte integers are unsigned little-endian. The format is serialized byte-by-byte; a compiler must not send native C/C++ structures. Minimum length is 36 bytes, maximum length is 1024 bytes. `totalLength` includes the header, all instructions, and the trailing CRC.

**20-byte header**

| Offset | Size | Field | Validation |
|---|---:|---|---|
| 0 | 4 | Magic | ASCII bytes `54 53 41 4E` (`TSAN`) |
| 4 | 1 | Format version | `1` |
| 5 | 1 | Header length | `20` |
| 6 | 2 | Total length | Exact package length |
| 8 | 4 | Sequence identifier | Application-chosen `u32` |
| 12 | 1 | Instruction count | `1..64`, including final END |
| 13 | 1 | Playback mode | `0=ONCE`, `1=LOOP` |
| 14 | 2 | Required capabilities | Subset of `0x000F`; unknown bits rejected |
| 16 | 1 | Configured channel mask | Bit 0 left, bit 1 right; `1..3` |
| 17 | 1 | Initial animation brightness | `0..255`, additionally scaled by the device master brightness |
| 18 | 2 | Reserved | Zero |

Currently defined required-capability bits are `0x0001` independent left/right output, `0x0002` progressive pixel operations, `0x0004` pulse/fade timing, and `0x0008` per-channel brightness/on-off. The current engine reports support for all four.

**12-byte instruction**

Each instruction is encoded as `opcode:u8, channels:u8, red:u8, green:u8, blue:u8, value:u8, durationMs:u16, argument:u16, reserved[2]`. Reserved bytes must be zero. Instruction channels must be a non-empty subset of the header channel mask, except REPEAT and END, which require channel mask zero. RGB values are literal RGB; the existing strip color-order configuration maps them to hardware output.

| Opcode | Name | Parameters and behavior |
|---:|---|---|
| `1` | SET_COLOR | Instantaneously set selected channel color; duration, value, and argument are zero. |
| `2` | SET_BRIGHTNESS | Instantaneously set selected channel brightness to `value` (`0..255`); RGB, duration, and argument are zero. |
| `3` | CHANNEL | Set selected channels on (`value=1`) or off (`value=0`); RGB, duration, and argument are zero. |
| `4` | SWEEP | Sequential moving single-pixel head in `durationMs=1..60000`; RGB is sweep color, `argument=0` forward or `1` reverse, value zero. |
| `5` | FILL | Progressive fill in `durationMs=1..60000`; RGB is fill color, `argument=0` from start or `1` from end, value zero. |
| `6` | REVERSE | Progressive fill from end to start in `durationMs=1..60000`; RGB is fill color, argument and value zero. |
| `7` | PULSE | Triangle-wave brightness pulse in `durationMs=1..60000`; RGB is pulse color, `value` is minimum brightness, `argument=1..16` pulses per instruction. |
| `8` | FADE | Fade from the currently displayed channel color to RGB over `durationMs=1..60000`; value and argument zero. |
| `9` | HOLD | Hold current output for `durationMs=1..60000`; RGB, value, and argument zero. |
| `10` | WAIT | Wait for `durationMs=1..60000` without changing current output; RGB, value, and argument zero. |
| `11` | RESET | Reset selected channels to black, enabled, and the header's initial brightness; duration, RGB, value, and argument zero. |
| `12` | REPEAT | Repeat the immediately preceding timed instruction `argument=1..32` additional times; channels, RGB, value, and duration zero. Nested/non-adjacent repeats are invalid. |
| `13` | END | Must be the final instruction; channels, RGB, value, duration, and argument zero. ONCE stops; LOOP restarts from the first instruction. |

Every package must end in exactly one final END and contain at least one timed instruction. Expanded one-pass execution time, including REPEAT iterations, is at most 600,000 ms; every individual timed instruction is at most 60,000 ms. LOOP repeats that bounded program indefinitely. Unknown opcodes, invalid parameters, unsupported required capabilities, invalid channels, inconsistent lengths, or non-zero reserved fields are rejected before activation.

Timed instruction deadlines are anchored to the prior instruction's scheduled end, so ordinary main-loop jitter does not accumulate across a sequence. Frame updates remain limited by the firmware loop cadence. If a LOOP is delayed by one or more full cycles, the engine skips those missed cycles rather than blocking or replaying a burst; status elapsed time is for the current loop iteration and excludes safety-pause time. All elapsed-time comparisons use rollover-safe unsigned `millis()` arithmetic.

**Integrity field:** The final four bytes are CRC-32/ISO-HDLC (IEEE 802.3 reflected polynomial `0xEDB88320`, initial value `0xFFFFFFFF`, final XOR `0xFFFFFFFF`) over every preceding package byte. The CRC is stored little-endian. CRC is corruption detection, not an authentication mechanism; uploads are protected by the existing authenticated command HMAC.

### Complete package examples

The following are complete 72-byte packages including CRC. Whitespace/newlines are not part of the bytes.

**ONCE**, sequence ID `0x11223344`, left channel, 220 default brightness: set amber, sweep forward for 2000 ms, hold for 500 ms, then stop.

```text
54 53 41 4E 01 14 48 00 44 33 22 11 04 00 00 00 01 DC 00 00
01 01 FF 60 00 00 00 00 00 00 00 00
04 01 FF 60 00 00 D0 07 00 00 00 00
09 01 00 00 00 00 F4 01 00 00 00 00
0D 00 00 00 00 00 00 00 00 00 00 00
3F 5F FE 8B
```

**LOOP**, sequence ID `0x55667788`, both channels, 220 default brightness: fill amber forward for 1000 ms, hold for 1000 ms, fade to black for 500 ms, then repeat.

```text
54 53 41 4E 01 14 48 00 88 77 66 55 04 01 00 00 03 DC 00 00
05 03 FF 60 00 00 E8 03 00 00 00 00
09 03 00 00 00 00 E8 03 00 00 00 00
08 03 00 00 00 00 F4 01 00 00 00 00
0D 00 00 00 00 00 00 00 00 00 00 00
60 E7 BC CC
```

### Authenticated upload and playback commands

Commands use the existing `CONFIG_CMD` v3 frame and monotonically increasing authenticated command counter. All mutations (`BEGIN`, `CHUNK`, `COMMIT`, `START`, `STOP`) require an authenticated Owner session in both Normal and Protected modes; the Normal-mode open-frame allowlist is unchanged. The read-only STATUS command requires an authenticated session. The animation capability and state characteristics remain discoverable as normal GATT READ characteristics.

1. Read `ANIMATION_CAPABILITIES` and verify the feature bit and package limits.
2. Send `0x70 BEGIN`: `transferId:u32` (non-zero), `totalLength:u16`, `chunkBytes:u16`. A valid new BEGIN discards any older incomplete staging transfer, but does not touch the active sequence.
3. Send `0x71 CHUNK`: `transferId:u32`, zero-based `chunkIndex:u16`, then exactly `chunkBytes` of data except the final short chunk. Chunks may arrive out of order. An identical duplicate is acknowledged; a conflicting duplicate is rejected. Result payload is `transferId:u32, firstMissingChunk:u16, chunkCount:u16`.
4. Send `0x72 COMMIT`: `transferId:u32`. Missing chunks return `TS_STATUS_INCOMPLETE` and leave staging available for retry. A complete package is parsed and validated in main-loop context, then atomically swaps into the inactive sequence slot. Parse/checksum failure does not alter the previous sequence.
5. Send `0x73 START`: `sequenceId:u32`, matching the committed package identifier.
6. Send `0x74 STOP` to stop playback, or read/subscribe to `ANIMATION_STATE`. `0x75 STATUS` returns result payload bytes `[state, mode, transferActive, instructionIndex, sequenceId:u32]`.

The config-result payload for BEGIN/CHUNK acknowledges transfer ID and chunk progress; for COMMIT/START/STOP/STATUS it begins `[state, mode, transferActive, instructionIndex, sequenceId:u32]`. The full state characteristic includes state, mode, transfer flag, sequence ID, current instruction index/count, elapsed milliseconds in the current playback (or LOOP iteration, excluding hardware-safety pauses; frozen at STOP or ONCE completion), transfer ID, last error status, and a zero reserved byte. State values are `0=empty`, `1=stopped`, `2=running`, `3=completed`. Notifications are sent on state changes and at most once per second as a heartbeat.

**MTU handling:** Do not hard-code an ATT MTU or assume the server's MTU request was accepted. The app must use the negotiated MTU and choose `chunkBytes <= min(213, ATT_MTU - 34)` when `ATT_MTU >= 36`; otherwise negotiate an MTU of at least 36 before BEGIN. The subtraction accounts for the ATT write overhead (3 bytes), v3 header (9), MAC slot (16), and animation chunk metadata (6). The device accepts smaller chunks and the final chunk may be shorter; it validates actual payload lengths independently.

A dropped connection discards only an incomplete upload. Transfer staging expires after 30 seconds without a valid BEGIN/CHUNK. Missing, duplicate, out-of-order, wrong-transfer, malformed, oversized, timed-out, and checksum-invalid inputs return an error status; none can activate partial bytes. Repeated retries of a valid identical chunk are safe.

Animation-specific result statuses are `TS_STATUS_CHECKSUM (0x0D)`, `TS_STATUS_INCOMPLETE (0x0E)`, and `TS_STATUS_TIMEOUT (0x0F)`; existing `INVALID_PARAM`, `INVALID_STATE`, `BUSY`, `UNAUTHORIZED`, and `UNSUPPORTED` statuses retain their existing values and meanings.

### Capability and resource limits

`ANIMATION_CAPABILITIES` is a 20-byte little-endian `TwinSignalAnimationCapabilitiesPacket`: offsets `0..3` are packet/engine/package versions and header length; `4..5` max package bytes; `6` max instructions; `7` maximum chunk data; `8..11` max execution ms; `12..13` supported opcode bitmask (`bit opcode-1`); `14` playback-mode bits (`bit 0 ONCE`, `bit 1 LOOP`); `15` channel bits (left `0x01`, right `0x02`); `16..17` supported strip pixel-count minimum/maximum; `18..19` brightness minimum/maximum. Engine version is `2`, package version is `1`, max package is 1024 bytes, instructions 64, chunk data 213 bytes, execution 600,000 ms, channels 3, pixel counts 12..24 even, brightness 0..255.

Memory is fixed: one 1024-byte upload buffer, a 128-byte chunk-receipt bitmap, and two fixed decoded sequence slots (active plus candidate, at most 64 instructions each). There are no dynamic allocations during playback and packages/sequences are not written to NVS. A sequence survives BLE disconnects but not reboot. The existing BLE command queue and OTA buffers are unchanged.

### Verification boundary

Host tests cover package parsing/rejection, once/loop/stop/replace, repeat, rollover, pause/resume, transfer chunk ordering/duplicates/missing chunks/disconnect/timeout, memory bounds, owner authorization, and decorative-output safety gating. Existing input-rendering regression tests still cover brake, left/right, hazard, and combined cases. These are logic tests only: LED timing, BLE radio behavior/MTU negotiation, current draw, and physical input priority still require verification on the ESP32-C3 hardware. No physical-hardware verification is claimed by this specification.

---

## 7. Custom Multi-Phase TSAN Animation Engine (Protocol v3.6)

### Capability & Compatibility

Protocol v3.6 (`TWINSIGNAL_BLE_PROTOCOL_MINOR=6`, firmware `1.5.0`) adds `TS_FEATURE_CUSTOM_ANIMATION` (`0x00010000u`) to `CAPABILITIES.featureMask` (`TS_FEATURE_MASK_V3_6 = 0x0001FFFFu`) without colliding with v3.3–v3.5 bits. All v3.5 opcodes (`0x70`–`0x75`) and characteristics remain intact. Clients must only send `0x76`–`0x79` when `0x00010000u` is advertised.

### Authenticated Upload Commands (`0x76`–`0x79`)

All four commands use authenticated v3 HMAC frames and require an **Owner** session in both Normal and Protected modes:

- `0x76 TS_OP_CUSTOM_ANIM_BEGIN` (`6 B`): `transferId:u16` (non-zero), `totalLength:u16` (`39..2048`), `chunkBytes:u16` (`1..215`). Starts a new staging session without disturbing any currently active animation.
- `0x77 TS_OP_CUSTOM_ANIM_DATA` (`4 + 1..215 B`): `transferId:u16`, `chunkIndex:u16`, followed by chunk payload (`<= min(215, ATT_MTU - 32)`). Supports out-of-order delivery and idempotent identical retries; rejects conflicting chunks. `CONFIG_RESULT` payload returns `[transferId:u16, firstMissingChunk:u16, chunkCount:u16, active:u8, 0]`.
- `0x78 TS_OP_CUSTOM_ANIM_COMMIT` (`2 B`): `transferId:u16`. Rejects incomplete transfers (`TS_STATUS_INCOMPLETE`, preserving staging for retry), validates the full TSAN v1 package (magic, schema version, bounds, CRC-32 IEEE 802.3, volley/keyframe timeline), atomically swaps into the double-buffered active slot, and activates playback. Failed validation never corrupts the previously active animation.
- `0x79 TS_OP_CUSTOM_ANIM_CANCEL` (`0 B`): Aborts any in-progress staging upload while leaving the previously committed animation intact.

### Package Format & Safety Layering

Parses the exact 21-byte header + volley table (`N * 4 B`) + keyframe table (`M * 14 B`, `M <= 64`) + 4-byte CRC-32 trailer (`<= 2048 B`) serialized by PulseShift Android `TwinSignalAnimationPackageSerializer`. Executes RAM-only with zero heap allocations during playback and clears on reboot. Safety priority remains strict: `Brake > Indicator/Hazard > Startup/Preview > Custom Animation > Tail`. When brake, indicator, hazard, startup, or hardware preview activates, decorative animation is suppressed immediately and resumes cleanly from its paused timestamp once cleared.

---

## 8. Permanent Custom Animation Library (Protocol v3.7)

Protocol v3.7 adds `TS_FEATURE_CUSTOM_ANIM_LIBRARY` (`0x00020000u`) and requires `TS_FEATURE_CUSTOM_ANIMATION` (`0x00010000u`) plus protocol minor `>= 7`.

All library opcodes require an authenticated Owner session:

- `0x7A` `LIB_CAPACITY`, `0 B`: returns store version, readiness, total/used/corrupt slots, selected slot, playback flags, and maximum package size.
- `0x7B` `LIB_LIST`, `1 B pageIndex`: returns list totals, selected slot, corrupt count, and 16-bit occupied/corrupt masks.
- `0x7C` `LIB_META`, `2 B slotIndex + chunkIndex`: returns seven 8-byte metadata chunks containing flags, package length, CRC32, stable 16-byte animation ID, 24-byte name, and timestamps.
- `0x7D` `LIB_SAVE`, `53 B`: persists staged or active RAM TSAN data to flash, with stable ID, slot hint, activation/loop/boot flags, expected CRC32, and epoch timestamp.
- `0x7E` `LIB_VERIFY`, `1 B slotIndex`: performs flash record CRC and TSAN readback validation.
- `0x7F` `LIB_SELECT`, `3 B`: stop, play once, play loop, or persist selection only.
- `0x80` `LIB_DELETE`, `1 B`: crash-safe tombstone delete.
- `0x81` `LIB_RENAME`, `30 B`: slot, UTF-8 name length, 24-byte name buffer, and update epoch.

The controller library uses the reserved SPIFFS partition, alternating A/B sectors, monotonic sequences, record CRC32, TSAN CRC32, and readback verification. It does not modify NVS or OTA partitions. The maximum logical slot count is derived from partition sector capacity and capped at 16 slots. The default 1.375 MiB SPIFFS partition provides 344 sectors: 2 control sectors plus up to 171 slot pairs, so the firmware reports no more than 16 usable library slots.

**Stable animation identity.** The 16-byte `stableId` in `0x7D LIB_SAVE` and the `0x7C LIB_META` chunks is the identity of a logical animation across phone and controller. The controller upserts on save: a save whose `stableId` matches an existing slot replaces that slot's stored content, name and playback flags. A re-save reports `skippedIdentical` only when the existing record is byte-identical (same ID, name, flags, package length and CRC32 confirmed by a full flash readback comparison); differing content under the same ID is rewritten, not skipped. Companion apps must derive the ID deterministically from the animation's preset identity (PulseShift Android uses `TwinSignalAnimationStableIds.forPreset(presetId)`, a SHA-256 based 32-hex-digit derivation), so a repeated save updates the existing phone backup and controller entry instead of minting duplicates. Note that because identity is per preset, a user-applied rename or playback change to the controller entry is replaced by the next save of the same preset. The shared identity is the contract that allows a phone backup entry to be re-uploaded to a replacement controller without creating a duplicate entry. PulseShift implements this as a one-tap restore for phone-backup-only entries (entries whose stable ID has no live controller flash slot, for example after the controller entry was deleted or the controller was replaced): the exact stored TSAN package bytes are re-staged in controller RAM over the `0x76`-`0x79` upload opcodes, saved to flash with `0x7D LIB_SAVE` under the entry's stable ID, and reported as restored only after the controller confirms the flash save (including its `readbackVerified` flag) and the `0x7E LIB_VERIFY` flash readback/CRC verification; a failed or unconfirmed stage is surfaced as an error and never reported as restored. A restore also starts the restored animation immediately: it plays, loops, and is saved with the boot-persist flag so it plays after controller reboot. The phone backup entry is never modified by a restore, and the phone backup survives controller deletion and controller replacement. Minting fresh random IDs per save is a protocol misuse that silently consumes controller slots with duplicate entries.


---

## 9. Startup Effect Range and Durations (Protocol v3.8)

Protocol v3.8 extends the `startupEffect` field of `LIGHTING_EXT` (offset `4`, unchanged byte) from `0..9` to `0..29` and adds `TS_FEATURE_STARTUP_EFFECTS_30` (`0x00040000u`). It is an additive change: no opcode, UUID, characteristic length, auth rule, OTA verification step, command header or MAC changes, and the meaning of IDs `0..9` is untouched.

**Duration model.** IDs `0..2` keep the original 1550 ms four-phase window. ID `3` (`Energy Spin-Up`) runs its full 6000 ms design timeline. IDs `4..29` run the per-style duration below. `animationSpeedPct` (50-200 %) scales the total duration and the internal phase offsets, so no style can freeze at any speed. Durations are base values at 100 %:

| ID | Name | ms | Source |
|---|---|---|---|
| 0 | Comet Fill | 1550 | TwinSignal v1.6 (unchanged) |
| 1 | Center Expand | 1550 | TwinSignal v1.6 (unchanged) |
| 2 | Pulse Wave | 1550 | TwinSignal v1.6 (unchanged) |
| 3 | Energy Spin-Up | 6000 | TwinSignal (full timeline) |
| 4 | Gatling Stretch | 6000 | Panigale |
| 5 | War Machine | 6000 | Panigale |
| 6 | Blade Storm | 6000 | Panigale |
| 7 | Predator Hunt | 6000 | Panigale |
| 8 | Glitch Storm | 6000 | Panigale |
| 9 | Thunder | 6000 | Panigale |
| 10 | Predator Slam | 2400 | Panigale |
| 11 | Glitch | 2700 | Panigale |
| 12 | Volley Fire | 2900 | Panigale |
| 13 | Rage Burst | 2400 | Panigale |
| 14 | Hyper Scan | 2700 | Panigale |
| 15 | Ignition Crank | 2900 | Panigale |
| 16 | Blade Cross | 2500 | Panigale |
| 17 | Lightning | 2500 | Panigale |
| 18 | Piston | 2700 | Panigale |
| 19 | Shutter Slam | 2500 | Panigale |
| 20 | Crossfire | 2900 | Panigale |
| 21 | Burst Fire | 3100 | Panigale |
| 22 | Twin Barrel | 3000 | Panigale |
| 23 | Ricochet | 2600 | Panigale |
| 24 | Katana Strike | 2400 | Panigale |
| 25 | Lock-On | 2650 | Panigale |
| 26 | Sniper | 2600 | Panigale |
| 27 | Caution Stripes | 2700 | Panigale |
| 28 | Impact | 2500 | Panigale |
| 29 | Corner Draw | 4700 | Panigale |

**Behaviour change clients must expect.** A style in `4..29` now plays for its own duration instead of the previous hard 1550 ms clamp. A brake press at any moment of that window still renders full brake in the same loop pass, and the cancellation latches.

**Additive compatibility matrix.**

| Firmware | App | Result |
|---|---|---|
| v3.7 and older | New app advertising v3.8 support | App sees no `0x00040000` bit, keeps the v3.7 list; IDs `10..29` are shown as unsupported and never written. IDs `0..9` behave exactly as before. |
| v3.8 | v3.7 and older app | App writes only IDs `0..9`, which keep their v3.7 meaning and frames. |
| v3.8 | v3.8 app | Full `0..29` range. |

Out-of-range values (`> 29`) are rejected by `validateTwinSignalConfig` and are never persisted; a stored legacy value above the range is migrated back to `0` (`Comet Fill`).