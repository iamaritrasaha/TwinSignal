#include <Adafruit_NeoPixel.h>
#include <math.h>

// TwinSignal — standalone dual-strip brake + turn-indicator simulation for Wokwi.
// This sketch models the bike's indicator switch state and generates the
// flashing cycle locally. Physical-bike firmware will instead read protected
// 12 V brake/indicator inputs through suitable interface circuitry.

namespace Pins {
  constexpr uint8_t LEFT_STRIP  = 18;
  constexpr uint8_t RIGHT_STRIP = 19;
  constexpr uint8_t BRAKE       = 25; // momentary button to GND (active LOW)
  constexpr uint8_t LEFT_SWITCH = 26; // slide switch: GND=OFF, 3V3=ON
  constexpr uint8_t RIGHT_SWITCH= 27; // slide switch: GND=OFF, 3V3=ON
}

constexpr uint16_t LED_COUNT = 20;          // Per strip; change to match your strip
constexpr uint8_t  BRIGHTNESS = 220;        // Master brightness (0..255)
constexpr uint32_t INDICATOR_PERIOD_MS = 1000;
constexpr uint32_t INDICATOR_ON_MS = 500;
constexpr uint32_t SWEEP_DURATION_MS = 260;
constexpr uint32_t INDICATOR_FADE_MS = 80;
constexpr uint32_t BRAKE_STROBE_MS = 360;   // 3 crisp sportbike pulses, then solid 100% red
constexpr uint32_t BRAKE_STROBE_STEP_MS = 60;
constexpr uint32_t STARTUP_COMET_MS = 340;
constexpr uint32_t STARTUP_FILL_MS = 420;
constexpr uint32_t STARTUP_SETTLE_MS = 450;
constexpr uint32_t FRAME_INTERVAL_MS = 16;  // ~60 FPS

Adafruit_NeoPixel leftStrip(LED_COUNT, Pins::LEFT_STRIP, NEO_GRB + NEO_KHZ800);
Adafruit_NeoPixel rightStrip(LED_COUNT, Pins::RIGHT_STRIP, NEO_GRB + NEO_KHZ800);

const uint32_t RED      = Adafruit_NeoPixel::Color(255, 0, 0);
const uint32_t TAIL_RED = Adafruit_NeoPixel::Color(128, 0, 0); // 50% brightness running light
const uint32_t AMBER    = Adafruit_NeoPixel::Color(255, 105, 0);
const uint32_t OFF      = Adafruit_NeoPixel::Color(0, 0, 0);

struct Inputs {
  bool brake;
  bool left;
  bool right;
};

Inputs previousInputs{false, false, false};
uint32_t indicatorEpoch = 0;
uint32_t brakeEpoch = 0;
uint32_t lastFrame = 0;

float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

float smoothstep(float t) {
  t = clamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

uint32_t lerpColor(uint8_t r1, uint8_t g1, uint8_t b1,
                   uint8_t r2, uint8_t g2, uint8_t b2,
                   float t) {
  t = clamp01(t);
  const uint8_t r = static_cast<uint8_t>(r1 + (r2 - r1) * t + 0.5f);
  const uint8_t g = static_cast<uint8_t>(g1 + (g2 - g1) * t + 0.5f);
  const uint8_t b = static_cast<uint8_t>(b1 + (b2 - b1) * t + 0.5f);
  return Adafruit_NeoPixel::Color(r, g, b);
}

void clearStrip(Adafruit_NeoPixel &strip) {
  strip.clear();
}

void fillStrip(Adafruit_NeoPixel &strip, uint32_t color) {
  for (uint16_t i = 0; i < LED_COUNT; ++i) {
    strip.setPixelColor(i, color);
  }
}

// Smooth sub-pixel amber sweep from pixel 0 (inner edge) outward,
// with a clean fade-out at the end of the ON pulse.
// Set reverse=true if the physical strip is installed in the opposite direction.
void setAmberSweep(Adafruit_NeoPixel &strip,
                   uint32_t pulseElapsedMs,
                   bool reverse = false) {
  if (pulseElapsedMs >= INDICATOR_ON_MS - INDICATOR_FADE_MS) {
    const float fadeT = static_cast<float>(
        pulseElapsedMs - (INDICATOR_ON_MS - INDICATOR_FADE_MS)) / INDICATOR_FADE_MS;
    const uint32_t c = lerpColor(255, 105, 0, 0, 0, 0, smoothstep(fadeT));
    fillStrip(strip, c);
    return;
  }

  const float progress = smoothstep(
      static_cast<float>(pulseElapsedMs) / SWEEP_DURATION_MS);
  const float head = progress * LED_COUNT;

  for (uint16_t i = 0; i < LED_COUNT; ++i) {
    const uint16_t pixel = reverse ? (LED_COUNT - 1 - i) : i;
    const float coverage = clamp01(head - static_cast<float>(i));
    strip.setPixelColor(pixel, lerpColor(0, 0, 0, 255, 105, 0, coverage));
  }
}

void renderBrake(Adafruit_NeoPixel &strip, uint32_t brakeElapsedMs) {
  if (brakeElapsedMs < BRAKE_STROBE_MS) {
    // 3 crisp sportbike brake pulses (100% <-> low red) before solid 100% red.
    const uint32_t step = brakeElapsedMs / BRAKE_STROBE_STEP_MS;
    const bool highPhase = (step % 2) == 0;
    fillStrip(strip, highPhase ? RED : Adafruit_NeoPixel::Color(35, 0, 0));
    return;
  }

  fillStrip(strip, RED);
}

void renderCometFrame(float headPos, float tailWidth) {
  for (uint16_t i = 0; i < LED_COUNT; ++i) {
    const float dist = fabsf(static_cast<float>(i) - headPos);
    const float intensity = clamp01(1.0f - (dist / tailWidth));
    const float eased = intensity * intensity;
    const uint32_t c = lerpColor(0, 0, 0, 255, 0, 0, eased);
    leftStrip.setPixelColor(i, c);
    rightStrip.setPixelColor(i, c);
  }
  leftStrip.show();
  rightStrip.show();
}

void runStartupAnimation() {
  const float tailWidth = 4.5f;

  // 1. Outward red comet (0 -> 19)
  uint32_t phaseStart = millis();
  while (true) {
    const uint32_t elapsed = millis() - phaseStart;
    const float t = smoothstep(static_cast<float>(elapsed) / STARTUP_COMET_MS);
    renderCometFrame(t * (LED_COUNT - 1), tailWidth);
    if (elapsed >= STARTUP_COMET_MS) break;
    delay(FRAME_INTERVAL_MS);
  }

  // 2. Bounce comet back inward (19 -> 0)
  phaseStart = millis();
  while (true) {
    const uint32_t elapsed = millis() - phaseStart;
    const float t = smoothstep(static_cast<float>(elapsed) / STARTUP_COMET_MS);
    renderCometFrame((1.0f - t) * (LED_COUNT - 1), tailWidth);
    if (elapsed >= STARTUP_COMET_MS) break;
    delay(FRAME_INTERVAL_MS);
  }

  // 3. Smooth outward fill to 100% red
  phaseStart = millis();
  while (true) {
    const uint32_t elapsed = millis() - phaseStart;
    const float head = smoothstep(static_cast<float>(elapsed) / STARTUP_FILL_MS) * LED_COUNT;
    for (uint16_t i = 0; i < LED_COUNT; ++i) {
      const float coverage = clamp01(head - static_cast<float>(i));
      const uint32_t c = lerpColor(0, 0, 0, 255, 0, 0, coverage);
      leftStrip.setPixelColor(i, c);
      rightStrip.setPixelColor(i, c);
    }
    leftStrip.show();
    rightStrip.show();
    if (elapsed >= STARTUP_FILL_MS) break;
    delay(FRAME_INTERVAL_MS);
  }

  // 4. Smoothly settle from 100% red down to 50% running light
  phaseStart = millis();
  while (true) {
    const uint32_t elapsed = millis() - phaseStart;
    const float t = smoothstep(static_cast<float>(elapsed) / STARTUP_SETTLE_MS);
    const uint32_t c = lerpColor(255, 0, 0, 128, 0, 0, t);
    fillStrip(leftStrip, c);
    fillStrip(rightStrip, c);
    leftStrip.show();
    rightStrip.show();
    if (elapsed >= STARTUP_SETTLE_MS) break;
    delay(FRAME_INTERVAL_MS);
  }
}

Inputs readInputs() {
  Inputs in;
  in.brake = (digitalRead(Pins::BRAKE) == LOW);
  in.left  = (digitalRead(Pins::LEFT_SWITCH) == HIGH);
  in.right = (digitalRead(Pins::RIGHT_SWITCH) == HIGH);
  return in;
}

void renderStrip(Adafruit_NeoPixel &strip,
                 bool brake,
                 uint32_t brakeElapsedMs,
                 bool indicatorSelected,
                 bool indicatorPulse,
                 uint32_t pulseElapsedMs) {
  if (!indicatorSelected) {
    // No indicator on this side: brake strobe/solid red, or 50% tail light.
    if (brake) renderBrake(strip, brakeElapsedMs);
    else fillStrip(strip, TAIL_RED);
    return;
  }

  if (!indicatorPulse) {
    // Indicator's OFF interval: show brake state when braking, else OFF for crisp contrast.
    if (brake) renderBrake(strip, brakeElapsedMs);
    else clearStrip(strip);
    return;
  }

  // Indicator's ON interval: run the smooth amber sweep on whichever side(s)
  // are selected. The brake input does not suppress the selected indicator.
  setAmberSweep(strip, pulseElapsedMs);
}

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

void setup() {
  Serial.begin(115200);

  pinMode(Pins::BRAKE, INPUT_PULLUP);
  // Slide switches connect their common pin to either GND (OFF) or 3V3 (ON).
  // PULLDOWN keeps each switch safely LOW if it is left open or in its middle position.
  pinMode(Pins::LEFT_SWITCH, INPUT_PULLDOWN);
  pinMode(Pins::RIGHT_SWITCH, INPUT_PULLDOWN);

  leftStrip.begin();
  rightStrip.begin();
  leftStrip.setBrightness(BRIGHTNESS);
  rightStrip.setBrightness(BRIGHTNESS);

  runStartupAnimation();

  const uint32_t now = millis();
  indicatorEpoch = now;
  brakeEpoch = now;
  previousInputs = readInputs();
  printState(previousInputs);

  Serial.println("TwinSignal brake + indicator simulator ready.");
  Serial.println("Press BRAKE; switch LEFT / RIGHT on; enable both for hazards.");
}

void loop() {
  const uint32_t now = millis();
  if (now - lastFrame < FRAME_INTERVAL_MS) return;
  lastFrame = now;

  const Inputs in = readInputs();
  const bool turnModeChanged = (in.left != previousInputs.left) ||
                               (in.right != previousInputs.right);
  const bool brakePressed = in.brake && !previousInputs.brake;

  if (brakePressed) {
    brakeEpoch = now;
  }

  if (turnModeChanged) {
    indicatorEpoch = now; // Start a fresh flash with its ON phase.
    printState(in);
  } else if (in.brake != previousInputs.brake) {
    printState(in);
  }
  previousInputs = in;

  const bool anyIndicator = in.left || in.right;
  const uint32_t turnElapsed = now - indicatorEpoch;
  const uint32_t phase = anyIndicator ? (turnElapsed % INDICATOR_PERIOD_MS) : 0;
  const bool indicatorPulse = anyIndicator && (phase < INDICATOR_ON_MS);
  const uint32_t pulseElapsed = indicatorPulse ? phase : 0;
  const uint32_t brakeElapsed = in.brake ? (now - brakeEpoch) : 0;

  renderStrip(leftStrip, in.brake, brakeElapsed, in.left, indicatorPulse, pulseElapsed);
  renderStrip(rightStrip, in.brake, brakeElapsed, in.right, indicatorPulse, pulseElapsed);

  leftStrip.show();
  rightStrip.show();
}
