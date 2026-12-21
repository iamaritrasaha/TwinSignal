// Debug-only startup instrumentation: per-effect frame-time probe and an
// effect cycler for bench work without the bike.
//
// Neither tool can reach a production image:
//   TWINSIGNAL_DEBUG_STARTUP_PROBE / TWINSIGNAL_DEBUG_STARTUP_CYCLE default to 0
//   and a TWIN_PRODUCTION_BUILD=1 build refuses to compile with either set.
//
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>

#include "twinsignal_config.h"

#if TWINSIGNAL_DEBUG_STARTUP_PROBE || TWINSIGNAL_DEBUG_STARTUP_CYCLE
#include <Arduino.h>

#include "twinsignal_lighting.h"
#endif

#if TWINSIGNAL_DEBUG_STARTUP_PROBE

// Worst-case and mean micros() cost of one startup render, per effect.
//
// The window measured is renderStartupFrame() alone: every Fx function, the
// decay accumulators, the gamma compose and setPixelColor() for both strips.
// presentStrips()/show() is excluded because it is shared with every other
// renderer and its cost does not depend on the startup style.
//
// Budget: worst case must stay under 6 ms per frame at 24 LEDs per strip so a
// 16 ms frame still leaves room for BLE and the brake path.
namespace TwinSignalStartupProbe {

constexpr uint32_t BUDGET_US = 6000u;
constexpr uint8_t kEffectSlots = TS_STARTUP_EFFECT_MAX + 1u;

struct EffectStats {
  uint32_t frames = 0;
  uint32_t maxUs = 0;
  uint64_t sumUs = 0;
};

inline EffectStats* stats() {
  static EffectStats table[kEffectSlots];
  return table;
}

// Off until asked: a debug build must not print probe lines during a normal run.
inline bool& enabled() {
  static bool value = TWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART != 0;
  return value;
}

inline void setEnabled(bool on) { enabled() = on; }

inline void record(uint8_t effectId, uint32_t microsTaken) {
  if (!enabled()) return;
  if (effectId >= kEffectSlots) return;
  EffectStats& s = stats()[effectId];
  ++s.frames;
  s.sumUs += microsTaken;
  if (microsTaken > s.maxUs) s.maxUs = microsTaken;
}

inline void reset() {
  EffectStats* table = stats();
  for (uint8_t i = 0; i < kEffectSlots; ++i) table[i] = EffectStats{};
}

// Prints one line per effect that rendered at least one frame, plus a verdict
// against BUDGET_US. Called when a greeting ends and from the periodic flush.
inline void flush() {
  if (!enabled()) return;
  EffectStats* table = stats();
  uint32_t worstUs = 0;
  uint8_t worstId = 0;
  bool any = false;
  Serial.println(F("STARTUP_PROBE begin (render only, show() excluded)"));
  for (uint8_t i = 0; i < kEffectSlots; ++i) {
    const EffectStats& s = table[i];
    if (s.frames == 0) continue;
    any = true;
    const uint32_t avgUs = static_cast<uint32_t>(s.sumUs / s.frames);
    if (s.maxUs > worstUs) {
      worstUs = s.maxUs;
      worstId = i;
    }
    Serial.print(F("STARTUP_PROBE id="));
    Serial.print(static_cast<unsigned>(i));
    Serial.print(F(" name="));
    const char* name = TwinSignalStartupFx::nameFor(i);
    Serial.print(name != nullptr ? name : "?");
    Serial.print(F(" frames="));
    Serial.print(s.frames);
    Serial.print(F(" max_us="));
    Serial.print(s.maxUs);
    Serial.print(F(" avg_us="));
    Serial.print(avgUs);
    Serial.print(F(" budget_us="));
    Serial.println(BUDGET_US);
  }
  if (any) {
    Serial.print(F("STARTUP_PROBE worst id="));
    Serial.print(static_cast<unsigned>(worstId));
    Serial.print(F(" max_us="));
    Serial.print(worstUs);
    Serial.print(F(" verdict="));
    Serial.println(worstUs < BUDGET_US ? "PASS" : "OVER_BUDGET");
  } else {
    Serial.println(F("STARTUP_PROBE no frames recorded"));
  }
  reset();
}

inline void flushIfDue(uint32_t now, uint32_t& lastFlushMs) {
  if (now - lastFlushMs < 5000u) return;
  lastFlushMs = now;
  flush();
}

}  // namespace TwinSignalStartupProbe

#endif  // TWINSIGNAL_DEBUG_STARTUP_PROBE

#if TWINSIGNAL_DEBUG_STARTUP_CYCLE

// Bench cycler: plays every startup effect in order with a short pause between
// greetings so each one can be watched on the strip. It obeys the same safety
// rules as the real greeting: it refuses to start while any brake, indicator or
// hazard signal is present and it cancels the moment one appears.
namespace TwinSignalStartupCycle {

constexpr uint32_t GAP_MS = 700u;
constexpr uint32_t LOG_MS = 0u;

inline uint32_t& lastEndMs() {
  static uint32_t value = 0;
  return value;
}
inline uint8_t& nextId() {
  static uint8_t value = TS_STARTUP_EFFECT_COMET_FILL;
  return value;
}
inline bool& announced() {
  static bool value = false;
  return value;
}

// Off until asked (see TWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART). While off,
// poll() does nothing at all, so a debug build can run the normal suite.
inline bool& enabled() {
  static bool value = TWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART != 0;
  return value;
}

inline void setEnabled(bool on) {
  enabled() = on;
  lastEndMs() = millis();
}

inline void arm(uint32_t now, uint8_t effectId) {
  g_cfg.startupEffect = effectId;
  g_startupCancelled = false;
  startupPhase = StartupPhase::CometOut;
  startupPhaseStart = now;
  TwinSignalStartupFx::renderer().reset();
  g_forceStripRefresh = true;
  Serial.print(F("STARTUP_CYCLE play id="));
  Serial.print(static_cast<unsigned>(effectId));
  Serial.print(F(" name="));
  const char* name = TwinSignalStartupFx::nameFor(effectId);
  Serial.print(name != nullptr ? name : "?");
  Serial.print(F(" duration_ms="));
  Serial.println(startupEffectDurationMs(g_cfg));
}

// Call once per loop pass, after advanceStartupState().
inline void poll(uint32_t now, bool brakeActive, bool leftActive, bool rightActive) {
  if (!enabled()) return;
  const bool anySignal = brakeActive || leftActive || rightActive;
  if (anySignal) {
    if (startupPhase != StartupPhase::Done) {
      Serial.println(F("STARTUP_CYCLE cancelled by input"));
      g_startupCancelled = true;
      startupPhase = StartupPhase::Done;
      TwinSignalStartupFx::renderer().reset();
    }
    lastEndMs() = now;
    announced() = false;
    return;
  }
  if (startupPhase != StartupPhase::Done) {
    lastEndMs() = now;
    return;
  }
  if (now - lastEndMs() < GAP_MS) return;

  uint8_t id = nextId();
  // Skip nothing: every ID from 0 to TS_STARTUP_EFFECT_MAX is played in order.
  arm(now, id);
  ++id;
  if (id > TS_STARTUP_EFFECT_MAX) id = TS_STARTUP_EFFECT_COMET_FILL;
  nextId() = id;
  announced() = true;
}

}  // namespace TwinSignalStartupCycle

#endif  // TWINSIGNAL_DEBUG_STARTUP_CYCLE
