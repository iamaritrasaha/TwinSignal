# TwinSignal BLE Protocol v3.3 / v3.4 Specification

**Firmware Version:** `1.3.0` (`TWINSIGNAL_FW_VERSION_MAJOR=1`, `MINOR=3`, `PATCH=0`)  
**Protocol Version:** `3.4` (`TWINSIGNAL_BLE_PROTOCOL_MAJOR=3`, `TWINSIGNAL_BLE_PROTOCOL_MINOR=4`)  
**Scope:** Stage 2A & 2B (v3.3) — LED counts (`12..24` even), persistent custom RGB & animations, optional authentication (`Normal` vs `Protected`), NVS migration, and v3.4 transient hardware preview (`0x40`, `PREVIEW_STATE`), with backward compatibility for v3.1/v3.2 firmware.

---

## 1. GATT Services & Characteristics

Service UUID: `fe13d210-3d4f-4b9d-a21c-92782ecb4000` (characteristic UUIDs share `fe13d2xx-3d4f-4b9d-a21c-92782ecb4000`, suffixes `0011`–`001f`).

| Characteristic | UUID | Properties | Size | Notes |
|---|---|---|---|---|
| `LIVE_STATE` | `fe13d211-...` | READ \| NOTIFY | 20 B | 10 Hz live input/output state (`TwinSignalLiveStatePacket`). |
| `DIAGNOSTICS` | `fe13d212-...` | READ \| NOTIFY | 20 B | Reset reason, edge counters, NVS stats, OTA slot flags (`TwinSignalDiagnosticsPacket`). |
| `CONFIG_CMD` | `fe13d215-...` | WRITE | var (<=244 B) | v3 authenticated HMAC frames (and Normal-mode open frames `flags=0x01` for allowlisted basic ops); also carries OTA (`0x60`–`0x64`). |
| `CONFIG_RESULT` | `fe13d216-...` | READ \| NOTIFY | 20 B | Command ack/status (`TwinSignalConfigResultPacketV2`). |
| `CONFIG_SNAPSHOT` | `fe13d217-...` | READ | 28 B | Effective runtime configuration (`TwinSignalConfigSnapshotPacket`). |
| `CAPABILITIES` | `fe13d218-...` | READ | 20 B | Hardware family, `featureMask`, revision, firmware `1.3.0`, OTA flags, `securityFlags`, device counts (`TwinSignalCapabilitiesPacket`). |
| `DEVICE_IDENTITY` | `fe13d219-...` | READ | 16 B | Reports `productId=0x0002`, `hardwareFamily=0x02`, `protocolMajor=3`, `protocolMinor=4`, `firmware=1.3.0`. |
| `AUTH_CHALLENGE` | `fe13d21a-...` | READ | 127 B | Per-read single-use server nonce + ephemeral P-256 `serverPub[65]` + salts (`TwinSignalAuthChallengePacket`). |
| `AUTH_PROOF` | `fe13d21b-...` | WRITE | var | `TOKEN_AUTH` (69 B), `CLAIM_OWNER` (181 B), `PIN_PAIR` (159 B), `CHANGE_PIN` (126 B), `RECOVER_OWNER` (213 B). |
| `AUTH_STATUS` | `fe13d21c-...` | READ \| NOTIFY | 76 B | Handshake status, `sessionRole`, throttle counters, wrapped `deviceKey` (`TwinSignalAuthStatusPacket`). |
| `AUTH_DEVICES` | `fe13d21d-...` | READ | 4 + 42*N B | Authenticated-only list of up to 8 paired devices (`TwinSignalAuthorizedDevicesHeader` + entries). |
| `LIGHTING_EXT` *(v3.3)* | `fe13d21e-...` | READ | 32 B | Extended lighting speed, effect styles, and custom RGB snapshot (`TwinSignalLightingExtPacket`). |
| `PREVIEW_STATE` *(v3.4)* | `fe13d21f-...` | READ \| NOTIFY | 12 B | Transient hardware preview state, active scenario, end reason, elapsed ms, safety flags (`TwinSignalPreviewStatePacket`). |

### Backward Compatibility Rule
Clients **must** discover `LIGHTING_EXT` (`...d21e`) and `PREVIEW_STATE` (`...d21f`) optionally and check `Capabilities.featureMask` and `Capabilities.securityFlags` rather than assuming `protocolMinor >= 3` or failing discovery when newer characteristics are absent (v3.1/v3.2 firmware).

---

## 2. Capability & Security Flags (`TwinSignalCapabilitiesPacket`, 20 B)

### `featureMask` bits added in v3.3 / v3.4
- `0x0400` (`TS_FEATURE_CUSTOM_RGB`): Persistent RGB per lighting role (`0x15`).
- `0x0800` (`TS_FEATURE_ANIMATION_CONFIG`): Configurable speed & effect styles (`0x16`).
- `0x1000` (`TS_FEATURE_OPTIONAL_AUTH`): Supports Normal/Protected security mode switching (`0x34`).
- `0x2000` (`TS_FEATURE_LED_COUNT_12_24`): Enforces even LED counts `{12, 14, 16, 18, 20, 22, 24}`.
- `TS_FEATURE_MASK_V3_3 = 0x00003FFFu`.
- `0x4000` (`TS_FEATURE_HARDWARE_PREVIEW`, v3.4): Transient live hardware preview (`0x40`, `PREVIEW_STATE`).
- `TS_FEATURE_MASK_V3_4 = 0x00007FFFu`.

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
| `4` | `u8` | `startupEffect` | `0=CometFill`, `1=CenterExpand`, `2=PulseWave` (default `0`) |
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

> Notes:
> - `0x51` (`TS_OP_RESTART_DEVICE`) requires an authenticated session (`TWINSIGNAL_ALLOW_OPEN_RESTART=0` default) even in Normal mode, preventing unauthenticated BLE peers from rebooting the controller.
> - Changing the Owner PIN uses `TS_AUTH_OP_CHANGE_PIN` (`authOp = 4`) on `AUTH_PROOF` (`fe13d21b-...`), not opcode `0x33`.
> - Production firmware rejects unsigned OTA packages (`flags = 0x01`) unless compiled with `-DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1`.
> - Autonomous lighting (tail, brake GPIO3, indicators GPIO0/1, startup sequence) runs continuously on the controller regardless of BLE connection or authentication state.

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
