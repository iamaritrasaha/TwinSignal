// TwinSignal BLE, NVS Persistence, PIN Pairing, and TSOT Dual-Slot OTA Controller
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "twinsignal_ble_protocol.h"

namespace TwinSignalBle {

using ConfigApplyFn = void (*)(const TwinSignalRuntimeConfig& cfg);

#if defined(ARDUINO_ARCH_ESP32)
void begin(TwinSignalRuntimeConfig& cfg, ConfigApplyFn onConfigApplied);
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
    uint32_t brakeEdges,
    uint32_t leftEdges,
    uint32_t rightEdges,
    bool bootButtonPressed,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
);
#else
inline void begin(TwinSignalRuntimeConfig&, ConfigApplyFn) {}
inline void poll(
    uint32_t,
    bool, bool, bool, bool,
    bool, bool, bool, bool,
    bool, uint8_t,
    uint32_t, uint32_t, uint32_t,
    bool,
    TwinSignalRuntimeConfig&, ConfigApplyFn
) {}
#endif

} // namespace TwinSignalBle
