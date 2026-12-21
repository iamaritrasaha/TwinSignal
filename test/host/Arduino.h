// Minimal Arduino core shim for the TwinSignal host test harness.
// Provides only the surface TwinSignal.ino uses, with a fully controllable
// virtual clock so tests run instantly and deterministically.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#define HIGH 0x1
#define LOW  0x0

#define INPUT           0x01
#define OUTPUT          0x03
#define INPUT_PULLUP    0x05
#define INPUT_PULLDOWN  0x09

// --- virtual clock ---------------------------------------------------------
extern uint32_t g_millis;

inline uint32_t millis() { return g_millis; }
// Microsecond clock. g_microsStepUs lets a test make one render pass look slow:
// every micros() call advances the clock by that many microseconds, so the
// startup frame-time guard can be driven end to end from loop().
extern uint32_t g_micros;
extern uint32_t g_microsStepUs;
inline uint32_t micros() {
  g_micros += g_microsStepUs;
  return g_micros;
}

// Arduino's flash-string helper. The host shim keeps strings in normal memory.
#ifndef F
#define F(x) (x)
#endif

// --- blocking-call detector ------------------------------------------------
// The firmware must never call delay()/delayMicroseconds() on its running
// path; the harness counts every call and tests assert the count stays 0.
extern uint32_t g_delayCalls;
inline void delay(uint32_t) { ++g_delayCalls; }
inline void delayMicroseconds(uint32_t) { ++g_delayCalls; }

// --- pin emulation ----------------------------------------------------------
extern uint8_t g_pinMode[32];   // last pinMode() per pin
extern uint8_t g_pinLevel[32];  // what digitalRead() returns per pin

inline void pinMode(uint8_t pin, uint8_t mode) { if (pin < 32) g_pinMode[pin] = mode; }
inline int digitalRead(uint8_t pin) { return pin < 32 ? g_pinLevel[pin] : LOW; }

// --- Serial capture ---------------------------------------------------------
struct SerialShim {
  void begin(unsigned long) { open = true; }
  void print(const char* s) { buf += s; }
  // String-literal overloads keep F("...") unambiguous under MSVC.
  template <size_t N>
  void print(const char (&s)[N]) { buf += s; }
  template <size_t N>
  void println(const char (&s)[N]) { buf += s; buf += '\n'; }
  void print(const std::string& s) { buf += s; }
  void print(unsigned long v) { buf += std::to_string(v); }
  void print(uint32_t v) { buf += std::to_string(v); }
  void println(const char* s) { buf += s; buf += '\n'; }
  void println(const std::string& s) { buf += s; buf += '\n'; }
  void println(unsigned long v) { buf += std::to_string(v); buf += '\n'; }
  void println(uint32_t v) { buf += std::to_string(v); buf += '\n'; }
  std::string buf;
  bool open = false;
};
extern SerialShim Serial;
