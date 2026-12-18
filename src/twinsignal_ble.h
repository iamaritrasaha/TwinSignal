// TwinSignal BLE, NVS Persistence, Owner Claim/Recovery, and TSOT Dual-Slot OTA Controller
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "twinsignal_ble_protocol.h"
#include "twinsignal_preview.h"
#include "twinsignal_animation.h"
#if !defined(ARDUINO_ARCH_ESP32)
#include "twinsignal_custom_animation.h"
#endif

class Adafruit_NeoPixel;

namespace TwinSignalBle {

using ConfigApplyFn = void (*)(const TwinSignalRuntimeConfig& cfg);

// LED-visible OTA transfer state for the main-loop render arbitration.
enum class OtaLedPhase : uint8_t { None = 0, Progress = 1, Success = 2, Failed = 3 };

struct OtaLedStatus {
  OtaLedPhase phase = OtaLedPhase::None;
  uint8_t progressPercent = 0;  // valid when phase == Progress
};

struct PreviewSnapshot {
  uint8_t state;
  uint8_t scenario;
  uint8_t endReason;
  uint32_t elapsedMs;
  TwinSignalRuntimeConfig config;
};

struct LiveTelemetry {
  uint32_t nowMs = 0;
  bool brakeActive = false;
  bool brakeRawActive = false;
  bool brakePinHigh = false;
  bool brakeActiveLevelHigh = false;
  bool leftActive = false;
  bool leftRawActive = false;
  bool rightActive = false;
  bool rightRawActive = false;
  bool indicatorPulse = false;
  uint8_t startupPhase = 0;
  bool brakeInputEnabled = false;
  uint32_t brakeEdges = 0;
  uint32_t leftEdges = 0;
  uint32_t rightEdges = 0;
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
OtaLedStatus otaLedStatus();
void animationTick(uint32_t nowMs, bool suppressOutput);
bool animationFrame(uint32_t nowMs, TwinSignalAnimation::Frame& out);
bool customAnimationRender(
    uint32_t nowMs,
    Adafruit_NeoPixel& leftStrip,
    Adafruit_NeoPixel& rightStrip,
    const TwinSignalRuntimeConfig& cfg
);
void poll(
    const LiveTelemetry& telemetry,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
);
#else
inline TwinSignalCustomAnimation::CustomAnimationEngine*& hostCustomAnimEngine() {
  static TwinSignalCustomAnimation::CustomAnimationEngine* ptr = nullptr;
  return ptr;
}
inline void begin(TwinSignalRuntimeConfig&, ConfigApplyFn, bool) {}
inline void maintainPreview(uint32_t, bool, bool, bool, bool, TwinSignalRuntimeConfig&, ConfigApplyFn) {}
inline bool previewSnapshot(uint32_t, PreviewSnapshot&) { return false; }
inline OtaLedStatus otaLedStatus() { return OtaLedStatus{}; }
inline void animationTick(uint32_t nowMs, bool suppressOutput) {
  if (hostCustomAnimEngine() != nullptr) {
    hostCustomAnimEngine()->tick(nowMs, suppressOutput);
  }
}
inline bool animationFrame(uint32_t, TwinSignalAnimation::Frame&) { return false; }
inline bool customAnimationRender(
    uint32_t nowMs,
    Adafruit_NeoPixel& leftStrip,
    Adafruit_NeoPixel& rightStrip,
    const TwinSignalRuntimeConfig& cfg
) {
  if (hostCustomAnimEngine() == nullptr) return false;
  return hostCustomAnimEngine()->render(nowMs, leftStrip, rightStrip, cfg.brightness);
}
inline void poll(const LiveTelemetry&, TwinSignalRuntimeConfig&, ConfigApplyFn) {}
#endif

} // namespace TwinSignalBle
