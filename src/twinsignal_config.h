// TwinSignal compile-time defaults, pin map, palette, and runtime config factory.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Adafruit_NeoPixel.h>
#include <stdint.h>
#include "twinsignal_ble_protocol.h"

// ---------------------------------------------------------------------------
// Pin assignment (ESP32-C3 Super Mini)
// ---------------------------------------------------------------------------
//
// All five pins are broken out on every Super Mini revision, none is a
// strapping pin (GPIO2/8/9), none carries USB (GPIO18/19) or UART0 (GPIO20/21),
// and each idles at its inactive level at reset thanks to polarity-derived
// pull resistors. Remap here for other ESP32-C3 board variants.
namespace Pins {
constexpr uint8_t LEFT_STRIP = 4;    // WS2812B data, left strip
constexpr uint8_t RIGHT_STRIP = 5;   // WS2812B data, right strip
constexpr uint8_t BRAKE = 3;         // brake signal input (momentary button in sim)
constexpr uint8_t LEFT_SWITCH = 0;   // left indicator signal input (latched switch in sim)
constexpr uint8_t RIGHT_SWITCH = 1;  // right indicator signal input (latched switch in sim)
}  // namespace Pins

// Input polarity: pin level that counts as "active". Matching pull-up /
// pull-down mode is derived in setup() so open inputs idle inactive.
#ifndef TWIN_BRAKE_ACTIVE_LEVEL
#define TWIN_BRAKE_ACTIVE_LEVEL LOW
#endif
#ifndef TWIN_SWITCH_ACTIVE_LEVEL
#define TWIN_SWITCH_ACTIVE_LEVEL HIGH
#endif
constexpr uint8_t BRAKE_ACTIVE_LEVEL = TWIN_BRAKE_ACTIVE_LEVEL;
constexpr uint8_t SWITCH_ACTIVE_LEVEL = TWIN_SWITCH_ACTIVE_LEVEL;

// ---------------------------------------------------------------------------
// Strip & timing configuration (-D TWIN_* overridable)
// ---------------------------------------------------------------------------

struct StripConfig {
  uint8_t pin;
  uint16_t pixelCount;
  bool reverseSweep;
  neoPixelType colorOrder;
};

#ifndef TWIN_LEFT_PIXELS
#define TWIN_LEFT_PIXELS TWINSIGNAL_DEFAULT_PIXELS
#endif
#ifndef TWIN_RIGHT_PIXELS
#define TWIN_RIGHT_PIXELS TWINSIGNAL_DEFAULT_PIXELS
#endif
#ifndef TWIN_STRIP_COLOR_ORDER
#define TWIN_STRIP_COLOR_ORDER (NEO_GRB + NEO_KHZ800)
#endif

constexpr StripConfig LEFT_STRIP_CONFIG = { Pins::LEFT_STRIP, TWIN_LEFT_PIXELS, false, TWIN_STRIP_COLOR_ORDER };
constexpr StripConfig RIGHT_STRIP_CONFIG = { Pins::RIGHT_STRIP, TWIN_RIGHT_PIXELS, false, TWIN_STRIP_COLOR_ORDER };

#ifndef TWIN_INDICATOR_PERIOD_MS
#define TWIN_INDICATOR_PERIOD_MS 1000  // full flasher cycle (ON + OFF)
#endif
#ifndef TWIN_INDICATOR_ON_MS
#define TWIN_INDICATOR_ON_MS 500  // ON part of each cycle
#endif
#ifndef TWIN_SWEEP_DURATION_MS
#define TWIN_SWEEP_DURATION_MS 260  // amber sweep travel time
#endif
#ifndef TWIN_INDICATOR_FADE_MS
// Amber fade-out at the end of ON. Phase 1 raised this from 80 ms so the fade
// spans ~9 render frames instead of ~5, which is what lets the per-frame easing
// in twinsignal_math.h spread the 8-bit steps out. The ON window and the
// flasher period are unchanged; only the fade length inside ON grows.
#define TWIN_INDICATOR_FADE_MS 150
#endif
#ifndef TWIN_BRAKE_STROBE_MS
#define TWIN_BRAKE_STROBE_MS 360  // 3 crisp pulses, then solid red
#endif
#ifndef TWIN_BRAKE_STROBE_STEP_MS
#define TWIN_BRAKE_STROBE_STEP_MS 60  // half-period of one strobe pulse
#endif
#ifndef TWIN_STARTUP_COMET_MS
#define TWIN_STARTUP_COMET_MS 340
#endif
#ifndef TWIN_STARTUP_FILL_MS
#define TWIN_STARTUP_FILL_MS 420
#endif
#ifndef TWIN_STARTUP_SETTLE_MS
#define TWIN_STARTUP_SETTLE_MS 450
#endif
#ifndef TWIN_FRAME_INTERVAL_MS
#define TWIN_FRAME_INTERVAL_MS 16  // ~60 FPS
#endif
#ifndef TWIN_DEBOUNCE_MS
#define TWIN_DEBOUNCE_MS 30  // input debounce window; 0 = raw reads
#endif

constexpr uint32_t INDICATOR_PERIOD_MS = TWIN_INDICATOR_PERIOD_MS;
constexpr uint32_t INDICATOR_ON_MS = TWIN_INDICATOR_ON_MS;
constexpr uint32_t SWEEP_DURATION_MS = TWIN_SWEEP_DURATION_MS;
constexpr uint32_t INDICATOR_FADE_MS = TWIN_INDICATOR_FADE_MS;
constexpr uint32_t BRAKE_STROBE_MS = TWIN_BRAKE_STROBE_MS;
constexpr uint32_t BRAKE_STROBE_STEP_MS = TWIN_BRAKE_STROBE_STEP_MS;
constexpr uint32_t STARTUP_COMET_MS = TWIN_STARTUP_COMET_MS;
constexpr uint32_t STARTUP_FILL_MS = TWIN_STARTUP_FILL_MS;
constexpr uint32_t STARTUP_SETTLE_MS = TWIN_STARTUP_SETTLE_MS;
constexpr uint32_t FRAME_INTERVAL_MS = TWIN_FRAME_INTERVAL_MS;
constexpr uint32_t DEBOUNCE_MS = TWIN_DEBOUNCE_MS;

// Phase 1: a strobe half-period shorter than two render frames cannot be
// reproduced by a 16 ms renderer - it aliases into an irregular blink. The
// animation speed setting is allowed to shorten the strobe step, so the clamp
// is applied at the render site (twinsignal_lighting.h currentBrakeColor).
// Default speed (100 %) leaves the 60 ms step untouched.
constexpr uint32_t MIN_STROBE_STEP_MS = 2u * FRAME_INTERVAL_MS;

// Behaviour switches.
// Disable GPIO3 brake sampling by default until a conditioned brake signal is
// physically connected (unconnected pins can read LOW on bench hardware and
// lock brake mode). Set to true only with verified brake input wiring.
// NOTE: Controller is NOT road-ready for brake signaling while false.
#ifndef TWIN_ENABLE_BRAKE_INPUT
#define TWIN_ENABLE_BRAKE_INPUT false
#endif
#ifndef TWIN_RUN_STARTUP_ANIMATION
#define TWIN_RUN_STARTUP_ANIMATION true
#endif
#ifndef TWIN_SKIP_STARTUP_ON_BRAKE
#define TWIN_SKIP_STARTUP_ON_BRAKE true
#endif
constexpr bool ENABLE_BRAKE_INPUT = TWIN_ENABLE_BRAKE_INPUT;
constexpr bool RUN_STARTUP_ANIMATION = TWIN_RUN_STARTUP_ANIMATION;
constexpr bool SKIP_STARTUP_ON_BRAKE = TWIN_SKIP_STARTUP_ON_BRAKE;

#if defined(TWIN_PRODUCTION_BUILD) && TWIN_PRODUCTION_BUILD
static_assert(ENABLE_BRAKE_INPUT,
              "TWIN_PRODUCTION_BUILD=1 requires TWIN_ENABLE_BRAKE_INPUT=true for road-ready brake signaling");
// Production wiring drives GPIO3 from the conditioned motorcycle brake line and
// reads it active HIGH (marker TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH). A
// production build compiled with the inverted default would silently misread
// every brake input, so refuse to build instead of trusting the tool invocation.
static_assert(BRAKE_ACTIVE_LEVEL == HIGH,
              "TWIN_PRODUCTION_BUILD=1 requires TWIN_BRAKE_ACTIVE_LEVEL=HIGH to match the "
              "qualified brake input conditioning (active HIGH on GPIO3)");
#endif

#ifndef TWIN_COMET_TAIL_FRACTION
#define TWIN_COMET_TAIL_FRACTION 0.225f
#endif
#ifndef TWIN_BRIGHTNESS
#define TWIN_BRIGHTNESS 220
#endif
constexpr float COMET_TAIL_FRACTION = TWIN_COMET_TAIL_FRACTION;
constexpr uint8_t BRIGHTNESS = TWIN_BRIGHTNESS;

#ifndef TWINSIGNAL_DEBUG_LIGHTING
#define TWINSIGNAL_DEBUG_LIGHTING 0
#endif

// Debug-only startup instrumentation (frame-time probe and effect cycler).
// Both are excluded from production images: a production build that enables
// either fails to compile, so no probe or cycler code can reach a shipped bin.
#ifndef TWINSIGNAL_DEBUG_STARTUP_PROBE
#define TWINSIGNAL_DEBUG_STARTUP_PROBE 0
#endif
#ifndef TWINSIGNAL_DEBUG_STARTUP_CYCLE
#define TWINSIGNAL_DEBUG_STARTUP_CYCLE 0
#endif
// Bench autostart: switches the probe and the effect cycler on at boot. Off by
// default so a debug build behaves like a normal one until asked to cycle.
#ifndef TWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART
#define TWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART 0
#endif
#if defined(TWIN_PRODUCTION_BUILD) && TWIN_PRODUCTION_BUILD
static_assert(TWINSIGNAL_DEBUG_STARTUP_PROBE == 0,
              "TWINSIGNAL_DEBUG_STARTUP_PROBE is a debug tool and must be 0 in a production build");
static_assert(TWINSIGNAL_DEBUG_STARTUP_CYCLE == 0,
              "TWINSIGNAL_DEBUG_STARTUP_CYCLE is a debug tool and must be 0 in a production build");
static_assert(TWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART == 0,
              "TWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART must be 0 in a production build");
#endif

// Startup safety guards (production behaviour, see twinsignal_startup_guard.h).
// A startup render frame longer than FRAME_US is "slow". The greeting is
// cancelled after CONSECUTIVE slow frames in a row, so one frame delayed by BLE
// traffic or a flash write cannot cancel an effect.
#ifndef TWIN_STARTUP_GUARD_FRAME_US
#define TWIN_STARTUP_GUARD_FRAME_US 8000u
#endif
#ifndef TWIN_STARTUP_GUARD_CONSECUTIVE
#define TWIN_STARTUP_GUARD_CONSECUTIVE 3u
#endif
constexpr uint32_t STARTUP_GUARD_FRAME_US = TWIN_STARTUP_GUARD_FRAME_US;
constexpr uint8_t STARTUP_GUARD_SLOW_FRAMES = TWIN_STARTUP_GUARD_CONSECUTIVE;

// Separate 8-bit brightness levels for running tail vs. active brake so idle
// WS2812B output stays visibly dim while brake hits full intensity.
#ifndef TWIN_TAIL_BRIGHTNESS_LEVEL
#define TWIN_TAIL_BRIGHTNESS_LEVEL 36u
#endif
#ifndef TWIN_TAIL_MIN_RED_LEVEL
#define TWIN_TAIL_MIN_RED_LEVEL 12u
#endif
#ifndef TWIN_BRAKE_LOW_BRIGHTNESS_LEVEL
#define TWIN_BRAKE_LOW_BRIGHTNESS_LEVEL 35u
#endif
constexpr uint8_t TAIL_BRIGHTNESS_LEVEL = TWIN_TAIL_BRIGHTNESS_LEVEL;
constexpr uint8_t TAIL_MIN_RED_LEVEL = TWIN_TAIL_MIN_RED_LEVEL;
constexpr uint8_t BRAKE_BRIGHTNESS_LEVEL = 255u;
constexpr uint8_t BRAKE_LOW_BRIGHTNESS_LEVEL = TWIN_BRAKE_LOW_BRIGHTNESS_LEVEL;

// Palette constants used by renderers and host tests.
inline const uint32_t COLOR_RED = Adafruit_NeoPixel::Color(255, 0, 0);
inline const uint32_t COLOR_TAIL = Adafruit_NeoPixel::Color(18, 0, 0);
inline const uint32_t COLOR_AMBER = Adafruit_NeoPixel::Color(255, 105, 0);
inline const uint32_t COLOR_BRAKE_LOW = Adafruit_NeoPixel::Color(35, 0, 0);
inline const uint32_t COLOR_BLACK = Adafruit_NeoPixel::Color(0, 0, 0);

// ---------------------------------------------------------------------------
// Compile-time configuration checks
// ---------------------------------------------------------------------------

static_assert(INDICATOR_PERIOD_MS > 0, "INDICATOR_PERIOD_MS must be non-zero (modulo by zero)");
static_assert(INDICATOR_ON_MS > 0, "INDICATOR_ON_MS must be non-zero (the indicator would never light)");
static_assert(SWEEP_DURATION_MS > 0 && INDICATOR_FADE_MS > 0 && BRAKE_STROBE_STEP_MS > 0,
              "timing divisors must be non-zero (divide by zero)");
static_assert(INDICATOR_ON_MS <= INDICATOR_PERIOD_MS,
              "indicator ON window must fit inside the flasher period");
static_assert(INDICATOR_FADE_MS < INDICATOR_ON_MS,
              "INDICATOR_FADE_MS must be shorter than INDICATOR_ON_MS "
              "(ON - FADE would underflow and silently disable the fade)");
static_assert(SWEEP_DURATION_MS + INDICATOR_FADE_MS <= INDICATOR_ON_MS,
              "sweep + fade must fit inside the indicator ON window "
              "(the sweep would otherwise be cut short mid-travel)");
static_assert(MIN_STROBE_STEP_MS >= FRAME_INTERVAL_MS,
              "MIN_STROBE_STEP_MS must cover at least one render frame");
static_assert(COMET_TAIL_FRACTION > 0.0f, "COMET_TAIL_FRACTION must be positive (divide by zero)");
static_assert(isValidTwinSignalLedCount(LEFT_STRIP_CONFIG.pixelCount) &&
              isValidTwinSignalLedCount(RIGHT_STRIP_CONFIG.pixelCount),
              "strip pixel counts must be one of 12, 14, 16, 18, 20, 22, 24");
static_assert(BRIGHTNESS >= TWINSIGNAL_MIN_BRIGHTNESS,
              "BRIGHTNESS must be at least TWINSIGNAL_MIN_BRIGHTNESS (25)");
static_assert(Pins::LEFT_STRIP != Pins::RIGHT_STRIP &&
              Pins::LEFT_STRIP != Pins::BRAKE &&
              Pins::RIGHT_STRIP != Pins::BRAKE &&
              Pins::LEFT_STRIP != Pins::LEFT_SWITCH &&
              Pins::LEFT_STRIP != Pins::RIGHT_SWITCH &&
              Pins::RIGHT_STRIP != Pins::LEFT_SWITCH &&
              Pins::RIGHT_STRIP != Pins::RIGHT_SWITCH &&
              Pins::BRAKE != Pins::LEFT_SWITCH &&
              Pins::BRAKE != Pins::RIGHT_SWITCH,
              "pin assignment conflict: each function needs its own GPIO");

// ---------------------------------------------------------------------------
// Shared state types & default runtime config factory
// ---------------------------------------------------------------------------

struct Inputs {
  bool brake;
  bool left;
  bool right;
};

enum class StartupPhase : uint8_t {
  CometOut,  // outward comet (0 -> N-1)
  CometIn,   // bounce comet back inward (N-1 -> 0)
  Fill,      // smooth outward fill to 100%
  Settle,    // smooth settle down to dim tail running light
  Done
};

enum class FrameRenderer : uint8_t {
  None = 0,
  Startup,
  Tail,
  Brake,
  Indicator,
  IndicatorOffBlack,
  BrakeAndIndicator,
  Preview,
  Animation
};

inline TwinSignalRuntimeConfig makeDefaultRuntimeConfig() {
  return TwinSignalRuntimeConfig{
    BRIGHTNESS,
    LEFT_STRIP_CONFIG.pixelCount,
    RIGHT_STRIP_CONFIG.pixelCount,
    LEFT_STRIP_CONFIG.reverseSweep,
    RIGHT_STRIP_CONFIG.reverseSweep,
    INDICATOR_PERIOD_MS,
    INDICATOR_ON_MS,
    SWEEP_DURATION_MS,
    INDICATOR_FADE_MS,
    BRAKE_STROBE_MS,
    BRAKE_STROBE_STEP_MS,
    RUN_STARTUP_ANIMATION,
    SKIP_STARTUP_ON_BRAKE,
    1u
  };
}
