// TwinSignal non-blocking input sampling and symmetric leaky-integrator debounce.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Arduino.h>
#include <stdint.h>
#include "twinsignal_config.h"

// Non-blocking symmetric leaky-integrator debounce state.
// First three fields remain aggregate-compatible with {stable, lastRaw, lastRawChangeMs}.
struct InputTracker {
  bool stable;              // debounced logical state (true = input active)
  bool lastRaw;             // last raw logical reading
  uint32_t lastRawChangeMs; // timestamp of most recent raw edge
  uint32_t lastSampleMs;    // timestamp of last integrator update
  uint32_t integratorMs;    // bounded integrator in [0, DEBOUNCE_MS]
};

// True when the pin sits at its configured active level.
inline bool readLogical(uint8_t pin, uint8_t activeLevel) {
  return digitalRead(pin) == activeLevel;
}

// Seeds the tracker with the current boot-time control state so an active
// switch at reset does not register as a fresh transition.
inline void primeTracker(InputTracker& tracker, bool active, uint32_t now) {
  tracker.stable = active;
  tracker.lastRaw = active;
  tracker.lastRawChangeMs = now;
  tracker.lastSampleMs = now;
  tracker.integratorMs = active ? DEBOUNCE_MS : 0u;
}

// Advances the bounded symmetric leaky-integrator debouncer [0, DEBOUNCE_MS].
// Sub-window EMI spikes cannot latch the opposite state indefinitely because
// valid samples drain/fill the integrator proportionally to elapsed time.
// Returns true when the debounced state transitions.
inline bool updateTracker(InputTracker& tracker, bool rawActive, uint32_t now) {
  if (rawActive != tracker.lastRaw) {
    tracker.lastRaw = rawActive;
    tracker.lastRawChangeMs = now;
  }

  if (DEBOUNCE_MS == 0u) {
    tracker.lastSampleMs = now;
    tracker.integratorMs = 0u;
    if (rawActive == tracker.stable) return false;
    tracker.stable = rawActive;
    return true;
  }

  const uint32_t elapsed = now - tracker.lastSampleMs;  // unsigned wrap-safe
  const uint32_t dt = (elapsed < DEBOUNCE_MS) ? elapsed : DEBOUNCE_MS;
  tracker.lastSampleMs = now;

  if (rawActive) {
    const uint32_t room = (tracker.integratorMs < DEBOUNCE_MS)
                            ? (DEBOUNCE_MS - tracker.integratorMs)
                            : 0u;
    tracker.integratorMs += (dt < room) ? dt : room;
    if (!tracker.stable && tracker.integratorMs >= DEBOUNCE_MS) {
      tracker.stable = true;
      return true;
    }
  } else {
    tracker.integratorMs = (dt < tracker.integratorMs) ? (tracker.integratorMs - dt) : 0u;
    if (tracker.stable && tracker.integratorMs == 0u) {
      tracker.stable = false;
      return true;
    }
  }

  return false;
}
