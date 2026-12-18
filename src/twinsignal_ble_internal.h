// TwinSignal BLE internal module boundaries (ESP32-C3 only)
// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(ARDUINO_ARCH_ESP32)

#include "twinsignal_ble.h"
#include "twinsignal_auth_session.h"
#include "twinsignal_ota_policy.h"
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mbedtls/sha256.h>
#include <atomic>
#include <stddef.h>
#include <stdint.h>

namespace TwinSignalBle {
namespace detail {

inline constexpr size_t CMD_QUEUE_CAP = 16;
inline constexpr uint8_t DEFAULT_BRIGHTNESS = 220;

// Full restore-defaults runtime config. Effect, color and animation-speed
// fields come from TwinSignalRuntimeConfig's default member initializers (the
// single source of truth for protocol defaults); only the core fields, which
// have no NSDMI, are explicit here. KEEP IN SYNC with makeDefaultRuntimeConfig()
// only where the two contracts intentionally coincide: this one restores the
// fixed command-layer defaults, the boot factory uses the TWIN_* build knobs.
inline TwinSignalRuntimeConfig makeRestoreDefaultsConfig() {
  TwinSignalRuntimeConfig cfg{};
  cfg.brightness = DEFAULT_BRIGHTNESS;
  cfg.leftPixelCount = TWINSIGNAL_DEFAULT_PIXELS;
  cfg.rightPixelCount = TWINSIGNAL_DEFAULT_PIXELS;
  cfg.leftReverseSweep = false;
  cfg.rightReverseSweep = false;
  cfg.indicatorPeriodMs = 1000;
  cfg.indicatorOnMs = 500;
  cfg.sweepDurationMs = 260;
  cfg.indicatorFadeMs = 80;
  cfg.brakeStrobeMs = 360;
  cfg.brakeStrobeStepMs = 60;
  cfg.runStartupAnimation = true;
  cfg.skipStartupOnBrake = true;
  return cfg;
}
inline constexpr size_t BLE_CMD_MAX_BYTES =
    TWINSIGNAL_CMD_V3_HEADER_BYTES + TWINSIGNAL_CMD_V3_MAX_PAYLOAD + TWINSIGNAL_AUTH_CMD_MAC_BYTES;
inline constexpr size_t OTA_APP_DESC_OFFSET = 32;
inline constexpr size_t OTA_HEADER_VERIFY_BYTES = 64;
inline constexpr size_t OTA_MIN_CHUNK_BYTES = 32;

inline uint16_t readU16(const uint8_t* p) {
  return TwinSignalSecurity::readLe16(p);
}

inline uint32_t readU32(const uint8_t* p) {
  return TwinSignalSecurity::readLe32(p);
}

struct QueuedCmd {
  uint8_t data[BLE_CMD_MAX_BYTES];
  uint8_t len;
  uint16_t connHandle;
  uint32_t counter;
  uint32_t receivedAtMs;
  uint8_t rejectionStatus;
};

enum class OtaState : uint8_t {
  Idle = 0,
  Active = 1,
  RebootPending = 2
};

enum class PendingAuthStage : uint8_t {
  None = 0,
  Queued = 1,
  VerifyingCurrentPin = 2,
  RunningPbkdf2 = 3
};

struct PendingAuthWork {
  PendingAuthStage stage = PendingAuthStage::None;
  uint32_t jobId = 0;
  uint8_t authOp = 0;
  uint16_t connHandle = BLE_HS_CONN_HANDLE_NONE;
  uint32_t receivedMs = 0;
  uint32_t firstCounter = 0;
  uint8_t clientId[TWINSIGNAL_AUTH_CLIENT_ID_BYTES]{};
  uint8_t labelLen = 0;
  uint8_t label[TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  uint8_t clientNonce[TWINSIGNAL_AUTH_NONCE_BYTES]{};
  uint8_t clientPub[TWINSIGNAL_AUTH_PUBKEY_BYTES]{};
  uint8_t proofOrTag[TWINSIGNAL_AUTH_PROOF_BYTES]{};
  uint8_t wrappedPin1[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t wrappedPin2[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t wrappedRecoveryKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t wrappedRecoverySecret[TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES]{};
  // Server-side context captured when job begins in poll()
  uint8_t sharedSecret[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t serverNonce[TWINSIGNAL_AUTH_NONCE_BYTES]{};
  uint8_t serverPub[TWINSIGNAL_AUTH_PUBKEY_BYTES]{};
  uint8_t newPinSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t newRecoverySalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t newPinPlain[TWINSIGNAL_AUTH_PIN_LENGTH]{};
  uint8_t newRecoverySecretPlain[TWINSIGNAL_AUTH_RECOVERY_SECRET_BYTES]{};
  uint8_t recoveryWrapKey[TWINSIGNAL_AUTH_KEY_BYTES]{};
  TwinSignalSecurity::Pbkdf2Job pbkdf2Job;
};

struct CommandContext {
  uint32_t nowMs;
  uint32_t receivedAtMs;
  bool brakeActive;
  bool leftActive;
  bool rightActive;
  bool isOwnerSession;
  TwinSignalRuntimeConfig& cfg;
  ConfigApplyFn onConfigApplied;
  bool changed;
};

// Shared connection & GATT handles (defined in twinsignal_ble.cpp)
extern std::atomic<bool> s_connected;
extern std::atomic<uint16_t> s_connHandle;
extern std::atomic<bool> s_authSub;
extern NimBLECharacteristic* s_authStatusChar;

// Shared NVS status counters (defined in twinsignal_nvs.cpp)
extern std::atomic<bool> s_nvsLoaded;
extern std::atomic<uint8_t> s_nvsSaveCount;
extern std::atomic<uint8_t> s_nvsErrorCount;

// Shared auth state flags (defined in twinsignal_ble_auth.cpp)
extern SemaphoreHandle_t s_authMux;
extern std::atomic<bool> s_authConfigChanged;

// Shared OTA state flags (defined in twinsignal_ble_ota.cpp)
extern std::atomic<bool> s_otaAbortPending;
extern std::atomic<bool> s_otaRebootScheduled;

// --- NVS persistence (twinsignal_nvs.cpp) -----------------------------------
bool loadConfigFromNvs(TwinSignalRuntimeConfig& cfg);
bool saveConfigToNvs(const TwinSignalRuntimeConfig& cfg);
uint32_t loadMinOtaSecureVersionFromNvs();
bool saveMinOtaSecureVersionToNvs(uint32_t secVer);
void incrementNvsErrorCount();
bool loadAuthFromNvsStore(
    bool& outClaimed,
    uint8_t& outAuthMode,
    uint8_t outPinSalt[TWINSIGNAL_AUTH_SALT_BYTES],
    uint8_t outPinVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    bool& outRecoveryConfigured,
    uint8_t outRecoverySalt[TWINSIGNAL_AUTH_SALT_BYTES],
    uint8_t outRecoveryVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    uint32_t& outFails,
    TwinSignalSecurity::AuthorizedDeviceTable& outTable
);
bool savePinThrottleToNvs(uint32_t fails);
bool savePinVerifierToNvs(
    const uint8_t salt[TWINSIGNAL_AUTH_SALT_BYTES],
    const uint8_t verifier[TWINSIGNAL_AUTH_KEY_BYTES]
);
bool saveAuthModeToNvs(uint8_t mode);
bool saveOwnerEnrollmentToNvs(
    const uint8_t pinSalt[TWINSIGNAL_AUTH_SALT_BYTES],
    const uint8_t pinVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    const uint8_t recSalt[TWINSIGNAL_AUTH_SALT_BYTES],
    const uint8_t recVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    const TwinSignalSecurity::AuthorizedDeviceRecord& ownerRec
);
bool saveAuthSlotToNvs(size_t idx, const TwinSignalSecurity::AuthorizedDeviceRecord& rec);
bool clearAuthSlotInNvs(size_t idx);
bool clearAllAuthInNvs();

// --- Auth & security management (twinsignal_ble_auth.cpp) -------------------
void initAuthState(uint32_t nowMs);
void onBleConnectAuth(uint16_t connHandle);
void onBleDisconnectAuth();
bool authorizeIncomingCommand(
    uint16_t connHandle,
    uint32_t counter,
    const TwinSignalCmdHeaderV3& hdr,
    const uint8_t* frameBytes,
    size_t bodyLen,
    const uint8_t* macTag,
    uint8_t& outRejectionStatus
);
void querySessionAuthSnapshot(
    uint16_t connHandle,
    uint8_t& outAuthMode,
    bool& outSessionAuthorized,
    bool& outIsOwner
);
void querySecurityCapabilitiesSnapshot(
    uint32_t nowMs,
    bool& outClaimed,
    uint8_t& outAuthMode,
    bool& outEnrollOpen,
    bool& outLockedOut,
    bool& outRecSet,
    uint8_t& outPairedCount
);
void refreshAuthTimers(uint32_t nowMs);
void pregenerateEphemeralKeyIfNeeded();
void pollSerialAuth(uint32_t nowMs);
void processPendingAuth(uint32_t nowMs, const TwinSignalRuntimeConfig& cfg);
void handleAuthChallengeRead(NimBLECharacteristic* pChar, uint16_t connHandle, uint32_t nowMs);
void handleAuthProofWrite(NimBLECharacteristic* pChar, uint16_t connHandle, uint32_t nowMs);
void handleAuthDevicesRead(NimBLECharacteristic* pChar, uint16_t connHandle);
uint8_t handleCmdSetEnrollmentWindow(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdRevokeDevice(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdRevokeOtherDevices(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdRenameDevice(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdSetAuthMode(const uint8_t* payload, uint16_t plen, CommandContext& ctx);

// --- OTA engine (twinsignal_ble_ota.cpp) ------------------------------------
void abortOtaSession();
void requestOtaAbortFromDisconnect();
void pollOtaMaintenance(uint32_t nowMs);
OtaLedStatus otaLedStatusImpl();
void scheduleDeviceRestart(uint32_t nowMs);
uint8_t activeOtaSlot();
uint8_t computeOtaFlags();
uint8_t handleCmdRestartDevice(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdOtaBegin(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdOtaData(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdOtaEnd(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdOtaAbort(const uint8_t* payload, uint16_t plen, CommandContext& ctx);
uint8_t handleCmdOtaConfirm(const uint8_t* payload, uint16_t plen, CommandContext& ctx);

// --- Snapshot/Caps publication (twinsignal_ble.cpp) -------------------------
void publishSnapshotAndCaps(const TwinSignalRuntimeConfig& cfg);

} // namespace detail
} // namespace TwinSignalBle

#endif
