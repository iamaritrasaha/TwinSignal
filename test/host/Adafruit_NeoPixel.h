// Minimal Adafruit_NeoPixel shim for the TwinSignal host test harness.
// Stores pixel values exactly as set and records every show() call (a "bus
// transmission") with timestamp, driving pin and full pixel snapshot, so
// tests can assert frame content and transmission counts.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

typedef uint32_t neoPixelType;

// Distinct constant values; only equality/combination behaviour matters here.
#define NEO_KHZ800 0x0000
#define NEO_GRB    0x0002
#define NEO_RGB    0x0004
#define NEO_GRBW   0x0006

// One recorded strip.show() transmission.
struct TxRecord {
  uint32_t t;                     // virtual millis() at transmission time
  uint8_t pin;                    // strip data pin (identifies the strip)
  std::vector<uint32_t> pixels;   // full pixel snapshot
};

extern std::vector<TxRecord> g_txLog;

class Adafruit_NeoPixel {
public:
  Adafruit_NeoPixel(uint16_t n, int16_t pin, neoPixelType type = NEO_GRB + NEO_KHZ800)
    : _count(n), _pin(pin), _type(type), _pixels(n, 0u), _brightness(255) {}

  void begin() {}

  // Note: the real library scales output by brightness; the logic under test
  // compares colours as set, so the shim stores them unscaled.
  void setBrightness(uint8_t b) { _brightness = b; }
  uint8_t getBrightness() const { return _brightness; }

  uint16_t numPixels() const { return _count; }

  void setPixelColor(uint16_t i, uint32_t c) {
    if (i < _count) _pixels[i] = c;
  }
  void fill(uint32_t c, uint16_t first = 0, uint16_t count = 0) {
    if (count == 0) count = _count;
    for (uint16_t i = first; i < _count && count; ++i, --count) _pixels[i] = c;
  }

  uint32_t getPixelColor(uint16_t i) const { return i < _count ? _pixels[i] : 0u; }

  // Defined in test_main.cpp: records a TxRecord.
  void show();

  static uint32_t Color(uint8_t r, uint8_t g, uint8_t b) {
    return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
  }
  static uint32_t Color(uint8_t r, uint8_t g, uint8_t b, uint8_t w) {
    return (static_cast<uint32_t>(w) << 24) | Color(r, g, b);
  }

  const std::vector<uint32_t>& pixels() const { return _pixels; }
  int16_t pinNumber() const { return _pin; }

private:
  uint16_t _count;
  int16_t _pin;
  neoPixelType _type;
  std::vector<uint32_t> _pixels;
  uint8_t _brightness;
};
