// TwinSignal BLE & Runtime Configuration Protocol v2
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
#include <stddef.h>

#define TWINSIGNAL_FW_VERSION_MAJOR 1
#define TWINSIGNAL_FW_VERSION_MINOR 0
#define TWINSIGNAL_FW_VERSION_PATCH 0

#define TWINSIGNAL_BLE_PROTOCOL_MAJOR 2
#define TWINSIGNAL_BLE_PROTOCOL_MINOR 0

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
#define TWINSIGNAL_CHAR_AUTH_CHALLENGE_UUID   "fe13d21a-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_AUTH_PROOF_UUID       "fe13d21b-3d4f-4b9d-a21c-92782ecb4000"
#define TWINSIGNAL_CHAR_AUTH_STATUS_UUID      "fe13d21c-3d4f-4b9d-a21c-92782ecb4000"

#define TWINSIGNAL_AUTH_KEY_BYTES 32
#define TWINSIGNAL_AUTH_NONCE_BYTES 16
#define TWINSIGNAL_AUTH_PROOF_BYTES 32

enum TwinSignalAuthStatus : uint8_t {
  TS_AUTH_OK = 0,
  TS_AUTH_UNPROVISIONED = 1,
  TS_AUTH_BAD_PROOF = 2,
  TS_AUTH_EXPIRED = 3,
  TS_AUTH_REPLAY = 4,
  TS_AUTH_BLE_SECURITY_REQUIRED = 5,
  TS_AUTH_INVALID_FRAME = 6
};

enum TwinSignalSecurityFlag : uint8_t {
  TS_SECURITY_AUTH_REQUIRED = 0x01,
  TS_SECURITY_BLE_ENCRYPTION_REQUIRED = 0x02,
  TS_SECURITY_BLE_MITM_REQUIRED = 0x04,
  TS_SECURITY_CREDENTIAL_PROVISIONED = 0x08
};

#define TWINSIGNAL_OTA_MAX_PACKAGE_BYTES 0x140000 // 1280 KiB slot

// ESP app image header validation for incoming OTA packages. The first chunk
// must start with the ESP image magic (0xE9) and carry the ESP32-C3 chip id
// (esp_image_header_t.chip_id, little-endian uint16 at offset 12; 0x0005 =
// ESP_CHIP_ID_ESP32_C3). Packages for any other chip target are rejected
// before flash writes continue. esp_ota_end() re-verifies the complete image
// (header, segments, checksum) before the boot slot is switched.
#define TWINSIGNAL_OTA_IMAGE_MAGIC        0xE9
#define TWINSIGNAL_OTA_IMAGE_CHIP_ID      0x0005 // ESP_CHIP_ID_ESP32_C3
#define TWINSIGNAL_OTA_IMAGE_CHIP_ID_OFFSET 12

// Dedicated TwinSignal OTA ECDSA P-256 public key (SEC1 uncompressed, 65 bytes).
// Completely separate from PulseShift's OTA trust root.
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
  TS_OP_SET_BRIGHTNESS      = 0x10,
  TS_OP_SET_STRIP_CONFIG    = 0x11,
  TS_OP_SET_INDICATOR_TIME  = 0x12,
  TS_OP_SET_BRAKE_STROBE    = 0x13,
  TS_OP_SET_STARTUP_OPTIONS = 0x14,
  TS_OP_SAVE_CONFIG         = 0x20,
  TS_OP_RESTORE_DEFAULTS    = 0x21,
  TS_OP_RESTART_DEVICE      = 0x51,
  TS_OP_OTA_BEGIN           = 0x60,
  TS_OP_OTA_DATA            = 0x61,
  TS_OP_OTA_END             = 0x62,
  TS_OP_OTA_ABORT           = 0x63,
  TS_OP_OTA_CONFIRM         = 0x64
};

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
  TS_STATUS_REPLAY           = 0x0C
};

struct TwinSignalRuntimeConfig {
  uint8_t  brightness;
  uint16_t leftPixelCount;
  uint16_t rightPixelCount;
  bool     leftReverseSweep;
  bool     rightReverseSweep;
  uint16_t indicatorPeriodMs;
  uint16_t indicatorOnMs;
  uint16_t sweepDurationMs;
  uint16_t indicatorFadeMs;
  uint16_t brakeStrobeMs;
  uint16_t brakeStrobeStepMs;
  bool     runStartupAnimation;
  bool     skipStartupOnBrake;
  uint32_t configRevision;
};

inline bool validateTwinSignalConfig(const TwinSignalRuntimeConfig& cfg) {
  if (cfg.leftPixelCount < 1 || cfg.leftPixelCount > 120) return false;
  if (cfg.rightPixelCount < 1 || cfg.rightPixelCount > 120) return false;
  if (cfg.indicatorPeriodMs == 0 || cfg.indicatorOnMs == 0) return false;
  if (cfg.indicatorOnMs > cfg.indicatorPeriodMs) return false;
  if (cfg.indicatorFadeMs == 0 || cfg.indicatorFadeMs >= cfg.indicatorOnMs) return false;
  // The renderer divides indicator pulse time by the sweep duration.
  if (cfg.sweepDurationMs == 0) return false;
  if (static_cast<uint32_t>(cfg.sweepDurationMs) + cfg.indicatorFadeMs > cfg.indicatorOnMs) return false;
  if (cfg.brakeStrobeStepMs == 0) return false;
  return true;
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
  uint8_t  reserved;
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

struct TwinSignalConfigCmdPacket {
  uint8_t  version;           // 1
  uint8_t  opcode;
  uint16_t sequence;
  uint8_t  payloadLength;
  uint8_t  flags;
  uint8_t  payload[14];
};

struct TwinSignalConfigResultPacket {
  uint8_t  version;           // 1
  uint8_t  respondedOpcode;
  uint16_t sequence;
  uint8_t  status;
  uint32_t activeRevision;
  uint8_t  payloadLength;
  uint8_t  payload[10];
};

struct TwinSignalConfigResultPacketV2 {
  uint8_t  version;           // 2
  uint8_t  respondedOpcode;
  uint32_t counter;
  uint8_t  status;
  uint32_t activeRevision;
  uint8_t  payloadLength;
  uint8_t  payload[8];
};

struct TwinSignalAuthChallengePacket {
  uint8_t  protocolMajor;     // 2
  uint8_t  status;            // TwinSignalAuthStatus
  uint8_t  deviceId[6];       // ESP32-C3 Bluetooth MAC, little-endian byte order as returned by esp_read_mac
  uint8_t  serverNonce[16];   // fresh per read, single use, 30-second lifetime
};

struct TwinSignalAuthProofPacket {
  uint8_t  protocolMajor;     // 2
  uint8_t  clientNonce[16];
  uint32_t firstCounter;
  uint8_t  proof[32];         // HMAC-SHA-256(device-specific 32-byte credential)
};

struct TwinSignalAuthStatusPacket {
  uint8_t  protocolMajor;     // 2
  uint8_t  status;            // TwinSignalAuthStatus
  uint32_t firstCounter;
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
  uint8_t  version;           // 1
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
  uint8_t  reserved[2];
};

struct TwinSignalDeviceIdentityPacket {
  uint8_t  identitySchemaVersion; // 1
  uint16_t productId;             // 0x0002 = TwinSignal
  uint8_t  hardwareFamily;        // 0x02 = ESP32-C3
  uint8_t  protocolMajor;         // 1
  uint8_t  protocolMinor;         // 0
  uint8_t  firmwareMajor;
  uint8_t  firmwareMinor;
  uint8_t  firmwarePatch;
  uint8_t  reserved[7];
};

// TwinSignal Authenticated OTA Trailer (76 bytes appended to firmware binary)
// Magic: "TSOT" (0x54, 0x53, 0x4F, 0x54)
//
// Signature mode policy (TSOT v1, backward compatible). The flags byte
// declares the package mode explicitly; it is never inferred from payload
// bytes:
//  - Signed (flags 0x00, all existing releases): sigLen 64, ECDSA P-256 over
//    the SHA-256 of the application payload, verified against the pinned key.
//  - Unsigned (flags 0x01): sigLen 0 and all 64 signature bytes zero. No
//    signature is required or verified; CRC32, image structure, chip target,
//    size and partition checks still apply.
//  - Any other flag combination is rejected. A missing signature is never
//    treated as a valid signature.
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

#pragma pack(pop)

static_assert(sizeof(TwinSignalLiveStatePacket) == 20, "TwinSignalLiveStatePacket must be 20 bytes");
static_assert(sizeof(TwinSignalDiagnosticsPacket) == 20, "TwinSignalDiagnosticsPacket must be 20 bytes");
static_assert(sizeof(TwinSignalConfigCmdPacket) == 20, "TwinSignalConfigCmdPacket must be 20 bytes");
static_assert(sizeof(TwinSignalConfigResultPacket) == 20, "TwinSignalConfigResultPacket must be 20 bytes");
static_assert(sizeof(TwinSignalConfigResultPacketV2) == 20, "TwinSignalConfigResultPacketV2 must be 20 bytes");
static_assert(sizeof(TwinSignalAuthChallengePacket) == 24, "TwinSignalAuthChallengePacket must be 24 bytes");
static_assert(sizeof(TwinSignalAuthProofPacket) == 53, "TwinSignalAuthProofPacket must be 53 bytes");
static_assert(sizeof(TwinSignalAuthStatusPacket) == 6, "TwinSignalAuthStatusPacket must be 6 bytes");
static_assert(sizeof(TwinSignalConfigSnapshotPacket) == 28, "TwinSignalConfigSnapshotPacket must be 28 bytes");
static_assert(sizeof(TwinSignalCapabilitiesPacket) == 20, "TwinSignalCapabilitiesPacket must be 20 bytes");
static_assert(sizeof(TwinSignalDeviceIdentityPacket) == 16, "TwinSignalDeviceIdentityPacket must be 16 bytes");
static_assert(sizeof(TwinSignalOtaTrailer) == 76, "TwinSignalOtaTrailer must be 76 bytes");
