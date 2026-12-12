# TwinSignal BLE Protocol v3.3 Specification

**Firmware Version:** `1.3.0` (`TWINSIGNAL_FW_VERSION_MAJOR=1`, `MINOR=3`, `PATCH=0`)  
**Protocol Version:** `3.3` (`TWINSIGNAL_BLE_PROTOCOL_MAJOR=3`, `TWINSIGNAL_BLE_PROTOCOL_MINOR=3`)  
**Scope:** Stage 2A & 2B additions — LED counts (`12..24` even), persistent custom RGB & animations, optional authentication (`Normal` vs `Protected`), NVS migration, and backward compatibility with v3.1/v3.2 firmware.

---

## 1. GATT Services & Characteristics

Service UUID: `fe13d21e-3d4f-4b9d-a21c-92782ecb0000` (unchanged).

| Characteristic | UUID | Properties | Size | Notes |
|---|---|---|---|---|
| `DEVICE_IDENTITY` | `...0001` | READ | 16 B | Reports `protocolMajor=3`, `protocolMinor=3`, `firmware=1.3.0`. |
| `CAPABILITIES` | `...0002` | READ | 20 B | Unchanged 20 B layout; adds `TS_SECURITY_OPTIONAL_AUTH` and v3.3 feature bits. |
| `CONFIG_SNAPSHOT` | `...1000` | READ \| NOTIFY | 28 B | Unchanged 28 B layout for v3.1/v3.2 compatibility. |
| `LIVE_TELEMETRY` | `...1001` | READ \| NOTIFY | 12 B | Unchanged. |
| `COMMAND` | `...2000` | WRITE \| WRITE_NR | var | Supports authenticated v3 HMAC frames and Normal-mode unauthenticated basic config frames (`flag=0x01`). |
| `COMMAND_ACK` | `...2001` | READ \| NOTIFY | 16 B | Unchanged. |
| `DIAGNOSTICS` | `...1002` | READ \| NOTIFY | 28 B | Unchanged. |
| `OTA_DATA` | `...3000` | WRITE \| WRITE_NR | var | Unchanged (Protected/Owner gated). |
| `OTA_STATUS` | `...3001` | READ \| NOTIFY | 20 B | Unchanged. |
| `AUTH_CHALLENGE` | `...4000` | READ \| NOTIFY | 48 B | Unchanged (`0x00`..`0xFF` ECDH/nonce). |
| `AUTH_RESPONSE` | `...4001` | WRITE | var | Unchanged. |
| `AUTH_STATUS` | `...4002` | READ \| NOTIFY | 20 B | Unchanged. |
| `LIGHTING_EXT` *(new)* | `fe13d21e-3d4f-4b9d-a21c-92782ecb4000` | READ \| NOTIFY | 32 B | Optional v3.3 extended lighting/RGB/animation snapshot. |

### Backward Compatibility Rule
Clients **must** discover `LIGHTING_EXT` optionally and check `Capabilities.featureMask` and `Capabilities.securityFlags` rather than assuming `protocolMinor >= 3` or failing discovery when `LIGHTING_EXT` is absent (v3.1/v3.2 firmware).

---

## 2. Capability & Security Flags (`TwinSignalCapabilitiesPacket`, 20 B)

### `featureMask` bits added in v3.3
- `0x0400` (`TS_FEATURE_CUSTOM_RGB`): Persistent RGB per lighting role (`0x15`).
- `0x0800` (`TS_FEATURE_ANIMATION_CONFIG`): Configurable speed & effect styles (`0x16`).
- `0x1000` (`TS_FEATURE_OPTIONAL_AUTH`): Supports Normal/Protected security mode switching (`0x34`).
- `0x2000` (`TS_FEATURE_LED_COUNT_12_24`): Enforces even LED counts `{12, 14, 16, 18, 20, 22, 24}`.
- `TS_FEATURE_MASK_V3_3 = 0x3FFF`.

### `securityFlags`
- `0x01` (`TS_SECURITY_AUTH_REQUIRED`): Set in **Protected** mode (`authMode == 1`); cleared in **Normal** mode (`authMode == 0`).
- `0x02` (`TS_SECURITY_OWNER_CLAIMED`): Set when an Owner PIN has been claimed.
- `0x04` (`TS_SECURITY_PIN_LOCKED_OUT`): Set while failed-PIN backoff is active.
- `0x08` (`TS_SECURITY_RECOVERY_CONFIGURED`): Always set (`1`).
- `0x10` (`TS_SECURITY_ENROLLMENT_OPEN`): Set during Owner-opened device pairing window.
- `0x20` (`TS_SECURITY_REBIND_ALLOWED`): Set when device rebind is enabled.
- `0x40` (`TS_SECURITY_OTA_OWNER_ONLY`): Preserved (`1`).
- `0x80` (`TS_SECURITY_OPTIONAL_AUTH`): Always set on v3.3 firmware to advertise Normal/Protected support.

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
| `6..8` | `u8[3]` | `tailRgb` | Default `(150, 0, 0)`; safety: `r >= 40 && g <= r/3 && b <= r/3` |
| `9..11` | `u8[3]` | `brakeRgb` | Default `(255, 0, 0)`; safety: `r >= 128 && g <= r/3 && b <= r/3` |
| `12..14` | `u8[3]` | `leftIndRgb` | Default `(255, 110, 0)`; safety: `r >= 128 && b <= 64` |
| `15..17` | `u8[3]` | `rightIndRgb` | Default `(255, 110, 0)`; safety: `r >= 128 && b <= 64` |
| `18..20` | `u8[3]` | `passRgb` | Default `(255, 255, 255)`; safety: `r > 0 || g > 0 || b > 0` |
| `21..23` | `u8[3]` | `startupRgb` | Default `(255, 110, 0)`; safety: `r > 0 || g > 0 || b > 0` |
| `24..27` | `u32` | `configRevision` | Synchronized with `CONFIG_SNAPSHOT.configRevision` |
| `28..31` | `u8[4]` | `reserved` | Zero (`0`) |

---

## 4. Command Framing & Opcodes

v3 command frame header (9 bytes + payload + 16-byte MAC slot):
`protoMajor(3) | opcode | counter(u32 LE) | payloadLen(u16 LE) | flags | payload... | macOrZero16`

- **Authenticated HMAC frame (`flags = 0x00`)**: Always accepted when session HMAC + replay counter pass, in both Normal and Protected modes. Required for all commands in Protected mode and always required for security/OTA operations.
- **Normal-mode Open frame (`flags = 0x01`, `TS_CMD_FLAG_OPEN_NORMAL`)**: Accepted **only** when `authMode == Normal (0)` AND opcode is in the basic-configuration allowlist (`0x10..0x16, 0x20, 0x21, 0x51`). Keeps the fixed 16-byte MAC slot zero-filled for uniform frame framing.

### Complete Command Behavior Matrix (Normal vs Protected Mode)

| Opcode | Name | Payload | Normal Mode (`authMode=0`) | Protected Mode (`authMode=1`) |
|---|---|---|---|---|
| `0x10` | `SET_BRIGHTNESS` | `u8 brightness (25..255)` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x11` | `SET_PIXEL_COUNTS` | `u8 left, u8 right` (`12,14,16,18,20,22,24`) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x12` | `SET_ORIENTATION` | `u8 leftReverse, u8 rightReverse` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x13` | `SET_INDICATOR_TIMING` | `u16 periodMs, u16 onMs, u16 sweepMs, u16 fadeMs` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x14` | `SET_BRAKE_STARTUP` | `u16 strobeMs, u16 strobeStepMs, u8 startup, u8 skipOnBrake` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x15` | `SET_RGB_CONFIG` | `18 B` (`tail[3], brake[3], left[3], right[3], pass[3], startup[3]`) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x16` | `SET_ANIMATION_CONFIG` | `5 B` (`speedPct, indEff, brakeEff, startupEff, passEff`) | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x20` | `SAVE_CONFIG_NVS` | `0 B` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x21` | `RESTORE_DEFAULTS` | `0 B` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x30` | `OPEN_ENROLLMENT` | `u16 windowSec` | **Owner session required** | **Owner session required** |
| `0x31` | `CLOSE_ENROLLMENT` | `0 B` | **Owner session required** | **Owner session required** |
| `0x32` | `REVOKE_DEVICE` | `u32 deviceIdHash` / `u8 index` | **Owner session required** | **Owner session required** |
| `0x33` | `CHANGE_PIN` | PIN update payload | **Owner session required** | **Owner session required** |
| `0x34` | `SET_AUTH_MODE` | `u8 mode` (`0=Normal, 1=Protected`) | **Owner session required** (requires claimed Owner) | **Owner session required** |
| `0x51` | `REQUEST_RESTART` | `0 B` | **Allowed** (Open or Auth session) | Owner or Device session |
| `0x60` | `OTA_BEGIN` | `u32 size, u32 crc32, ...` | **Owner session required** | **Owner session required** |
| `0x61` | `OTA_DATA_COMMIT` | chunk commit | **Owner session required** | **Owner session required** |
| `0x62` | `OTA_END` | `0 B` | **Owner session required** | **Owner session required** |
| `0x63` | `OTA_ABORT` | `0 B` | Owner or Device session | Owner or Device session |
| `0x64` | `OTA_CONFIRM` | `0 B` | **Owner session required** | **Owner session required** |

> Autonomous lighting (tail, brake GPIO3, indicators GPIO0/1, startup sequence) runs continuously on the controller regardless of BLE connection or authentication state.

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
  - Recovery (`AUTH_CHALLENGE` / `AUTH_RESPONSE` factory/PIN reset) remains enabled and functional in Protected Mode.
