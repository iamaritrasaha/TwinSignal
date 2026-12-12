// TwinSignal BLE, NVS Persistence, Owner Claim/Recovery, and TSOT Dual-Slot OTA Controller
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "twinsignal_ble_protocol.h"
#include "twinsignal_preview.h"

namespace TwinSignalBle {

using ConfigApplyFn = void (*)(const TwinSignalRuntimeConfig& cfg);

struct PreviewSnapshot {
  uint8_t state;
  uint8_t scenario;
  uint8_t endReason;
  uint32_t elapsedMs;
  TwinSignalRuntimeConfig config;
};

#if defined(ARDUINO_ARCH_ESP32)
void begin(TwinSignalRuntimeConfig& cfg, ConfigApplyFn onConfigApplied, bool brakeInputEnabled);
void maintainPreview(
    uint32_t nowMs,
    bool brakeInputEnabled,
    bool brakeActive,
    bool leftActive,
    bool rightActive,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
);
bool previewSnapshot(uint32_t nowMs, PreviewSnapshot& out);
void poll(
    uint32_t nowMs,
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
    bool brakeInputEnabled,
    uint32_t brakeEdges,
    uint32_t leftEdges,
    uint32_t rightEdges,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
);
#else
inline void begin(TwinSignalRuntimeConfig&, ConfigApplyFn, bool) {}
inline void maintainPreview(uint32_t, bool, bool, bool, bool, TwinSignalRuntimeConfig&, ConfigApplyFn) {}
inline bool previewSnapshot(uint32_t, PreviewSnapshot&) { return false; }
inline void poll(
    uint32_t,
    bool, bool, bool, bool,
    bool, bool, bool, bool,
    bool, uint8_t, bool,
    uint32_t, uint32_t, uint32_t,
    TwinSignalRuntimeConfig&, ConfigApplyFn
) {}
#endif

} // namespace TwinSignalBle
