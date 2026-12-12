// TwinSignal - dual-strip brake + turn-indicator firmware.
// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Aritra Saha
//
// Official hardware target: ESP32-C3 (RISC-V, single core, Wi-Fi + BLE),
// physically an ESP32-C3 Super Mini class development board. See README.md
// for the verified pinout rationale and wiring.
//
// This sketch models the bike's indicator switch state and generates the
// flashing cycle locally. Physical-bike firmware reads the original
// brake/indicator signal circuits through suitable interface circuitry
// (READ-ONLY: TwinSignal never drives anything back into the bike's
// lighting circuits).
//
// Everything tweakable lives in the Configuration section below. The
// static_asserts after it catch timing combinations that would misbehave at
// runtime (unsigned underflow in the fade window, divide-by-zero faults, a
// sweep that no longer fits inside its ON window). Numeric defaults can be
// overridden at build time with -D flags (the test harness in test/ uses
// this) without editing the file.
//
// The whole sketch is non-blocking: loop() debounces inputs, advances the
// startup state machine and renders animations from a millis() time base,
// with no delay()-driven loops anywhere on the running path.

#include <Adafruit_NeoPixel.h>
#include <math.h>
#include "src/twinsignal_ble_protocol.h"
#include "src/twinsignal_ble.h"

struct Inputs;
struct InputTracker;
enum class StartupPhase : uint8_t;

// ---------------------------------------------------------------------------
// Pin assignment (ESP32-C3)
// ---------------------------------------------------------------------------
//
// Physical target: ESP32-C3 Super Mini (Aitewin "SuperMini" and compatible
// clones). Verified board facts (see README "GPIO assignments" for sources):
//
//   - Exposed GPIOs: 0-10, 20 (UART0 RX), 21 (UART0 TX). GPIO11-17 belong to
//     the internal flash, GPIO18/19 are the native USB pads (not on header).
//   - Strapping pins: GPIO2 (must be HIGH at reset), GPIO8 (onboard blue
//     LED, must be HIGH for download boot), GPIO9 (BOOT button, pulled up).
//   - GPIO4-7 double as wired JTAG; the practical debug path on this board
//     is USB-Serial-JTAG via the USB connector, which stays available.
//
// All five pins below are broken out on every Super Mini revision, none is a
// strapping pin, none carries USB or UART0, and each idles at its inactive
// level at reset thanks to the polarity-derived pull resistors. To support a
// different ESP32-C3 board variant, remap them here - nothing else in the
// firmware references raw pin numbers.
namespace Pins {
constexpr uint8_t LEFT_STRIP = 4;    // WS2812B data, left strip
constexpr uint8_t RIGHT_STRIP = 5;   // WS2812B data, right strip
constexpr uint8_t BRAKE = 3;         // brake signal input (momentary button in sim)
constexpr uint8_t LEFT_SWITCH = 0;   // left indicator signal input (latched switch in sim)
constexpr uint8_t RIGHT_SWITCH = 1;  // right indicator signal input (latched switch in sim)
}

// Why these pins are safe:
//   - GPIO0/1: no strapping role on ESP32-C3, so idling LOW (pull-down while
//     the switch is off) cannot affect boot - unlike classic ESP32's GPIO0.
//   - GPIO3: idles HIGH via pull-up (brake inactive); no reset-time role.
//   - GPIO4/5: free, ADC1-capable, no reset-time role. Trade-off: they also
//     mux wired JTAG (MTMS/MTDI); USB-Serial-JTAG remains available.
//   - Deliberately NOT used: GPIO2/8/9 (strapping: boot failures if pulled
//     against their required reset level), GPIO6/7 (exposed on some
//     revisions but constrained - reserved), GPIO20/21 (UART0 = serial
//     console / Wokwi serial monitor), GPIO10 (kept spare for expansion).
//   - Inputs are 3.3 V logic only. Never wire motorcycle 12 V signals
//     directly to a GPIO; physical deployment needs protected conditioning
//     (see README).

// Input polarity: the pin level that counts as "active". Flip these to match
// the real interface circuitry. The matching pull-up/pull-down pin mode is
// derived from them in setup(), so each input idles at its inactive level
// even if left open or mid-travel.
#ifndef TWIN_BRAKE_ACTIVE_LEVEL
#define TWIN_BRAKE_ACTIVE_LEVEL LOW
#endif
#ifndef TWIN_SWITCH_ACTIVE_LEVEL
#define TWIN_SWITCH_ACTIVE_LEVEL HIGH
#endif
constexpr uint8_t BRAKE_ACTIVE_LEVEL = TWIN_BRAKE_ACTIVE_LEVEL;    // brake button pulls the pin to GND by default
constexpr uint8_t SWITCH_ACTIVE_LEVEL = TWIN_SWITCH_ACTIVE_LEVEL;  // indicator switch feeds 3V3 when ON by default

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

// Per-strip setup. pixelCount must match the physical strip (and the Wokwi
// diagram's "pixels" attribute). reverseSweep flips the amber sweep for
// strips mounted the other way round - no code changes needed. The two
// strips may have different pixel counts.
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

constexpr StripConfig LEFT_STRIP_CONFIG = { Pins::LEFT_STRIP, TWIN_LEFT_PIXELS, false, NEO_GRB + NEO_KHZ800 };
constexpr StripConfig RIGHT_STRIP_CONFIG = { Pins::RIGHT_STRIP, TWIN_RIGHT_PIXELS, false, NEO_GRB + NEO_KHZ800 };

// Timing, in milliseconds.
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
#define TWIN_INDICATOR_FADE_MS 80  // amber fade-out at the end of ON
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
constexpr bool ENABLE_BRAKE_INPUT = TWIN_ENABLE_BRAKE_INPUT;        // false: ignore Pins::BRAKE (idle/indicators only)
constexpr bool RUN_STARTUP_ANIMATION = TWIN_RUN_STARTUP_ANIMATION;  // false: boot straight to tail light
constexpr bool SKIP_STARTUP_ON_BRAKE = TWIN_SKIP_STARTUP_ON_BRAKE;  // holding BRAKE skips the animation

#ifndef TWIN_COMET_TAIL_FRACTION
#define TWIN_COMET_TAIL_FRACTION 0.225f  // comet tail length as a fraction of the strip
#endif
#ifndef TWIN_BRIGHTNESS
#define TWIN_BRIGHTNESS 220  // master brightness (25..255)
#endif
constexpr float COMET_TAIL_FRACTION = TWIN_COMET_TAIL_FRACTION;
constexpr uint8_t BRIGHTNESS = TWIN_BRIGHTNESS;

#ifndef TWINSIGNAL_DEBUG_LIGHTING
#define TWINSIGNAL_DEBUG_LIGHTING 0
#endif

// Separate 8-bit brightness levels for running tail vs. active brake so idle
// WS2812B output stays visibly dim while brake hits full intensity.
constexpr uint8_t TAIL_BRIGHTNESS_LEVEL = 36u;       // ~14% cap applied to g_cfg.tailColor (default 128 -> 18)
constexpr uint8_t TAIL_MIN_RED_LEVEL = 12u;          // keeps tail lit at TWINSIGNAL_MIN_BRIGHTNESS (25)
constexpr uint8_t BRAKE_BRIGHTNESS_LEVEL = 255u;     // 100% scale applied to g_cfg.brakeColor (default 255 -> 255)
constexpr uint8_t BRAKE_LOW_BRIGHTNESS_LEVEL = 35u;  // strobe low phase (~14% of brake)

// Palette. The sweep, strobe, tail and startup animation all derive from
// these, so recolour everything from here.
const uint32_t COLOR_RED = Adafruit_NeoPixel::Color(255, 0, 0);
const uint32_t COLOR_TAIL = Adafruit_NeoPixel::Color(18, 0, 0);   // dim idle tail (128 * 36 / 255)
const uint32_t COLOR_AMBER = Adafruit_NeoPixel::Color(255, 105, 0);
const uint32_t COLOR_BRAKE_LOW = Adafruit_NeoPixel::Color(35, 0, 0);  // strobe low phase
const uint32_t COLOR_BLACK = Adafruit_NeoPixel::Color(0, 0, 0);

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
static_assert(COMET_TAIL_FRACTION > 0.0f, "COMET_TAIL_FRACTION must be positive (divide by zero)");
static_assert(isValidTwinSignalLedCount(LEFT_STRIP_CONFIG.pixelCount) && isValidTwinSignalLedCount(RIGHT_STRIP_CONFIG.pixelCount),
              "strip pixel counts must be one of 12, 14, 16, 18, 20, 22, 24");
static_assert(BRIGHTNESS >= TWINSIGNAL_MIN_BRIGHTNESS,
              "BRIGHTNESS must be at least TWINSIGNAL_MIN_BRIGHTNESS (25)");
static_assert(Pins::LEFT_STRIP != Pins::RIGHT_STRIP && Pins::LEFT_STRIP != Pins::BRAKE && Pins::RIGHT_STRIP != Pins::BRAKE && Pins::LEFT_STRIP != Pins::LEFT_SWITCH && Pins::LEFT_STRIP != Pins::RIGHT_SWITCH && Pins::RIGHT_STRIP != Pins::LEFT_SWITCH && Pins::RIGHT_STRIP != Pins::RIGHT_SWITCH && Pins::BRAKE != Pins::LEFT_SWITCH && Pins::BRAKE != Pins::RIGHT_SWITCH,
              "pin assignment conflict: each function needs its own GPIO");

Adafruit_NeoPixel leftStrip(LEFT_STRIP_CONFIG.pixelCount, LEFT_STRIP_CONFIG.pin, LEFT_STRIP_CONFIG.colorOrder);
Adafruit_NeoPixel rightStrip(RIGHT_STRIP_CONFIG.pixelCount, RIGHT_STRIP_CONFIG.pin, RIGHT_STRIP_CONFIG.colorOrder);

// Runtime configuration (initialized from compile-time defaults; overlaid by NVS/BLE on ESP32-C3)
TwinSignalRuntimeConfig g_cfg{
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
StripConfig g_leftStripCfg = LEFT_STRIP_CONFIG;
StripConfig g_rightStripCfg = RIGHT_STRIP_CONFIG;
uint32_t g_brakeEdges = 0;
uint32_t g_brakeRawEdges = 0;
uint32_t g_leftEdges = 0;
uint32_t g_rightEdges = 0;
bool g_lastRawBrakeActive = false;
bool g_brakePinHigh = true;
bool g_forceStripRefresh = true;

struct Inputs {
  bool brake;
  bool left;
  bool right;
};

// Startup animation state machine (replaces the old blocking while(true)/delay loop).
enum class StartupPhase : uint8_t {
  CometOut,  // outward red comet (0 -> N-1)
  CometIn,   // bounce comet back inward (N-1 -> 0)
  Fill,      // smooth outward fill to 100% red
  Settle,    // smooth settle from 100% red down to dim tail running light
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
  Preview
};

void applyRuntimeConfig(const TwinSignalRuntimeConfig &cfg) {
  g_leftStripCfg.pixelCount = cfg.leftPixelCount;
  g_leftStripCfg.reverseSweep = cfg.leftReverseSweep;
  g_rightStripCfg.pixelCount = cfg.rightPixelCount;
  g_rightStripCfg.reverseSweep = cfg.rightReverseSweep;
#ifdef ARDUINO_ARCH_ESP32
  if (leftStrip.numPixels() != cfg.leftPixelCount) {
    leftStrip.updateLength(cfg.leftPixelCount);
  }
  if (rightStrip.numPixels() != cfg.rightPixelCount) {
    rightStrip.updateLength(cfg.rightPixelCount);
  }
#endif
  leftStrip.setBrightness(cfg.brightness);
  rightStrip.setBrightness(cfg.brightness);
  g_forceStripRefresh = true;
}

// ---------------------------------------------------------------------------
// Mutable state (defined before the functions so plain C++ compilation - the
// host test harness - works without Arduino's injected prototypes)
// ---------------------------------------------------------------------------

// Non-blocking input debounce state.
struct InputTracker {
  bool stable;   // debounced logical state (true = input active)
  bool lastRaw;  // last raw logical reading
  uint32_t lastRawChangeMs;
};

InputTracker brakeTracker{ false, false, 0 };
InputTracker leftTracker{ false, false, 0 };
InputTracker rightTracker{ false, false, 0 };
uint32_t indicatorEpoch = 0;
uint32_t brakeEpoch = 0;
uint32_t lastFrame = 0;
uint32_t leftSignature = 0;  // content last pushed to each strip
uint32_t rightSignature = 0;

StartupPhase startupPhase = StartupPhase::Done;  // setup() arms it
uint32_t startupPhaseStart = 0;

FrameRenderer g_lastLeftRenderer = FrameRenderer::None;
FrameRenderer g_lastRightRenderer = FrameRenderer::None;
uint32_t g_lastLightingDebugMs = 0;
uint32_t g_lastDebugSignature = 0;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

float smoothstep(float t) {
  t = clamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

uint32_t lerpColor(uint32_t from, uint32_t to, float t) {
  t = clamp01(t);
  const uint8_t r1 = static_cast<uint8_t>((from >> 16) & 0xFFu);
  const uint8_t g1 = static_cast<uint8_t>((from >> 8) & 0xFFu);
  const uint8_t b1 = static_cast<uint8_t>(from & 0xFFu);
  const uint8_t r2 = static_cast<uint8_t>((to >> 16) & 0xFFu);
  const uint8_t g2 = static_cast<uint8_t>((to >> 8) & 0xFFu);
  const uint8_t b2 = static_cast<uint8_t>(to & 0xFFu);
  const uint8_t r = static_cast<uint8_t>(r1 + (r2 - r1) * t + 0.5f);
  const uint8_t g = static_cast<uint8_t>(g1 + (g2 - g1) * t + 0.5f);
  const uint8_t b = static_cast<uint8_t>(b1 + (b2 - b1) * t + 0.5f);
  return Adafruit_NeoPixel::Color(r, g, b);
}

void fillStrip(Adafruit_NeoPixel &strip, uint32_t color) {
  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    strip.setPixelColor(i, color);
  }
}

// Only re-transmit a strip when its content, length, or brightness actually
// changed, so static frames (idle tail light, held brake) cost no bus time.
// FNV-1a over brightness, pixel count, and packed pixel values.
uint32_t stripSignature(Adafruit_NeoPixel &strip) {
  uint32_t hash = 2166136261u;
  hash = (hash ^ strip.getBrightness()) * 16777619u;
  const uint16_t count = strip.numPixels();
  hash = (hash ^ (count & 0xFFu)) * 16777619u;
  hash = (hash ^ ((count >> 8) & 0xFFu)) * 16777619u;
  for (uint16_t i = 0; i < count; ++i) {
    const uint32_t c = strip.getPixelColor(i);
    for (uint8_t shift = 0; shift < 32; shift += 8) {
      hash = (hash ^ ((c >> shift) & 0xFFu)) * 16777619u;
    }
  }
  return hash;
}

void showIfChanged(Adafruit_NeoPixel &strip, uint32_t &lastSignature, bool forceRefresh) {
  const uint32_t signature = stripSignature(strip);
  if (!forceRefresh && signature == lastSignature) return;
  lastSignature = signature;
  strip.show();
}

// One bus transaction per changed strip per frame, on the operating path and
// during the startup animation alike.
void presentStrips() {
  const bool force = g_forceStripRefresh;
  g_forceStripRefresh = false;
  showIfChanged(leftStrip, leftSignature, force);
  showIfChanged(rightStrip, rightSignature, force);
}

// ---------------------------------------------------------------------------
// Inputs (non-blocking debounce)
// ---------------------------------------------------------------------------

// True when the pin sits at its configured active level. Taking the level
// itself (instead of an active-low flag) keeps the polarity self-evident at
// every call site.
bool readLogical(uint8_t pin, uint8_t activeLevel) {
  return digitalRead(pin) == activeLevel;
}

void primeTracker(InputTracker &tracker, bool active, uint32_t now) {
  tracker.stable = active;
  tracker.lastRaw = active;
  tracker.lastRawChangeMs = now;
}

// A raw change becomes the debounced state once it has held steady for
// DEBOUNCE_MS. Returns true when the debounced state changes.
bool updateTracker(InputTracker &tracker, bool rawActive, uint32_t now) {
  if (rawActive != tracker.lastRaw) {
    tracker.lastRaw = rawActive;
    tracker.lastRawChangeMs = now;
  }

  if (rawActive == tracker.stable) return false;
  if (now - tracker.lastRawChangeMs < DEBOUNCE_MS) return false;

  tracker.stable = rawActive;
  return true;
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

uint32_t toNeoColor(const TwinSignalRgb &c) {
  return Adafruit_NeoPixel::Color(c.r, c.g, c.b);
}

uint32_t scaledColor(const TwinSignalRgb &c, uint8_t num, uint8_t den) {
  if (den == 0u) return COLOR_BLACK;
  const uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(c.r) * num) / den);
  const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(c.g) * num) / den);
  const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(c.b) * num) / den);
  return Adafruit_NeoPixel::Color(r, g, b);
}

uint32_t tailNeoColor() {
  uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(g_cfg.tailColor.r) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(g_cfg.tailColor.g) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(g_cfg.tailColor.b) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  if (r < TAIL_MIN_RED_LEVEL) r = TAIL_MIN_RED_LEVEL;
  return Adafruit_NeoPixel::Color(r, g, b);
}

uint32_t brakeNeoColor() {
  return scaledColor(g_cfg.brakeColor, BRAKE_BRIGHTNESS_LEVEL, 255u);
}

uint32_t brakeLowNeoColor() {
  return scaledColor(g_cfg.brakeColor, BRAKE_LOW_BRIGHTNESS_LEVEL, 255u);
}

uint32_t startupNeoColor() {
  return toNeoColor(g_cfg.startupColor);
}

uint32_t indicatorNeoColor(bool isLeft) {
  return toNeoColor(isLeft ? g_cfg.leftIndicatorColor : g_cfg.rightIndicatorColor);
}

uint32_t scaleDurationBySpeed(uint32_t baseMs) {
  const uint32_t speed = g_cfg.animationSpeedPct < TWINSIGNAL_MIN_ANIMATION_SPEED_PCT
                           ? TWINSIGNAL_DEFAULT_ANIMATION_SPEED_PCT
                           : g_cfg.animationSpeedPct;
  const uint32_t scaled = (baseMs * 100u + (speed / 2u)) / speed;
  return scaled == 0u ? 1u : scaled;
}

uint32_t currentBrakeColor(uint32_t brakeElapsedMs) {
  const uint32_t fullColor = brakeNeoColor();
  if (g_cfg.brakeEffect == TS_BRAKE_EFFECT_SOLID) {
    return fullColor;
  }
  if (brakeElapsedMs < g_cfg.brakeStrobeMs) {
    const uint32_t lowColor = brakeLowNeoColor();
    const uint32_t stepMs = scaleDurationBySpeed(g_cfg.brakeStrobeStepMs);
    if (g_cfg.brakeEffect == TS_BRAKE_EFFECT_PULSE_HOLD) {
      const uint32_t cycle = stepMs * 2u;
      const uint32_t pos = brakeElapsedMs % cycle;
      const float half = static_cast<float>(stepMs);
      const float t = (pos < stepMs) ? (static_cast<float>(pos) / half)
                                     : (1.0f - static_cast<float>(pos - stepMs) / half);
      return lerpColor(lowColor, fullColor, smoothstep(t));
    }
    // 3 crisp sportbike brake pulses (100% <-> low red) before solid 100% red.
    const uint32_t step = brakeElapsedMs / stepMs;
    const bool highPhase = (step % 2) == 0;
    return highPhase ? fullColor : lowColor;
  }

  return fullColor;
}

void renderBrake(Adafruit_NeoPixel &strip, uint32_t brakeElapsedMs) {
  fillStrip(strip, currentBrakeColor(brakeElapsedMs));
}

// Maps logical pixel index (0 = inner edge toward centerline, count-1 = outer
// edge) to the physical strip index, respecting reverseSweep.
uint16_t physicalPixelIndex(uint16_t logicalIndex, uint16_t count, bool reverseSweep) {
  return reverseSweep ? static_cast<uint16_t>(count - 1u - logicalIndex) : logicalIndex;
}

// Number of inner pixels dedicated to continuous brake illumination when brake
// and indicator are active on the same strip. On 1-pixel strips, returns 1 so
// braking is never suppressed.
uint16_t brakeZoneCount(uint16_t totalPixels) {
  if (totalPixels <= 1u) return totalPixels;
  return static_cast<uint16_t>(totalPixels / 2u);
}

// Smooth sub-pixel indicator animation across [startLogical, startLogical + zoneCount),
// with a clean fade-out at the end of the ON pulse.
void setIndicatorRange(Adafruit_NeoPixel &strip, const StripConfig &cfg,
                       uint32_t indicatorColor, uint32_t pulseElapsedMs,
                       uint16_t startLogical, uint16_t zoneCount) {
  if (zoneCount == 0u) return;
  const uint16_t count = strip.numPixels();
  const uint32_t fadeStartMs = static_cast<uint32_t>(g_cfg.indicatorOnMs) - static_cast<uint32_t>(g_cfg.indicatorFadeMs);

  if (pulseElapsedMs >= fadeStartMs) {
    const float fadeT = static_cast<float>(
                          pulseElapsedMs - fadeStartMs)
                        / static_cast<float>(g_cfg.indicatorFadeMs);
    const uint32_t fadeColor = lerpColor(indicatorColor, COLOR_BLACK, smoothstep(fadeT));
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, cfg.reverseSweep),
        fadeColor);
    }
    return;
  }

  if (g_cfg.indicatorEffect == TS_IND_EFFECT_SOLID) {
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, cfg.reverseSweep),
        indicatorColor);
    }
    return;
  }

  uint32_t effectiveSweepMs = scaleDurationBySpeed(g_cfg.sweepDurationMs);
  if (fadeStartMs > 0u && effectiveSweepMs > fadeStartMs) {
    effectiveSweepMs = fadeStartMs;
  }
  if (effectiveSweepMs == 0u) effectiveSweepMs = 1u;

  const float progress = smoothstep(
    static_cast<float>(pulseElapsedMs) / static_cast<float>(effectiveSweepMs));

  if (g_cfg.indicatorEffect == TS_IND_EFFECT_PULSE) {
    const uint32_t pulseColor = lerpColor(COLOR_BLACK, indicatorColor, progress);
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, cfg.reverseSweep),
        pulseColor);
    }
    return;
  }

  const float head = progress * zoneCount;
  for (uint16_t i = 0; i < zoneCount; ++i) {
    const uint16_t pixel = physicalPixelIndex(
      static_cast<uint16_t>(startLogical + i), count, cfg.reverseSweep);
    strip.setPixelColor(pixel, lerpColor(COLOR_BLACK, indicatorColor, clamp01(head - static_cast<float>(i))));
  }
}

void setAmberSweep(Adafruit_NeoPixel &strip, const StripConfig &cfg, uint32_t pulseElapsedMs) {
  setIndicatorRange(strip, cfg, indicatorNeoColor(true), pulseElapsedMs, 0u, strip.numPixels());
}

void renderStrip(Adafruit_NeoPixel &strip, const StripConfig &cfg, bool isLeft,
                 bool brake, uint32_t brakeElapsedMs,
                 bool indicatorSelected, bool indicatorPulse, uint32_t pulseElapsedMs) {
  const uint16_t count = strip.numPixels();
  FrameRenderer &rendererOut = isLeft ? g_lastLeftRenderer : g_lastRightRenderer;
  if (!indicatorSelected) {
    // No indicator on this side: brake strobe/solid, or configured tail light.
    if (brake) {
      renderBrake(strip, brakeElapsedMs);
      rendererOut = FrameRenderer::Brake;
    } else {
      fillStrip(strip, tailNeoColor());
      rendererOut = FrameRenderer::Tail;
    }
    return;
  }

  if (!indicatorPulse) {
    // Indicator's OFF interval: full-strip brake when braking, else OFF for crisp contrast.
    if (brake) {
      renderBrake(strip, brakeElapsedMs);
      rendererOut = FrameRenderer::Brake;
    } else {
      fillStrip(strip, COLOR_BLACK);
      rendererOut = FrameRenderer::IndicatorOffBlack;
    }
    return;
  }

  const uint32_t indColor = indicatorNeoColor(isLeft);
  // Indicator's ON interval:
  if (!brake) {
    setIndicatorRange(strip, cfg, indColor, pulseElapsedMs, 0u, count);
    rendererOut = FrameRenderer::Indicator;
    return;
  }

  // Simultaneous brake + indicator: brake has priority on the inner brake zone
  // (strobe -> solid, never suppressed), while outer pixels animate indicator on
  // multi-pixel strips. On 1-pixel strips, innerBrakeCount == 1 so brake wins.
  const uint16_t innerBrakeCount = brakeZoneCount(count);
  const uint32_t brakeColor = currentBrakeColor(brakeElapsedMs);
  for (uint16_t i = 0; i < innerBrakeCount; ++i) {
    strip.setPixelColor(physicalPixelIndex(i, count, cfg.reverseSweep), brakeColor);
  }
  const uint16_t outerIndicatorCount = static_cast<uint16_t>(count - innerBrakeCount);
  setIndicatorRange(strip, cfg, indColor, pulseElapsedMs, innerBrakeCount, outerIndicatorCount);
  rendererOut = FrameRenderer::BrakeAndIndicator;
}

// Hardware preview renderer. Keep this frame math aligned with
// TwinSignalPreviewRenderer.kt; it uses no heap allocation and only runs from
// the ordinary 16 ms firmware frame loop.
uint32_t previewLerpColor(uint32_t from, uint32_t to, float t) {
  t = clamp01(t);
  const int32_t r1 = static_cast<int32_t>((from >> 16) & 0xFFu);
  const int32_t g1 = static_cast<int32_t>((from >> 8) & 0xFFu);
  const int32_t b1 = static_cast<int32_t>(from & 0xFFu);
  const int32_t r2 = static_cast<int32_t>((to >> 16) & 0xFFu);
  const int32_t g2 = static_cast<int32_t>((to >> 8) & 0xFFu);
  const int32_t b2 = static_cast<int32_t>(to & 0xFFu);
  return Adafruit_NeoPixel::Color(
      static_cast<uint8_t>(static_cast<float>(r1) + static_cast<float>(r2 - r1) * t),
      static_cast<uint8_t>(static_cast<float>(g1) + static_cast<float>(g2 - g1) * t),
      static_cast<uint8_t>(static_cast<float>(b1) + static_cast<float>(b2 - b1) * t));
}

uint32_t previewTailColor(const TwinSignalRuntimeConfig& cfg) {
  uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(cfg.tailColor.r) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(cfg.tailColor.g) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(cfg.tailColor.b) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  if (r < TAIL_MIN_RED_LEVEL) r = TAIL_MIN_RED_LEVEL;
  return Adafruit_NeoPixel::Color(r, g, b);
}

uint32_t previewBrakeColor(const TwinSignalRuntimeConfig& cfg, uint64_t elapsedMs) {
  const uint32_t full = toNeoColor(cfg.brakeColor);
  if (cfg.brakeEffect == TS_BRAKE_EFFECT_SOLID || elapsedMs >= cfg.brakeStrobeMs) return full;
  const uint32_t low = scaledColor(cfg.brakeColor, BRAKE_LOW_BRIGHTNESS_LEVEL, 255u);
  const uint64_t step = cfg.brakeStrobeStepMs > 0u ? cfg.brakeStrobeStepMs : 1u;
  if (cfg.brakeEffect == TS_BRAKE_EFFECT_PULSE_HOLD) {
    const uint64_t cycle = step * 4u;
    const uint64_t phase = elapsedMs % cycle;
    const float half = static_cast<float>(step * 2u);
    const float t = phase < step * 2u
        ? static_cast<float>(phase) / half
        : 1.0f - static_cast<float>(phase - step * 2u) / half;
    return previewLerpColor(low, full, smoothstep(t));
  }
  return ((elapsedMs / step) % 2u == 0u) ? full : low;
}

void previewFill(Adafruit_NeoPixel& strip, uint32_t color) {
  for (uint16_t i = 0; i < strip.numPixels(); ++i) strip.setPixelColor(i, color);
}

void previewSetIndicatorRange(
    Adafruit_NeoPixel& strip,
    const TwinSignalRuntimeConfig& cfg,
    uint32_t color,
    uint32_t pulseElapsedMs,
    uint16_t startLogical,
    uint16_t zoneCount,
    bool reverse
) {
  if (zoneCount == 0u) return;
  const uint16_t count = strip.numPixels();
  const uint32_t fadeStart = cfg.indicatorOnMs > cfg.indicatorFadeMs
      ? static_cast<uint32_t>(cfg.indicatorOnMs - cfg.indicatorFadeMs)
      : 0u;
  if (pulseElapsedMs >= fadeStart) {
    const float fade = smoothstep(static_cast<float>(pulseElapsedMs - fadeStart) /
                                  static_cast<float>(cfg.indicatorFadeMs > 0u ? cfg.indicatorFadeMs : 1u));
    const uint32_t faded = previewLerpColor(color, COLOR_BLACK, fade);
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverse), faded);
    }
    return;
  }

  if (cfg.indicatorEffect == TS_IND_EFFECT_SOLID) {
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverse), color);
    }
    return;
  }
  if (cfg.indicatorEffect == TS_IND_EFFECT_PULSE) {
    const float denom = static_cast<float>(fadeStart > 0u ? fadeStart : 1u);
    const float level = smoothstep((static_cast<float>(pulseElapsedMs) / denom) * 1.4f);
    const uint32_t pulse = previewLerpColor(COLOR_BLACK, color, level);
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverse), pulse);
    }
    return;
  }

  const float progress = cfg.sweepDurationMs == 0u
      ? 1.0f
      : smoothstep(static_cast<float>(pulseElapsedMs) / static_cast<float>(cfg.sweepDurationMs));
  const float head = progress * zoneCount;
  for (uint16_t i = 0; i < zoneCount; ++i) {
    const uint16_t pixel = physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverse);
    strip.setPixelColor(pixel, previewLerpColor(COLOR_BLACK, color, clamp01(head - static_cast<float>(i))));
  }
}

void previewRenderSide(
    Adafruit_NeoPixel& strip,
    const TwinSignalRuntimeConfig& cfg,
    bool isLeft,
    bool brake,
    uint64_t brakeElapsedMs,
    bool indicatorSelected,
    bool indicatorPulse,
    uint32_t pulseElapsedMs
) {
  const uint16_t count = strip.numPixels();
  const bool reverse = isLeft ? cfg.leftReverseSweep : cfg.rightReverseSweep;
  const uint32_t tail = previewTailColor(cfg);
  if (!indicatorSelected) {
    previewFill(strip, brake ? previewBrakeColor(cfg, brakeElapsedMs) : tail);
    return;
  }
  if (!indicatorPulse) {
    previewFill(strip, brake ? previewBrakeColor(cfg, brakeElapsedMs) : COLOR_BLACK);
    return;
  }
  const uint32_t indicator = toNeoColor(isLeft ? cfg.leftIndicatorColor : cfg.rightIndicatorColor);
  if (!brake) {
    previewSetIndicatorRange(strip, cfg, indicator, pulseElapsedMs, 0u, count, reverse);
    return;
  }
  const uint16_t innerBrake = brakeZoneCount(count);
  const uint32_t brakeColor = previewBrakeColor(cfg, brakeElapsedMs);
  for (uint16_t i = 0; i < innerBrake; ++i) {
    strip.setPixelColor(physicalPixelIndex(i, count, reverse), brakeColor);
  }
  previewSetIndicatorRange(strip, cfg, indicator, pulseElapsedMs, innerBrake,
                           static_cast<uint16_t>(count - innerBrake), reverse);
}

void previewRenderComet(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg, float normalizedHead) {
  const float count = static_cast<float>(strip.numPixels());
  const float head = normalizedHead * (count - 1.0f);
  const float tailWidth = 0.225f * count;
  const uint32_t color = toNeoColor(cfg.startupColor);
  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    const float intensity = clamp01(1.0f - fabsf(static_cast<float>(i) - head) / tailWidth);
    strip.setPixelColor(i, previewLerpColor(COLOR_BLACK, color, intensity * intensity));
  }
}

void previewRenderStartup(Adafruit_NeoPixel& left, Adafruit_NeoPixel& right,
                          const TwinSignalRuntimeConfig& cfg, uint64_t elapsedMs) {
  if (!cfg.runStartupAnimation) {
    previewFill(left, previewTailColor(cfg));
    previewFill(right, previewTailColor(cfg));
    return;
  }
  const uint64_t scaled = elapsedMs * cfg.animationSpeedPct / 100u;
  constexpr uint64_t cometMs = 340u, fillMs = 420u, settleMs = 450u;
  constexpr uint64_t phase1 = cometMs, phase2 = cometMs * 2u, phase3 = phase2 + fillMs;
  const uint64_t cycle = scaled % (phase3 + settleMs);
  const uint32_t startup = toNeoColor(cfg.startupColor);
  const uint32_t tail = previewTailColor(cfg);
  const auto render = [&](Adafruit_NeoPixel& strip) {
    const uint16_t count = strip.numPixels();
    if (cfg.startupEffect == TS_STARTUP_EFFECT_CENTER_EXPAND) {
      if (cycle < phase2) {
        const float mid = (static_cast<float>(count) - 1.0f) * 0.5f;
        const float maxDist = (static_cast<float>(count) * 0.5f) > 1.0f
            ? (static_cast<float>(count) * 0.5f) : 1.0f;
        const float reach = smoothstep(static_cast<float>(cycle) / static_cast<float>(phase2)) * (maxDist + 0.5f);
        for (uint16_t i = 0; i < count; ++i) {
          strip.setPixelColor(i, previewLerpColor(COLOR_BLACK, startup,
              clamp01(reach - fabsf(static_cast<float>(i) - mid))));
        }
      } else if (cycle < phase3) {
        const float head = smoothstep(static_cast<float>(cycle - phase2) / static_cast<float>(fillMs)) * count;
        for (uint16_t i = 0; i < count; ++i) {
          strip.setPixelColor(i, previewLerpColor(COLOR_BLACK, startup, clamp01(head - i)));
        }
      } else {
        const float t = smoothstep(static_cast<float>(cycle - phase3) / static_cast<float>(settleMs));
        previewFill(strip, previewLerpColor(startup, tail, t));
      }
      return;
    }
    if (cfg.startupEffect == TS_STARTUP_EFFECT_PULSE_WAVE) {
      if (cycle < phase3) {
        const int32_t offset = static_cast<int32_t>(cycle % 400u) - 200;
        const float wave = smoothstep(static_cast<float>(offset < 0 ? -offset : offset) / 200.0f);
        previewFill(strip, previewLerpColor(tail, startup, 1.0f - wave));
      } else {
        const float t = smoothstep(static_cast<float>(cycle - phase3) / static_cast<float>(settleMs));
        previewFill(strip, previewLerpColor(startup, tail, t));
      }
      return;
    }
    if (cycle < phase1) {
      previewRenderComet(strip, cfg, smoothstep(static_cast<float>(cycle) / static_cast<float>(cometMs)));
    } else if (cycle < phase2) {
      previewRenderComet(strip, cfg, 1.0f - smoothstep(static_cast<float>(cycle - phase1) / static_cast<float>(cometMs)));
    } else if (cycle < phase3) {
      const float head = smoothstep(static_cast<float>(cycle - phase2) / static_cast<float>(fillMs)) * count;
      for (uint16_t i = 0; i < count; ++i) {
        strip.setPixelColor(i, previewLerpColor(COLOR_BLACK, startup, clamp01(head - i)));
      }
    } else {
      const float t = smoothstep(static_cast<float>(cycle - phase3) / static_cast<float>(settleMs));
      previewFill(strip, previewLerpColor(startup, tail, t));
    }
  };
  render(left);
  render(right);
}

void renderPreviewFrame(const TwinSignalRuntimeConfig& cfg, uint8_t scenario, uint32_t elapsedMs) {
  const uint16_t leftCount = leftStrip.numPixels();
  const uint16_t rightCount = rightStrip.numPixels();
  const uint32_t tail = previewTailColor(cfg);
  const uint64_t speed = cfg.animationSpeedPct < TWINSIGNAL_MIN_ANIMATION_SPEED_PCT
      ? TWINSIGNAL_DEFAULT_ANIMATION_SPEED_PCT : cfg.animationSpeedPct;
  const uint64_t scaledElapsed = static_cast<uint64_t>(elapsedMs) * speed / 100u;
  if (scenario == TS_PREVIEW_STARTUP) {
    previewRenderStartup(leftStrip, rightStrip, cfg, elapsedMs);
  } else if (scenario == TS_PREVIEW_PASS) {
    const uint64_t phase = scaledElapsed % 900u;
    if (cfg.passEffect == TS_PASS_EFFECT_DOUBLE_FLASH) {
      const uint32_t color = (phase < 140u || (phase >= 240u && phase < 380u))
          ? toNeoColor(cfg.passColor) : tail;
      previewFill(leftStrip, color);
      previewFill(rightStrip, color);
    } else if (cfg.passEffect == TS_PASS_EFFECT_SOLID_FLASH) {
      const uint32_t color = phase < 450u ? toNeoColor(cfg.passColor) : tail;
      previewFill(leftStrip, color);
      previewFill(rightStrip, color);
    } else {
      const float progress = clamp01(static_cast<float>(phase) / 420.0f);
      const uint32_t pass = toNeoColor(cfg.passColor);
      for (uint16_t i = 0; i < leftCount; ++i) {
        leftStrip.setPixelColor(i, previewLerpColor(tail, pass, clamp01(progress * leftCount - i)));
      }
      for (uint16_t i = 0; i < rightCount; ++i) {
        rightStrip.setPixelColor(i, previewLerpColor(tail, pass, clamp01(progress * rightCount - i)));
      }
    }
  } else {
    const bool brake = scenario == TS_PREVIEW_BRAKE || scenario == TS_PREVIEW_BRAKE_LEFT ||
                       scenario == TS_PREVIEW_BRAKE_RIGHT || scenario == TS_PREVIEW_BRAKE_HAZARD;
    const bool leftActive = scenario == TS_PREVIEW_LEFT_INDICATOR || scenario == TS_PREVIEW_HAZARD ||
                            scenario == TS_PREVIEW_BRAKE_LEFT || scenario == TS_PREVIEW_BRAKE_HAZARD;
    const bool rightActive = scenario == TS_PREVIEW_RIGHT_INDICATOR || scenario == TS_PREVIEW_HAZARD ||
                             scenario == TS_PREVIEW_BRAKE_RIGHT || scenario == TS_PREVIEW_BRAKE_HAZARD;
    const bool anyIndicator = leftActive || rightActive;
    const uint64_t phase = anyIndicator ? scaledElapsed % cfg.indicatorPeriodMs : 0u;
    const bool pulseOn = anyIndicator && phase < cfg.indicatorOnMs;
    const uint32_t pulseElapsed = pulseOn ? static_cast<uint32_t>(phase) : 0u;
    previewRenderSide(leftStrip, cfg, true, brake, scaledElapsed, leftActive, pulseOn, pulseElapsed);
    previewRenderSide(rightStrip, cfg, false, brake, scaledElapsed, rightActive, pulseOn, pulseElapsed);
  }
  g_lastLeftRenderer = FrameRenderer::Preview;
  g_lastRightRenderer = FrameRenderer::Preview;
}

// ---------------------------------------------------------------------------
// Startup animation (non-blocking state machine)
// ---------------------------------------------------------------------------

void renderCometStrip(Adafruit_NeoPixel &strip, float norm) {
  const float count = static_cast<float>(strip.numPixels());
  const float head = norm * (count - 1.0f);
  const float tailWidth = COMET_TAIL_FRACTION * count;
  const uint32_t baseColor = startupNeoColor();

  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    const float dist = fabsf(static_cast<float>(i) - head);
    const float intensity = clamp01(1.0f - (dist / tailWidth));
    strip.setPixelColor(i, lerpColor(COLOR_BLACK, baseColor, intensity * intensity));
  }
}

void renderCenterExpandStrip(Adafruit_NeoPixel &strip, float progress) {
  const uint16_t n = strip.numPixels();
  const float center = (static_cast<float>(n) - 1.0f) * 0.5f;
  const float maxRadius = center + 0.5f;
  const float reach = smoothstep(progress) * maxRadius;
  const uint32_t baseColor = startupNeoColor();
  for (uint16_t i = 0; i < n; ++i) {
    const float dist = fabsf(static_cast<float>(i) - center);
    const float cov = clamp01(reach - dist + 0.5f);
    strip.setPixelColor(i, lerpColor(COLOR_BLACK, baseColor, cov));
  }
}

void renderPulseWaveStrip(Adafruit_NeoPixel &strip, float phase) {
  const uint32_t baseColor = startupNeoColor();
  const float intensity = 0.5f - 0.5f * cosf(phase * 6.2831853f);
  fillStrip(strip, lerpColor(COLOR_BLACK, baseColor, smoothstep(intensity)));
}

void renderCometFrame(float norm) {
  renderCometStrip(leftStrip, norm);
  renderCometStrip(rightStrip, norm);
}

void fillOutward(Adafruit_NeoPixel &strip, float t) {
  const float head = t * strip.numPixels();
  const uint32_t baseColor = startupNeoColor();
  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    const float coverage = clamp01(head - static_cast<float>(i));
    strip.setPixelColor(i, lerpColor(COLOR_BLACK, baseColor, coverage));
  }
}

void renderStartupFillFrame(float t) {
  fillOutward(leftStrip, smoothstep(t));
  fillOutward(rightStrip, smoothstep(t));
}

void renderStartupSettleFrame(float t) {
  const uint32_t c = lerpColor(startupNeoColor(), tailNeoColor(), smoothstep(t));
  fillStrip(leftStrip, c);
  fillStrip(rightStrip, c);
}

// Land on the configured tail light no matter how the animation ended.
void finishStartup() {
  fillStrip(leftStrip, tailNeoColor());
  fillStrip(rightStrip, tailNeoColor());
  presentStrips();
}

uint32_t startupPhaseDurationMs(StartupPhase phase) {
  switch (phase) {
    case StartupPhase::CometOut:
    case StartupPhase::CometIn: return scaleDurationBySpeed(STARTUP_COMET_MS);
    case StartupPhase::Fill: return scaleDurationBySpeed(STARTUP_FILL_MS);
    case StartupPhase::Settle: return scaleDurationBySpeed(STARTUP_SETTLE_MS);
    case StartupPhase::Done: return 0;
  }
  return 0;
}

StartupPhase startupNextPhase(StartupPhase phase) {
  switch (phase) {
    case StartupPhase::CometOut: return StartupPhase::CometIn;
    case StartupPhase::CometIn: return StartupPhase::Fill;
    case StartupPhase::Fill: return StartupPhase::Settle;
    default: return StartupPhase::Done;
  }
}

void renderStartupFrame(StartupPhase phase, float t) {
  g_lastLeftRenderer = FrameRenderer::Startup;
  g_lastRightRenderer = FrameRenderer::Startup;
  if (g_cfg.startupEffect == TS_STARTUP_EFFECT_CENTER_EXPAND) {
    switch (phase) {
      case StartupPhase::CometOut:
        {
          renderCenterExpandStrip(leftStrip, t);
          renderCenterExpandStrip(rightStrip, t);
          break;
        }
      case StartupPhase::CometIn:
        {
          renderCenterExpandStrip(leftStrip, 1.0f - t);
          renderCenterExpandStrip(rightStrip, 1.0f - t);
          break;
        }
      case StartupPhase::Fill:
        {
          renderCenterExpandStrip(leftStrip, t);
          renderCenterExpandStrip(rightStrip, t);
          break;
        }
      case StartupPhase::Settle: renderStartupSettleFrame(t); break;
      case StartupPhase::Done: break;
    }
    return;
  }
  if (g_cfg.startupEffect == TS_STARTUP_EFFECT_PULSE_WAVE) {
    switch (phase) {
      case StartupPhase::CometOut:
      case StartupPhase::CometIn:
      case StartupPhase::Fill:
        {
          renderPulseWaveStrip(leftStrip, t);
          renderPulseWaveStrip(rightStrip, t);
          break;
        }
      case StartupPhase::Settle: renderStartupSettleFrame(t); break;
      case StartupPhase::Done: break;
    }
    return;
  }
  switch (phase) {
    case StartupPhase::CometOut: renderCometFrame(smoothstep(t)); break;
    case StartupPhase::CometIn: renderCometFrame(1.0f - smoothstep(t)); break;
    case StartupPhase::Fill: renderStartupFillFrame(t); break;
    case StartupPhase::Settle: renderStartupSettleFrame(t); break;
    case StartupPhase::Done: break;
  }
}

// Advances the startup animation clock without blocking inputs or suppressing
// active braking. Returns true when startup is finished (or skipped).
bool advanceStartupState(uint32_t now, bool brakeActive) {
  if (!g_cfg.runStartupAnimation) {
    startupPhase = StartupPhase::Done;
    return true;
  }
  if (startupPhase == StartupPhase::Done) return true;

  if (g_cfg.skipStartupOnBrake && brakeActive) {
    startupPhase = StartupPhase::Done;
    return true;
  }

  while (startupPhase != StartupPhase::Done) {
    const uint32_t duration = startupPhaseDurationMs(startupPhase);
    const uint32_t elapsed = now - startupPhaseStart;
    if (elapsed < duration) break;
    startupPhase = startupNextPhase(startupPhase);
    startupPhaseStart += duration;
  }
  return startupPhase == StartupPhase::Done;
}

// ---------------------------------------------------------------------------
// Serial state reporting
// ---------------------------------------------------------------------------

void printBrakeDiag(int rawPinLevel, bool rawActive, bool debouncedActive) {
  Serial.print("BRAKE_DIAG raw_pin=");
  Serial.print(rawPinLevel == HIGH ? "HIGH" : "LOW");
  Serial.print(" raw=");
  Serial.print(rawActive ? "ACTIVE" : "INACTIVE");
  Serial.print(" debounced=");
  Serial.print(debouncedActive ? "ON" : "OFF");
  Serial.print(" active_level=");
  Serial.print(BRAKE_ACTIVE_LEVEL == LOW ? "LOW" : "HIGH");
  Serial.print(" raw_edges=");
  Serial.print(g_brakeRawEdges);
  Serial.print(" debounced_edges=");
  Serial.println(g_brakeEdges);
}

void printState(const Inputs &in) {
  Serial.print("BRAKE=");
  Serial.print(in.brake ? "ON" : "OFF");
  Serial.print(" | LEFT=");
  Serial.print(in.left ? "ON" : "OFF");
  Serial.print(" | RIGHT=");
  Serial.print(in.right ? "ON" : "OFF");
  if (in.left && in.right) Serial.println(" | MODE=HAZARD");
  else if (in.left) Serial.println(" | MODE=LEFT");
  else if (in.right) Serial.println(" | MODE=RIGHT");
  else if (in.brake) Serial.println(" | MODE=BRAKE");
  else Serial.println(" | MODE=IDLE");
}

#if TWINSIGNAL_DEBUG_LIGHTING
const char *rendererName(FrameRenderer r) {
  switch (r) {
    case FrameRenderer::Startup: return "STARTUP_RENDERER";
    case FrameRenderer::Tail: return "TAIL_RENDERER";
    case FrameRenderer::Brake: return "BRAKE_RENDERER";
    case FrameRenderer::Indicator: return "IND_RENDERER";
    case FrameRenderer::IndicatorOffBlack: return "IND_OFF_BLACK";
    case FrameRenderer::BrakeAndIndicator: return "BRAKE_IND_RENDERER";
    default: return "NONE";
  }
}

const char *startupPhaseName(StartupPhase p) {
  switch (p) {
    case StartupPhase::CometOut: return "CometOut";
    case StartupPhase::CometIn: return "CometIn";
    case StartupPhase::Fill: return "Fill";
    case StartupPhase::Settle: return "Settle";
    case StartupPhase::Done: return "Done";
  }
  return "Unknown";
}

uint8_t scaledOutputChannel(uint8_t logicalChannel, uint8_t masterBrightness) {
  if (masterBrightness == 255u) return logicalChannel;
  const uint16_t b = static_cast<uint16_t>(masterBrightness) + 1u;
  return static_cast<uint8_t>((static_cast<uint16_t>(logicalChannel) * b) >> 8);
}

void emitLightingDebugDiag(uint32_t nowMs, const Inputs &in, int rawBrakePin, bool rawBrakeActive) {
  const uint32_t lp0 = leftStrip.getPixelColor(0);
  const uint32_t rp0 = rightStrip.getPixelColor(0);
  const uint32_t sig = (static_cast<uint32_t>(in.brake) << 0) |
                       (static_cast<uint32_t>(rawBrakeActive) << 1) |
                       (static_cast<uint32_t>(startupPhase) << 2) |
                       (static_cast<uint32_t>(g_lastLeftRenderer) << 6) |
                       (lp0 ^ rp0 ^ g_cfg.brightness);
  const bool changed = (sig != g_lastDebugSignature);
  if (!changed && (nowMs - g_lastLightingDebugMs < 1000u)) return;
  g_lastLightingDebugMs = nowMs;
  g_lastDebugSignature = sig;

  const uint8_t lr = static_cast<uint8_t>((lp0 >> 16) & 0xFFu);
  const uint8_t lg = static_cast<uint8_t>((lp0 >> 8) & 0xFFu);
  const uint8_t lb = static_cast<uint8_t>(lp0 & 0xFFu);
  const uint8_t rr = static_cast<uint8_t>((rp0 >> 16) & 0xFFu);
  const uint8_t rg = static_cast<uint8_t>((rp0 >> 8) & 0xFFu);
  const uint8_t rb = static_cast<uint8_t>(rp0 & 0xFFu);
  const uint8_t hwLr = scaledOutputChannel(lr, leftStrip.getBrightness());
  const uint8_t hwLg = scaledOutputChannel(lg, leftStrip.getBrightness());
  const uint8_t hwLb = scaledOutputChannel(lb, leftStrip.getBrightness());

  const char *stateLabel = in.brake ? ((in.left || in.right) ? "BRAKE+IND" : "BRAKE")
                         : (in.left && in.right) ? "HAZARD"
                         : in.left ? "LEFT"
                         : in.right ? "RIGHT"
                         : (startupPhase != StartupPhase::Done ? "STARTUP" : "IDLE");

  Serial.print("LIGHTING_DIAG state=");
  Serial.print(stateLabel);
  Serial.print(" brk_en=");
  Serial.print(static_cast<uint32_t>(ENABLE_BRAKE_INPUT ? 1u : 0u));
  Serial.print(" raw_gpio3=");
  Serial.print(ENABLE_BRAKE_INPUT ? (rawBrakePin == HIGH ? "HIGH" : "LOW") : "DISABLED");
  Serial.print(" raw_brk=");
  Serial.print(static_cast<uint32_t>(rawBrakeActive ? 1u : 0u));
  Serial.print(" deb_brk=");
  Serial.print(static_cast<uint32_t>(in.brake ? 1u : 0u));
  Serial.print(" startup=");
  Serial.print(startupPhaseName(startupPhase));
  Serial.print(" anim=ind:");
  Serial.print(static_cast<uint32_t>(g_cfg.indicatorEffect));
  Serial.print(",brk:");
  Serial.print(static_cast<uint32_t>(g_cfg.brakeEffect));
  Serial.print(",start:");
  Serial.print(static_cast<uint32_t>(g_cfg.startupEffect));
  Serial.print(",spd:");
  Serial.print(static_cast<uint32_t>(g_cfg.animationSpeedPct));
  Serial.print(" sel_tail=(");
  Serial.print(static_cast<uint32_t>(g_cfg.tailColor.r)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(g_cfg.tailColor.g)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(g_cfg.tailColor.b));
  Serial.print(") sel_brk=(");
  Serial.print(static_cast<uint32_t>(g_cfg.brakeColor.r)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(g_cfg.brakeColor.g)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(g_cfg.brakeColor.b));
  Serial.print(") buf_L0=(");
  Serial.print(static_cast<uint32_t>(lr)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(lg)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(lb));
  Serial.print(") hw_L0=(");
  Serial.print(static_cast<uint32_t>(hwLr)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(hwLg)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(hwLb));
  Serial.print(") buf_R0=(");
  Serial.print(static_cast<uint32_t>(rr)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(rg)); Serial.print(",");
  Serial.print(static_cast<uint32_t>(rb));
  Serial.print(") master=");
  Serial.print(static_cast<uint32_t>(g_cfg.brightness));
  Serial.print(" rendererL=");
  Serial.print(rendererName(g_lastLeftRenderer));
  Serial.print(" rendererR=");
  Serial.println(rendererName(g_lastRightRenderer));
}
#endif

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

void setup() {
  Serial.begin(115200);

#ifdef ARDUINO_ARCH_ESP32
  Serial.printf("Target: %s rev %u, %u core(s)\n",
                ESP.getChipModel(), ESP.getChipRevision(), ESP.getChipCores());
#endif

  // Pull direction follows the configured polarity, so each enabled input idles
  // at its inactive level even if its switch is left open or mid-travel.
  // When ENABLE_BRAKE_INPUT is false, Pins::BRAKE is left untouched and never read.
  if (ENABLE_BRAKE_INPUT) {
    pinMode(Pins::BRAKE, (BRAKE_ACTIVE_LEVEL == LOW) ? INPUT_PULLUP : INPUT_PULLDOWN);
  }
  pinMode(Pins::LEFT_SWITCH, (SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP);
  pinMode(Pins::RIGHT_SWITCH, (SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP);

  leftStrip.begin();
  rightStrip.begin();
  TwinSignalBle::begin(g_cfg, applyRuntimeConfig, ENABLE_BRAKE_INPUT);
  applyRuntimeConfig(g_cfg);
  fillStrip(leftStrip, COLOR_BLACK);
  fillStrip(rightStrip, COLOR_BLACK);
  leftStrip.show();
  rightStrip.show();
  leftSignature = stripSignature(leftStrip);  // the black clear is already on the wire
  rightSignature = stripSignature(rightStrip);

  // Arm the non-blocking startup animation; loop() advances it from here.
  const uint32_t now = millis();
  if (g_cfg.runStartupAnimation) {
    startupPhase = StartupPhase::CometOut;
    startupPhaseStart = now;
  } else {
    startupPhase = StartupPhase::Done;
  }

  // Prime the debouncers with the current control positions so a control
  // already active at boot does not register as a fresh edge.
  const int initialBrakePin = ENABLE_BRAKE_INPUT
                                ? digitalRead(Pins::BRAKE)
                                : ((BRAKE_ACTIVE_LEVEL == LOW) ? HIGH : LOW);
  const bool initialBrakeActive = ENABLE_BRAKE_INPUT && (initialBrakePin == BRAKE_ACTIVE_LEVEL);
  g_lastRawBrakeActive = initialBrakeActive;
  g_brakePinHigh = ENABLE_BRAKE_INPUT && (initialBrakePin == HIGH);
  primeTracker(brakeTracker, initialBrakeActive, now);
  primeTracker(leftTracker, readLogical(Pins::LEFT_SWITCH, SWITCH_ACTIVE_LEVEL), now);
  primeTracker(rightTracker, readLogical(Pins::RIGHT_SWITCH, SWITCH_ACTIVE_LEVEL), now);

  indicatorEpoch = now;
  brakeEpoch = now;
  lastFrame = now - FRAME_INTERVAL_MS;  // render the first frame immediately

  const Inputs in{ brakeTracker.stable, leftTracker.stable, rightTracker.stable };
  printState(in);
  if (ENABLE_BRAKE_INPUT) {
    printBrakeDiag(initialBrakePin, initialBrakeActive, brakeTracker.stable);
  }

  Serial.print("TwinSignal FW v");
  Serial.print(static_cast<uint32_t>(TWINSIGNAL_FW_VERSION_MAJOR));
  Serial.print(".");
  Serial.print(static_cast<uint32_t>(TWINSIGNAL_FW_VERSION_MINOR));
  Serial.print(".");
  Serial.print(static_cast<uint32_t>(TWINSIGNAL_FW_VERSION_PATCH));
  Serial.print(" (proto v");
  Serial.print(static_cast<uint32_t>(TWINSIGNAL_BLE_PROTOCOL_MAJOR));
  Serial.print(".");
  Serial.print(static_cast<uint32_t>(TWINSIGNAL_BLE_PROTOCOL_MINOR));
  Serial.print(", tail_cap=");
  Serial.print(static_cast<uint32_t>(TAIL_BRIGHTNESS_LEVEL));
  Serial.print(", brake_cap=");
  Serial.print(static_cast<uint32_t>(BRAKE_BRIGHTNESS_LEVEL));
  Serial.print(", brk_en=");
  Serial.print(static_cast<uint32_t>(ENABLE_BRAKE_INPUT ? 1u : 0u));
  Serial.println(") ready.");
  if (ENABLE_BRAKE_INPUT) {
    Serial.println("TwinSignal brake + indicator controller ready.");
    Serial.println("Press BRAKE; switch LEFT / RIGHT on; enable both for hazards.");
    if (SKIP_STARTUP_ON_BRAKE) {
      Serial.println("(Hold BRAKE during the boot animation to skip it.)");
    }
  } else {
    Serial.println("TwinSignal indicator + idle tail controller ready (brake input DISABLED).");
    Serial.println("WARNING: TWIN_ENABLE_BRAKE_INPUT=false; not road-ready for brake signaling.");
  }
}

void loop() {
  const uint32_t now = millis();

  // Inputs are sampled and debounced on every loop() iteration (never gated by
  // the 16 ms frame interval) so rapid transitions and brake activations are
  // timestamped accurately and never missed between render frames.
  const int rawBrakePin = ENABLE_BRAKE_INPUT
                            ? digitalRead(Pins::BRAKE)
                            : ((BRAKE_ACTIVE_LEVEL == LOW) ? HIGH : LOW);
  const bool rawBrakeActive = ENABLE_BRAKE_INPUT && (rawBrakePin == BRAKE_ACTIVE_LEVEL);
  const bool rawLeftActive = (digitalRead(Pins::LEFT_SWITCH) == SWITCH_ACTIVE_LEVEL);
  const bool rawRightActive = (digitalRead(Pins::RIGHT_SWITCH) == SWITCH_ACTIVE_LEVEL);
  g_brakePinHigh = ENABLE_BRAKE_INPUT && (rawBrakePin == HIGH);

  if (ENABLE_BRAKE_INPUT && rawBrakeActive != g_lastRawBrakeActive) {
    g_lastRawBrakeActive = rawBrakeActive;
    ++g_brakeRawEdges;
    printBrakeDiag(rawBrakePin, rawBrakeActive, brakeTracker.stable);
  }

  const bool brakeChanged = ENABLE_BRAKE_INPUT
                              ? updateTracker(brakeTracker, rawBrakeActive, now)
                              : updateTracker(brakeTracker, false, now);
  const bool leftChanged = updateTracker(leftTracker, rawLeftActive, now);
  const bool rightChanged = updateTracker(rightTracker, rawRightActive, now);

  if (ENABLE_BRAKE_INPUT && brakeChanged) {
    ++g_brakeEdges;
    printBrakeDiag(rawBrakePin, rawBrakeActive, brakeTracker.stable);
  }
  if (leftChanged) ++g_leftEdges;
  if (rightChanged) ++g_rightEdges;

  // Run preview safety and inactivity checks on every input sample, before
  // the ordinary LED frame limiter can defer an override or link-loss cleanup.
  TwinSignalBle::maintainPreview(
    now,
    ENABLE_BRAKE_INPUT,
    brakeTracker.stable,
    leftTracker.stable,
    rightTracker.stable,
    g_cfg,
    applyRuntimeConfig);

  // Reset strobe / indicator epochs BEFORE startup handling so activations during
  // startup are never dropped when startup finishes or aborts.
  if (brakeChanged && brakeTracker.stable) {
    brakeEpoch = now;
  }
  if (leftChanged || rightChanged) {
    indicatorEpoch = now;
  }

  const bool stateChanged = brakeChanged || leftChanged || rightChanged;
  if (!stateChanged && !g_forceStripRefresh && (now - lastFrame < FRAME_INTERVAL_MS)) {
    return;
  }
  lastFrame = now;

  const bool wasStartupRunning = (startupPhase != StartupPhase::Done);
  const bool startupDone = advanceStartupState(now, brakeTracker.stable);
  const Inputs in{ brakeTracker.stable, leftTracker.stable, rightTracker.stable };

  if (wasStartupRunning && startupDone && (in.left || in.right) && !(leftChanged || rightChanged)) {
    indicatorEpoch = now;
  }

  if (leftChanged || rightChanged || brakeChanged) {
    printState(in);
  }

  const bool anyIndicator = in.left || in.right;
  const uint32_t turnElapsed = now - indicatorEpoch;
  const uint32_t phase = anyIndicator ? (turnElapsed % g_cfg.indicatorPeriodMs) : 0;
  const bool indicatorPulse = anyIndicator && (phase < g_cfg.indicatorOnMs);
  const uint32_t pulseElapsed = indicatorPulse ? phase : 0;
  const uint32_t brakeElapsed = in.brake ? (now - brakeEpoch) : 0;

  TwinSignalBle::PreviewSnapshot preview{};
  if (TwinSignalBle::previewSnapshot(now, preview)) {
    renderPreviewFrame(preview.config, preview.scenario, preview.elapsedMs);
    presentStrips();
    TwinSignalBle::poll(
      now,
      in.brake, rawBrakeActive, g_brakePinHigh, (BRAKE_ACTIVE_LEVEL == HIGH),
      in.left, rawLeftActive,
      in.right, rawRightActive,
      indicatorPulse, static_cast<uint8_t>(startupPhase), ENABLE_BRAKE_INPUT,
      g_brakeEdges, g_leftEdges, g_rightEdges,
      g_cfg, applyRuntimeConfig);
    return;
  }

  // Braking must NEVER be suppressed by the startup animation (even if
  // skipStartupOnBrake is false). Render startup frames only while idle/no-brake.
  if (!startupDone && !in.brake) {
    const uint32_t duration = startupPhaseDurationMs(startupPhase);
    const uint32_t elapsed = now - startupPhaseStart;
    const float t = (duration == 0) ? 1.0f : clamp01(static_cast<float>(elapsed) / duration);
    renderStartupFrame(startupPhase, t);
    presentStrips();
#if TWINSIGNAL_DEBUG_LIGHTING
    emitLightingDebugDiag(now, in, rawBrakePin, rawBrakeActive);
#endif
    TwinSignalBle::poll(
      now,
      in.brake, rawBrakeActive, g_brakePinHigh, (BRAKE_ACTIVE_LEVEL == HIGH),
      in.left, rawLeftActive,
      in.right, rawRightActive,
      false, static_cast<uint8_t>(startupPhase), ENABLE_BRAKE_INPUT,
      g_brakeEdges, g_leftEdges, g_rightEdges,
      g_cfg, applyRuntimeConfig);
    return;
  }

  renderStrip(leftStrip, g_leftStripCfg, true, in.brake, brakeElapsed, in.left, indicatorPulse, pulseElapsed);
  renderStrip(rightStrip, g_rightStripCfg, false, in.brake, brakeElapsed, in.right, indicatorPulse, pulseElapsed);

  presentStrips();
#if TWINSIGNAL_DEBUG_LIGHTING
  emitLightingDebugDiag(now, in, rawBrakePin, rawBrakeActive);
#endif

  TwinSignalBle::poll(
    now,
    in.brake, rawBrakeActive, g_brakePinHigh, (BRAKE_ACTIVE_LEVEL == HIGH),
    in.left, rawLeftActive,
    in.right, rawRightActive,
    indicatorPulse, static_cast<uint8_t>(startupPhase), ENABLE_BRAKE_INPUT,
    g_brakeEdges, g_leftEdges, g_rightEdges,
    g_cfg, applyRuntimeConfig);
}
