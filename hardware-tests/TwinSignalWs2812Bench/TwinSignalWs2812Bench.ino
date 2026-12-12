// TwinSignal dual-strip WS2812B Stage 3 bench check.
// Drives GPIO4 (left strip) and GPIO5 (right strip) in parallel.
// Use an external regulated 5 V LED supply and a 5 V logic-level shifter.
// SPDX-License-Identifier: Apache-2.0

#include <Arduino.h>
#include <Adafruit_NeoPixel.h>

constexpr uint8_t LEFT_DATA_GPIO = 4;
constexpr uint8_t RIGHT_DATA_GPIO = 5;
constexpr uint16_t PIXEL_COUNT = 8;
constexpr uint8_t TEST_BRIGHTNESS = 24;
constexpr uint32_t MODE_INTERVAL_MS = 1500;
constexpr uint32_t CHASE_INTERVAL_MS = 120;

Adafruit_NeoPixel leftStrip(PIXEL_COUNT, LEFT_DATA_GPIO, NEO_GRB + NEO_KHZ800);
Adafruit_NeoPixel rightStrip(PIXEL_COUNT, RIGHT_DATA_GPIO, NEO_GRB + NEO_KHZ800);
uint8_t lastMode = 0xFF;
uint32_t lastChaseMs = 0;

void renderStripMode(Adafruit_NeoPixel &strip, uint8_t mode, uint32_t nowMs) {
  strip.clear();
  switch (mode) {
    case 0: strip.fill(Adafruit_NeoPixel::Color(255, 0, 0)); break;
    case 1: strip.fill(Adafruit_NeoPixel::Color(0, 255, 0)); break;
    case 2: strip.fill(Adafruit_NeoPixel::Color(0, 0, 255)); break;
    case 3: strip.fill(Adafruit_NeoPixel::Color(255, 80, 0)); break;
    case 4: {
      const uint16_t pixel = static_cast<uint16_t>((nowMs / CHASE_INTERVAL_MS) % PIXEL_COUNT);
      strip.setPixelColor(pixel, Adafruit_NeoPixel::Color(255, 80, 0));
      break;
    }
    default: break; // all off
  }
  strip.show();
}

void renderMode(uint8_t mode, uint32_t nowMs) {
  renderStripMode(leftStrip, mode, nowMs);
  renderStripMode(rightStrip, mode, nowMs);
}

void setup() {
  Serial.begin(115200);

  const uint32_t waitStartedMs = millis();
  while (!Serial && static_cast<uint32_t>(millis() - waitStartedMs) < 5000u) {
    delay(10);
  }

  leftStrip.begin();
  rightStrip.begin();
  leftStrip.setBrightness(TEST_BRIGHTNESS);
  rightStrip.setBrightness(TEST_BRIGHTNESS);
  leftStrip.clear();
  rightStrip.clear();
  leftStrip.show();
  rightStrip.show();

  Serial.println();
  Serial.println("TwinSignal WS2812B bench check: GPIO4 (left) + GPIO5 (right), 8 pixels, low brightness");
  Serial.println("Expected: red, green, blue, amber, amber chase, off.");
  Serial.println("Use external 5 V power, common GND, and a 5 V logic shifter.");
}

void loop() {
  const uint32_t nowMs = millis();
  const uint8_t mode = static_cast<uint8_t>((nowMs / MODE_INTERVAL_MS) % 6u);
  const bool chaseFrameDue = mode == 4u &&
      static_cast<uint32_t>(nowMs - lastChaseMs) >= CHASE_INTERVAL_MS;

  if (mode != lastMode || chaseFrameDue) {
    renderMode(mode, nowMs);
    lastMode = mode;
    lastChaseMs = nowMs;
  }
}
