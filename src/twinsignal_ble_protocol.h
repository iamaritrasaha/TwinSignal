// TwinSignal BLE & Runtime Configuration Protocol v3 (Owner Claim, Key Recovery & Custom Animation)
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
#include <stddef.h>

#define TWINSIGNAL_FW_VERSION_MAJOR 1
#define TWINSIGNAL_FW_VERSION_MINOR 7
// 1.7.1: fixes the CAPABILITIES featureMask, which 1.7.0 still published as the
// v3.7 mask (0x0003FFFF) although the firmware already spoke protocol 3.8, so
// TS_FEATURE_STARTUP_EFFECTS_30 (0x00040000) was never advertised and the
// companion app kept startup effects 10..29 disabled. Protocol minor stays 8:
// no opcode, packet, UUID, auth, OTA or NVS change.
#define TWINSIGNAL_FW_VERSION_PATCH 1

#define TWINSIGNAL_BLE_PROTOCOL_MAJOR 3
// v3.8 (minor 8): additive startup-effect catalogue 0..29 plus per-effect
// startup durations and the TS_FEATURE_STARTUP_EFFECTS_30 capability bit.
// No opcode, packet struct, UUID, auth, OTA or NVS change.
#define TWINSIGNAL_BLE_PROTOCOL_MINOR 8

#define TWINSIGNAL_PRODUCT_ID       0x0002
#define TWINSIGNAL_HARDWARE_FAMILY  0x02 // ESP32-C3

#define TWINSIGNAL_BLE_DEVICE_NAME  "TwinSignal"
#define TWINSIGNAL_BLE_SERVICE_UUID "fe13d210-3d4f-4b9d-a21c-92782ecb4000"

#define TWINSIGNAL_CHAR_LIVE_STATE_UUID      "fe13d211-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_DIAGNOSTICS_UUID     "fe13d212-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_CONFIG_CMD_UUID      "fe13d215-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_CONFIG_RESULT_UUID   "fe13d216-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_CONFIG_SNAPSHOT_UUID "fe13d217-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_CAPABILITIES_UUID    "fe13d218-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_DEVICE_IDENTITY_UUID "fe13d219-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_AUTH_CHALLENGE_UUID  "fe13d21a-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_AUTH_PROOF_UUID      "fe13d21b-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_AUTH_STATUS_UUID     "fe13d21c-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_AUTH_DEVICES_UUID    "fe13d21d-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_LIGHTING_EXT_UUID    "fe13d21e-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_PREVIEW_STATE_UUID   "fe13d21f-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_ANIMATION_CAPS_UUID  "fe13d220-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_ANIMATION_STATE_UUID "fe13d221-3d4f-4b9d-a21c-92782ecb4000"

#define TWINSIGNAL_AUTH_KEY_BYTES            32
#define TWINSIGNAL_AUTH_SALT_BYTES           16
#define TWINSIGNAL_AUTH_NONCE_BYTES          16
#define TWINSIGNAL_AUTH_CLIENT_ID_BYTES      16
#define TWINSIGNAL_AUTH_PUBKEY_BYTES         65
#define TWINSIGNAL_AUTH_PROOF_BYTES          32
#define TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES 16
#define TWINSIGNAL_AUTH_CMD_MAC_BYTES        16
#define TWINSIGNAL_AUTH_LABEL_MAX_BYTES      24
#define TWINSIGNAL_AUTH_PIN_LENGTH           6
#define TWINSIGNAL_AUTH_PBKDF2_ITERS         4096
#define TWINSIGNAL_MAX_AUTHORIZED_DEVICES    8
#define TWINSIGNAL_CMD_V3_HEADER_BYTES       9
#define TWINSIGNAL_CMD_V3_MAX_PAYLOAD        219

enum TwinSignalDeviceRole : uint8_t {
  TS_ROLE_NONE   = 0,
  TS_ROLE_DEVICE = 1,
  TS_ROLE_OWNER  = 2
};

enum TwinSignalAuthOp : uint8_t {
  TS_AUTH_OP_TOKEN_AUTH    = 1,
  TS_AUTH_OP_CLAIM_OWNER   = 2,
  TS_AUTH_OP_PIN_PAIR      = 3,
  TS_AUTH_OP_CHANGE_PIN    = 4,
  TS_AUTH_OP_RECOVER_OWNER = 5
};

enum TwinSignalAuthStatus : uint8_t {
  TS_AUTH_OK              = 0,
  TS_AUTH_UNCLAIMED       = 1,
  TS_AUTH_ALREADY_CLAIMED = 2,
  TS_AUTH_PAIRING_CLOSED  = 3,
  TS_AUTH_BAD_PIN         = 4,
  TS_AUTH_BAD_RECOVERY    = 5,
  TS_AUTH_LOCKED_OUT      = 6,
  TS_AUTH_UNKNOWN_TOKEN   = 7,
  TS_AUTH_BAD_PROOF       = 8,
  TS_AUTH_EXPIRED         = 9,
  TS_AUTH_REPLAY          = 10,
  TS_AUTH_DEVICE_LIMIT    = 11,
  TS_AUTH_OWNER_REQUIRED  = 12,
  TS_AUTH_UNAUTHORIZED    = 13,
  TS_AUTH_INVALID_FRAME   = 14,
  TS_AUTH_STORAGE_ERROR   = 15,
  TS_AUTH_PENDING         = 16
};

enum TwinSignalAuthChallengeFlag : uint8_t {
  TS_CHALLENGE_OWNER_CLAIMED     = 0x01,
  TS_CHALLENGE_ENROLLMENT_OPEN   = 0x02,
  TS_CHALLENGE_LOCKED_OUT        = 0x04,
  TS_CHALLENGE_CLAIM_IN_PROGRESS = 0x08,
  TS_CHALLENGE_RECOVERY_SET      = 0x10
};

enum TwinSignalSecurityFlag : uint8_t {
  TS_SECURITY_AUTH_REQUIRED      = 0x01,
  TS_SECURITY_OWNER_CLAIMED      = 0x02,
  TS_SECURITY_ENROLLMENT_OPEN    = 0x04,
  TS_SECURITY_LOCKED_OUT         = 0x08,
  TS_SECURITY_HAS_PAIRED_DEVICES = 0x10,
  TS_SECURITY_RECOVERY_SET       = 0x20,
  TS_SECURITY_OTA_OWNER_ONLY     = 0x40, // new in v3.2: OTA write path is owner-gated
  TS_SECURITY_OPTIONAL_AUTH      = 0x80  // new in v3.3: Normal / Protected auth modes supported
};

enum TwinSignalAuthMode : uint8_t {
  TS_AUTH_MODE_NORMAL    = 0,
  TS_AUTH_MODE_PROTECTED = 1
};

enum TwinSignalFeatureMask : uint32_t {
  TS_FEATURE_CUSTOM_RGB       = 0x00000400u,
  TS_FEATURE_ANIMATION_CONFIG = 0x00000800u,
  TS_FEATURE_OPTIONAL_AUTH    = 0x00001000u,
  TS_FEATURE_LED_COUNT_12_24  = 0x00002000u,
  TS_FEATURE_MASK_V3_3        = 0x00003FFFu,
  TS_FEATURE_HARDWARE_PREVIEW = 0x00004000u,
  TS_FEATURE_MASK_V3_4        = TS_FEATURE_MASK_V3_3 | TS_FEATURE_HARDWARE_PREVIEW,
  TS_FEATURE_AUTONOMOUS_ANIMATION = 0x00008000u,
  TS_FEATURE_MASK_V3_5        = TS_FEATURE_MASK_V3_4 | TS_FEATURE_AUTONOMOUS_ANIMATION,
  TS_FEATURE_CUSTOM_ANIMATION = 0x00010000u,
  TS_FEATURE_MASK_V3_6        = TS_FEATURE_MASK_V3_5 | TS_FEATURE_CUSTOM_ANIMATION,
  TS_FEATURE_CUSTOM_ANIM_LIBRARY = 0x00020000u,
  TS_FEATURE_MASK_V3_7        = TS_FEATURE_MASK_V3_6 | TS_FEATURE_CUSTOM_ANIM_LIBRARY,
  // v3.8: startup styles 10..29 with per-effect durations. 0x00020000 is taken
  // by CUSTOM_ANIM_LIBRARY (v3.7), so the first free bit is 0x00040000.
  TS_FEATURE_STARTUP_EFFECTS_30 = 0x00040000u,
  TS_FEATURE_MASK_V3_8        = TS_FEATURE_MASK_V3_7 | TS_FEATURE_STARTUP_EFFECTS_30
};

// ---------------------------------------------------------------------------
// Published capability surface: the single source of truth.
//
// TWINSIGNAL_PUBLISHED_FEATURE_MASK is the exact featureMask value the firmware
// publishes in the CAPABILITIES characteristic. The protocol header, the ESP32
// runtime (twinsignalEncodeCapabilitiesPacket, used by publishSnapshotAndCaps)
// and the host golden tests all read this one constant, so the negotiated
// feature surface can no longer lag behind the protocol version the way it did
// in 1.7.0 (protocol minor 8 reported, v3.7 mask advertised). The companion
// app's contract test pins the same bytes via test/fixtures/capabilities_v3_8.hex.
// ---------------------------------------------------------------------------
inline constexpr uint32_t TWINSIGNAL_PUBLISHED_FEATURE_MASK = TS_FEATURE_MASK_V3_8;

// The published mask and the protocol minor can never disagree again: any
// protocol minor that promises the extended startup-effect catalogue must
// advertise its capability bit, and the mask may never contain bits outside
// the newest named mask.
static_assert((TWINSIGNAL_BLE_PROTOCOL_MINOR < 8u) ||
                  ((TWINSIGNAL_PUBLISHED_FEATURE_MASK & TS_FEATURE_STARTUP_EFFECTS_30) != 0u),
              "protocol minor 8+ must advertise TS_FEATURE_STARTUP_EFFECTS_30");
static_assert((TWINSIGNAL_PUBLISHED_FEATURE_MASK & ~TS_FEATURE_MASK_V3_8) == 0u,
              "published feature mask must not contain bits unknown to the protocol header");

enum TwinSignalCommandHeaderFlag : uint8_t {
  TS_CMD_FLAG_NONE        = 0x00,
  TS_CMD_FLAG_OPEN_NORMAL = 0x01
};

enum TwinSignalIndicatorEffect : uint8_t {
  TS_IND_EFFECT_SWEEP = 0,
  TS_IND_EFFECT_SOLID = 1,
  TS_IND_EFFECT_PULSE = 2
};

enum TwinSignalBrakeEffect : uint8_t {
  TS_BRAKE_EFFECT_STROBE_SOLID = 0,
  TS_BRAKE_EFFECT_SOLID        = 1,
  TS_BRAKE_EFFECT_PULSE_HOLD   = 2
};

enum TwinSignalStartupEffect : uint8_t {
  TS_STARTUP_EFFECT_COMET_FILL    = 0,
  TS_STARTUP_EFFECT_CENTER_EXPAND = 1,
  TS_STARTUP_EFFECT_PULSE_WAVE    = 2,
  // IDs 0..2 keep the original 4-phase 1550 ms startup geometry.
  // IDs 3..9 keep their existing meaning but now run their full native 6000 ms
  // timeline instead of being compressed into 1550 ms (v3.8).
  TS_STARTUP_EFFECT_ENERGY_SPINUP   = 3,
  TS_STARTUP_EFFECT_GATLING_STRETCH = 4,
  TS_STARTUP_EFFECT_WAR_MACHINE     = 5,
  TS_STARTUP_EFFECT_BLADE_STORM     = 6,
  TS_STARTUP_EFFECT_PREDATOR_HUNT   = 7,
  TS_STARTUP_EFFECT_GLITCH_STORM    = 8,
  TS_STARTUP_EFFECT_THUNDER         = 9,
  // v3.8 additive catalogue (IDs 10..29). Ported verbatim from the Panigale
  // sketch STARTS[] table with their original timelines and decay values.
  TS_STARTUP_EFFECT_PREDATOR_SLAM   = 10,
  TS_STARTUP_EFFECT_GLITCH          = 11,
  TS_STARTUP_EFFECT_VOLLEY_FIRE     = 12,
  TS_STARTUP_EFFECT_RAGE_BURST      = 13,
  TS_STARTUP_EFFECT_HYPER_SCAN      = 14,
  TS_STARTUP_EFFECT_IGNITION_CRANK  = 15,
  TS_STARTUP_EFFECT_BLADE_CROSS     = 16,
  TS_STARTUP_EFFECT_LIGHTNING       = 17,
  TS_STARTUP_EFFECT_PISTON          = 18,
  TS_STARTUP_EFFECT_SHUTTER_SLAM    = 19,
  TS_STARTUP_EFFECT_CROSSFIRE       = 20,
  TS_STARTUP_EFFECT_BURST_FIRE      = 21,
  TS_STARTUP_EFFECT_TWIN_BARREL     = 22,
  TS_STARTUP_EFFECT_RICOCHET        = 23,
  TS_STARTUP_EFFECT_KATANA_STRIKE   = 24,
  TS_STARTUP_EFFECT_LOCK_ON         = 25,
  TS_STARTUP_EFFECT_SNIPER          = 26,
  TS_STARTUP_EFFECT_CAUTION_STRIPES = 27,
  TS_STARTUP_EFFECT_IMPACT          = 28,
  TS_STARTUP_EFFECT_CORNER_DRAW     = 29
};

inline constexpr uint8_t TS_STARTUP_EFFECT_MAX = TS_STARTUP_EFFECT_CORNER_DRAW;

enum TwinSignalPassEffect : uint8_t {
  TS_PASS_EFFECT_DOUBLE_FLASH = 0,
  TS_PASS_EFFECT_SWEEP_FLASH  = 1,
  TS_PASS_EFFECT_SOLID_FLASH  = 2
};

inline constexpr uint16_t TWINSIGNAL_MIN_PIXELS = 12u;
inline constexpr uint16_t TWINSIGNAL_MAX_PIXELS = 24u;
inline constexpr uint16_t TWINSIGNAL_DEFAULT_PIXELS = 12u;
inline constexpr uint8_t TWINSIGNAL_MIN_BRIGHTNESS = 25u;
inline constexpr uint8_t TWINSIGNAL_MIN_ANIMATION_SPEED_PCT = 50u;
inline constexpr uint8_t TWINSIGNAL_MAX_ANIMATION_SPEED_PCT = 200u;
inline constexpr uint8_t TWINSIGNAL_DEFAULT_ANIMATION_SPEED_PCT = 100u;

struct TwinSignalRgb {
  uint8_t r;
  uint8_t g;
  uint8_t b;
};

inline constexpr bool operator==(const TwinSignalRgb& a, const TwinSignalRgb& b) {
  return a.r == b.r && a.g == b.g && a.b == b.b;
}

inline constexpr bool operator!=(const TwinSignalRgb& a, const TwinSignalRgb& b) {
  return !(a == b);
}

inline constexpr TwinSignalRgb TWINSIGNAL_DEFAULT_TAIL_RGB      = {128u, 0u, 0u};
inline constexpr TwinSignalRgb TWINSIGNAL_DEFAULT_BRAKE_RGB     = {255u, 0u, 0u};
inline constexpr TwinSignalRgb TWINSIGNAL_DEFAULT_INDICATOR_RGB = {255u, 105u, 0u};
inline constexpr TwinSignalRgb TWINSIGNAL_DEFAULT_PASS_RGB      = {255u, 255u, 255u};
inline constexpr TwinSignalRgb TWINSIGNAL_DEFAULT_STARTUP_RGB   = {255u, 0u, 0u};

inline constexpr bool isValidTwinSignalLedCount(uint16_t count) {
  return count >= TWINSIGNAL_MIN_PIXELS && count <= TWINSIGNAL_MAX_PIXELS && (count % 2u) == 0u;
}

inline uint16_t normalizeTwinSignalLedCount(uint16_t count) {
  if (count <= TWINSIGNAL_MIN_PIXELS) return TWINSIGNAL_MIN_PIXELS;
  if (count >= TWINSIGNAL_MAX_PIXELS) return TWINSIGNAL_MAX_PIXELS;
  return static_cast<uint16_t>(count & ~1u);
}

enum TwinSignalAuthorizedDeviceFlag : uint8_t {
  TS_DEVICE_FLAG_CURRENT_SESSION = 0x01,
  TS_DEVICE_FLAG_IS_OWNER        = 0x02
};

enum TwinSignalLiveDiagFlag : uint8_t {
  TS_LIVE_DIAG_BRAKE_RAW_ACTIVE   = 0x01,
  TS_LIVE_DIAG_BRAKE_DEB_ACTIVE   = 0x02,
  TS_LIVE_DIAG_BRAKE_PIN_HIGH     = 0x04,
  TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH  = 0x08,
  TS_LIVE_DIAG_LEFT_RAW_ACTIVE    = 0x10,
  TS_LIVE_DIAG_RIGHT_RAW_ACTIVE   = 0x20,
  TS_LIVE_DIAG_PREVIEW_ACTIVE     = 0x40,
  TS_LIVE_DIAG_VALID              = 0x80
};

enum TwinSignalDiagnosticsFlag : uint8_t {
  TS_DIAG_PREVIEW_ACTIVE      = 0x08,
  TS_DIAG_BRAKE_INPUT_KNOWN   = 0x10,
  TS_DIAG_BRAKE_INPUT_ENABLED = 0x20
};

#define TWINSIGNAL_OTA_MAX_PACKAGE_BYTES 0x140000 // 1280 KiB slot

// ESP app image header validation for incoming OTA packages.
#define TWINSIGNAL_OTA_IMAGE_MAGIC          0xE9
#define TWINSIGNAL_OTA_IMAGE_CHIP_ID        0x0005 // ESP_CHIP_ID_ESP32_C3
#define TWINSIGNAL_OTA_IMAGE_CHIP_ID_OFFSET 12

// Dedicated TwinSignal OTA ECDSA P-256 public key (SEC1 uncompressed, 65 bytes).
static constexpr uint8_t TWINSIGNAL_OTA_PUBLIC_KEY[65] = {
  0x04,
  0xC8, 0x58, 0x99, 0xA4, 0x9A, 0xDE, 0xF4,
  0x3D, 0xA1, 0xD8, 0xDF, 0x44, 0x24, 0x7D, 0x9A,
  0x97, 0x46, 0xF4, 0x55, 0x95, 0x4C, 0x54, 0x3C,
  0xF8, 0x16, 0x98, 0x03, 0xAC, 0xEC, 0x40, 0xBA,
  0xEF, 0x0F, 0x81, 0xA6, 0xEF, 0xFA, 0x63, 0xDB,
  0xAC, 0xBD, 0x6C, 0x87, 0xFE, 0x5E, 0x1B, 0xA9,
  0x4E, 0xD0, 0xF5, 0x93, 0xAB, 0x5E, 0x4F, 0x33,
  0xE0, 0xB0, 0x84, 0x05, 0x9F, 0x68, 0xA1, 0xEA, 0x93
};

enum TwinSignalConfigOpcode : uint8_t {
  TS_OP_SET_BRIGHTNESS       = 0x10,
  TS_OP_SET_STRIP_CONFIG     = 0x11,
  TS_OP_SET_INDICATOR_TIME   = 0x12,
  TS_OP_SET_BRAKE_STROBE     = 0x13,
  TS_OP_SET_STARTUP_OPTIONS  = 0x14,
  TS_OP_SET_RGB_CONFIG       = 0x15, // v3.3: 18B (6 x RGB3: tail, brake, leftInd, rightInd, pass, startup)
  TS_OP_SET_ANIMATION_CONFIG = 0x16, // v3.3: 5B (speedPct, indEffect, brakeEffect, startupEffect, passEffect)
  TS_OP_SAVE_CONFIG          = 0x20,
  TS_OP_RESTORE_DEFAULTS     = 0x21,
  TS_OP_SET_ENROLLMENT_WIN   = 0x30, // Owner-only: 1B payload (1=open 60s, 0=close)
  TS_OP_REVOKE_DEVICE        = 0x31, // Owner-only: 16B clientId (non-owner devices)
  TS_OP_REVOKE_OTHER_DEVICES = 0x32, // Owner-only: revokes all non-owner devices
  TS_OP_RENAME_DEVICE        = 0x33, // Owner-only: 16B clientId + 1B labelLen + 24B label
  TS_OP_SET_AUTH_MODE        = 0x34, // Owner-only (v3.3): 1B mode (0=Normal, 1=Protected)
  TS_OP_HARDWARE_PREVIEW     = 0x40, // v3.4: versioned, transient preview actions
  TS_OP_RESTART_DEVICE       = 0x51,
  TS_OP_OTA_BEGIN            = 0x60,
  TS_OP_OTA_DATA             = 0x61,
  TS_OP_OTA_END              = 0x62,
  TS_OP_OTA_ABORT            = 0x63,
  TS_OP_OTA_CONFIRM          = 0x64,
  TS_OP_ANIMATION_BEGIN      = 0x70,
  TS_OP_ANIMATION_CHUNK      = 0x71,
  TS_OP_ANIMATION_COMMIT     = 0x72,
  TS_OP_ANIMATION_START      = 0x73,
  TS_OP_ANIMATION_STOP       = 0x74,
  TS_OP_ANIMATION_STATUS     = 0x75,
  TS_OP_CUSTOM_ANIM_BEGIN    = 0x76, // v3.6: 6B (transferId:u16, totalLength:u16, chunkBytes:u16)
  TS_OP_CUSTOM_ANIM_DATA     = 0x77, // v3.6: 4B + data (transferId:u16, chunkIndex:u16, data[1..215])
  TS_OP_CUSTOM_ANIM_COMMIT   = 0x78, // v3.6: 2B (transferId:u16)
  TS_OP_CUSTOM_ANIM_CANCEL   = 0x79, // v3.6: 0B (abort staging transfer)
  TS_OP_CUSTOM_ANIM_LIB_CAPACITY = 0x7A, // v3.7: 0B -> capacity & active state
  TS_OP_CUSTOM_ANIM_LIB_LIST     = 0x7B, // v3.7: 1B (pageIndex) -> occupied/corrupt bitmasks
  TS_OP_CUSTOM_ANIM_LIB_META     = 0x7C, // v3.7: 2B (slotIndex, chunkIndex) -> 8B slot metadata chunk
  TS_OP_CUSTOM_ANIM_LIB_SAVE     = 0x7D, // v3.7: 53B -> persist staged or active RAM package to flash
  TS_OP_CUSTOM_ANIM_LIB_VERIFY   = 0x7E, // v3.7: 1B (slotIndex) -> readback CRC & TSAN verify
  TS_OP_CUSTOM_ANIM_LIB_SELECT   = 0x7F, // v3.7: 3B (slotIndex, action, playbackFlags) -> play/loop/stop/persist
  TS_OP_CUSTOM_ANIM_LIB_DELETE   = 0x80, // v3.7: 1B (slotIndex) -> crash-safe tombstone delete
  TS_OP_CUSTOM_ANIM_LIB_RENAME   = 0x81  // v3.7: 30B (slotIndex, nameLen, name[24], updatedEpochSec)
};

enum TwinSignalCustomAnimLibAction : uint8_t {
  TS_CUSTOM_ANIM_ACTION_STOP                = 0,
  TS_CUSTOM_ANIM_ACTION_PLAY_ONCE           = 1,
  TS_CUSTOM_ANIM_ACTION_PLAY_LOOP           = 2,
  TS_CUSTOM_ANIM_ACTION_SELECT_PERSIST_ONLY = 3
};

// Mandatory Pass activation truth rule: active ONLY when all three inputs are active.
inline constexpr bool twinsignalIsPassActive(bool leftIndicator, bool rightIndicator, bool brake) {
  return leftIndicator && rightIndicator && brake;
}

// OTA writes, animation changes, and security management require an OWNER
// session. OTA_ABORT and animation status remain available to authorized
// sessions. The dispatcher and host tests share this policy function.
inline bool twinsignalOpRequiresOwnerSession(uint8_t opcode) {
  switch (opcode) {
    case TS_OP_OTA_BEGIN:
    case TS_OP_OTA_DATA:
    case TS_OP_OTA_END:
    case TS_OP_OTA_CONFIRM:
    case TS_OP_ANIMATION_BEGIN:
    case TS_OP_ANIMATION_CHUNK:
    case TS_OP_ANIMATION_COMMIT:
    case TS_OP_ANIMATION_START:
    case TS_OP_ANIMATION_STOP:
    case TS_OP_CUSTOM_ANIM_BEGIN:
    case TS_OP_CUSTOM_ANIM_DATA:
    case TS_OP_CUSTOM_ANIM_COMMIT:
    case TS_OP_CUSTOM_ANIM_CANCEL:
    case TS_OP_CUSTOM_ANIM_LIB_CAPACITY:
    case TS_OP_CUSTOM_ANIM_LIB_LIST:
    case TS_OP_CUSTOM_ANIM_LIB_META:
    case TS_OP_CUSTOM_ANIM_LIB_SAVE:
    case TS_OP_CUSTOM_ANIM_LIB_VERIFY:
    case TS_OP_CUSTOM_ANIM_LIB_SELECT:
    case TS_OP_CUSTOM_ANIM_LIB_DELETE:
    case TS_OP_CUSTOM_ANIM_LIB_RENAME:
      return true;
    default:
      return false;
  }
}

#ifndef TWINSIGNAL_ALLOW_OPEN_RESTART
#define TWINSIGNAL_ALLOW_OPEN_RESTART 0
#endif

// v3.3 Optional Authentication: in Normal mode (TS_AUTH_MODE_NORMAL), basic
// configuration and maintenance commands do not require a PIN session, while
// security management (0x30-0x34) and OTA operations (0x60-0x64) remain gated.
inline bool twinsignalOpAllowedWithoutAuthInNormalMode(uint8_t opcode) {
  switch (opcode) {
    case TS_OP_SET_BRIGHTNESS:
    case TS_OP_SET_STRIP_CONFIG:
    case TS_OP_SET_INDICATOR_TIME:
    case TS_OP_SET_BRAKE_STROBE:
    case TS_OP_SET_STARTUP_OPTIONS:
    case TS_OP_SET_RGB_CONFIG:
    case TS_OP_SET_ANIMATION_CONFIG:
    case TS_OP_SAVE_CONFIG:
    case TS_OP_RESTORE_DEFAULTS:
#if TWINSIGNAL_ALLOW_OPEN_RESTART
    case TS_OP_RESTART_DEVICE:
#endif
    case TS_OP_HARDWARE_PREVIEW:
      return true;
    default:
      return false;
  }
}

// Coherent permission evaluator shared between firmware and host tests.
inline bool twinsignalAuthorizeCommand(
    uint8_t authMode,
    bool sessionAuthorized,
    bool isOwnerSession,
    uint8_t opcode
) {
  if (twinsignalOpRequiresOwnerSession(opcode)) {
    return sessionAuthorized && isOwnerSession;
  }
  switch (opcode) {
    case TS_OP_SET_ENROLLMENT_WIN:
    case TS_OP_REVOKE_DEVICE:
    case TS_OP_REVOKE_OTHER_DEVICES:
    case TS_OP_RENAME_DEVICE:
    case TS_OP_SET_AUTH_MODE:
      return sessionAuthorized && isOwnerSession;
    case TS_OP_OTA_ABORT:
      return sessionAuthorized;
    default:
      break;
  }
  if (sessionAuthorized) return true;
  if (authMode == TS_AUTH_MODE_NORMAL) {
    return twinsignalOpAllowedWithoutAuthInNormalMode(opcode);
  }
  return false;
}

inline uint8_t migrateLegacyAuthMode(bool ownerClaimed, bool hasStoredAuthMode, uint8_t storedAuthMode) {
  if (!ownerClaimed) return TS_AUTH_MODE_NORMAL;
  if (!hasStoredAuthMode) return TS_AUTH_MODE_PROTECTED;
  return (storedAuthMode == TS_AUTH_MODE_NORMAL) ? TS_AUTH_MODE_NORMAL : TS_AUTH_MODE_PROTECTED;
}

enum TwinSignalStatusCode : uint8_t {
  TS_STATUS_OK               = 0x00,
  TS_STATUS_INVALID_PARAM    = 0x01,
  TS_STATUS_UNSUPPORTED      = 0x02,
  TS_STATUS_BUSY             = 0x03,
  TS_STATUS_INVALID_STATE    = 0x05,
  TS_STATUS_STORAGE_ERROR    = 0x06,
  TS_STATUS_VERSION_MISMATCH = 0x07,
  TS_STATUS_OTA_CHECKSUM     = 0x09,
  TS_STATUS_OTA_FLASH        = 0x0A,
  TS_STATUS_UNAUTHORIZED     = 0x0B,
  TS_STATUS_REPLAY            = 0x0C,
  TS_STATUS_CHECKSUM          = 0x0D,
  TS_STATUS_INCOMPLETE        = 0x0E,
  TS_STATUS_TIMEOUT           = 0x0F
};

struct TwinSignalRuntimeConfig {
  uint8_t       brightness;
  uint16_t      leftPixelCount;
  uint16_t      rightPixelCount;
  bool          leftReverseSweep;
  bool          rightReverseSweep;
  uint16_t      indicatorPeriodMs;
  uint16_t      indicatorOnMs;
  uint16_t      sweepDurationMs;
  uint16_t      indicatorFadeMs;
  uint16_t      brakeStrobeMs;
  uint16_t      brakeStrobeStepMs;
  bool          runStartupAnimation;
  bool          skipStartupOnBrake;
  uint32_t      configRevision;
  uint8_t       animationSpeedPct = TWINSIGNAL_DEFAULT_ANIMATION_SPEED_PCT;
  uint8_t       indicatorEffect   = TS_IND_EFFECT_SWEEP;
  uint8_t       brakeEffect       = TS_BRAKE_EFFECT_STROBE_SOLID;
  uint8_t       startupEffect     = TS_STARTUP_EFFECT_COMET_FILL;
  uint8_t       passEffect        = TS_PASS_EFFECT_DOUBLE_FLASH;
  TwinSignalRgb tailColor           = TWINSIGNAL_DEFAULT_TAIL_RGB;
  TwinSignalRgb brakeColor          = TWINSIGNAL_DEFAULT_BRAKE_RGB;
  TwinSignalRgb leftIndicatorColor  = TWINSIGNAL_DEFAULT_INDICATOR_RGB;
  TwinSignalRgb rightIndicatorColor = TWINSIGNAL_DEFAULT_INDICATOR_RGB;
  TwinSignalRgb passColor           = TWINSIGNAL_DEFAULT_PASS_RGB;
  TwinSignalRgb startupColor        = TWINSIGNAL_DEFAULT_STARTUP_RGB;
};

inline constexpr bool operator==(const TwinSignalRuntimeConfig& a, const TwinSignalRuntimeConfig& b) {
  return a.brightness == b.brightness &&
         a.leftPixelCount == b.leftPixelCount &&
         a.rightPixelCount == b.rightPixelCount &&
         a.leftReverseSweep == b.leftReverseSweep &&
         a.rightReverseSweep == b.rightReverseSweep &&
         a.indicatorPeriodMs == b.indicatorPeriodMs &&
         a.indicatorOnMs == b.indicatorOnMs &&
         a.sweepDurationMs == b.sweepDurationMs &&
         a.indicatorFadeMs == b.indicatorFadeMs &&
         a.brakeStrobeMs == b.brakeStrobeMs &&
         a.brakeStrobeStepMs == b.brakeStrobeStepMs &&
         a.runStartupAnimation == b.runStartupAnimation &&
         a.skipStartupOnBrake == b.skipStartupOnBrake &&
         a.configRevision == b.configRevision &&
         a.animationSpeedPct == b.animationSpeedPct &&
         a.indicatorEffect == b.indicatorEffect &&
         a.brakeEffect == b.brakeEffect &&
         a.startupEffect == b.startupEffect &&
         a.passEffect == b.passEffect &&
         a.tailColor == b.tailColor &&
         a.brakeColor == b.brakeColor &&
         a.leftIndicatorColor == b.leftIndicatorColor &&
         a.rightIndicatorColor == b.rightIndicatorColor &&
         a.passColor == b.passColor &&
         a.startupColor == b.startupColor;
}

inline constexpr bool operator!=(const TwinSignalRuntimeConfig& a, const TwinSignalRuntimeConfig& b) {
  return !(a == b);
}

inline bool isValidBrakeRgb(const TwinSignalRgb& c) {
  return c.r >= 128u && c.g <= (c.r / 3u) && c.b <= (c.r / 3u);
}

inline bool isValidTailRgb(const TwinSignalRgb& c) {
  return c.r >= 40u && c.g <= (c.r / 3u) && c.b <= (c.r / 3u);
}

inline bool isValidIndicatorRgb(const TwinSignalRgb& c) {
  return c.r >= 128u && c.b <= 64u;
}

inline bool isValidEffectRgb(const TwinSignalRgb& c) {
  return c.r > 0u || c.g > 0u || c.b > 0u;
}

inline bool validateTwinSignalColors(const TwinSignalRuntimeConfig& cfg) {
  return isValidTailRgb(cfg.tailColor) &&
         isValidBrakeRgb(cfg.brakeColor) &&
         isValidIndicatorRgb(cfg.leftIndicatorColor) &&
         isValidIndicatorRgb(cfg.rightIndicatorColor) &&
         isValidEffectRgb(cfg.passColor) &&
         isValidEffectRgb(cfg.startupColor);
}

inline bool validateTwinSignalAnimation(const TwinSignalRuntimeConfig& cfg) {
  if (cfg.animationSpeedPct < TWINSIGNAL_MIN_ANIMATION_SPEED_PCT ||
      cfg.animationSpeedPct > TWINSIGNAL_MAX_ANIMATION_SPEED_PCT) {
    return false;
  }
  if (cfg.indicatorEffect > TS_IND_EFFECT_PULSE) return false;
  if (cfg.brakeEffect > TS_BRAKE_EFFECT_PULSE_HOLD) return false;
  if (cfg.startupEffect > TS_STARTUP_EFFECT_MAX) return false;
  if (cfg.passEffect > TS_PASS_EFFECT_SOLID_FLASH) return false;
  return true;
}

inline bool validateTwinSignalConfig(const TwinSignalRuntimeConfig& cfg) {
  if (cfg.brightness < TWINSIGNAL_MIN_BRIGHTNESS) return false;
  if (!isValidTwinSignalLedCount(cfg.leftPixelCount)) return false;
  if (!isValidTwinSignalLedCount(cfg.rightPixelCount)) return false;
  if (cfg.indicatorPeriodMs == 0 || cfg.indicatorOnMs == 0) return false;
  if (cfg.indicatorOnMs > cfg.indicatorPeriodMs) return false;
  if (cfg.indicatorFadeMs == 0 || cfg.indicatorFadeMs >= cfg.indicatorOnMs) return false;
  if (cfg.sweepDurationMs == 0) return false;
  if (static_cast<uint32_t>(cfg.sweepDurationMs) + cfg.indicatorFadeMs > cfg.indicatorOnMs) return false;
  if (cfg.brakeStrobeStepMs == 0) return false;
  if (!validateTwinSignalAnimation(cfg)) return false;
  if (!validateTwinSignalColors(cfg)) return false;
  return true;
}

// Safely migrates legacy NVS config fields (e.g. out-of-range pixel counts or
// low brightness) without discarding valid timing/reversal/startup settings.
inline bool migrateLegacyTwinSignalConfig(TwinSignalRuntimeConfig& cfg) {
  if (cfg.brightness < TWINSIGNAL_MIN_BRIGHTNESS) cfg.brightness = TWINSIGNAL_MIN_BRIGHTNESS;
  cfg.leftPixelCount = normalizeTwinSignalLedCount(cfg.leftPixelCount);
  cfg.rightPixelCount = normalizeTwinSignalLedCount(cfg.rightPixelCount);
  if (cfg.animationSpeedPct < TWINSIGNAL_MIN_ANIMATION_SPEED_PCT ||
      cfg.animationSpeedPct > TWINSIGNAL_MAX_ANIMATION_SPEED_PCT) {
    cfg.animationSpeedPct = TWINSIGNAL_DEFAULT_ANIMATION_SPEED_PCT;
  }
  if (cfg.indicatorEffect > TS_IND_EFFECT_PULSE) cfg.indicatorEffect = TS_IND_EFFECT_SWEEP;
  if (cfg.brakeEffect > TS_BRAKE_EFFECT_PULSE_HOLD) cfg.brakeEffect = TS_BRAKE_EFFECT_STROBE_SOLID;
  if (cfg.startupEffect > TS_STARTUP_EFFECT_MAX) cfg.startupEffect = TS_STARTUP_EFFECT_COMET_FILL;
  if (cfg.passEffect > TS_PASS_EFFECT_SOLID_FLASH) cfg.passEffect = TS_PASS_EFFECT_DOUBLE_FLASH;
  if (!isValidTailRgb(cfg.tailColor)) cfg.tailColor = TWINSIGNAL_DEFAULT_TAIL_RGB;
  if (!isValidBrakeRgb(cfg.brakeColor)) cfg.brakeColor = TWINSIGNAL_DEFAULT_BRAKE_RGB;
  if (!isValidIndicatorRgb(cfg.leftIndicatorColor)) cfg.leftIndicatorColor = TWINSIGNAL_DEFAULT_INDICATOR_RGB;
  if (!isValidIndicatorRgb(cfg.rightIndicatorColor)) cfg.rightIndicatorColor = TWINSIGNAL_DEFAULT_INDICATOR_RGB;
  if (!isValidEffectRgb(cfg.passColor)) cfg.passColor = TWINSIGNAL_DEFAULT_PASS_RGB;
  if (!isValidEffectRgb(cfg.startupColor)) cfg.startupColor = TWINSIGNAL_DEFAULT_STARTUP_RGB;
  return validateTwinSignalConfig(cfg);
}

#pragma pack(push, 1)

struct TwinSignalLiveStatePacket {
  uint8_t  version;           // 1
  uint8_t  inputFlags;        // bit0:brake, bit1:left, bit2:right, bit3:hazard, bit4:pulse, bit5:startup, bit6:bleConn, bit7:nvsLoaded
  uint8_t  startupPhase;      // 0..4
  uint8_t  activeBrightness;  // 0..255
  uint16_t sequence;
  uint32_t uptimeMs;
  uint16_t leftPixelCount;
  uint16_t rightPixelCount;
  uint16_t indicatorPeriodMs;
  uint16_t indicatorOnMs;
  uint8_t  configRevisionLo;
  uint8_t  diagInputFlags;    // TwinSignalLiveDiagFlag
};

struct TwinSignalDiagnosticsPacket {
  uint8_t  version;           // 1
  uint8_t  resetReason;
  uint16_t sequence;
  uint32_t brakeEdgeCount;
  uint32_t leftEdgeCount;
  uint32_t rightEdgeCount;
  uint8_t  nvsSaveCount;
  uint8_t  nvsErrorCount;
  uint8_t  otaActiveSlot;     // 0=app0, 1=app1, 0xFF=unknown
  uint8_t  otaFlags;          // bit0=otaSupported, bit1=dualSlot, bit2=rollbackPossible
};

struct TwinSignalConfigResultPacketV2 {
  uint8_t  version;           // 3
  uint8_t  respondedOpcode;
  uint32_t counter;
  uint8_t  status;
  uint32_t activeRevision;
  uint8_t  payloadLength;
  uint8_t  payload[8];
};

struct TwinSignalAuthChallengePacket {
  uint8_t  protocolMajor;       // 3
  uint8_t  status;              // TwinSignalAuthStatus
  uint8_t  flags;               // TwinSignalAuthChallengeFlag
  uint8_t  failedAttempts;
  uint16_t lockoutRemainingSec;
  uint8_t  pairedDeviceCount;
  uint8_t  maxPairedDevices;
  uint8_t  deviceId[6];         // ESP32-C3 Bluetooth MAC
  uint8_t  serverNonce[16];     // fresh per read, single use, 30s lifetime
  uint8_t  pinSalt[16];         // owner PIN salt
  uint8_t  recoverySalt[16];    // recovery verifier salt
  uint8_t  serverPub[65];       // ephemeral NIST P-256 uncompressed public key
};

struct TwinSignalTokenAuthRequestPacket {
  uint8_t  authOp;              // TS_AUTH_OP_TOKEN_AUTH (1)
  uint32_t firstCounter;
  uint8_t  clientId[16];
  uint8_t  clientNonce[16];
  uint8_t  proof[32];
};

struct TwinSignalClaimOwnerRequestPacket {
  uint8_t  authOp;              // TS_AUTH_OP_CLAIM_OWNER (2)
  uint32_t firstCounter;
  uint8_t  clientId[16];
  uint8_t  labelLen;
  uint8_t  label[24];
  uint8_t  clientNonce[16];
  uint8_t  clientPub[65];
  uint8_t  wrappedPin[6];
  uint8_t  wrappedRecoverySecret[16];
  uint8_t  claimTag[32];
};

struct TwinSignalPinPairRequestPacket {
  uint8_t  authOp;              // TS_AUTH_OP_PIN_PAIR (3)
  uint32_t firstCounter;
  uint8_t  clientId[16];
  uint8_t  labelLen;
  uint8_t  label[24];
  uint8_t  clientNonce[16];
  uint8_t  clientPub[65];
  uint8_t  pinProof[32];
};

struct TwinSignalChangePinRequestPacket {
  uint8_t  authOp;              // TS_AUTH_OP_CHANGE_PIN (4)
  uint8_t  clientNonce[16];
  uint8_t  clientPub[65];
  uint8_t  wrappedCurrentPin[6];
  uint8_t  wrappedNewPin[6];
  uint8_t  changeTag[32];
};

struct TwinSignalRecoverOwnerRequestPacket {
  uint8_t  authOp;              // TS_AUTH_OP_RECOVER_OWNER (5)
  uint32_t firstCounter;
  uint8_t  clientId[16];
  uint8_t  labelLen;
  uint8_t  label[24];
  uint8_t  clientNonce[16];
  uint8_t  clientPub[65];
  uint8_t  wrappedRecoveryKey[32]; // K_rec wrapped under sharedSecret
  uint8_t  wrappedNewPin[6];
  uint8_t  wrappedNewRecoverySecret[16];
  uint8_t  recoveryTag[32];
};

struct TwinSignalAuthStatusPacket {
  uint8_t  protocolMajor;       // 3
  uint8_t  authOp;              // TwinSignalAuthOp
  uint8_t  status;              // TwinSignalAuthStatus
  uint8_t  sessionRole;         // TwinSignalDeviceRole
  uint8_t  failedAttempts;
  uint16_t lockoutRemainingSec;
  uint32_t firstCounter;
  uint8_t  hasWrappedKey;
  uint8_t  wrappedDeviceKey[32];
  uint8_t  wrapTag[32];
};

struct TwinSignalAuthorizedDevicesHeader {
  uint8_t  version;             // 1
  uint8_t  status;              // TS_AUTH_OK or TS_AUTH_UNAUTHORIZED
  uint8_t  count;
  uint8_t  maxCount;
};

struct TwinSignalAuthorizedDeviceEntry {
  uint8_t  clientId[16];
  uint8_t  flags;               // TwinSignalAuthorizedDeviceFlag
  uint8_t  labelLen;
  uint8_t  label[24];
};

struct TwinSignalConfigSnapshotPacket {
  uint8_t  version;           // 1
  uint8_t  brightness;
  uint16_t leftPixelCount;
  uint16_t rightPixelCount;
  uint8_t  flags;             // bit0:leftRev, bit1:rightRev, bit2:runStartup, bit3:skipStartupOnBrake
  uint16_t indicatorPeriodMs;
  uint16_t indicatorOnMs;
  uint16_t sweepDurationMs;
  uint16_t indicatorFadeMs;
  uint16_t brakeStrobeMs;
  uint16_t brakeStrobeStepMs;
  uint32_t configRevision;
  uint8_t  reserved[5];
};

struct TwinSignalCapabilitiesPacket {
  uint8_t  version;           // 3
  uint8_t  hardwareFamily;    // 0x02 = ESP32-C3
  uint32_t featureMask;
  uint32_t configRevision;
  uint8_t  firmwareMajor;
  uint8_t  firmwareMinor;
  uint8_t  firmwarePatch;
  uint8_t  otaActiveSlot;
  uint8_t  otaFlags;
  uint16_t maxPixelsPerStrip;
  uint8_t  securityFlags;     // TwinSignalSecurityFlag
  uint8_t  pairedDeviceCount;
  uint8_t  maxPairedDevices;
};

struct TwinSignalDeviceIdentityPacket {
  uint8_t  identitySchemaVersion; // 1
  uint16_t productId;             // 0x0002 = TwinSignal
  uint8_t  hardwareFamily;        // 0x02 = ESP32-C3
  uint8_t  protocolMajor;         // 3
  uint8_t  protocolMinor;         // TWINSIGNAL_BLE_PROTOCOL_MINOR
  uint8_t  firmwareMajor;
  uint8_t  firmwareMinor;
  uint8_t  firmwarePatch;
  uint8_t  reserved[7];
};

struct TwinSignalLightingExtPacket {
  uint8_t  version;              // 1
  uint8_t  animationSpeedPct;    // 50..200 (100 = 1.0x)
  uint8_t  indicatorEffect;      // TwinSignalIndicatorEffect
  uint8_t  brakeEffect;          // TwinSignalBrakeEffect
  uint8_t  startupEffect;        // TwinSignalStartupEffect
  uint8_t  passEffect;           // TwinSignalPassEffect
  uint8_t  tailRgb[3];
  uint8_t  brakeRgb[3];
  uint8_t  leftIndicatorRgb[3];
  uint8_t  rightIndicatorRgb[3];
  uint8_t  passRgb[3];
  uint8_t  startupRgb[3];
  uint32_t configRevision;
  uint8_t  reserved[4];
};

struct TwinSignalAnimationCapabilitiesPacket {
  uint8_t  version;
  uint8_t  engineVersion;
  uint8_t  packageVersion;
  uint8_t  headerBytes;
  uint16_t maxPackageBytes;
  uint8_t  maxInstructions;
  uint8_t  maxChunkBytes;
  uint32_t maxExecutionMs;
  uint16_t supportedOpcodeMask;
  uint8_t  supportedPlaybackModes;
  uint8_t  supportedChannels;
  uint8_t  minPixelsPerStrip;
  uint8_t  maxPixelsPerStrip;
  uint8_t  minAnimationBrightness;
  uint8_t  maxAnimationBrightness;
};

struct TwinSignalAnimationStatusPacket {
  uint8_t  version;
  uint8_t  state;
  uint8_t  playbackMode;
  uint8_t  transferActive;
  uint32_t sequenceId;
  uint8_t  instructionIndex;
  uint8_t  instructionCount;
  uint32_t elapsedMs;
  uint32_t transferId;
  uint8_t  lastError;
  uint8_t  reserved;
};

#define TWINSIGNAL_OTA_TRAILER_FLAG_UNSIGNED   0x01
#define TWINSIGNAL_OTA_TRAILER_FLAG_KNOWN_MASK 0x01

struct TwinSignalOtaTrailer {
  uint8_t  magic[4];
  uint8_t  version;         // 1
  uint8_t  flags;           // 0 = signed, 1 = unsigned
  uint32_t appCrc32;        // Little-endian IEEE 802.3 CRC32
  uint16_t sigLen;          // 64 (signed) or 0 (unsigned)
  uint8_t  signature[64];   // Raw NIST P-256 ECDSA r[32] || s[32], or zeros
};

struct TwinSignalCmdHeaderV3 {
  uint8_t  version;
  uint8_t  opcode;
  uint32_t counter;
  uint16_t payloadLength;
  uint8_t  flags;
};

struct TwinSignalSetBrightnessPayload {
  uint8_t brightness;
};

struct TwinSignalSetStripConfigPayload {
  uint8_t  side;
  uint16_t pixelCount;
  uint8_t  reverseSweep;
};

struct TwinSignalSetIndicatorTimePayload {
  uint16_t indicatorPeriodMs;
  uint16_t indicatorOnMs;
  uint16_t sweepDurationMs;
  uint16_t indicatorFadeMs;
};

struct TwinSignalSetBrakeStrobePayload {
  uint16_t brakeStrobeMs;
  uint16_t brakeStrobeStepMs;
};

struct TwinSignalSetStartupOptionsPayload {
  uint8_t runStartupAnimation;
  uint8_t skipStartupOnBrake;
};

struct TwinSignalSetRgbPayload {
  TwinSignalRgb tailColor;
  TwinSignalRgb brakeColor;
  TwinSignalRgb leftIndicatorColor;
  TwinSignalRgb rightIndicatorColor;
  TwinSignalRgb passColor;
  TwinSignalRgb startupColor;
};

struct TwinSignalSetAnimPayload {
  uint8_t animationSpeedPct;
  uint8_t indicatorEffect;
  uint8_t brakeEffect;
  uint8_t startupEffect;
  uint8_t passEffect;
};

struct TwinSignalSetModePayload {
  uint8_t value;
};

struct TwinSignalRenameDevicePayload {
  uint8_t clientId[TWINSIGNAL_AUTH_CLIENT_ID_BYTES];
  uint8_t labelLen;
  uint8_t label[TWINSIGNAL_AUTH_LABEL_MAX_BYTES];
};

struct TwinSignalOtaBeginPayload {
  uint32_t totalSize;
};

struct TwinSignalOtaDataHeader {
  uint16_t chunkIndex;
};

struct TwinSignalCustomAnimBeginPayload {
  uint16_t transferId;
  uint16_t totalLength;
  uint16_t chunkBytes;
};

struct TwinSignalCustomAnimDataHeader {
  uint16_t transferId;
  uint16_t chunkIndex;
};

struct TwinSignalCustomAnimCommitPayload {
  uint16_t transferId;
};

struct TwinSignalCustomAnimLibListPayload {
  uint8_t pageIndex;
};

struct TwinSignalCustomAnimLibMetaPayload {
  uint8_t slotIndex;
  uint8_t chunkIndex;
};

struct TwinSignalCustomAnimLibSavePayload {
  uint16_t transferId;
  uint8_t  slotHint;
  uint8_t  flags;
  uint32_t expectedCrc32;
  uint32_t updatedEpochSec;
  uint8_t  animId[16];
  uint8_t  nameLen;
  uint8_t  name[24];
};

struct TwinSignalCustomAnimLibSlotPayload {
  uint8_t slotIndex;
};

struct TwinSignalCustomAnimLibSelectPayload {
  uint8_t slotIndex;
  uint8_t action;
  uint8_t playbackFlags;
};

struct TwinSignalCustomAnimLibRenamePayload {
  uint8_t  slotIndex;
  uint8_t  nameLen;
  uint8_t  name[24];
  uint32_t updatedEpochSec;
};

#pragma pack(pop)

static_assert(sizeof(TwinSignalLiveStatePacket) == 20, "TwinSignalLiveStatePacket must be 20 bytes");
static_assert(sizeof(TwinSignalDiagnosticsPacket) == 20, "TwinSignalDiagnosticsPacket must be 20 bytes");
static_assert(sizeof(TwinSignalConfigResultPacketV2) == 20, "TwinSignalConfigResultPacketV2 must be 20 bytes");
static_assert(sizeof(TwinSignalAuthChallengePacket) == 127, "TwinSignalAuthChallengePacket must be 127 bytes");
static_assert(sizeof(TwinSignalTokenAuthRequestPacket) == 69, "TwinSignalTokenAuthRequestPacket must be 69 bytes");
static_assert(sizeof(TwinSignalClaimOwnerRequestPacket) == 181, "TwinSignalClaimOwnerRequestPacket must be 181 bytes");
static_assert(sizeof(TwinSignalPinPairRequestPacket) == 159, "TwinSignalPinPairRequestPacket must be 159 bytes");
static_assert(sizeof(TwinSignalChangePinRequestPacket) == 126, "TwinSignalChangePinRequestPacket must be 126 bytes");
static_assert(sizeof(TwinSignalRecoverOwnerRequestPacket) == 213, "TwinSignalRecoverOwnerRequestPacket must be 213 bytes");
static_assert(sizeof(TwinSignalAuthStatusPacket) == 76, "TwinSignalAuthStatusPacket must be 76 bytes");
static_assert(sizeof(TwinSignalAuthorizedDevicesHeader) == 4, "TwinSignalAuthorizedDevicesHeader must be 4 bytes");
static_assert(sizeof(TwinSignalAuthorizedDeviceEntry) == 42, "TwinSignalAuthorizedDeviceEntry must be 42 bytes");
static_assert(sizeof(TwinSignalConfigSnapshotPacket) == 28, "TwinSignalConfigSnapshotPacket must be 28 bytes");
static_assert(sizeof(TwinSignalCapabilitiesPacket) == 20, "TwinSignalCapabilitiesPacket must be 20 bytes");
static_assert(sizeof(TwinSignalDeviceIdentityPacket) == 16, "TwinSignalDeviceIdentityPacket must be 16 bytes");
static_assert(sizeof(TwinSignalLightingExtPacket) == 32, "TwinSignalLightingExtPacket must be 32 bytes");
static_assert(sizeof(TwinSignalOtaTrailer) == 76, "TwinSignalOtaTrailer must be 76 bytes");
static_assert(sizeof(TwinSignalCmdHeaderV3) == TWINSIGNAL_CMD_V3_HEADER_BYTES, "TwinSignalCmdHeaderV3 must be 9 bytes");
static_assert(sizeof(TwinSignalAnimationCapabilitiesPacket) == 20u,
              "animation capabilities packet must be 20 bytes");
static_assert(sizeof(TwinSignalAnimationStatusPacket) == 20u,
              "animation status packet must be 20 bytes");
static_assert(sizeof(TwinSignalSetBrightnessPayload) == 1, "TwinSignalSetBrightnessPayload must be 1 byte");
static_assert(sizeof(TwinSignalSetStripConfigPayload) == 4, "TwinSignalSetStripConfigPayload must be 4 bytes");
static_assert(sizeof(TwinSignalSetIndicatorTimePayload) == 8, "TwinSignalSetIndicatorTimePayload must be 8 bytes");
static_assert(sizeof(TwinSignalSetBrakeStrobePayload) == 4, "TwinSignalSetBrakeStrobePayload must be 4 bytes");
static_assert(sizeof(TwinSignalSetStartupOptionsPayload) == 2, "TwinSignalSetStartupOptionsPayload must be 2 bytes");
static_assert(sizeof(TwinSignalSetRgbPayload) == 18, "TwinSignalSetRgbPayload must be 18 bytes");
static_assert(sizeof(TwinSignalSetAnimPayload) == 5, "TwinSignalSetAnimPayload must be 5 bytes");
static_assert(sizeof(TwinSignalSetModePayload) == 1, "TwinSignalSetModePayload must be 1 byte");
static_assert(sizeof(TwinSignalRenameDevicePayload) == 41, "TwinSignalRenameDevicePayload must be 41 bytes");
static_assert(sizeof(TwinSignalOtaBeginPayload) == 4, "TwinSignalOtaBeginPayload must be 4 bytes");
static_assert(sizeof(TwinSignalOtaDataHeader) == 2, "TwinSignalOtaDataHeader must be 2 bytes");
static_assert(sizeof(TwinSignalCustomAnimBeginPayload) == 6, "TwinSignalCustomAnimBeginPayload must be 6 bytes");
static_assert(sizeof(TwinSignalCustomAnimDataHeader) == 4, "TwinSignalCustomAnimDataHeader must be 4 bytes");
static_assert(sizeof(TwinSignalCustomAnimCommitPayload) == 2, "TwinSignalCustomAnimCommitPayload must be 2 bytes");
static_assert(sizeof(TwinSignalCustomAnimLibListPayload) == 1, "TwinSignalCustomAnimLibListPayload must be 1 byte");
static_assert(sizeof(TwinSignalCustomAnimLibMetaPayload) == 2, "TwinSignalCustomAnimLibMetaPayload must be 2 bytes");
static_assert(sizeof(TwinSignalCustomAnimLibSavePayload) == 53, "TwinSignalCustomAnimLibSavePayload must be 53 bytes");
static_assert(sizeof(TwinSignalCustomAnimLibSlotPayload) == 1, "TwinSignalCustomAnimLibSlotPayload must be 1 byte");
static_assert(sizeof(TwinSignalCustomAnimLibSelectPayload) == 3, "TwinSignalCustomAnimLibSelectPayload must be 3 bytes");
static_assert(sizeof(TwinSignalCustomAnimLibRenamePayload) == 30, "TwinSignalCustomAnimLibRenamePayload must be 30 bytes");

// Shared telemetry packet encoders used by both ESP32-C3 BLE transport and host tests.
inline TwinSignalLiveStatePacket twinsignalEncodeLiveStatePacket(
    uint32_t nowMs,
    bool brakeInputEnabled,
    bool brakeActive,
    bool brakeRawActive,
    bool brakePinHigh,
    bool brakeActiveLevelHigh,
    bool leftActive,
    bool leftRawActive,
    bool rightActive,
    bool rightRawActive,
    bool indicatorPulse,
    uint8_t startupPhase,
    uint8_t activeBrightness,
    uint16_t sequence,
    uint16_t leftPixelCount,
    uint16_t rightPixelCount,
    uint16_t indicatorPeriodMs,
    uint16_t indicatorOnMs,
    uint32_t configRevision,
    bool nvsLoaded,
    bool previewActive
) {
  // Safety invariant: when brake input sampling is disabled, never report an
  // active brake state or a fabricated GPIO3 pin level.
  const bool effectiveBrakeActive = brakeInputEnabled && brakeActive;
  const bool effectiveBrakeRawActive = brakeInputEnabled && brakeRawActive;
  const bool effectiveBrakePinHigh = brakeInputEnabled && brakePinHigh;

  TwinSignalLiveStatePacket pkt{};
  pkt.version = 1;
  pkt.inputFlags = (effectiveBrakeActive ? 0x01 : 0x00) |
                   (leftActive ? 0x02 : 0x00) |
                   (rightActive ? 0x04 : 0x00) |
                   ((leftActive && rightActive) ? 0x08 : 0x00) |
                   (indicatorPulse ? 0x10 : 0x00) |
                   ((startupPhase < 4) ? 0x20 : 0x00) |
                   0x40 |
                   (nvsLoaded ? 0x80 : 0x00);
  pkt.startupPhase = startupPhase;
  pkt.activeBrightness = activeBrightness;
  pkt.sequence = sequence;
  pkt.uptimeMs = nowMs;
  pkt.leftPixelCount = leftPixelCount;
  pkt.rightPixelCount = rightPixelCount;
  pkt.indicatorPeriodMs = indicatorPeriodMs;
  pkt.indicatorOnMs = indicatorOnMs;
  pkt.configRevisionLo = static_cast<uint8_t>(configRevision & 0xFFu);
  pkt.diagInputFlags = TS_LIVE_DIAG_VALID |
                       (effectiveBrakeRawActive ? TS_LIVE_DIAG_BRAKE_RAW_ACTIVE : 0x00) |
                       (effectiveBrakeActive ? TS_LIVE_DIAG_BRAKE_DEB_ACTIVE : 0x00) |
                       (effectiveBrakePinHigh ? TS_LIVE_DIAG_BRAKE_PIN_HIGH : 0x00) |
                       (brakeActiveLevelHigh ? TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH : 0x00) |
                       (leftRawActive ? TS_LIVE_DIAG_LEFT_RAW_ACTIVE : 0x00) |
                       (rightRawActive ? TS_LIVE_DIAG_RIGHT_RAW_ACTIVE : 0x00) |
                       (previewActive ? TS_LIVE_DIAG_PREVIEW_ACTIVE : 0x00);
  return pkt;
}

inline TwinSignalDiagnosticsPacket twinsignalEncodeDiagnosticsPacket(
    uint8_t resetReason,
    uint16_t sequence,
    uint32_t brakeEdgeCount,
    uint32_t leftEdgeCount,
    uint32_t rightEdgeCount,
    uint8_t nvsSaveCount,
    uint8_t nvsErrorCount,
    uint8_t otaActiveSlot,
    uint8_t baseOtaFlags,
    bool previewActive,
    bool brakeInputEnabled
) {
  TwinSignalDiagnosticsPacket diag{};
  diag.version = 1;
  diag.resetReason = resetReason;
  diag.sequence = sequence;
  diag.brakeEdgeCount = brakeEdgeCount;
  diag.leftEdgeCount = leftEdgeCount;
  diag.rightEdgeCount = rightEdgeCount;
  diag.nvsSaveCount = nvsSaveCount;
  diag.nvsErrorCount = nvsErrorCount;
  diag.otaActiveSlot = otaActiveSlot;
  diag.otaFlags = baseOtaFlags |
                  (previewActive ? TS_DIAG_PREVIEW_ACTIVE : 0x00) |
                  TS_DIAG_BRAKE_INPUT_KNOWN |
                  (brakeInputEnabled ? TS_DIAG_BRAKE_INPUT_ENABLED : 0x00);
  return diag;
}

// ---------------------------------------------------------------------------
// Pure packet encoders shared by the ESP32 runtime and the host golden tests.
//
// Both functions are byte-for-byte equivalent to the field-by-field struct
// filling the runtime used before 1.7.1; the ONLY behavioural change is that
// the capabilities featureMask now comes from TWINSIGNAL_PUBLISHED_FEATURE_MASK
// (0x0007FFFF) instead of the stale TS_FEATURE_MASK_V3_7 (0x0003FFFF). Keeping
// the construction in this header lets the host suite encode the exact wire
// bytes a BLE client reads and pin them as golden fixtures.
// ---------------------------------------------------------------------------

struct TwinSignalCapabilitiesInputs {
  uint32_t configRevision;     // active runtime configuration revision
  uint8_t  otaActiveSlot;      // 0 = app0, 1 = app1, 0xFF = unknown
  uint8_t  otaFlags;           // bit0 supported, bit1 dual slot, bit2 rollback possible
  uint8_t  securityFlags;      // TwinSignalSecurityFlag composition
  uint8_t  pairedDeviceCount;  // occupied authorized-device slots
};

inline TwinSignalCapabilitiesPacket twinsignalEncodeCapabilitiesPacket(const TwinSignalCapabilitiesInputs& in) {
  TwinSignalCapabilitiesPacket caps{};
  caps.version = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  caps.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
  caps.featureMask = TWINSIGNAL_PUBLISHED_FEATURE_MASK;
  caps.configRevision = in.configRevision;
  caps.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
  caps.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
  caps.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
  caps.otaActiveSlot = in.otaActiveSlot;
  caps.otaFlags = in.otaFlags;
  caps.maxPixelsPerStrip = TWINSIGNAL_MAX_PIXELS;
  caps.securityFlags = in.securityFlags;
  caps.pairedDeviceCount = in.pairedDeviceCount;
  caps.maxPairedDevices = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;
  return caps;
}

inline TwinSignalDeviceIdentityPacket twinsignalEncodeDeviceIdentityPacket() {
  TwinSignalDeviceIdentityPacket id{};
  id.identitySchemaVersion = 1;
  id.productId = TWINSIGNAL_PRODUCT_ID;
  id.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
  id.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  id.protocolMinor = TWINSIGNAL_BLE_PROTOCOL_MINOR;
  id.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
  id.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
  id.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
  return id;
}
