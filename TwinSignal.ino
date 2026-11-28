#include <Adafruit_NeoPixel.h>
#include <math.h>

// TwinSignal - standalone dual-strip brake + turn-indicator simulation for Wokwi.
// This sketch models the bike's indicator switch state and generates the
// flashing cycle locally. Physical-bike firmware will instead read protected
// 12 V brake/indicator inputs through suitable interface circuitry.
//
// Everything tweakable lives in the Configuration section below. The
// static_asserts after it catch timing combinations that would misbehave at
// runtime (unsigned underflow in the fade window, divide-by-zero faults, a
// sweep that no longer fits inside its ON window).

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

namespace Pins {
  constexpr uint8_t LEFT_STRIP   = 18;
  constexpr uint8_t RIGHT_STRIP  = 19;
  constexpr uint8_t BRAKE        = 25; // momentary button
  constexpr uint8_t LEFT_SWITCH  = 26; // latched indicator switch
  constexpr uint8_t RIGHT_SWITCH = 27;
}

// Input polarity: the pin level that counts as "active". Flip these to match
// the real interface circuitry. The matching pull-up/pull-down pin mode is
// derived from them in setup(), so each input idles at its inactive level
// even if left open or mid-travel.
constexpr uint8_t BRAKE_ACTIVE_LEVEL  = LOW;  // brake button pulls the pin to GND
constexpr uint8_t SWITCH_ACTIVE_LEVEL = HIGH; // indicator switch feeds 3V3 when ON

// Per-strip setup. pixelCount must match the physical strip (and the Wokwi
// diagram's "pixels" attribute). reverseSweep flips the amber sweep for
// strips mounted the other way round - no code changes needed. The two
// strips may have different pixel counts.
struct StripConfig {
  uint8_t      pin;
  uint16_t     pixelCount;
  bool         reverseSweep;
  neoPixelType colorOrder;
};

constexpr StripConfig LEFT_STRIP_CONFIG  = {Pins::LEFT_STRIP,  20, false, NEO_GRB + NEO_KHZ800};
constexpr StripConfig RIGHT_STRIP_CONFIG = {Pins::RIGHT_STRIP, 20, false, NEO_GRB + NEO_KHZ800};

// Timing, in milliseconds.
constexpr uint32_t INDICATOR_PERIOD_MS  = 1000; // full flasher cycle (ON + OFF)
constexpr uint32_t INDICATOR_ON_MS      = 500;  // ON part of each cycle
constexpr uint32_t SWEEP_DURATION_MS    = 260;  // amber sweep travel time
constexpr uint32_t INDICATOR_FADE_MS    = 80;   // amber fade-out at the end of ON
constexpr uint32_t BRAKE_STROBE_MS      = 360;  // 3 crisp pulses, then solid red
constexpr uint32_t BRAKE_STROBE_STEP_MS = 60;   // half-period of one strobe pulse
constexpr uint32_t STARTUP_COMET_MS     = 340;
constexpr uint32_t STARTUP_FILL_MS      = 420;
constexpr uint32_t STARTUP_SETTLE_MS    = 450;
constexpr uint32_t FRAME_INTERVAL_MS    = 16;   // ~60 FPS
constexpr uint32_t DEBOUNCE_MS          = 30;   // input debounce window; 0 = raw reads

// Behaviour switches.
constexpr bool RUN_STARTUP_ANIMATION = true;   // false: boot straight to tail light
constexpr bool SKIP_STARTUP_ON_BRAKE = true;   // holding BRAKE skips the animation
constexpr float COMET_TAIL_FRACTION  = 0.225f; // comet tail length as a fraction of the strip
constexpr uint8_t BRIGHTNESS         = 220;    // master brightness (0..255)

// Palette. The sweep, strobe, tail and startup animation all derive from
// these, so recolour everything from here.
const uint32_t COLOR_RED       = Adafruit_NeoPixel::Color(255, 0, 0);
const uint32_t COLOR_TAIL      = Adafruit_NeoPixel::Color(128, 0, 0); // 50% running light
const uint32_t COLOR_AMBER     = Adafruit_NeoPixel::Color(255, 105, 0);
const uint32_t COLOR_BRAKE_LOW = Adafruit_NeoPixel::Color(35, 0, 0);  // strobe low phase
const uint32_t COLOR_BLACK     = Adafruit_NeoPixel::Color(0, 0, 0);

// ---------------------------------------------------------------------------
// Compile-time configuration checks
// ---------------------------------------------------------------------------

static_assert(INDICATOR_PERIOD_MS > 0, "INDICATOR_PERIOD_MS must be non-zero (modulo by zero)");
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

Adafruit_NeoPixel leftStrip(LEFT_STRIP_CONFIG.pixelCount, LEFT_STRIP_CONFIG.pin, LEFT_STRIP_CONFIG.colorOrder);
Adafruit_NeoPixel rightStrip(RIGHT_STRIP_CONFIG.pixelCount, RIGHT_STRIP_CONFIG.pin, RIGHT_STRIP_CONFIG.colorOrder);

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

struct Inputs {
  bool brake;
  bool left;
  bool right;
};

// Non-blocking input debounce state. Defined here, before the first function,
// because the Arduino preprocessor inserts prototypes above it.
struct InputTracker {
  bool stable;             // debounced logical state (true = input active)
  bool lastRaw;            // last raw logical reading
  uint32_t lastRawChangeMs;
};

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

// Only re-transmit a strip when its content actually changed, so static
// frames (idle tail light, held brake) cost no bus time. FNV-1a over the
// packed pixel values.
uint32_t stripSignature(Adafruit_NeoPixel &strip) {
  uint32_t hash = 2166136261u;
  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    const uint32_t c = strip.getPixelColor(i);
    for (uint8_t shift = 0; shift < 32; shift += 8) {
      hash = (hash ^ ((c >> shift) & 0xFFu)) * 16777619u;
    }
  }
  return hash;
}

void showIfChanged(Adafruit_NeoPixel &strip, uint32_t &lastSignature) {
  const uint32_t signature = stripSignature(strip);
  if (signature == lastSignature) return;
  lastSignature = signature;
  strip.show();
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

void renderBrake(Adafruit_NeoPixel &strip, uint32_t brakeElapsedMs) {
  if (brakeElapsedMs < BRAKE_STROBE_MS) {
    // 3 crisp sportbike brake pulses (100% <-> low red) before solid 100% red.
    const uint32_t step = brakeElapsedMs / BRAKE_STROBE_STEP_MS;
    const bool highPhase = (step % 2) == 0;
    fillStrip(strip, highPhase ? COLOR_RED : COLOR_BRAKE_LOW);
    return;
  }

  fillStrip(strip, COLOR_RED);
}

// Smooth sub-pixel amber sweep from pixel 0 (inner edge) outward, with a
// clean fade-out at the end of the ON pulse. A strip mounted in the opposite
// direction just sets reverseSweep in its StripConfig.
void setAmberSweep(Adafruit_NeoPixel &strip, const StripConfig &cfg, uint32_t pulseElapsedMs) {
  const uint16_t count = strip.numPixels();

  if (pulseElapsedMs >= INDICATOR_ON_MS - INDICATOR_FADE_MS) {
    const float fadeT = static_cast<float>(
        pulseElapsedMs - (INDICATOR_ON_MS - INDICATOR_FADE_MS)) / INDICATOR_FADE_MS;
    fillStrip(strip, lerpColor(COLOR_AMBER, COLOR_BLACK, smoothstep(fadeT)));
    return;
  }

  const float progress = smoothstep(
      static_cast<float>(pulseElapsedMs) / SWEEP_DURATION_MS);
  const float head = progress * count;

  for (uint16_t i = 0; i < count; ++i) {
    const uint16_t pixel = cfg.reverseSweep ? static_cast<uint16_t>(count - 1 - i) : i;
    strip.setPixelColor(pixel, lerpColor(COLOR_BLACK, COLOR_AMBER, clamp01(head - static_cast<float>(i))));
  }
}

void renderStrip(Adafruit_NeoPixel &strip, const StripConfig &cfg,
                 bool brake, uint32_t brakeElapsedMs,
                 bool indicatorSelected, bool indicatorPulse, uint32_t pulseElapsedMs) {
  if (!indicatorSelected) {
    // No indicator on this side: brake strobe/solid red, or 50% tail light.
    if (brake) renderBrake(strip, brakeElapsedMs);
    else fillStrip(strip, COLOR_TAIL);
    return;
  }

  if (!indicatorPulse) {
    // Indicator's OFF interval: show brake state when braking, else OFF for crisp contrast.
    if (brake) renderBrake(strip, brakeElapsedMs);
    else fillStrip(strip, COLOR_BLACK);
    return;
  }

  // Indicator's ON interval: run the smooth amber sweep on whichever side(s)
  // are selected. The brake input does not suppress the selected indicator.
  setAmberSweep(strip, cfg, pulseElapsedMs);
}

// ---------------------------------------------------------------------------
// Startup animation
// ---------------------------------------------------------------------------

void renderCometStrip(Adafruit_NeoPixel &strip, float norm) {
  const float count = static_cast<float>(strip.numPixels());
  const float head = norm * (count - 1.0f);
  const float tailWidth = COMET_TAIL_FRACTION * count;

  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    const float dist = fabsf(static_cast<float>(i) - head);
    const float intensity = clamp01(1.0f - (dist / tailWidth));
    strip.setPixelColor(i, lerpColor(COLOR_BLACK, COLOR_RED, intensity * intensity));
  }
}

void renderCometFrame(float norm) {
  renderCometStrip(leftStrip, norm);
  renderCometStrip(rightStrip, norm);
  leftStrip.show();
  rightStrip.show();
}

void fillOutward(Adafruit_NeoPixel &strip, float t) {
  const float head = t * strip.numPixels();
  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    const float coverage = clamp01(head - static_cast<float>(i));
    strip.setPixelColor(i, lerpColor(COLOR_BLACK, COLOR_RED, coverage));
  }
}

void renderStartupFillFrame(float t) {
  fillOutward(leftStrip, smoothstep(t));
  fillOutward(rightStrip, smoothstep(t));
  leftStrip.show();
  rightStrip.show();
}

void renderStartupSettleFrame(float t) {
  const uint32_t c = lerpColor(COLOR_RED, COLOR_TAIL, smoothstep(t));
  fillStrip(leftStrip, c);
  fillStrip(rightStrip, c);
  leftStrip.show();
  rightStrip.show();
}

// Land on the 50% tail light no matter how the animation ended.
void finishStartup() {
  fillStrip(leftStrip, COLOR_TAIL);
  fillStrip(rightStrip, COLOR_TAIL);
  leftStrip.show();
  rightStrip.show();
}

// Runs one animation phase: renderFrame(t) with t ramping 0 -> 1 over
// durationMs at ~FRAME_INTERVAL_MS. Returns false when skipped early.
template <typename FrameFn>
bool runPhase(uint32_t durationMs, FrameFn renderFrame) {
  if (durationMs == 0) {
    renderFrame(1.0f);
    return true;
  }

  const uint32_t start = millis();
  while (true) {
    const uint32_t elapsed = millis() - start;
    renderFrame(clamp01(static_cast<float>(elapsed) / durationMs));
    if (SKIP_STARTUP_ON_BRAKE && readLogical(Pins::BRAKE, BRAKE_ACTIVE_LEVEL)) return false;
    if (elapsed >= durationMs) return true;
    delay(FRAME_INTERVAL_MS);
  }
}

void runStartupAnimation() {
  if (!RUN_STARTUP_ANIMATION) return;

  // 1. Outward red comet (0 -> N-1)
  if (!runPhase(STARTUP_COMET_MS, [](float t) { renderCometFrame(smoothstep(t)); })) {
    finishStartup();
    return;
  }

  // 2. Bounce comet back inward (N-1 -> 0)
  if (!runPhase(STARTUP_COMET_MS, [](float t) { renderCometFrame(1.0f - smoothstep(t)); })) {
    finishStartup();
    return;
  }

  // 3. Smooth outward fill to 100% red
  if (!runPhase(STARTUP_FILL_MS, [](float t) { renderStartupFillFrame(t); })) {
    finishStartup();
    return;
  }

  // 4. Smoothly settle from 100% red down to 50% running light
  runPhase(STARTUP_SETTLE_MS, [](float t) { renderStartupSettleFrame(t); });

  finishStartup();
}

// ---------------------------------------------------------------------------
// Serial state reporting
// ---------------------------------------------------------------------------

void printState(const Inputs &in) {
  Serial.print("BRAKE="); Serial.print(in.brake ? "ON" : "OFF");
  Serial.print(" | LEFT="); Serial.print(in.left ? "ON" : "OFF");
  Serial.print(" | RIGHT="); Serial.print(in.right ? "ON" : "OFF");
  if (in.left && in.right) Serial.println(" | MODE=HAZARD");
  else if (in.left) Serial.println(" | MODE=LEFT");
  else if (in.right) Serial.println(" | MODE=RIGHT");
  else if (in.brake) Serial.println(" | MODE=BRAKE");
  else Serial.println(" | MODE=IDLE");
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

InputTracker brakeTracker{false, false, 0};
InputTracker leftTracker{false, false, 0};
InputTracker rightTracker{false, false, 0};
uint32_t indicatorEpoch = 0;
uint32_t brakeEpoch = 0;
uint32_t lastFrame = 0;
uint32_t leftSignature = 0;  // content last pushed to each strip
uint32_t rightSignature = 0;

void setup() {
  Serial.begin(115200);

  // Pull direction follows the configured polarity, so each input idles at
  // the inactive level even if its switch is left open or mid-travel.
  pinMode(Pins::BRAKE, (BRAKE_ACTIVE_LEVEL == LOW) ? INPUT_PULLUP : INPUT_PULLDOWN);
  pinMode(Pins::LEFT_SWITCH, (SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP);
  pinMode(Pins::RIGHT_SWITCH, (SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP);

  leftStrip.begin();
  rightStrip.begin();
  leftStrip.setBrightness(BRIGHTNESS);
  rightStrip.setBrightness(BRIGHTNESS);
  fillStrip(leftStrip, COLOR_BLACK);
  fillStrip(rightStrip, COLOR_BLACK);
  leftStrip.show();
  rightStrip.show();

  runStartupAnimation();

  // Prime the debouncers with the current control positions so a control
  // already active at boot does not register as a fresh edge.
  const uint32_t now = millis();
  primeTracker(brakeTracker, readLogical(Pins::BRAKE, BRAKE_ACTIVE_LEVEL), now);
  primeTracker(leftTracker, readLogical(Pins::LEFT_SWITCH, SWITCH_ACTIVE_LEVEL), now);
  primeTracker(rightTracker, readLogical(Pins::RIGHT_SWITCH, SWITCH_ACTIVE_LEVEL), now);

  indicatorEpoch = now;
  brakeEpoch = now;

  const Inputs in{brakeTracker.stable, leftTracker.stable, rightTracker.stable};
  printState(in);

  Serial.println("TwinSignal brake + indicator simulator ready.");
  Serial.println("Press BRAKE; switch LEFT / RIGHT on; enable both for hazards.");
  if (SKIP_STARTUP_ON_BRAKE) {
    Serial.println("(Hold BRAKE during the boot animation to skip it.)");
  }
}

void loop() {
  const uint32_t now = millis();
  if (now - lastFrame < FRAME_INTERVAL_MS) return;
  lastFrame = now;

  const bool brakeChanged = updateTracker(brakeTracker, readLogical(Pins::BRAKE, BRAKE_ACTIVE_LEVEL), now);
  const bool leftChanged  = updateTracker(leftTracker, readLogical(Pins::LEFT_SWITCH, SWITCH_ACTIVE_LEVEL), now);
  const bool rightChanged = updateTracker(rightTracker, readLogical(Pins::RIGHT_SWITCH, SWITCH_ACTIVE_LEVEL), now);

  const Inputs in{brakeTracker.stable, leftTracker.stable, rightTracker.stable};

  if (brakeChanged && in.brake) {
    brakeEpoch = now; // restart the strobe on every fresh press
  }

  if (leftChanged || rightChanged) {
    indicatorEpoch = now; // Start a fresh flash with its ON phase.
    printState(in);
  } else if (brakeChanged) {
    printState(in);
  }

  const bool anyIndicator = in.left || in.right;
  const uint32_t turnElapsed = now - indicatorEpoch;
  const uint32_t phase = anyIndicator ? (turnElapsed % INDICATOR_PERIOD_MS) : 0;
  const bool indicatorPulse = anyIndicator && (phase < INDICATOR_ON_MS);
  const uint32_t pulseElapsed = indicatorPulse ? phase : 0;
  const uint32_t brakeElapsed = in.brake ? (now - brakeEpoch) : 0;

  renderStrip(leftStrip, LEFT_STRIP_CONFIG, in.brake, brakeElapsed, in.left, indicatorPulse, pulseElapsed);
  renderStrip(rightStrip, RIGHT_STRIP_CONFIG, in.brake, brakeElapsed, in.right, indicatorPulse, pulseElapsed);

  showIfChanged(leftStrip, leftSignature);
  showIfChanged(rightStrip, rightSignature);
}
