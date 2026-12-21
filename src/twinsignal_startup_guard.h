// TwinSignal startup safety guards (applied on every boot, not debug only).
// SPDX-License-Identifier: Apache-2.0
//
// Two guards protect the decorative startup greeting on a device that may be
// reachable only over the air:
//
//   1. Reset-reason skip: if the previous boot ended in a panic, a watchdog or
//      a brownout, the greeting is skipped for this boot only. A decorative
//      animation must never be the reason a board keeps rebooting. Nothing is
//      stored, so the next clean boot plays normally.
//
//   2. Frame-time guard: if STARTUP_GUARD_SLOW_FRAMES startup frames in a
//      row take longer than STARTUP_GUARD_FRAME_US, the greeting is
//      cancelled for this boot. One slow frame (BLE preemption, a flash write
//      landing on the same tick) must never cancel an effect, so the streak
//      resets on any frame inside budget.
//
// Both are pure policy, kept out of the sketch so the host suite can drive them
// directly. See docs/STARTUP-EFFECTS.md and TwinSignal.ino setup()/loop().
#pragma once

#include <stdint.h>

#include "twinsignal_config.h"

#ifdef ARDUINO_ARCH_ESP32
#include <esp_system.h>
#endif

namespace TwinSignalStartupGuard {

// Normalised reset reasons. Kept separate from esp_reset_reason_t so the host
// build can exercise the policy without the ESP-IDF.
enum class BootKind : uint8_t {
  Clean = 0,
  PowerOn,
  Panic,
  TaskWdt,
  IntWdt,
  Wdt,
  Brownout,
  Software,
  DeepSleep,
  External,
  Other
};

// A greeting is skipped after any abnormal termination. PowerOn, Software
// (esp_restart), DeepSleep and External resets are all considered clean: an
// ordinary ignition cycle or an OTA reboot must play the greeting.
inline bool shouldSkipStartupForReset(BootKind kind) {
  switch (kind) {
    case BootKind::Panic:
    case BootKind::TaskWdt:
    case BootKind::IntWdt:
    case BootKind::Wdt:
    case BootKind::Brownout:
      return true;
    default:
      return false;
  }
}

#ifdef ARDUINO_ARCH_ESP32
inline BootKind currentBootKind() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return BootKind::PowerOn;
    case ESP_RST_PANIC: return BootKind::Panic;
    case ESP_RST_TASK_WDT: return BootKind::TaskWdt;
    case ESP_RST_INT_WDT: return BootKind::IntWdt;
    case ESP_RST_WDT: return BootKind::Wdt;
    case ESP_RST_BROWNOUT: return BootKind::Brownout;
    case ESP_RST_SW: return BootKind::Software;
    case ESP_RST_DEEPSLEEP: return BootKind::DeepSleep;
    case ESP_RST_EXT: return BootKind::External;
    default: return BootKind::Other;
  }
}
#else
// Host suite: the test sets the reason it wants setup() to observe.
extern BootKind g_hostBootKind;
inline BootKind currentBootKind() { return g_hostBootKind; }
#endif

// Consecutive-slow-frame guard. Deterministic and allocation free.
struct FrameTimeGuard {
  uint8_t slowStreak = 0;
  bool tripped = false;

  void reset() {
    slowStreak = 0;
    tripped = false;
  }

  // Feed one measured startup render duration. Returns true once the greeting
  // must be cancelled for this boot (and keeps returning true).
  bool observe(uint32_t frameUs) {
    if (tripped) return true;
    if (frameUs > STARTUP_GUARD_FRAME_US) {
      if (slowStreak < 0xFFu) ++slowStreak;
      if (slowStreak >= STARTUP_GUARD_SLOW_FRAMES) {
        tripped = true;
      }
    } else {
      slowStreak = 0;
    }
    return tripped;
  }
};

static_assert(STARTUP_GUARD_SLOW_FRAMES >= 2u,
              "a single slow frame must never cancel the greeting");
static_assert(STARTUP_GUARD_FRAME_US < 16000u,
              "the guard threshold must stay inside one render frame");

}  // namespace TwinSignalStartupGuard
