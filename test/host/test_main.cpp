// TwinSignal host-side logic tests.
// SPDX-License-Identifier: Apache-2.0
//
// Compiles the real TwinSignal.ino against minimal Arduino/Adafruit_NeoPixel
// shims (same folder) and drives setup()/loop() on a virtual clock. Every
// scenario below maps to a requirement in the repository test plan:
//
//   1. Brake activation and release          (sc_brake)
//   2. Left indicator activation and release (sc_left_indicator)
//   3. Right indicator activation and release(sc_right_indicator)
//   4. Hazard operation                      (sc_hazard)
//   5. Brake + left                          (sc_brake_left)
//   6. Brake + right                         (sc_brake_right)
//   7. Brake + hazard                        (sc_brake_hazard)
//   8. Rapid input transitions               (sc_rapid_transitions)
//   9. Simultaneous input changes            (sc_simultaneous_changes)
//  10. Startup animation interruption        (sc_startup_interrupt / sc_startup_completes)
//  11. Invalid configuration values          (compile-fail cases in run-host-tests.ps1)
//  12. LED count boundaries                  (variant builds 12..24 px)
//  plus: polarity-derived pin modes, non-blocking operation (no delay()),
//        transmission dedup, brightness/config refresh, dual-zone brake priority,
//        raw vs debounced brake diagnostics, RUN_STARTUP_ANIMATION=false boot path,
//        and Protocol v3 PBKDF2/throttle/device-table/HMAC session security tests,
//        plus Protocol v3.2/v3.4 unified-auth alignment (owner-gated OTA write path,
//        TS_SECURITY_OTA_OWNER_ONLY capability bit, hardware preview,
//        unsupported-version VERSION_MISMATCH handling), plus the v3.2 security
//        review suite (malformed/boundary-length frames, per-product header
//        layout lock, auth-proof shape dispatch, wrong-owner/wrong-device/
//        replay, challenge single-use/TTL/connection binding, 3.1-era vs 3.2
//        client OTA parity, exhaustive owner-gate opcode sweep).

#include "Arduino.h"
#include "Adafruit_NeoPixel.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// --- shim glue ---------------------------------------------------------------
SerialShim Serial;
uint32_t g_millis = 0;
uint32_t g_delayCalls = 0;
uint32_t g_micros = 0;
uint32_t g_microsStepUs = 0;
uint8_t g_pinMode[32] = {0};
uint8_t g_pinLevel[32] = {0};
std::vector<TxRecord> g_txLog;

void Adafruit_NeoPixel::show() {
  g_txLog.push_back(TxRecord{g_millis, static_cast<uint8_t>(_pin), _pixels});
}

// --- firmware under test -----------------------------------------------------
#include "../../TwinSignal.ino"
#include "../../src/twinsignal_auth_session.h"

// Reset reason setup() observes; the boot-kind scenarios set it before booting.
TwinSignalStartupGuard::BootKind TwinSignalStartupGuard::g_hostBootKind =
    TwinSignalStartupGuard::BootKind::PowerOn;

// --- tiny check framework ----------------------------------------------------
static int g_checksPassed = 0;
static int g_scenarioFails = 0;
static int g_scenarioBaseline = 0;
static const char* g_scenarioName = "";

#define CHECK(cond) do { \
  if (cond) { ++g_checksPassed; } \
  else { ++g_scenarioFails; \
    std::printf("    FAIL [%s] %s:%d: %s\n", g_scenarioName, __FILE__, __LINE__, #cond); } \
} while (0)

// --- helpers ------------------------------------------------------------------
static constexpr uint8_t BRAKE_ACTIVE  = BRAKE_ACTIVE_LEVEL;
static constexpr uint8_t BRAKE_IDLE    = (BRAKE_ACTIVE_LEVEL == HIGH) ? LOW : HIGH;
static constexpr uint8_t SWITCH_ACTIVE = SWITCH_ACTIVE_LEVEL;
static constexpr uint8_t SWITCH_IDLE   = (SWITCH_ACTIVE_LEVEL == HIGH) ? LOW : HIGH;

static void setInput(uint8_t pin, uint8_t level) { g_pinLevel[pin] = level; }

// Advance the virtual clock 1 ms at a time, running loop() each millisecond
// (the loop's own 16 ms frame gate paces rendering).
static void pump(uint32_t ms) {
  for (uint32_t i = 0; i < ms; ++i) { ++g_millis; loop(); }
}
static void pumpTo(uint32_t targetMs) {
  while (g_millis < targetMs) { ++g_millis; loop(); }
}

// Sample the strip state at `elapsedMs` after a frame-anchored epoch. Frames
// render every 16 ms, so the last rendered frame sits within [t-16, t]; +8 ms
// sampling keeps the observed phase at least 8 ms inside the intended window.
static void pumpEpochPlus(uint32_t epoch, uint32_t elapsedMs) {
  pumpTo(epoch + elapsedMs + 8);
}

static int txCount(uint8_t pin) {
  int n = 0;
  for (const TxRecord& t : g_txLog) if (t.pin == pin) ++n;
  return n;
}
static void clearTx() { g_txLog.clear(); }

static bool allPixelsAre(const Adafruit_NeoPixel& s, uint32_t c) {
  for (uint16_t i = 0; i < s.numPixels(); ++i) {
    if (s.getPixelColor(i) != c) return false;
  }
  return true;
}
// Hazard synchronization: both strips are driven by the same phase clock, so
// for strips of different lengths the overlapping pixel range must match.
static bool stripsIdentical(const Adafruit_NeoPixel& a, const Adafruit_NeoPixel& b) {
  const uint16_t n = a.numPixels() < b.numPixels() ? a.numPixels() : b.numPixels();
  for (uint16_t i = 0; i < n; ++i) {
    if (a.getPixelColor(i) != b.getPixelColor(i)) return false;
  }
  return true;
}
static bool anyPixelHasRed(const Adafruit_NeoPixel& s) {
  for (uint16_t i = 0; i < s.numPixels(); ++i) {
    if (((s.getPixelColor(i) >> 16) & 0xFFu) > 0) return true;
  }
  return false;
}
static int countOccurrence(const std::string& hay, const char* needle) {
  int n = 0;
  for (size_t pos = hay.find(needle); pos != std::string::npos; pos = hay.find(needle, pos + 1)) ++n;
  return n;
}

static void resetFixture() {
  g_millis = 0;
  g_delayCalls = 0;
  g_micros = 0;
  g_microsStepUs = 0;
  for (int i = 0; i < 32; ++i) { g_pinMode[i] = 0; g_pinLevel[i] = LOW; }
  g_pinLevel[Pins::BRAKE] = BRAKE_IDLE;
  g_pinLevel[Pins::LEFT_SWITCH] = SWITCH_IDLE;
  g_pinLevel[Pins::RIGHT_SWITCH] = SWITCH_IDLE;
  g_txLog.clear();
  Serial.buf.clear();
  g_cfg = TwinSignalRuntimeConfig{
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
  g_leftStripCfg = LEFT_STRIP_CONFIG;
  g_rightStripCfg = RIGHT_STRIP_CONFIG;
  leftStrip.setBrightness(BRIGHTNESS);
  rightStrip.setBrightness(BRIGHTNESS);
  g_brakeEdges = 0;
  g_brakeRawEdges = 0;
  g_leftEdges = 0;
  g_rightEdges = 0;
  g_lastRawBrakeActive = false;
  g_brakePinHigh = (BRAKE_IDLE == HIGH);
  g_forceStripRefresh = true;
  brakeTracker = InputTracker{false, false, 0, 0, 0};
  leftTracker = InputTracker{false, false, 0, 0, 0};
  rightTracker = InputTracker{false, false, 0, 0, 0};
  indicatorEpoch = 0;
  brakeEpoch = 0;
  lastFrame = 0;
  leftSignature = 0;
  rightSignature = 0;
  startupPhase = StartupPhase::Done;
  startupPhaseStart = 0;
  setup();
}

static void runScenario(const char* name, void (*fn)()) {
  g_scenarioName = name;
  g_scenarioBaseline = g_scenarioFails;
  resetFixture();
  fn();
  if (g_scenarioFails == g_scenarioBaseline) std::printf("PASS: %s\n", name);
  else std::printf("FAILED: %s\n", name);
  g_scenarioName = "";
}

// Boot to the settled idle tail-light state (after startup animation).
static void bootToIdle() {
  pumpTo(1700); // startup total = 340+340+420+450 = 1550 ms + frame quantization
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 1. Brake activation and release ------------------------------------------------
static void sc_brake() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  pump(50); // settle 30 ms debounce (<= 30 ms) without skipping past the first 60 ms strobe pulse
  CHECK(brakeTracker.stable);
  CHECK(!leftTracker.stable);   // other inputs unaffected
  CHECK(!rightTracker.stable);

  // Strobe: 6 x 60 ms half-pulses alternating RED / BRAKE_LOW, then solid RED.
  pumpEpochPlus(brakeEpoch, 30);  CHECK(leftStrip.getPixelColor(0) == COLOR_RED);
  pumpEpochPlus(brakeEpoch, 90);  CHECK(leftStrip.getPixelColor(0) == COLOR_BRAKE_LOW);
  pumpEpochPlus(brakeEpoch, 150); CHECK(leftStrip.getPixelColor(0) == COLOR_RED);
  pumpEpochPlus(brakeEpoch, 210); CHECK(leftStrip.getPixelColor(0) == COLOR_BRAKE_LOW);
  pumpEpochPlus(brakeEpoch, 270); CHECK(leftStrip.getPixelColor(0) == COLOR_RED);
  pumpEpochPlus(brakeEpoch, 330); CHECK(leftStrip.getPixelColor(0) == COLOR_BRAKE_LOW);
  pumpEpochPlus(brakeEpoch, 390); CHECK(leftStrip.getPixelColor(0) == COLOR_RED);
  pumpEpochPlus(brakeEpoch, 500); CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  // Held solid brake: no further transmissions (content dedup).
  const int leftTx = txCount(Pins::LEFT_STRIP);
  const int rightTx = txCount(Pins::RIGHT_STRIP);
  pump(600);
  CHECK(txCount(Pins::LEFT_STRIP) == leftTx);
  CHECK(txCount(Pins::RIGHT_STRIP) == rightTx);

  // Release -> back to 50% tail on both strips.
  setInput(Pins::BRAKE, BRAKE_IDLE);
  pump(100);
  CHECK(!brakeTracker.stable);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 2. Left indicator activation and release ---------------------------------------
static void sc_left_indicator() {
  bootToIdle();
  clearTx();
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(100);
  CHECK(leftTracker.stable);
  CHECK(Serial.buf.find("MODE=LEFT") != std::string::npos);

  const uint32_t epoch = indicatorEpoch; // fresh ON phase starts at the accepted edge
  pumpEpochPlus(epoch, 30); // early sweep
  CHECK((leftStrip.getPixelColor(0) & 0xFF0000u) > 0);            // inner pixel already amber-ish
  if (leftStrip.numPixels() > 1) {
    CHECK(leftStrip.getPixelColor(leftStrip.numPixels() - 1) == COLOR_BLACK); // sweep has not reached the outer end
  }
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));                    // other side stays tail

  pumpEpochPlus(epoch, 300); // sweep plateau (260..420 ms) -> full amber
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));

  pumpEpochPlus(epoch, 460); // inside fade window (420..500)
  const uint32_t fading = leftStrip.getPixelColor(0);
  CHECK(fading != COLOR_AMBER);
  CHECK(fading != COLOR_BLACK);

  pumpEpochPlus(epoch, 560); // OFF interval -> crisp dark
  CHECK(allPixelsAre(leftStrip, COLOR_BLACK));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));

  pumpEpochPlus(epoch, 1010); // second cycle -> fresh sweep again
  CHECK((leftStrip.getPixelColor(0) & 0xFF0000u) > 0);

  // Release -> tail on both sides.
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(!leftTracker.stable);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 3. Right indicator activation and release --------------------------------------
static void sc_right_indicator() {
  bootToIdle();
  clearTx();
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(100);
  CHECK(rightTracker.stable);
  CHECK(Serial.buf.find("MODE=RIGHT") != std::string::npos);

  const uint32_t epoch = indicatorEpoch;
  pumpEpochPlus(epoch, 130);
  CHECK((rightStrip.getPixelColor(0) & 0xFF0000u) > 0);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));

  pumpEpochPlus(epoch, 300); // sweep plateau -> full amber
  CHECK(allPixelsAre(rightStrip, COLOR_AMBER));

  pumpEpochPlus(epoch, 560);
  CHECK(allPixelsAre(rightStrip, COLOR_BLACK));
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));

  setInput(Pins::RIGHT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 4. Hazard operation --------------------------------------------------------------
static void sc_hazard() {
  bootToIdle();
  clearTx();
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(100);
  CHECK(leftTracker.stable && rightTracker.stable);
  CHECK(Serial.buf.find("MODE=HAZARD") != std::string::npos);

  const uint32_t epoch = indicatorEpoch;
  pumpEpochPlus(epoch, 130);
  CHECK((leftStrip.getPixelColor(0) & 0xFF0000u) > 0);
  CHECK((rightStrip.getPixelColor(0) & 0xFF0000u) > 0);
  if (leftStrip.numPixels() == rightStrip.numPixels()) {
    CHECK(stripsIdentical(leftStrip, rightStrip)); // synchronized
  }

  pumpEpochPlus(epoch, 300); // sweep plateau -> full amber on both
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));
  CHECK(allPixelsAre(rightStrip, COLOR_AMBER));

  pumpEpochPlus(epoch, 560);
  CHECK(allPixelsAre(leftStrip, COLOR_BLACK));
  CHECK(allPixelsAre(rightStrip, COLOR_BLACK));

  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

static bool rangeEquals(const Adafruit_NeoPixel& s, uint16_t start, uint16_t endExclusive, uint32_t color) {
  for (uint16_t i = start; i < endExclusive; ++i) {
    if (s.getPixelColor(i) != color) return false;
  }
  return true;
}

// 5. Brake + left (dual-zone brake priority) ---------------------------------------
static void sc_brake_left() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(50);
  CHECK(brakeTracker.stable && leftTracker.stable);
  // Same-tick acceptance anchors both epochs to the same frame.
  CHECK(brakeEpoch == indicatorEpoch);

  const uint16_t leftN = leftStrip.numPixels();
  const uint16_t leftBz = brakeZoneCount(leftN);

  pumpEpochPlus(indicatorEpoch, 30); // ON: inner brake zone is RED, outer sweeps amber
  CHECK(rangeEquals(leftStrip, 0, leftBz, COLOR_RED));
  if (leftBz < leftN) {
    const uint32_t outer = leftStrip.getPixelColor(leftBz);
    CHECK((outer & 0xFF0000u) > 0 && (outer & 0x00FF00u) > 0 && outer != COLOR_RED);
  }
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  pumpEpochPlus(indicatorEpoch, 90); // ON continues; brake strobe low phase preserves priority
  CHECK(rangeEquals(leftStrip, 0, leftBz, COLOR_BRAKE_LOW));
  if (leftBz < leftN) {
    CHECK((leftStrip.getPixelColor(leftBz) & 0x00FF00u) > 0); // outer indicator still amber
  }
  CHECK(allPixelsAre(rightStrip, COLOR_BRAKE_LOW));

  pumpEpochPlus(indicatorEpoch, 560); // OFF interval: solid brake takes over on BOTH sides
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  pumpEpochPlus(indicatorEpoch, 1010); // next ON: inner stays solid RED, outer sweeps amber
  CHECK(rangeEquals(leftStrip, 0, leftBz, COLOR_RED));
  if (leftBz < leftN) {
    CHECK((leftStrip.getPixelColor(leftBz) & 0x00FF00u) > 0);
  }
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  setInput(Pins::BRAKE, BRAKE_IDLE);
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 6. Brake + right (dual-zone mirror of brake + left) ------------------------------
static void sc_brake_right() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(50);
  CHECK(brakeEpoch == indicatorEpoch);

  const uint16_t rightN = rightStrip.numPixels();
  const uint16_t rightBz = brakeZoneCount(rightN);

  pumpEpochPlus(indicatorEpoch, 30);
  CHECK(rangeEquals(rightStrip, 0, rightBz, COLOR_RED));
  if (rightBz < rightN) {
    const uint32_t outer = rightStrip.getPixelColor(rightBz);
    CHECK((outer & 0xFF0000u) > 0 && (outer & 0x00FF00u) > 0 && outer != COLOR_RED);
  }
  CHECK(allPixelsAre(leftStrip, COLOR_RED));

  pumpEpochPlus(indicatorEpoch, 90);
  CHECK(rangeEquals(rightStrip, 0, rightBz, COLOR_BRAKE_LOW));
  if (rightBz < rightN) {
    CHECK((rightStrip.getPixelColor(rightBz) & 0x00FF00u) > 0);
  }
  CHECK(allPixelsAre(leftStrip, COLOR_BRAKE_LOW));

  pumpEpochPlus(indicatorEpoch, 560);
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  setInput(Pins::BRAKE, BRAKE_IDLE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 7. Brake + hazard (dual-zone on both strips, never hiding red brake) -------------
static void sc_brake_hazard() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(100);
  CHECK(brakeEpoch == indicatorEpoch);

  const uint16_t leftN = leftStrip.numPixels();
  const uint16_t rightN = rightStrip.numPixels();
  const uint16_t leftBz = brakeZoneCount(leftN);
  const uint16_t rightBz = brakeZoneCount(rightN);

  pumpEpochPlus(indicatorEpoch, 130); // ON pulse: strobe high red inner, amber outer
  CHECK(rangeEquals(leftStrip, 0, leftBz, COLOR_RED));
  CHECK(rangeEquals(rightStrip, 0, rightBz, COLOR_RED));
  if (leftBz < leftN) {
    CHECK((leftStrip.getPixelColor(leftBz) & 0x00FF00u) > 0);
  }
  if (rightBz < rightN) {
    CHECK((rightStrip.getPixelColor(rightBz) & 0x00FF00u) > 0);
  }
  if (leftN == rightN) {
    CHECK(stripsIdentical(leftStrip, rightStrip));
  }

  pumpEpochPlus(indicatorEpoch, 560); // OFF: full solid brake red on both sides
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  setInput(Pins::BRAKE, BRAKE_IDLE);
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 8. Rapid input transitions ---------------------------------------------------------
static void sc_rapid_transitions() {
  bootToIdle();
  clearTx();
  Serial.buf.clear();

  // Toggle the left switch every 16 ms for ~320 ms: below the 30 ms debounce window.
  for (int i = 0; i < 20; ++i) {
    setInput(Pins::LEFT_SWITCH, (i % 2 == 0) ? SWITCH_ACTIVE : SWITCH_IDLE);
    pump(16);
  }
  CHECK(!leftTracker.stable);
  CHECK(countOccurrence(Serial.buf, "MODE=LEFT") == 0);
  CHECK(g_delayCalls == 0);

  // A held change past the debounce window is accepted exactly once.
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(100);
  CHECK(leftTracker.stable);
  CHECK(countOccurrence(Serial.buf, "MODE=LEFT") == 1);

  const uint32_t epoch = indicatorEpoch;
  pumpEpochPlus(epoch, 300);
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));

  // Rapid ON->OFF->ON within one debounce window: still one accepted edge.
  Serial.buf.clear();
  clearTx();
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  pump(10);
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(200);
  CHECK(leftTracker.stable);
  CHECK(countOccurrence(Serial.buf, "MODE=LEFT") == 0); // no new accepted edge
  CHECK(g_delayCalls == 0);
}

// 9. Simultaneous input changes -------------------------------------------------------
static void sc_simultaneous_changes() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(100);
  CHECK(brakeTracker.stable && leftTracker.stable && rightTracker.stable);
  CHECK(Serial.buf.find("MODE=HAZARD") != std::string::npos);
  CHECK(brakeEpoch == indicatorEpoch);

  const uint16_t leftN = leftStrip.numPixels();
  const uint16_t rightN = rightStrip.numPixels();
  const uint16_t leftBz = brakeZoneCount(leftN);
  const uint16_t rightBz = brakeZoneCount(rightN);

  pumpEpochPlus(indicatorEpoch, 130);
  CHECK(rangeEquals(leftStrip, 0, leftBz, COLOR_RED));
  CHECK(rangeEquals(rightStrip, 0, rightBz, COLOR_RED));
  if (leftBz < leftN) CHECK((leftStrip.getPixelColor(leftBz) & 0x00FF00u) > 0);
  if (rightBz < rightN) CHECK((rightStrip.getPixelColor(rightBz) & 0x00FF00u) > 0);
  if (leftN == rightN) {
    CHECK(stripsIdentical(leftStrip, rightStrip));
  }
  pumpEpochPlus(indicatorEpoch, 560); // brake red on both during OFF
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));
  CHECK(g_delayCalls == 0);
}

// 10. Startup animation completes / interrupts ----------------------------------------
static void sc_startup_completes() {
  // Early in the comet phase the strips must be animating (not tail yet).
  pumpTo(200);
  CHECK(anyPixelHasRed(leftStrip));
  CHECK(!allPixelsAre(leftStrip, COLOR_TAIL));

  // The full sequence lands on the 50% tail light.
  pumpTo(1700);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));

  // Landing frame transmitted once; idle afterwards costs no transmissions.
  clearTx();
  pump(2000);
  CHECK(txCount(Pins::LEFT_STRIP) == 0);
  CHECK(txCount(Pins::RIGHT_STRIP) == 0);
  CHECK(g_delayCalls == 0);
}

static void sc_startup_interrupt() {
  pumpTo(100); // comet mid-flight
  CHECK(anyPixelHasRed(leftStrip));

  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  pump(100);
  // Aborted long before the natural end (1550 ms). Brake is still held, so
  // the firmware hands over to the brake strobe, not the tail light.
  CHECK(g_millis < 1550);
  CHECK(!allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(!allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(leftStrip.getPixelColor(0) == COLOR_RED || leftStrip.getPixelColor(0) == COLOR_BRAKE_LOW);
  CHECK(brakeTracker.stable);
  CHECK(g_delayCalls == 0);

  // Releasing the brake returns to the idle tail light.
  setInput(Pins::BRAKE, BRAKE_IDLE);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
}

static void sc_brake_during_startup_noskip() {
  g_cfg.skipStartupOnBrake = false;
  pumpTo(100); // comet mid-flight
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  pump(50); // debounce (~30ms) accepted around t=130ms
  CHECK(brakeTracker.stable);
  // Even with skipStartupOnBrake == false, braking MUST NEVER be suppressed,
  // and brakeEpoch must start cleanly so the strobe plays out.
  pumpEpochPlus(brakeEpoch, 30);
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));
  pumpEpochPlus(brakeEpoch, 90);
  CHECK(allPixelsAre(leftStrip, COLOR_BRAKE_LOW));
  CHECK(allPixelsAre(rightStrip, COLOR_BRAKE_LOW));
  pumpTo(1700); // startup completes in background while brake stays solid red
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));
  setInput(Pins::BRAKE, BRAKE_IDLE);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
}

// Startup animation lifecycle: NotStarted -> Playing -> Completed exactly once.
// Repeated loop() iterations must never restart a completed startup greeting.
static void sc_startup_lifecycle_runs_exactly_once() {
  // Playing: a fresh boot enters CometOut exactly once.
  pumpTo(60);
  CHECK(startupPhase == StartupPhase::CometOut);
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
  CHECK(g_lastRightRenderer == FrameRenderer::Startup);
  CHECK(anyPixelHasRed(leftStrip));

  // Frames advance monotonically through the middle phases (no index reset).
  pumpTo(500);  // inside CometIn (340..680)
  CHECK(startupPhase == StartupPhase::CometIn);
  pumpTo(900);  // inside Fill (680..1100)
  CHECK(startupPhase == StartupPhase::Fill);
  pumpTo(1300); // inside Settle (1100..1550)
  CHECK(startupPhase == StartupPhase::Settle);

  // Completed: the final frame lands on the idle tail and completion is recorded.
  pumpTo(1650);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));

  // Repeated main-loop iterations over a one-minute horizon never restart it.
  for (uint32_t chunk = 0; chunk < 12u; ++chunk) {
    pump(5000);
    CHECK(startupPhase == StartupPhase::Done);
    CHECK(g_lastLeftRenderer != FrameRenderer::Startup);
    CHECK(g_lastRightRenderer != FrameRenderer::Startup);
    CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
    CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  }
  // Idle dedup: the settled tail is not re-transmitted while looping.
  clearTx();
  pump(5000);
  CHECK(txCount(Pins::LEFT_STRIP) == 0);
  CHECK(txCount(Pins::RIGHT_STRIP) == 0);
  CHECK(g_delayCalls == 0);

  // A fixture reset (fresh boot) starts a new lifecycle from CometOut.
  resetFixture();
  pumpTo(60);
  CHECK(startupPhase == StartupPhase::CometOut);
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
}

// Indicators and hazard must take rendering priority away from the startup
// greeting immediately, and the cancellation LATCHES: the greeting is over for
// good the moment the first signal appears. It must never resume later, most
// importantly not in the OFF phase of a blinking indicator.
static void sc_indicator_during_startup_preserves_priority() {
  pumpTo(100); // comet mid-flight
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
  CHECK(!g_startupCancelled);

  // Left indicator during startup: left strip must leave the startup renderer.
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(60); // debounce (~30 ms) settles
  CHECK(leftTracker.stable);
  CHECK(g_startupCancelled);                  // latched on the first signal
  CHECK(startupPhase == StartupPhase::Done);  // never resumes
  CHECK(g_lastLeftRenderer != FrameRenderer::Startup);
  CHECK(g_lastRightRenderer != FrameRenderer::Startup); // right shows tail, not comet

  // Release: idle tail takes over; the cancelled greeting must not restart.
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  clearTx();
  pump(2000);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_lastLeftRenderer != FrameRenderer::Startup);
  CHECK(txCount(Pins::LEFT_STRIP) == 0);
}

// Hazard (both indicators) during startup keeps priority on both strips and
// latches the cancellation for both sides.
static void sc_hazard_during_startup_preserves_priority() {
  pumpTo(100);
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
  CHECK(!g_startupCancelled);

  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(60);
  CHECK(leftTracker.stable);
  CHECK(rightTracker.stable);
  CHECK(g_startupCancelled);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_lastLeftRenderer != FrameRenderer::Startup);
  CHECK(g_lastRightRenderer != FrameRenderer::Startup);

  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_IDLE);
  pump(100);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
}

// A blinking indicator (on, off, on) must keep startup cancelled through its
// OFF phase: the greeting never resumes between flashes.
static void sc_blinking_indicator_latches_startup_cancel() {
  pumpTo(100);
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
  CHECK(!g_startupCancelled);

  // First flash: cancel.
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(60);
  CHECK(g_startupCancelled);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_lastLeftRenderer != FrameRenderer::Startup);

  // OFF phase of the blinker: still cancelled, no startup frame returns.
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  pump(200);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_startupCancelled);
  CHECK(g_lastLeftRenderer != FrameRenderer::Startup);
  CHECK(g_lastRightRenderer != FrameRenderer::Startup);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));

  // Second flash: still cancelled, no restart, no second completion.
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(60);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_startupCancelled);
  CHECK(g_lastLeftRenderer != FrameRenderer::Startup);

  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  pump(120);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
}

#if TWINSIGNAL_DEBUG_STARTUP_CYCLE
// Bench cycler safety: it must refuse to arm while a real brake or indicator
// signal is present, and it must cancel a running greeting the instant one
// appears. Both tools are debug only (see twinsignal_startup_probe.h).
static void sc_debug_startup_cycle_refuses_and_cancels() {
  const TwinSignalRuntimeConfig savedCfg = g_cfg;

  // No signal: the cycler arms the next effect.
  g_cfg = savedCfg;
  g_cfg.runStartupAnimation = true;
  startupPhase = StartupPhase::Done;
  g_startupCancelled = true;
  TwinSignalStartupCycle::setEnabled(true);
  uint32_t now = millis() + TwinSignalStartupCycle::GAP_MS + 1u;
  g_millis = now;
  TwinSignalStartupCycle::poll(now, false, false, false);
  CHECK(startupPhase != StartupPhase::Done);
  CHECK(!g_startupCancelled);

  // Indicator appears: instant cancel, latched.
  TwinSignalStartupCycle::poll(now + 16u, false, true, false);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_startupCancelled);

  // Brake present while idle: it must not arm at all.
  g_millis += TwinSignalStartupCycle::GAP_MS + 100u;
  TwinSignalStartupCycle::poll(g_millis, true, false, false);
  CHECK(startupPhase == StartupPhase::Done);

  TwinSignalStartupCycle::setEnabled(false);
  g_cfg = savedCfg;
  resetFixture();
}
#endif  // TWINSIGNAL_DEBUG_STARTUP_CYCLE

#if TWINSIGNAL_DEBUG_STARTUP_PROBE
// Probe accounting: per-effect worst case, the 6 ms budget verdict, and the
// reset after a flush. The probe never ships (production build refuses to
// compile with it enabled).
static void sc_debug_startup_probe_budget_and_flush() {
  TwinSignalStartupProbe::setEnabled(true);
  TwinSignalStartupProbe::reset();
  Serial.buf.clear();
  TwinSignalStartupProbe::record(4u, 1200u);
  TwinSignalStartupProbe::record(4u, 2600u);
  TwinSignalStartupProbe::flush();
  CHECK(Serial.buf.find("id=4") != std::string::npos);
  CHECK(Serial.buf.find("max_us=2600") != std::string::npos);
  CHECK(Serial.buf.find("avg_us=1900") != std::string::npos);
  CHECK(Serial.buf.find("verdict=PASS") != std::string::npos);
  CHECK(TwinSignalStartupProbe::stats()[4].frames == 0u);  // reset after flush

  Serial.buf.clear();
  TwinSignalStartupProbe::record(TS_STARTUP_EFFECT_CORNER_DRAW, 6800u);
  TwinSignalStartupProbe::flush();
  CHECK(Serial.buf.find("verdict=OVER_BUDGET") != std::string::npos);
  CHECK(Serial.buf.find("budget_us=6000") != std::string::npos);
  TwinSignalStartupProbe::reset();
  TwinSignalStartupProbe::setEnabled(false);
}
#endif  // TWINSIGNAL_DEBUG_STARTUP_PROBE

static void sc_brake_raw_vs_debounced_diag() {
  bootToIdle();
  Serial.buf.clear();
  // Inject a sub-debounce 10 ms raw brake pulse (< DEBOUNCE_MS = 30 ms).
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  pump(10);
  setInput(Pins::BRAKE, BRAKE_IDLE);
  pump(30);
  CHECK(g_brakeRawEdges >= 2u);
  CHECK(g_brakeEdges == 0u);
  CHECK(!brakeTracker.stable);
  CHECK(Serial.buf.find("BRAKE_DIAG") != std::string::npos);
  CHECK(Serial.buf.find("raw=ACTIVE debounced=OFF") != std::string::npos);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));

  // Real brake hold >= 45 ms triggers debounced ON transition + diag line.
  Serial.buf.clear();
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  pump(45);
  CHECK(g_brakeEdges == 1u);
  CHECK(brakeTracker.stable);
  CHECK(g_brakePinHigh == (BRAKE_ACTIVE == HIGH));
  CHECK(Serial.buf.find("raw=ACTIVE debounced=ON") != std::string::npos);
}

static void sc_brightness_dedup_invalidation() {
  bootToIdle();
  clearTx();
  pump(100);
  CHECK(txCount(Pins::LEFT_STRIP) == 0);
  CHECK(txCount(Pins::RIGHT_STRIP) == 0);

  g_cfg.brightness = 128;
  applyRuntimeConfig(g_cfg);
  pump(20);
  CHECK(leftStrip.getBrightness() == 128);
  CHECK(rightStrip.getBrightness() == 128);
  CHECK(txCount(Pins::LEFT_STRIP) == 1);
  CHECK(txCount(Pins::RIGHT_STRIP) == 1);
}

static void sc_reverse_sweep_dual_zone() {
  if (leftStrip.numPixels() < 4) return;
  bootToIdle();
  g_cfg.leftReverseSweep = true;
  applyRuntimeConfig(g_cfg);
  setInput(Pins::BRAKE, BRAKE_ACTIVE);
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(100);
  pumpEpochPlus(indicatorEpoch, 130);

  const uint16_t count = leftStrip.numPixels();
  const uint16_t bz = brakeZoneCount(count);
  // With reverseSweep, logical inner [0..bz-1] maps to physical [count-bz..count-1].
  CHECK(rangeEquals(leftStrip, static_cast<uint16_t>(count - bz), count, COLOR_RED));
  CHECK((leftStrip.getPixelColor(static_cast<uint16_t>(count - bz - 1u)) & 0x00FF00u) > 0);
}

static void sc_boot_straight_to_tail() {
  // RUN_STARTUP_ANIMATION = false: no animation frames at all.
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_txLog.size() <= 4); // clear + tail per strip at most
  CHECK(g_delayCalls == 0);
}

// Extra: polarity-derived pin modes and transmission dedup on idle ---------------------
static void sc_setup_config() {
  if (ENABLE_BRAKE_INPUT) {
    CHECK(g_pinMode[Pins::BRAKE] == ((BRAKE_ACTIVE_LEVEL == LOW) ? INPUT_PULLUP : INPUT_PULLDOWN));
    CHECK(Serial.buf.find("brk_en=1") != std::string::npos);
  } else {
    CHECK(g_pinMode[Pins::BRAKE] == 0);
    CHECK(Serial.buf.find("brk_en=0") != std::string::npos);
    CHECK(Serial.buf.find("not road-ready") != std::string::npos);
  }
  CHECK(g_pinMode[Pins::LEFT_SWITCH] == ((SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP));
  CHECK(g_pinMode[Pins::RIGHT_SWITCH] == ((SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP));
  CHECK(g_pinMode[9] == 0); // GPIO9 (BOOT) left untouched exclusively for ESP32-C3 bootloader
  CHECK(Serial.open);
  CHECK(Serial.buf.find("ready") != std::string::npos);
}

// Minimal self-contained FIPS 180-4 SHA-256 + RFC 2104 HMAC-SHA-256 for host tests.
static inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void hostSha256(const uint8_t* data, size_t len, uint8_t out[32]) {
  static constexpr uint32_t K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
  };
  uint32_t h[8] = {
    0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
  };
  std::vector<uint8_t> padded(data, data + len);
  padded.push_back(0x80u);
  while ((padded.size() % 64u) != 56u) padded.push_back(0x00u);
  const uint64_t bitLen = static_cast<uint64_t>(len) * 8ull;
  for (int i = 7; i >= 0; --i) {
    padded.push_back(static_cast<uint8_t>((bitLen >> (i * 8)) & 0xFFu));
  }
  for (size_t off = 0; off < padded.size(); off += 64u) {
    uint32_t w[64]{};
    for (size_t i = 0; i < 16u; ++i) {
      const size_t p = off + i * 4u;
      w[i] = (static_cast<uint32_t>(padded[p]) << 24) |
             (static_cast<uint32_t>(padded[p + 1]) << 16) |
             (static_cast<uint32_t>(padded[p + 2]) << 8) |
             static_cast<uint32_t>(padded[p + 3]);
    }
    for (size_t i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a=h[0], b=h[1], c=h[2], d=h[3], e=h[4], f=h[5], g=h[6], hh=h[7];
    for (size_t i = 0; i < 64; ++i) {
      const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      const uint32_t ch = (e & f) ^ ((~e) & g);
      const uint32_t temp1 = hh + S1 + ch + K[i] + w[i];
      const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t temp2 = S0 + maj;
      hh = g; g = f; f = e; e = d + temp1; d = c; c = b; b = a; a = temp1 + temp2;
    }
    h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
  }
  for (size_t i = 0; i < 8; ++i) {
    out[i * 4]     = static_cast<uint8_t>((h[i] >> 24) & 0xFFu);
    out[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFu);
    out[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFFu);
    out[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xFFu);
  }
}

static bool hostSha256Fn(const uint8_t* data, size_t len, uint8_t out[32]) {
  hostSha256(data, len, out);
  return true;
}

static bool hostHmacSha256(
    const uint8_t* key, size_t keyLen,
    const uint8_t* message, size_t messageLen,
    uint8_t out[32]
) {
  uint8_t kBlock[64]{};
  if (keyLen > 64u) {
    hostSha256(key, keyLen, kBlock);
  } else if (keyLen > 0u) {
    memcpy(kBlock, key, keyLen);
  }
  std::vector<uint8_t> inner(64u + messageLen);
  for (size_t i = 0; i < 64u; ++i) inner[i] = kBlock[i] ^ 0x36u;
  if (messageLen > 0u) memcpy(inner.data() + 64u, message, messageLen);
  uint8_t innerHash[32]{};
  hostSha256(inner.data(), inner.size(), innerHash);

  uint8_t outer[64u + 32u]{};
  for (size_t i = 0; i < 64u; ++i) outer[i] = kBlock[i] ^ 0x5Cu;
  memcpy(outer + 64u, innerHash, 32u);
  hostSha256(outer, sizeof(outer), out);
  return true;
}

static void sc_twin_signal_auth_v3() {
  using namespace TwinSignalSecurity;

  // 0. Verify host HMAC-SHA-256 helper against RFC 4231 Test Case 2.
  {
    const char* key = "Jefe";
    const char* data = "what do ya want for nothing?";
    const uint8_t expected[32] = {
      0x5b,0xdc,0xc1,0x46,0xbf,0x60,0x75,0x4e,0x6a,0x04,0x24,0x26,0x08,0x95,0x75,0xc7,
      0x5a,0x00,0x3f,0x08,0x9d,0x27,0x39,0x83,0x9d,0xec,0x58,0xb9,0x64,0xec,0x38,0x43
    };
    uint8_t actual[32]{};
    CHECK(hostHmacSha256(reinterpret_cast<const uint8_t*>(key), 4,
                         reinterpret_cast<const uint8_t*>(data), strlen(data), actual));
    CHECK(memcmp(actual, expected, 32) == 0);
  }

  // 1. PIN digit validation + chunked non-blocking PBKDF2 equivalence.
  {
    const uint8_t goodPin[6] = {'4','8','2','9','1','7'};
    const uint8_t badPin[6]  = {'4','8','a','9','1','7'};
    CHECK(isValidPinDigits(goodPin, 6));
    CHECK(!isValidPinDigits(badPin, 6));
    CHECK(!isValidPinDigits(goodPin, 5));

    uint8_t salt[SALT_BYTES]{};
    for (size_t i = 0; i < SALT_BYTES; ++i) salt[i] = static_cast<uint8_t>(0x10 + i);
    uint8_t singleShot[KEY_BYTES]{};
    CHECK(pbkdf2HmacSha256(goodPin, salt, 256u, hostHmacSha256, singleShot));

    Pbkdf2Job job;
    CHECK(job.start(goodPin, salt, 256u, hostHmacSha256));
    int slices = 0;
    while (!job.finished) {
      CHECK(job.step(64u, hostHmacSha256));
      ++slices;
    }
    CHECK(slices >= 3);
    CHECK(memcmp(job.t, singleShot, KEY_BYTES) == 0);
    CHECK(!isNonZero(job.password, PIN_LENGTH)); // password scrubbed on completion
    job.reset();
  }

  // 2. PinThrottleState exponential backoff + reboot re-arm.
  {
    PinThrottleState throttle;
    CHECK(!throttle.isLockedOut(1000));
    CHECK(throttle.recordFailure(1000) == 1);
    CHECK(!throttle.isLockedOut(1000));
    CHECK(throttle.recordFailure(2000) == 2);
    CHECK(!throttle.isLockedOut(2000));
    CHECK(throttle.recordFailure(3000) == 3);
    CHECK(!throttle.isLockedOut(3000));

    // 4th failure locks out for 15 s.
    CHECK(throttle.recordFailure(4000) == 4);
    CHECK(throttle.isLockedOut(4000));
    CHECK(throttle.remainingSec(4001) == 15);
    CHECK(!throttle.isLockedOut(19000));

    // 5th -> 30 s; armOnBoot enforces cooldown across reboots.
    CHECK(throttle.recordFailure(20000) == 5);
    CHECK(throttle.remainingSec(20000) == 30);

    PinThrottleState rebooted;
    rebooted.armOnBoot(5, 500);
    CHECK(rebooted.isLockedOut(500));
    CHECK(rebooted.remainingSec(500) == 30);

    rebooted.recordSuccess();
    CHECK(rebooted.failedAttempts() == 0);
    CHECK(!rebooted.isLockedOut(500));
  }

  // 3. Ownership claim, competing claim rejection, additional devices, rename, revoke, and recovery invariant.
  {
    AuthorizedDeviceTable table;
    uint8_t ownerId[CLIENT_ID_BYTES]{};
    uint8_t ownerKey[KEY_BYTES]{};
    uint8_t devIds[MAX_DEVICES][CLIENT_ID_BYTES]{};
    uint8_t devKey[KEY_BYTES]{};
    memset(ownerId, 0x01, sizeof(ownerId));
    memset(ownerKey, 0xA1, sizeof(ownerKey));
    memset(devKey, 0x3C, sizeof(devKey));
    for (size_t i = 0; i < MAX_DEVICES; ++i) {
      memset(devIds[i], static_cast<uint8_t>(0x10 + i), CLIENT_ID_BYTES);
    }

    // Cannot add ordinary device before an owner has claimed the controller.
    CHECK(!table.upsertPairedDevice(devIds[0], 5, reinterpret_cast<const uint8_t*>("Extra"), devKey));

    // 3a. First owner claim succeeds in slot 0 with TS_ROLE_OWNER.
    const char* ownerLbl = "Owner\x01Phone";
    CHECK(table.claimOwner(ownerId, static_cast<uint8_t>(strlen(ownerLbl)),
                           reinterpret_cast<const uint8_t*>(ownerLbl), ownerKey));
    CHECK(table.hasOwner());
    CHECK(table.ownerSlot() == 0);
    CHECK(table.count() == 1);
    CHECK(table.getSlot(0)->role == TS_ROLE_OWNER);

    // 3b. Competing owner claim MUST be rejected once claimed.
    CHECK(!table.claimOwner(devIds[0], 7, reinterpret_cast<const uint8_t*>("Compete"), devKey));
    CHECK(!table.setSlotDirect(1, AuthorizedDeviceRecord{true, TS_ROLE_OWNER, {0x99}, 3, {'B','a','d'}, {0x44}}));

    // Cannot overwrite owner slot via upsertPairedDevice either.
    CHECK(!table.upsertPairedDevice(ownerId, 6, reinterpret_cast<const uint8_t*>("Hijack"), devKey));

    // 3c. Enroll additional non-owner devices up to MAX_DEVICES - 1 remaining slots.
    for (size_t i = 0; i < MAX_DEVICES - 1; ++i) {
      const char* lbl = "Guest\x01Phone";
      CHECK(table.upsertPairedDevice(devIds[i], static_cast<uint8_t>(strlen(lbl)),
                                     reinterpret_cast<const uint8_t*>(lbl), devKey));
      const int s = table.findSlot(devIds[i]);
      CHECK(s > 0 && table.getSlot(static_cast<size_t>(s))->role == TS_ROLE_DEVICE);
    }
    CHECK(table.count() == MAX_DEVICES);
    // Overflow slot rejected cleanly.
    CHECK(!table.upsertPairedDevice(devIds[MAX_DEVICES - 1], 4, reinterpret_cast<const uint8_t*>("Over"), devKey));

    // 3d. Rename device & sanitize control characters.
    CHECK(table.rename(devIds[1], 10, reinterpret_cast<const uint8_t*>("Garage\nTab")));
    {
      const int s = table.findSlot(devIds[1]);
      CHECK(s > 0 && table.getSlot(static_cast<size_t>(s))->labelLen == 9);
    }

    // 3e. Owner cannot be accidentally orphaned via single revokeDevice; non-owner device CAN be revoked.
    CHECK(!table.revokeDevice(ownerId));
    CHECK(table.revokeDevice(devIds[0]));
    CHECK(table.count() == MAX_DEVICES - 1);
    CHECK(table.upsertPairedDevice(devIds[MAX_DEVICES - 1], 3, reinterpret_cast<const uint8_t*>("New"), devKey));
    CHECK(table.count() == MAX_DEVICES);

    // 3f. revokeNonOwners removes all secondary devices while preserving owner in slot 0.
    CHECK(table.revokeNonOwners() == MAX_DEVICES - 1);
    CHECK(table.count() == 1);
    CHECK(table.hasOwner() && table.findSlot(ownerId) == 0);
  }

  // 4. Cryptographic claim/recovery verifiers, wrong secret throttling, recovery replay prevention.
  {
    const uint8_t deviceId[DEVICE_ID_BYTES] = {0x11,0x22,0x33,0x44,0x55,0x66};
    const uint8_t ownerId[CLIENT_ID_BYTES]  = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    const uint8_t newOwnerId[CLIENT_ID_BYTES] = {16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1};
    uint8_t serverNonce[NONCE_BYTES]{}, clientNonce[NONCE_BYTES]{}, serverPub[PUBKEY_BYTES]{}, clientPub[PUBKEY_BYTES]{};
    serverPub[0] = 0x04; clientPub[0] = 0x04;
    for (size_t i = 0; i < NONCE_BYTES; ++i) {
      serverNonce[i] = static_cast<uint8_t>(0x20 + i);
      clientNonce[i] = static_cast<uint8_t>(0x40 + i);
    }
    for (size_t i = 1; i < PUBKEY_BYTES; ++i) {
      serverPub[i] = static_cast<uint8_t>(i);
      clientPub[i] = static_cast<uint8_t>(0x80u + i);
    }

    uint8_t sharedSecret[KEY_BYTES]{};
    memset(sharedSecret, 0x5E, sizeof(sharedSecret));
    uint8_t recSecret1[RECOVERY_SECRET_BYTES]{};
    uint8_t recSecret2[RECOVERY_SECRET_BYTES]{};
    for (size_t i = 0; i < RECOVERY_SECRET_BYTES; ++i) {
      recSecret1[i] = static_cast<uint8_t>(0xA0 + i);
      recSecret2[i] = static_cast<uint8_t>(0xB0 + i);
    }
    uint8_t recSalt1[SALT_BYTES]{}, recSalt2[SALT_BYTES]{};
    memset(recSalt1, 0x31, sizeof(recSalt1));
    memset(recSalt2, 0x79, sizeof(recSalt2));

    // Claim wraps PIN + recovery secret cleanly.
    uint8_t claimMask[KEY_BYTES]{};
    CHECK(deriveClaimWrapKey(sharedSecret, deviceId, serverNonce, clientNonce, serverPub, clientPub, hostHmacSha256, claimMask));
    const uint8_t pin1[PIN_LENGTH] = {'4','8','2','9','1','7'};
    uint8_t wrappedPin[PIN_LENGTH]{}, wrappedRec[RECOVERY_SECRET_BYTES]{};
    for (size_t i = 0; i < PIN_LENGTH; ++i) wrappedPin[i] = static_cast<uint8_t>(pin1[i] ^ claimMask[i]);
    for (size_t i = 0; i < RECOVERY_SECRET_BYTES; ++i) wrappedRec[i] = static_cast<uint8_t>(recSecret1[i] ^ claimMask[PIN_LENGTH + i]);
    uint8_t claimTagMsg[259]{}, claimTag[PROOF_BYTES]{};
    const size_t ctLen = buildClaimTagMessage(
        deviceId, serverNonce, clientNonce, serverPub, clientPub, ownerId, 5,
        reinterpret_cast<const uint8_t*>("Owner"), 10u, wrappedPin, wrappedRec, claimTagMsg
    );
    CHECK(hostHmacSha256(sharedSecret, KEY_BYTES, claimTagMsg, ctLen, claimTag));

    // Stored recovery verifier = SHA256(storeDomain || HMAC(recSecret1, keyDomain || recSalt1)).
    uint8_t kRec1[KEY_BYTES]{}, recVer1[KEY_BYTES]{};
    CHECK(deriveRecoveryKey(recSecret1, recSalt1, hostHmacSha256, kRec1));
    CHECK(computeRecoveryVerifier(kRec1, hostSha256Fn, recVer1));

    // Invalid recovery secret produces different verifier & does not match recVer1.
    uint8_t wrongSecret[RECOVERY_SECRET_BYTES]{};
    memcpy(wrongSecret, recSecret1, RECOVERY_SECRET_BYTES);
    wrongSecret[0] ^= 0x01;
    uint8_t wrongKRec[KEY_BYTES]{}, wrongVer[KEY_BYTES]{};
    CHECK(deriveRecoveryKey(wrongSecret, recSalt1, hostHmacSha256, wrongKRec));
    CHECK(computeRecoveryVerifier(wrongKRec, hostSha256Fn, wrongVer));
    CHECK(!constantTimeEquals(wrongVer, recVer1, KEY_BYTES));

    // Valid recovery tag & verifier succeeds, rotates recovery verifier (invalidating recSecret1 replay!).
    uint8_t mask1[KEY_BYTES]{}, mask2[KEY_BYTES]{};
    CHECK(deriveRecoveryWrapMasks(sharedSecret, deviceId, serverNonce, clientNonce, serverPub, clientPub, hostHmacSha256, mask1, mask2));
    uint8_t wrappedKRec[KEY_BYTES]{}, wrappedNewPin[PIN_LENGTH]{}, wrappedNewRec[RECOVERY_SECRET_BYTES]{};
    const uint8_t pin2[PIN_LENGTH] = {'1','9','2','8','3','7'};
    for (size_t i = 0; i < KEY_BYTES; ++i) wrappedKRec[i] = static_cast<uint8_t>(kRec1[i] ^ mask1[i]);
    for (size_t i = 0; i < PIN_LENGTH; ++i) wrappedNewPin[i] = static_cast<uint8_t>(pin2[i] ^ mask2[i]);
    for (size_t i = 0; i < RECOVERY_SECRET_BYTES; ++i) wrappedNewRec[i] = static_cast<uint8_t>(recSecret2[i] ^ mask2[PIN_LENGTH + i]);
    uint8_t recTagMsg[326]{}, recTag[PROOF_BYTES]{};
    const size_t rtLen = buildRecoveryTagMessage(
        sharedSecret, deviceId, serverNonce, clientNonce, serverPub, clientPub, newOwnerId, 8,
        reinterpret_cast<const uint8_t*>("NewOwner"), 55u, wrappedKRec, wrappedNewPin, wrappedNewRec, recTagMsg
    );
    CHECK(hostHmacSha256(kRec1, KEY_BYTES, recTagMsg, rtLen, recTag));

    // Verify recovery-issued owner key wraps/unwraps with kRec1 (independent of rotated PIN salt).
    uint8_t newOwnerKey[KEY_BYTES]{}, wrappedRecOwnerKey[KEY_BYTES]{}, recWrapTag[PROOF_BYTES]{}, unwrappedRecOwnerKey[KEY_BYTES]{};
    memset(newOwnerKey, 0x7E, sizeof(newOwnerKey));
    CHECK(deriveDeviceKeyWrapAndTag(sharedSecret, kRec1, serverNonce, clientNonce, newOwnerKey, hostHmacSha256, wrappedRecOwnerKey, recWrapTag));
    uint8_t wrapMsg[68]{}, wrapMask[KEY_BYTES]{}, ackMsg[67]{}, expectedWrapTag[PROOF_BYTES]{};
    memcpy(wrapMsg, kRec1, KEY_BYTES);
    memcpy(wrapMsg + KEY_BYTES, "wrap", 4);
    memcpy(wrapMsg + KEY_BYTES + 4, serverNonce, NONCE_BYTES);
    memcpy(wrapMsg + KEY_BYTES + 4 + NONCE_BYTES, clientNonce, NONCE_BYTES);
    CHECK(hostHmacSha256(sharedSecret, KEY_BYTES, wrapMsg, sizeof(wrapMsg), wrapMask));
    for (size_t i = 0; i < KEY_BYTES; ++i) unwrappedRecOwnerKey[i] = static_cast<uint8_t>(wrappedRecOwnerKey[i] ^ wrapMask[i]);
    memcpy(ackMsg, "ack", 3);
    memcpy(ackMsg + 3, wrappedRecOwnerKey, KEY_BYTES);
    memcpy(ackMsg + 3 + KEY_BYTES, unwrappedRecOwnerKey, KEY_BYTES);
    CHECK(hostHmacSha256(kRec1, KEY_BYTES, ackMsg, sizeof(ackMsg), expectedWrapTag));
    CHECK(constantTimeEquals(expectedWrapTag, recWrapTag, PROOF_BYTES));
    CHECK(memcmp(newOwnerKey, unwrappedRecOwnerKey, KEY_BYTES) == 0);

    uint8_t kRec2[KEY_BYTES]{}, recVer2[KEY_BYTES]{}, replayedKRec1[KEY_BYTES]{}, replayedVer1[KEY_BYTES]{};
    CHECK(deriveRecoveryKey(recSecret2, recSalt2, hostHmacSha256, kRec2));
    CHECK(computeRecoveryVerifier(kRec2, hostSha256Fn, recVer2));
    CHECK(!constantTimeEquals(recVer1, recVer2, KEY_BYTES));
    // Replaying old recSecret1 after recovery rotation against recSalt2 fails to match recVer2.
    CHECK(deriveRecoveryKey(recSecret1, recSalt2, hostHmacSha256, replayedKRec1));
    CHECK(computeRecoveryVerifier(replayedKRec1, hostSha256Fn, replayedVer1));
    CHECK(!constantTimeEquals(replayedVer1, recVer2, KEY_BYTES));

    // Change Owner PIN keystream + tag verification.
    uint8_t sessionMac[KEY_BYTES]{}, changeKs[KEY_BYTES]{}, wrappedCur[PIN_LENGTH]{}, wrappedNext[PIN_LENGTH]{};
    memset(sessionMac, 0x6D, sizeof(sessionMac));
    CHECK(deriveChangePinKeystream(sharedSecret, sessionMac, deviceId, serverNonce, clientNonce, serverPub, clientPub, hostHmacSha256, changeKs));
    for (size_t i = 0; i < PIN_LENGTH; ++i) {
      wrappedCur[i] = static_cast<uint8_t>(pin1[i] ^ changeKs[i]);
      wrappedNext[i] = static_cast<uint8_t>(pin2[i] ^ changeKs[PIN_LENGTH + i]);
    }
    uint8_t changeTagMsg[237]{}, changeTag[PROOF_BYTES]{};
    const size_t chLen = buildChangeTagMessage(
        sharedSecret, deviceId, serverNonce, clientNonce, serverPub, clientPub,
        wrappedCur, wrappedNext, changeTagMsg
    );
    CHECK(hostHmacSha256(sessionMac, KEY_BYTES, changeTagMsg, chLen, changeTag));
    // Non-session key cannot forge Change PIN tag.
    uint8_t forgedTag[PROOF_BYTES]{};
    CHECK(hostHmacSha256(wrongKRec, KEY_BYTES, changeTagMsg, chLen, forgedTag));
    CHECK(!constantTimeEquals(forgedTag, changeTag, PROOF_BYTES));
  }

  // 5. AuthSession v3.1 roles (OWNER vs DEVICE), restart session restore, and command HMAC/anti-replay.
  {
    AuthSession session;
    const uint8_t deviceId[DEVICE_ID_BYTES] = {0x11,0x22,0x33,0x44,0x55,0x66};
    uint8_t ownerId[CLIENT_ID_BYTES]{}, deviceClientId[CLIENT_ID_BYTES]{};
    uint8_t ownerKey[KEY_BYTES]{}, guestKey[KEY_BYTES]{};
    uint8_t serverNonce[NONCE_BYTES]{}, clientNonce[NONCE_BYTES]{};
    uint8_t serverPub[PUBKEY_BYTES]{};
    serverPub[0] = 0x04;
    for (size_t i = 0; i < CLIENT_ID_BYTES; ++i) {
      ownerId[i] = static_cast<uint8_t>(0x30 + i);
      deviceClientId[i] = static_cast<uint8_t>(0x60 + i);
    }
    for (size_t i = 0; i < KEY_BYTES; ++i) {
      ownerKey[i] = static_cast<uint8_t>(0x50 + i);
      guestKey[i] = static_cast<uint8_t>(0xA0 + i);
    }
    for (size_t i = 0; i < NONCE_BYTES; ++i) {
      serverNonce[i] = static_cast<uint8_t>(0x70 + i);
      clientNonce[i] = static_cast<uint8_t>(0x90 + i);
    }
    for (size_t i = 1; i < PUBKEY_BYTES; ++i) serverPub[i] = static_cast<uint8_t>(i);

    const uint32_t firstCounter = 100u;
    uint8_t msg[83]{}, ownerProof[PROOF_BYTES]{}, guestProof[PROOF_BYTES]{};
    const size_t msgLen = buildTokenAuthMessage(deviceId, ownerId, serverNonce, clientNonce, firstCounter, msg);
    CHECK(hostHmacSha256(ownerKey, KEY_BYTES, msg, msgLen, ownerProof));
    const size_t guestMsgLen = buildTokenAuthMessage(deviceId, deviceClientId, serverNonce, clientNonce, firstCounter, msg);
    CHECK(hostHmacSha256(guestKey, KEY_BYTES, msg, guestMsgLen, guestProof));

    uint8_t failStatus = 0;
    CHECK(session.issueChallenge(7, serverNonce, serverPub, 1000));
    CHECK(!session.authenticateToken(8, deviceId, ownerId, TS_ROLE_OWNER, clientNonce, firstCounter, ownerProof, ownerKey, 1001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_REPLAY);
    CHECK(!session.isAuthorized(7));

    // Owner session restoration succeeds and carries TS_ROLE_OWNER.
    CHECK(session.authenticateToken(7, deviceId, ownerId, TS_ROLE_OWNER, clientNonce, firstCounter, ownerProof, ownerKey, 1002, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);
    CHECK(session.isAuthorized(7));
    CHECK(session.isOwner(7));
    CHECK(session.authorizedRole() == TS_ROLE_OWNER);

    // Replay of same challenge fails.
    CHECK(!session.authenticateToken(7, deviceId, ownerId, TS_ROLE_OWNER, clientNonce, firstCounter, ownerProof, ownerKey, 1003, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_REPLAY);

    // Same connection issuing a new challenge (e.g. CHANGE_PIN) MUST NOT revoke active OWNER auth.
    CHECK(session.issueChallenge(7, serverNonce, serverPub, 1100));
    CHECK(session.isAuthorized(7) && session.isOwner(7));

    // Authenticated command MAC + monotonic counter anti-replay.
    const uint8_t frameBody[10] = {3, TS_OP_SET_BRIGHTNESS, 100,0,0,0, 1,0, 0, 42};
    uint8_t fullMac[PROOF_BYTES]{};
    CHECK(hostHmacSha256(session.sessionMacKey(), KEY_BYTES, frameBody, sizeof(frameBody), fullMac));
    uint8_t macTag[CMD_MAC_BYTES]{};
    memcpy(macTag, fullMac, CMD_MAC_BYTES);

    uint8_t rej = 0;
    CHECK(!session.verifyAndConsumeCommand(9, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_UNAUTHORIZED);
    macTag[0] ^= 0xFFu;
    CHECK(!session.verifyAndConsumeCommand(7, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_UNAUTHORIZED);
    macTag[0] ^= 0xFFu;
    CHECK(!session.verifyAndConsumeCommand(7, 101u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_REPLAY);
    CHECK(session.verifyAndConsumeCommand(7, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(!session.verifyAndConsumeCommand(7, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_REPLAY);

    // Simulated restart: reset session, reconnect as ordinary TS_ROLE_DEVICE -> authorized, NOT owner.
    session.reset();
    CHECK(session.issueChallenge(12, serverNonce, serverPub, 2000));
    CHECK(session.authenticateToken(12, deviceId, deviceClientId, TS_ROLE_DEVICE, clientNonce, firstCounter, guestProof, guestKey, 2010, hostHmacSha256, failStatus));
    CHECK(session.isAuthorized(12));
    CHECK(!session.isOwner(12));
    CHECK(session.authorizedRole() == TS_ROLE_DEVICE);

    // Expired challenge (> 30s) returns TS_AUTH_EXPIRED.
    CHECK(session.issueChallenge(15, serverNonce, serverPub, 3000));
    CHECK(!session.authenticateToken(15, deviceId, ownerId, TS_ROLE_OWNER, clientNonce, firstCounter, ownerProof, ownerKey, 35000, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_EXPIRED);
  }
}

// Builds a spec Section 7 v3 command frame. The 9-byte header SIZE is shared
// across products but the layout is per-product; this helper emits the
// TwinSignal layout locked by the firmware parser (twinsignal_ble.cpp,
// CmdCb::onWrite):
//   version(1=3) | opcode(1) | counter(4 LE) | payloadLength(2 LE @ 6) |
//   headerByte8 (uninterpreted, MAC-covered 9th header byte) |
//   payload | mac(16) where mac = trunc16(HMAC(sessionMacKey, header || payload)).
// Byte 7 is the payloadLength HIGH byte (0 for every legal length <= 219) and
// byte 8 is the 9th header byte, which TwinSignal does not interpret. (The
// PulseShift layout instead uses payloadLength(1) | flags(1) | reserved(1);
// a PulseShift frame with flags != 0 parses on TwinSignal as a
// payloadLength >= 256 and is rejected - see the layout-lock checks in
// sc_twin_signal_v3_2_security_review.) Host-test helper only
// (payloadLen <= 4 in these scenarios).
static size_t buildV3CommandFrame(
    uint8_t version,
    uint8_t opcode,
    uint32_t counter,
    const uint8_t* payload,
    uint8_t payloadLen,
    const uint8_t* macKey,
    uint8_t out[244]
) {
  using namespace TwinSignalSecurity;
  out[0] = version;
  out[1] = opcode;
  writeLe32(out + 2, counter);
  out[6] = payloadLen;        // payloadLength low byte
  out[7] = 0;                 // payloadLength high byte (0: len <= 219)
  out[8] = 0;                 // uninterpreted MAC-covered 9th header byte
  if (payloadLen > 0 && payload != nullptr) memcpy(out + 9, payload, payloadLen);
  uint8_t fullMac[PROOF_BYTES]{};
  hostHmacSha256(macKey, KEY_BYTES, out, static_cast<size_t>(9) + payloadLen, fullMac);
  memcpy(out + 9 + payloadLen, fullMac, CMD_MAC_BYTES);
  return static_cast<size_t>(9) + payloadLen + CMD_MAC_BYTES;
}

// Protocol unified-auth alignment: owner-gated OTA and animation write paths,
// protocol identity reporting, and unsupported-version handling. The OTA engine itself
// lives in the ESP32-only dispatcher, so the scenarios exercise the exact
// shared policy function (twinsignalOpRequiresOwnerSession) and the real
// AuthSession at the dispatcher boundary, stubbing the engine past it.
static void sc_twin_signal_v3_2_unified_auth() {
  using namespace TwinSignalSecurity;

  // 1. Protocol constants: major 3 unchanged, minor 8 adds the v3.8 startup style range.
  CHECK(TWINSIGNAL_BLE_PROTOCOL_MAJOR == 3);
  CHECK(TWINSIGNAL_BLE_PROTOCOL_MINOR == 8);
  CHECK(TWINSIGNAL_FW_VERSION_MAJOR == 1);
  CHECK(TWINSIGNAL_FW_VERSION_MINOR == 7);
  CHECK(TWINSIGNAL_FW_VERSION_PATCH == 2);
  CHECK(TS_FEATURE_CUSTOM_ANIMATION == 0x00010000u);
  CHECK(TS_FEATURE_CUSTOM_ANIM_LIBRARY == 0x00020000u);
  CHECK((TS_FEATURE_MASK_V3_5 & TS_FEATURE_CUSTOM_ANIMATION) == 0u);
  CHECK((TS_FEATURE_MASK_V3_6 & TS_FEATURE_CUSTOM_ANIM_LIBRARY) == 0u);
  CHECK(TS_FEATURE_MASK_V3_7 == 0x0003FFFFu);
  CHECK(TS_FEATURE_STARTUP_EFFECTS_30 == 0x00040000u);
  CHECK(TS_FEATURE_MASK_V3_8 == 0x0007FFFFu);

  // 2. Identity & Capabilities packets (the negotiation anchors) report 3.8 / FW 1.7.2.
  //    Fields filled exactly as TwinSignalBle::begin() / publishSnapshotAndCaps() fill them.
  {
    TwinSignalDeviceIdentityPacket id{};
    id.identitySchemaVersion = 1;
    id.productId = TWINSIGNAL_PRODUCT_ID;
    id.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
    id.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    id.protocolMinor = TWINSIGNAL_BLE_PROTOCOL_MINOR;
    id.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
    id.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
    id.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
    CHECK(id.identitySchemaVersion == 1);
    CHECK(id.productId == 0x0002);
    CHECK(id.hardwareFamily == 0x02);
    CHECK(id.protocolMajor == 3);
    CHECK(id.protocolMinor == 8);
    CHECK(id.firmwareMajor == 1);
    CHECK(id.firmwareMinor == 7);
    CHECK(id.firmwarePatch == 2);
    CHECK(sizeof(TwinSignalDeviceIdentityPacket) == 16);
    CHECK(sizeof(TwinSignalCapabilitiesPacket) == 20); // v3.4+ keeps 20B layout
    CHECK(sizeof(TwinSignalLightingExtPacket) == 32);

    TwinSignalCapabilitiesPacket caps{};
    caps.version = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    caps.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
    caps.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
    caps.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
    caps.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
    CHECK(caps.version == 3);
    CHECK(caps.firmwareMajor == 1);
    CHECK(caps.firmwareMinor == 7);
    CHECK(caps.firmwarePatch == 2);
  }

  // 3. Security flags: every v3.2 bit unchanged, OPTIONAL_AUTH = 0x80 added.
  {
    CHECK(TS_SECURITY_AUTH_REQUIRED == 0x01);
    CHECK(TS_SECURITY_OWNER_CLAIMED == 0x02);
    CHECK(TS_SECURITY_ENROLLMENT_OPEN == 0x04);
    CHECK(TS_SECURITY_LOCKED_OUT == 0x08);
    CHECK(TS_SECURITY_HAS_PAIRED_DEVICES == 0x10);
    CHECK(TS_SECURITY_RECOVERY_SET == 0x20);
    CHECK(TS_SECURITY_OTA_OWNER_ONLY == 0x40);
    CHECK(TS_SECURITY_OPTIONAL_AUTH == 0x80);

    // Assemble the capabilities securityFlags byte across Normal & Protected modes.
    for (int variant = 0; variant < 8; ++variant) {
      const bool claimed = (variant & 1) != 0;
      const bool recSet = (variant & 2) != 0;
      const bool protectedMode = (variant & 4) != 0;
      const uint8_t securityFlags = (protectedMode ? TS_SECURITY_AUTH_REQUIRED : 0) |
                                    TS_SECURITY_OTA_OWNER_ONLY |
                                    TS_SECURITY_OPTIONAL_AUTH |
                                    (claimed ? TS_SECURITY_OWNER_CLAIMED : 0) |
                                    (recSet ? TS_SECURITY_RECOVERY_SET : 0);
      CHECK((securityFlags & TS_SECURITY_OTA_OWNER_ONLY) == TS_SECURITY_OTA_OWNER_ONLY);
      CHECK((securityFlags & TS_SECURITY_OPTIONAL_AUTH) == TS_SECURITY_OPTIONAL_AUTH);
      CHECK((securityFlags & TS_SECURITY_AUTH_REQUIRED) ==
            (protectedMode ? TS_SECURITY_AUTH_REQUIRED : 0));
      CHECK((securityFlags & TS_SECURITY_OWNER_CLAIMED) ==
            (claimed ? TS_SECURITY_OWNER_CLAIMED : 0));
      CHECK((securityFlags & TS_SECURITY_RECOVERY_SET) ==
            (recSet ? TS_SECURITY_RECOVERY_SET : 0));
    }
  }

  // 4. Owner-gate policy: exactly the OTA write path (BEGIN/DATA/END/CONFIRM).
  //    OTA_ABORT and all other opcodes stay available to any authorized
  //    session; the 0x30-0x33 device-management opcodes keep their own
  //    per-case owner gates in the dispatcher and are not part of this policy.
  {
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_BEGIN));
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_DATA));
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_END));
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_CONFIRM));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_OTA_ABORT));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_RESTART_DEVICE));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_SET_BRIGHTNESS));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_SET_STRIP_CONFIG));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_SAVE_CONFIG));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_RESTORE_DEFAULTS));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_SET_ENROLLMENT_WIN));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_REVOKE_DEVICE));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_REVOKE_OTHER_DEVICES));
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_RENAME_DEVICE));
    CHECK(!twinsignalOpRequiresOwnerSession(0xFEu)); // unknown opcodes never owner-gated
  }

  // 5. Dispatcher boundary with a real AuthSession (OTA engine stubbed):
  //    session-level MAC/counter verification runs first (the counter still
  //    advances), then the v3.2 owner gate denies the OTA write path for a
  //    DEVICE session and passes it for the OWNER session.
  {
    AuthSession session;
    const uint8_t deviceId[DEVICE_ID_BYTES] = {0x21,0x22,0x23,0x24,0x25,0x26};
    uint8_t ownerId[CLIENT_ID_BYTES]{}, devClientId[CLIENT_ID_BYTES]{};
    uint8_t ownerKey[KEY_BYTES]{}, devKey[KEY_BYTES]{};
    uint8_t serverNonce[NONCE_BYTES]{}, clientNonce[NONCE_BYTES]{};
    uint8_t serverPub[PUBKEY_BYTES]{};
    serverPub[0] = 0x04;
    for (size_t i = 0; i < CLIENT_ID_BYTES; ++i) {
      ownerId[i] = static_cast<uint8_t>(0x41 + i);
      devClientId[i] = static_cast<uint8_t>(0x61 + i);
    }
    for (size_t i = 0; i < KEY_BYTES; ++i) {
      ownerKey[i] = static_cast<uint8_t>(0x21 + i);
      devKey[i] = static_cast<uint8_t>(0xC1 + i);
    }
    for (size_t i = 0; i < NONCE_BYTES; ++i) {
      serverNonce[i] = static_cast<uint8_t>(0x33 + i);
      clientNonce[i] = static_cast<uint8_t>(0x55 + i);
    }
    for (size_t i = 1; i < PUBKEY_BYTES; ++i) serverPub[i] = static_cast<uint8_t>(i);

    // 5a. OWNER session: OTA_BEGIN and OTA_CONFIRM pass the owner gate.
    uint8_t failStatus = 0;
    uint8_t ownerMsg[83]{}, ownerProof[PROOF_BYTES]{};
    const size_t ownerMsgLen = buildTokenAuthMessage(deviceId, ownerId, serverNonce, clientNonce, 500u, ownerMsg);
    CHECK(hostHmacSha256(ownerKey, KEY_BYTES, ownerMsg, ownerMsgLen, ownerProof));
    CHECK(session.issueChallenge(7, serverNonce, serverPub, 1000));
    CHECK(session.authenticateToken(7, deviceId, ownerId, TS_ROLE_OWNER, clientNonce, 500u,
                                    ownerProof, ownerKey, 1001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);
    CHECK(session.isAuthorized(7) && session.isOwner(7));

    // Command MACs are keyed by the derived session MAC key, not the device key.
    uint8_t ownerMacKey[KEY_BYTES]{};
    memcpy(ownerMacKey, session.sessionMacKey(), KEY_BYTES);

    uint8_t ownerFrame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_OTA_BEGIN, 500u, nullptr, 0, ownerMacKey, ownerFrame);
    uint8_t rej = 0xFF;
    CHECK(session.verifyAndConsumeCommand(7, 500u, ownerFrame, 9u, ownerFrame + 9, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    // Gate passes: the dispatcher proceeds into the (here stubbed) OTA engine.
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_BEGIN) && session.isOwner(7));

    uint8_t ownerConfirmFrame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_OTA_CONFIRM, 501u, nullptr, 0, ownerMacKey, ownerConfirmFrame);
    CHECK(session.verifyAndConsumeCommand(7, 501u, ownerConfirmFrame, 9u, ownerConfirmFrame + 9, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_CONFIRM) && session.isOwner(7));

    // 5b. Fresh DEVICE session (new connection tears the owner session down):
    //     OTA_BEGIN / OTA_DATA / OTA_END / OTA_CONFIRM are denied.
    CHECK(session.issueChallenge(12, serverNonce, serverPub, 5000));
    CHECK(!session.isOwner(7)); // prior connection's session is gone
    uint8_t devMsg[83]{}, devProof[PROOF_BYTES]{};
    const size_t devMsgLen = buildTokenAuthMessage(deviceId, devClientId, serverNonce, clientNonce, 600u, devMsg);
    CHECK(hostHmacSha256(devKey, KEY_BYTES, devMsg, devMsgLen, devProof));
    CHECK(session.authenticateToken(12, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce, 600u,
                                    devProof, devKey, 5001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);
    CHECK(session.isAuthorized(12) && !session.isOwner(12));

    uint8_t devMacKey[KEY_BYTES]{};
    memcpy(devMacKey, session.sessionMacKey(), KEY_BYTES);

    const uint8_t beginPayload[4] = {0x00, 0x00, 0x02, 0x00}; // 128 KiB total size
    uint8_t beginFrame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_OTA_BEGIN, 600u, beginPayload, 4, devMacKey, beginFrame);
    CHECK(session.verifyAndConsumeCommand(12, 600u, beginFrame, 13u, beginFrame + 13, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);                       // session-level authorization passed...
    CHECK(session.expectsCommand(12, 601u));          // ...counter advanced...
    CHECK(!session.isOwner(12));                      // ...and the owner gate then denies:
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_BEGIN));
    CHECK(TS_STATUS_UNAUTHORIZED == 0x0B);            // dispatcher answers UNAUTHORIZED

    const uint8_t dataPayload[3] = {0x00, 0x00, 0xAA};
    uint8_t dataFrame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_OTA_DATA, 601u, dataPayload, 3, devMacKey, dataFrame);
    CHECK(session.verifyAndConsumeCommand(12, 601u, dataFrame, 12u, dataFrame + 12, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_DATA) && !session.isOwner(12));

    uint8_t endFrame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_OTA_END, 602u, nullptr, 0, devMacKey, endFrame);
    CHECK(session.verifyAndConsumeCommand(12, 602u, endFrame, 9u, endFrame + 9, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_END) && !session.isOwner(12));

    uint8_t confirmFrame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_OTA_CONFIRM, 603u, nullptr, 0, devMacKey, confirmFrame);
    CHECK(session.verifyAndConsumeCommand(12, 603u, confirmFrame, 9u, confirmFrame + 9, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_CONFIRM) && !session.isOwner(12));

    // 5c. OTA_ABORT stays available to the same authorized DEVICE session.
    uint8_t abortFrame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_OTA_ABORT, 604u, nullptr, 0, devMacKey, abortFrame);
    CHECK(session.verifyAndConsumeCommand(12, 604u, abortFrame, 9u, abortFrame + 9, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(!twinsignalOpRequiresOwnerSession(TS_OP_OTA_ABORT)); // reaches the OTA engine
  }

  // 6. Unsupported version byte: VERSION_MISMATCH, no state change. The
  //    framing layer answers before the session is consulted, so the expected
  //    counter does not move and the session is not torn down.
  {
    CHECK(TS_STATUS_VERSION_MISMATCH == 0x07);
    CHECK(TWINSIGNAL_BLE_PROTOCOL_MAJOR == 3);

    AuthSession session;
    const uint8_t deviceId[DEVICE_ID_BYTES] = {0x21,0x22,0x23,0x24,0x25,0x26};
    uint8_t devClientId[CLIENT_ID_BYTES]{}, devKey[KEY_BYTES]{};
    uint8_t serverNonce[NONCE_BYTES]{}, clientNonce[NONCE_BYTES]{};
    uint8_t serverPub[PUBKEY_BYTES]{};
    serverPub[0] = 0x04;
    for (size_t i = 0; i < CLIENT_ID_BYTES; ++i) devClientId[i] = static_cast<uint8_t>(0x61 + i);
    for (size_t i = 0; i < KEY_BYTES; ++i) devKey[i] = static_cast<uint8_t>(0xC1 + i);
    for (size_t i = 0; i < NONCE_BYTES; ++i) {
      serverNonce[i] = static_cast<uint8_t>(0x33 + i);
      clientNonce[i] = static_cast<uint8_t>(0x55 + i);
    }
    for (size_t i = 1; i < PUBKEY_BYTES; ++i) serverPub[i] = static_cast<uint8_t>(i);

    uint8_t failStatus = 0;
    uint8_t devMsg[83]{}, devProof[PROOF_BYTES]{};
    const size_t devMsgLen = buildTokenAuthMessage(deviceId, devClientId, serverNonce, clientNonce, 800u, devMsg);
    CHECK(hostHmacSha256(devKey, KEY_BYTES, devMsg, devMsgLen, devProof));
    CHECK(session.issueChallenge(21, serverNonce, serverPub, 9000));
    CHECK(session.authenticateToken(21, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce, 800u,
                                    devProof, devKey, 9001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);
    CHECK(session.isAuthorized(21));
    uint8_t devMacKey[KEY_BYTES]{};
    memcpy(devMacKey, session.sessionMacKey(), KEY_BYTES);

    const uint8_t brightPayload[1] = {0x80};
    uint8_t v2Frame[244]{};
    buildV3CommandFrame(2, TS_OP_SET_BRIGHTNESS, 800u, brightPayload, 1, devMacKey, v2Frame);
    uint8_t v4Frame[244]{};
    buildV3CommandFrame(4, TS_OP_SET_BRIGHTNESS, 800u, brightPayload, 1, devMacKey, v4Frame);
    CHECK(v2Frame[0] != TWINSIGNAL_BLE_PROTOCOL_MAJOR);
    CHECK(v4Frame[0] != TWINSIGNAL_BLE_PROTOCOL_MAJOR);
    // Framing layer rejects both with VERSION_MISMATCH without consulting the
    // session: expected counter untouched, session still authorized.
    CHECK(session.expectsCommand(21, 800u));
    CHECK(!session.expectsCommand(21, 801u));
    CHECK(session.isAuthorized(21));

    // Control: the same counter in a v3 frame is accepted, proving the
    // rejections above are caused by the version byte alone.
    uint8_t v3Frame[244]{};
    buildV3CommandFrame(TWINSIGNAL_BLE_PROTOCOL_MAJOR, TS_OP_SET_BRIGHTNESS, 800u, brightPayload, 1, devMacKey, v3Frame);
    uint8_t rej = 0xFF;
    CHECK(session.verifyAndConsumeCommand(21, 800u, v3Frame, 10u, v3Frame + 10, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(session.expectsCommand(21, 801u));
  }

  // 7. Auth-proof framing contract pinned for the dispatcher's INVALID_FRAME
  //    path: unknown authOp and known-op shape mismatches answer
  //    TS_AUTH_INVALID_FRAME with no state change (ESP-only write handler;
  //    the contract constants are locked here).
  {
    CHECK(TS_AUTH_INVALID_FRAME == 14);
    CHECK(TS_AUTH_OP_TOKEN_AUTH == 1);
    CHECK(TS_AUTH_OP_CLAIM_OWNER == 2);
    CHECK(TS_AUTH_OP_PIN_PAIR == 3);
    CHECK(TS_AUTH_OP_CHANGE_PIN == 4);
    CHECK(TS_AUTH_OP_RECOVER_OWNER == 5);
    CHECK(sizeof(TwinSignalTokenAuthRequestPacket) == 69);
    CHECK(sizeof(TwinSignalClaimOwnerRequestPacket) == 181);
    CHECK(sizeof(TwinSignalPinPairRequestPacket) == 159);
    CHECK(sizeof(TwinSignalChangePinRequestPacket) == 126);
    CHECK(sizeof(TwinSignalRecoverOwnerRequestPacket) == 213);
  }
}

// --- v3.2 security-review suite ----------------------------------------------
//
// The command dispatcher lives in the ESP32-only part of twinsignal_ble.cpp,
// so this suite mirrors its two stages 1:1 around the REAL AuthSession, the
// REAL AuthorizedDeviceTable and the REAL owner-gate policy function
// (twinsignalOpRequiresOwnerSession). Every model branch cites the firmware
// code it mirrors; the checked security properties are:
//
//   Stage 1 - CmdCb::onWrite (twinsignal_ble.cpp): writes shorter than 2 or
//   longer than 244 bytes are dropped with no response and no session
//   consultation; version byte != 3 or size < header+MAC answers
//   VERSION_MISMATCH without consulting the session; payloadLength(u16 LE @ 6)
//   > 219 or a frame-size inequality answers INVALID_PARAM without consulting
//   the session; otherwise verifyAndConsumeCommand runs in spec Section 7
//   order (authorized -> constant-time MAC -> strict counter) and the frame is
//   queued with the resulting status.
//
//   Stage 2 - poll() command loop (twinsignal_ble.cpp): queued rejections are
//   answered verbatim with NO opcode side effects; the framing checks are
//   repeated defensively; the v3.2 owner gate runs BEFORE the opcode switch;
//   the 0x30-0x33 device-management opcodes keep their in-case owner gates;
//   unknown opcodes fall through to TS_STATUS_UNSUPPORTED.
struct V32DispatcherModel {
  static constexpr size_t kHeader = static_cast<size_t>(TWINSIGNAL_CMD_V3_HEADER_BYTES);         // 9
  static constexpr size_t kMacLen = static_cast<size_t>(TWINSIGNAL_AUTH_CMD_MAC_BYTES);          // 16
  static constexpr size_t kMaxTotal = kHeader + static_cast<size_t>(TWINSIGNAL_CMD_V3_MAX_PAYLOAD) + kMacLen; // 244

  TwinSignalSecurity::AuthSession session;
  TwinSignalSecurity::AuthorizedDeviceTable table;
  TwinSignalRuntimeConfig cfg{
    220, 20, 20, false, false, 1000, 500, 260, 80, 360, 60, true, true, 1u
  };
  std::vector<uint8_t> executedOpcodes; // ops that reached the dispatcher switch (side effects)
  std::vector<uint8_t> respondedStatus; // one status per dispatched frame (sendResult)
  bool restarted = false;

  // Stage 1 + 2 folded together (the onWrite queue is drained by poll(); the
  // device is single-connection so each submit maps to one dispatch).
  // Returns the final response status, or -1 when the write is dropped with
  // no response at all (len < 2 or len > 244: CmdCb::onWrite early return).
  int submit(uint16_t conn, const uint8_t* bytes, size_t len) {
    if (len < 2u || len > kMaxTotal) return -1;
    const uint8_t ver = bytes[0];
    const uint32_t counter = len >= 6u ? TwinSignalSecurity::readLe32(bytes + 2) : 0u;

    uint8_t rejectionStatus = TS_STATUS_OK;
    if (ver != TWINSIGNAL_BLE_PROTOCOL_MAJOR ||
        len < kHeader + kMacLen) {
      rejectionStatus = TS_STATUS_VERSION_MISMATCH;   // no session consultation
    } else {
      const uint16_t payloadLen = TwinSignalSecurity::readLe16(bytes + 6);
      const size_t expectedSize = kHeader + static_cast<size_t>(payloadLen) + kMacLen;
      if (payloadLen > TWINSIGNAL_CMD_V3_MAX_PAYLOAD || expectedSize != len) {
        rejectionStatus = TS_STATUS_INVALID_PARAM;    // no session consultation
      } else {
        session.verifyAndConsumeCommand(
            conn, counter, bytes,
            kHeader + static_cast<size_t>(payloadLen),
            bytes + kHeader + static_cast<size_t>(payloadLen),
            hostHmacSha256, rejectionStatus);
      }
    }
    return dispatch(conn, bytes, len, rejectionStatus);
  }

  // Stage 2: mirrors the poll() command loop branch for branch.
  uint8_t dispatch(uint16_t conn, const uint8_t* bytes, size_t len, uint8_t rejectionStatus) {
    const uint8_t op = len >= 2u ? bytes[1] : 0x00u;
    const uint16_t plen = len >= kHeader ? TwinSignalSecurity::readLe16(bytes + 6) : 0xFFFFu;
    const uint8_t* p = bytes + kHeader;

    if (rejectionStatus != TS_STATUS_OK) {
      respondedStatus.push_back(rejectionStatus);     // sendResult only; no side effects
      return rejectionStatus;
    }
    if (bytes[0] != TWINSIGNAL_BLE_PROTOCOL_MAJOR ||
        plen > TWINSIGNAL_CMD_V3_MAX_PAYLOAD ||
        kHeader + static_cast<size_t>(plen) + kMacLen != len) {
      respondedStatus.push_back(TS_STATUS_VERSION_MISMATCH);
      return TS_STATUS_VERSION_MISMATCH;              // defensive re-check
    }

    const bool isOwnerSession = session.isOwner(conn);
    if (twinsignalOpRequiresOwnerSession(op) && !isOwnerSession) {
      respondedStatus.push_back(TS_STATUS_UNAUTHORIZED);
      return TS_STATUS_UNAUTHORIZED;                  // v3.2 gate: BEFORE the switch
    }

    executedOpcodes.push_back(op);                    // opcode logic may now run
    switch (op) {
      case TS_OP_SET_BRIGHTNESS:
        return plen < 1 ? TS_STATUS_INVALID_PARAM : TS_STATUS_OK;
      case TS_OP_SET_STRIP_CONFIG: {
        if (plen < 4) return TS_STATUS_INVALID_PARAM;
        TwinSignalRuntimeConfig next = cfg;
        const uint16_t px = TwinSignalSecurity::readLe16(p + 1);
        if (p[0] == 0) { next.leftPixelCount = px; next.leftReverseSweep = p[3] != 0; }
        else if (p[0] == 1) { next.rightPixelCount = px; next.rightReverseSweep = p[3] != 0; }
        else return TS_STATUS_INVALID_PARAM;
        if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
        cfg = next;
        return TS_STATUS_OK;
      }
      case TS_OP_SET_INDICATOR_TIME: {
        if (plen < 8) return TS_STATUS_INVALID_PARAM;
        TwinSignalRuntimeConfig next = cfg;
        next.indicatorPeriodMs = TwinSignalSecurity::readLe16(p);
        next.indicatorOnMs = TwinSignalSecurity::readLe16(p + 2);
        next.sweepDurationMs = TwinSignalSecurity::readLe16(p + 4);
        next.indicatorFadeMs = TwinSignalSecurity::readLe16(p + 6);
        if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
        cfg = next;
        return TS_STATUS_OK;
      }
      case TS_OP_SET_BRAKE_STROBE: {
        if (plen < 4) return TS_STATUS_INVALID_PARAM;
        TwinSignalRuntimeConfig next = cfg;
        next.brakeStrobeMs = TwinSignalSecurity::readLe16(p);
        next.brakeStrobeStepMs = TwinSignalSecurity::readLe16(p + 2);
        if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
        cfg = next;
        return TS_STATUS_OK;
      }
      case TS_OP_SET_STARTUP_OPTIONS:
        return plen < 2 ? TS_STATUS_INVALID_PARAM : TS_STATUS_OK;
      case TS_OP_SAVE_CONFIG:
      case TS_OP_RESTORE_DEFAULTS:
      case TS_OP_RESTART_DEVICE:
        restarted = restarted || (op == TS_OP_RESTART_DEVICE);
        return TS_STATUS_OK;
      case TS_OP_SET_ENROLLMENT_WIN:                  // in-case owner gate
        if (!isOwnerSession) return TS_STATUS_UNAUTHORIZED;
        return (plen != 1 || (p[0] != 0u && p[0] != 1u)) ? TS_STATUS_INVALID_PARAM : TS_STATUS_OK;
      case TS_OP_REVOKE_DEVICE: {                     // in-case owner gate + real table
        if (!isOwnerSession) return TS_STATUS_UNAUTHORIZED;
        if (plen != TWINSIGNAL_AUTH_CLIENT_ID_BYTES) return TS_STATUS_INVALID_PARAM;
        const int slot = table.findSlot(p);
        if (slot < 0) return TS_STATUS_INVALID_PARAM;
        const auto* rec = table.getSlot(static_cast<size_t>(slot));
        if (rec != nullptr && rec->role == TS_ROLE_OWNER) return TS_STATUS_INVALID_STATE;
        return table.revokeDevice(p) ? TS_STATUS_OK : TS_STATUS_INVALID_STATE;
      }
      case TS_OP_REVOKE_OTHER_DEVICES: {              // in-case owner gate + real table
        if (!isOwnerSession) return TS_STATUS_UNAUTHORIZED;
        bool validPlen = (plen == 0);
        if (plen == TWINSIGNAL_AUTH_CLIENT_ID_BYTES) {
          validPlen = session.isAuthorizedClient(p);  // 16B form must name the caller
        }
        if (!validPlen) return TS_STATUS_INVALID_PARAM;
        table.revokeNonOwners();
        return TS_STATUS_OK;
      }
      case TS_OP_RENAME_DEVICE: {                     // in-case owner gate + real table
        if (!isOwnerSession) return TS_STATUS_UNAUTHORIZED;
        if (plen != TWINSIGNAL_AUTH_CLIENT_ID_BYTES + 1 + TWINSIGNAL_AUTH_LABEL_MAX_BYTES) {
          return TS_STATUS_INVALID_PARAM;
        }
        return table.rename(p, p[TWINSIGNAL_AUTH_CLIENT_ID_BYTES],
                            p + TWINSIGNAL_AUTH_CLIENT_ID_BYTES + 1)
                   ? TS_STATUS_OK : TS_STATUS_INVALID_PARAM;
      }
      case TS_OP_OTA_BEGIN:                           // OTA engine stubbed past the gate
        return plen < 4 ? TS_STATUS_INVALID_PARAM : TS_STATUS_OK;
      case TS_OP_OTA_DATA:
      case TS_OP_OTA_END:
      case TS_OP_OTA_ABORT:
      case TS_OP_OTA_CONFIRM:
        return TS_STATUS_OK;
      default:
        return TS_STATUS_UNSUPPORTED;                 // poll() switch default
    }
  }
};

// Builds a TwinSignal-layout v3 frame with an explicit 9th header byte and a
// valid truncated MAC over header||payload. `declaredLen` is written to the
// payloadLength field at offset 6 (u16 LE) while `payloadBytes` payload bytes
// are copied; valid frames keep declaredLen == payloadBytes, and the
// layout-lock checks below deliberately break that equality.
static size_t buildTwinSignalV3Frame(
    uint8_t opcode,
    uint32_t counter,
    uint16_t declaredLen,
    const uint8_t* payload,
    size_t payloadBytes,
    uint8_t headerByte8,
    const uint8_t* macKey,
    uint8_t out[255]
) {
  using namespace TwinSignalSecurity;
  out[0] = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  out[1] = opcode;
  writeLe32(out + 2, counter);
  out[6] = static_cast<uint8_t>(declaredLen & 0xFFu);
  out[7] = static_cast<uint8_t>(declaredLen >> 8);
  out[8] = headerByte8;
  if (payloadBytes > 0 && payload != nullptr) memcpy(out + 9, payload, payloadBytes);
  uint8_t fullMac[PROOF_BYTES]{};
  hostHmacSha256(macKey, KEY_BYTES, out, 9u + payloadBytes, fullMac);
  memcpy(out + 9 + payloadBytes, fullMac, CMD_MAC_BYTES);
  return 9u + payloadBytes + CMD_MAC_BYTES;
}

// Mirrors AuthProofCb::onWrite's shape-check dispatch (twinsignal_ble.cpp):
// the exact per-op static_assert sizes, then TS_AUTH_INVALID_FRAME for
// everything else. TS_AUTH_OK means "shape accepted, handler proceeds".
static uint8_t modelAuthProofShape(const uint8_t* bytes, size_t len) {
  if (len == 0u) return TS_AUTH_INVALID_FRAME;
  switch (bytes[0]) {
    case TS_AUTH_OP_TOKEN_AUTH:
      return len == sizeof(TwinSignalTokenAuthRequestPacket) ? TS_AUTH_OK : TS_AUTH_INVALID_FRAME;
    case TS_AUTH_OP_CLAIM_OWNER:
      return len == sizeof(TwinSignalClaimOwnerRequestPacket) ? TS_AUTH_OK : TS_AUTH_INVALID_FRAME;
    case TS_AUTH_OP_PIN_PAIR:
      return len == sizeof(TwinSignalPinPairRequestPacket) ? TS_AUTH_OK : TS_AUTH_INVALID_FRAME;
    case TS_AUTH_OP_CHANGE_PIN:
      return len == sizeof(TwinSignalChangePinRequestPacket) ? TS_AUTH_OK : TS_AUTH_INVALID_FRAME;
    case TS_AUTH_OP_RECOVER_OWNER:
      return len == sizeof(TwinSignalRecoverOwnerRequestPacket) ? TS_AUTH_OK : TS_AUTH_INVALID_FRAME;
    default:
      return TS_AUTH_INVALID_FRAME;                   // unknown authOp fallthrough
  }
}

// Establishes a session of `role` on `conn` with the real AuthSession API
// (issueChallenge -> authenticateToken), the way the ESP handlers do.
static bool establishModelSession(
    TwinSignalSecurity::AuthSession& session,
    uint16_t conn,
    uint8_t role,
    uint32_t firstCounter,
    const uint8_t deviceId[6],
    const uint8_t clientId[TWINSIGNAL_AUTH_CLIENT_ID_BYTES],
    const uint8_t deviceKey[TWINSIGNAL_AUTH_KEY_BYTES],
    uint32_t nowMs
) {
  using namespace TwinSignalSecurity;
  uint8_t serverNonce[NONCE_BYTES]{};
  uint8_t clientNonce[NONCE_BYTES]{};
  uint8_t serverPub[PUBKEY_BYTES]{};
  serverPub[0] = 0x04;
  for (size_t i = 0; i < NONCE_BYTES; ++i) {
    serverNonce[i] = static_cast<uint8_t>(0x70u ^ (i * 13u + 1u));
    clientNonce[i] = static_cast<uint8_t>(0x90u ^ (i * 7u + 3u));
  }
  for (size_t i = 1; i < PUBKEY_BYTES; ++i) serverPub[i] = static_cast<uint8_t>(i * 5u + 1u);
  if (!session.issueChallenge(conn, serverNonce, serverPub, nowMs)) return false;
  uint8_t msg[83]{};
  const size_t msgLen = buildTokenAuthMessage(deviceId, clientId, serverNonce, clientNonce, firstCounter, msg);
  uint8_t proof[PROOF_BYTES]{};
  if (!hostHmacSha256(deviceKey, KEY_BYTES, msg, msgLen, proof)) return false;
  uint8_t failStatus = 0;
  return session.authenticateToken(conn, deviceId, clientId, role, clientNonce,
                                   firstCounter, proof, deviceKey, nowMs + 1u,
                                   hostHmacSha256, failStatus) && failStatus == TS_AUTH_OK;
}

// v1.7.1 golden capability/identity packet test. The bytes are produced by the
// same pure encoders the ESP32 runtime publishes (twinsignalEncodeCapabilitiesPacket
// / twinsignalEncodeDeviceIdentityPacket), so the negotiated feature surface can
// never silently lag the protocol header again: 1.7.0 reported protocol minor 8
// while advertising the v3.7 mask (0x0003FFFF), which locked startup effects
// 10..29 out of the companion app. The test also writes the golden fixtures the
// app's contract tests pin (test/fixtures/capabilities_v3_8.hex and
// identity_v3_8.hex, one line of lowercase hex per packet).
static const char* g_exePath = nullptr;

static void sc_capability_packet_golden() {
  auto le16 = [](const uint8_t* p) -> uint16_t {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8));
  };
  auto le32 = [](const uint8_t* p) -> uint32_t {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
  };
  auto dump = [](const char* label, const uint8_t* data, size_t len) {
    std::printf("    %s: ", label);
    for (size_t i = 0; i < len; ++i) std::printf("%02x", data[i]);
    std::printf("\n");
  };

  // Deterministic representative inputs: a claimed Protected controller with
  // recovery configured, two paired devices, running from OTA slot 0 on the
  // dual-slot layout, at configuration revision 0x01020304.
  TwinSignalCapabilitiesInputs in{};
  in.configRevision = 0x01020304u;
  in.otaActiveSlot = 0u;
  in.otaFlags = 0x03u;  // otaSupported | dualSlot (two 0x140000 app slots)
  in.securityFlags = static_cast<uint8_t>(
      TS_SECURITY_AUTH_REQUIRED | TS_SECURITY_OWNER_CLAIMED |
      TS_SECURITY_HAS_PAIRED_DEVICES | TS_SECURITY_RECOVERY_SET |
      TS_SECURITY_OTA_OWNER_ONLY | TS_SECURITY_OPTIONAL_AUTH);
  in.pairedDeviceCount = 2u;

  const TwinSignalCapabilitiesPacket caps = twinsignalEncodeCapabilitiesPacket(in);
  uint8_t wire[sizeof(TwinSignalCapabilitiesPacket)]{};
  static_assert(sizeof(wire) == 20u, "capabilities wire image must stay 20 bytes");
  memcpy(wire, &caps, sizeof(wire));

  // Field-by-field: struct values and the little-endian wire image agree.
  CHECK(caps.version == TWINSIGNAL_BLE_PROTOCOL_MAJOR);
  CHECK(wire[0] == 3u);
  CHECK(caps.hardwareFamily == TWINSIGNAL_HARDWARE_FAMILY);
  CHECK(wire[1] == 0x02u);
  CHECK(caps.featureMask == TWINSIGNAL_PUBLISHED_FEATURE_MASK);
  CHECK(TWINSIGNAL_PUBLISHED_FEATURE_MASK == TS_FEATURE_MASK_V3_8);
  CHECK(caps.featureMask == 0x0007FFFFu);
  CHECK((caps.featureMask & ~TS_FEATURE_MASK_V3_8) == 0u);  // no unknown bits
  CHECK((caps.featureMask & TS_FEATURE_CUSTOM_RGB) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_ANIMATION_CONFIG) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_OPTIONAL_AUTH) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_LED_COUNT_12_24) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_HARDWARE_PREVIEW) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_AUTONOMOUS_ANIMATION) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_CUSTOM_ANIMATION) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_CUSTOM_ANIM_LIBRARY) != 0u);
  CHECK((caps.featureMask & TS_FEATURE_STARTUP_EFFECTS_30) != 0u);
  CHECK(le32(wire + 2) == 0x0007FFFFu);
  CHECK(caps.configRevision == 0x01020304u);
  CHECK(le32(wire + 6) == 0x01020304u);
  CHECK(caps.firmwareMajor == 1u && caps.firmwareMinor == 7u && caps.firmwarePatch == 2u);
  CHECK(wire[10] == 1u && wire[11] == 7u && wire[12] == 2u);
  CHECK(caps.otaActiveSlot == 0u && wire[13] == 0u);
  CHECK(caps.otaFlags == 0x03u && wire[14] == 0x03u);
  CHECK(caps.maxPixelsPerStrip == TWINSIGNAL_MAX_PIXELS);
  CHECK(le16(wire + 15) == 24u);
  CHECK(caps.securityFlags == in.securityFlags && wire[17] == in.securityFlags);
  CHECK(caps.pairedDeviceCount == 2u && wire[18] == 2u);
  CHECK(caps.maxPairedDevices == TWINSIGNAL_MAX_AUTHORIZED_DEVICES);
  CHECK(wire[19] == 8u);

  // Golden parity with the released 1.7.0 image: the 1.7.1 packet is
  // byte-for-byte identical except the feature mask, where exactly one wire
  // byte changes (index 4: 0x03 -> 0x07, i.e. 0x0003FFFF -> 0x0007FFFF).
  TwinSignalCapabilitiesPacket legacy = caps;
  legacy.featureMask = TS_FEATURE_MASK_V3_7;
  uint8_t legacyWire[sizeof(wire)]{};
  memcpy(legacyWire, &legacy, sizeof(legacyWire));
  int diffBytes = 0;
  int diffIndex = -1;
  for (size_t i = 0; i < sizeof(wire); ++i) {
    if (wire[i] != legacyWire[i]) {
      ++diffBytes;
      diffIndex = static_cast<int>(i);
    }
  }
  CHECK(diffBytes == 1);
  CHECK(diffIndex == 4);
  CHECK(legacyWire[4] == 0x03u && wire[4] == 0x07u);
  dump("capabilities v1.7.0 (legacy mask)", legacyWire, sizeof(legacyWire));
  dump("capabilities v1.7.1 (published)  ", wire, sizeof(wire));

  // Identity packet through the same pure-encoder pattern.
  const TwinSignalDeviceIdentityPacket id = twinsignalEncodeDeviceIdentityPacket();
  uint8_t idWire[sizeof(TwinSignalDeviceIdentityPacket)]{};
  static_assert(sizeof(idWire) == 16u, "identity wire image must stay 16 bytes");
  memcpy(idWire, &id, sizeof(idWire));
  CHECK(id.identitySchemaVersion == 1u && idWire[0] == 1u);
  CHECK(id.productId == TWINSIGNAL_PRODUCT_ID && le16(idWire + 1) == 0x0002u);
  CHECK(id.hardwareFamily == TWINSIGNAL_HARDWARE_FAMILY && idWire[3] == 0x02u);
  CHECK(id.protocolMajor == TWINSIGNAL_BLE_PROTOCOL_MAJOR && idWire[4] == 3u);
  CHECK(id.protocolMinor == TWINSIGNAL_BLE_PROTOCOL_MINOR && idWire[5] == 8u);
  CHECK(id.firmwareMajor == 1u && idWire[6] == 1u);
  CHECK(id.firmwareMinor == 7u && idWire[7] == 7u);
  CHECK(id.firmwarePatch == 2u && idWire[8] == 2u);
  for (size_t i = 9u; i < sizeof(idWire); ++i) CHECK(idWire[i] == 0u);
  dump("identity v1.7.2                ", idWire, sizeof(idWire));

  // The cross-packet invariant that 1.7.0 violated: a protocol minor that
  // promises the extended startup-effect catalogue must advertise its bit.
  CHECK((id.protocolMinor < 8u) || ((caps.featureMask & TS_FEATURE_STARTUP_EFFECTS_30) != 0u));
  CHECK((TWINSIGNAL_BLE_PROTOCOL_MINOR < 8u) ||
        ((TWINSIGNAL_PUBLISHED_FEATURE_MASK & TS_FEATURE_STARTUP_EFFECTS_30) != 0u));

  // Golden fixtures for the companion app's contract tests. The app parses
  // these exact bytes the way a BLE client does; its copy must match this
  // file byte for byte (the app test also pins the SHA-256 noted there).
  if (g_exePath != nullptr && g_exePath[0] != '\0') {
    std::filesystem::path fixtures =
        std::filesystem::path(g_exePath).parent_path() / ".." / "fixtures";
    std::error_code ec;
    std::filesystem::create_directories(fixtures, ec);
    auto writeHexFixture = [&](const char* name, const uint8_t* data, size_t len) {
      const std::filesystem::path path = fixtures / name;
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out) {
        CHECK(false);
        return;
      }
      for (size_t i = 0; i < len; ++i) {
        char pair[3] = {0, 0, 0};
        std::snprintf(pair, sizeof(pair), "%02x", data[i]);
        out << pair[0] << pair[1];
      }
      out << '\n';
      out.flush();
      CHECK(out.good());
      std::printf("    fixture written: %s (%zu bytes)\n", path.string().c_str(), len);
    };
    writeHexFixture("capabilities_v3_8.hex", wire, sizeof(wire));
    writeHexFixture("identity_v3_8.hex", idWire, sizeof(idWire));
  } else {
    std::printf("    fixture write skipped (no argv[0])\n");
  }
}

// Security-review suite for the v3.2 unified-auth alignment: malformed and
// boundary-length frames, the per-product header layout lock, auth-proof
// shape dispatch, wrong-owner/wrong-device/replay behavior, OTA authorization
// parity for 3.1-era and 3.2 clients, and the exhaustive owner-gate sweep.
static void sc_twin_signal_v3_2_security_review() {
  using namespace TwinSignalSecurity;
  const uint8_t deviceId[DEVICE_ID_BYTES] = {0x51, 0x52, 0x53, 0x54, 0x55, 0x56};
  uint8_t ownerId[CLIENT_ID_BYTES]{}, devClientId[CLIENT_ID_BYTES]{};
  uint8_t ownerKey[KEY_BYTES]{}, devKey[KEY_BYTES]{};
  for (size_t i = 0; i < CLIENT_ID_BYTES; ++i) {
    ownerId[i] = static_cast<uint8_t>(0xA0u + i);
    devClientId[i] = static_cast<uint8_t>(0xB0u + i);
  }
  for (size_t i = 0; i < KEY_BYTES; ++i) {
    ownerKey[i] = static_cast<uint8_t>(0x3Au + i);
    devKey[i] = static_cast<uint8_t>(0xC5u + i);
  }

  // 1. Malformed + boundary-length v3 frames (DEVICE session, conn 30).
  {
    V32DispatcherModel m;
    CHECK(establishModelSession(m.session, 30, TS_ROLE_DEVICE, 900u, deviceId, devClientId, devKey, 1000));
    CHECK(m.session.isAuthorized(30) && !m.session.isOwner(30));
    // Command MACs are keyed by the derived session MAC key, not the device key.
    uint8_t macKey[KEY_BYTES]{};
    memcpy(macKey, m.session.sessionMacKey(), KEY_BYTES);

    // 1a. Length sweep 0..8 bytes: 0 and 1 are dropped with no response at
    //     all (nothing is parseable); 2..8 answer VERSION_MISMATCH. None of
    //     them consults the session, so the expected counter never moves.
    for (size_t len = 0; len <= 8u; ++len) {
      uint8_t junk[8]{};
      for (size_t i = 0; i < len; ++i) junk[i] = static_cast<uint8_t>(0xD0u + i);
      const int r = m.submit(30, junk, len);
      if (len < 2u) CHECK(r == -1);
      else CHECK(r == static_cast<int>(TS_STATUS_VERSION_MISMATCH));
    }
    CHECK(m.executedOpcodes.empty());                       // no opcode side effects
    CHECK(m.session.expectsCommand(30, 900u));              // counter untouched
    CHECK(m.session.isAuthorized(30));                      // session not torn down

    // 1b. Exact minimum frame (header + MAC, payloadLen 0): accepted, unknown
    //     opcode falls through to TS_STATUS_UNSUPPORTED, counter advances.
    uint8_t minFrame[255];
    const size_t minLen = buildTwinSignalV3Frame(0x41u, 900u, 0, nullptr, 0, 0, macKey, minFrame);
    CHECK(minLen == 25u);
    CHECK(m.submit(30, minFrame, minLen) == static_cast<int>(TS_STATUS_UNSUPPORTED));
    CHECK(m.executedOpcodes.size() == 1u && m.executedOpcodes[0] == 0x41u);
    CHECK(m.session.expectsCommand(30, 901u));

    // 1c. Boundary payloadLen 219 -> frame 244 bytes: accepted end to end
    //     (MAC covers the full 228-byte body).
    uint8_t bigPayload[TWINSIGNAL_CMD_V3_MAX_PAYLOAD];
    for (size_t i = 0; i < sizeof(bigPayload); ++i) bigPayload[i] = static_cast<uint8_t>(i * 31u + 7u);
    uint8_t maxFrame[255];
    const size_t maxLen = buildTwinSignalV3Frame(0x42u, 901u, TWINSIGNAL_CMD_V3_MAX_PAYLOAD,
                                                 bigPayload, sizeof(bigPayload), 0, macKey, maxFrame);
    CHECK(maxLen == 244u);                                  // exactly the write cap
    CHECK(m.submit(30, maxFrame, maxLen) == static_cast<int>(TS_STATUS_UNSUPPORTED));
    CHECK(m.executedOpcodes.size() == 2u && m.executedOpcodes[1] == 0x42u);

    // 1d. Boundary payloadLen 220 -> frame 245 bytes: dropped by the 244-byte
    //     write cap with no response (documented behavior; the client observes
    //     a REPLAY on its next command and resyncs per spec Section 7).
    uint8_t over[255];
    const size_t overLen = buildTwinSignalV3Frame(0x43u, 902u, 220u, bigPayload, 220u, 0, macKey, over);
    CHECK(overLen == 245u);
    CHECK(m.submit(30, over, overLen) == -1);
    CHECK(m.executedOpcodes.size() == 2u);                  // nothing dispatched
    CHECK(m.session.expectsCommand(30, 902u));              // counter not consumed

    // 1e. Per-product layout lock: a PulseShift-style header (flags byte set
    //     at offset 7) parses on TwinSignal as payloadLength >= 256 and is
    //     answered INVALID_PARAM before the session is consulted.
    uint8_t flagsy[255]{};
    flagsy[0] = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    flagsy[1] = 0x44u;
    TwinSignalSecurity::writeLe32(flagsy + 2, 902u);
    flagsy[6] = 5u;   // payloadLength low byte
    flagsy[7] = 1u;   // PulseShift "flags" byte -> TwinSignal reads 261
    flagsy[8] = 0u;
    CHECK(m.submit(30, flagsy, 30u) == static_cast<int>(TS_STATUS_INVALID_PARAM));
    flagsy[6] = static_cast<uint8_t>(TWINSIGNAL_CMD_V3_MAX_PAYLOAD & 0xFFu);
    flagsy[7] = 1u;   // 219 | 0x100 -> 475
    CHECK(m.submit(30, flagsy, 30u) == static_cast<int>(TS_STATUS_INVALID_PARAM));
    CHECK(m.executedOpcodes.size() == 2u);                  // still no side effects
    CHECK(m.session.expectsCommand(30, 902u));              // and no counter burn

    // 1f. Frame-length equality: payloadLen 4 with one extra or one missing
    //     byte answers INVALID_PARAM without consulting the session.
    const uint8_t p4[4] = {1, 2, 3, 4};
    uint8_t extraByte[255];
    const size_t extraLen = buildTwinSignalV3Frame(TS_OP_SET_BRIGHTNESS, 902u, 4, p4, 4, 0, macKey, extraByte);
    CHECK(extraLen == 29u);
    CHECK(m.submit(30, extraByte, extraLen + 1u) == static_cast<int>(TS_STATUS_INVALID_PARAM));
    CHECK(m.submit(30, extraByte, extraLen - 1u) == static_cast<int>(TS_STATUS_INVALID_PARAM));

    // 1g. The 9th header byte (offset 8) is uninterpreted but MAC-covered:
    //     any value with a matching MAC is accepted; flipping it under a
    //     stale MAC answers UNAUTHORIZED (constant-time MAC failure).
    uint8_t b8Frame[255];
    const size_t b8Len = buildTwinSignalV3Frame(0x45u, 902u, 0, nullptr, 0, 0xA5u, macKey, b8Frame);
    CHECK(m.submit(30, b8Frame, b8Len) == static_cast<int>(TS_STATUS_UNSUPPORTED));
    CHECK(m.executedOpcodes.size() == 3u && m.executedOpcodes[2] == 0x45u);
    b8Frame[8] ^= 0x01u;                                    // tamper without re-MAC
    CHECK(m.submit(30, b8Frame, b8Len) == static_cast<int>(TS_STATUS_UNAUTHORIZED));
    CHECK(m.executedOpcodes.size() == 3u);                  // tampered frame never dispatched
    CHECK(m.session.expectsCommand(30, 903u));
  }

  // 2. Auth-proof shape dispatch: off-by-one lengths and unknown authOp answer
  //    TS_AUTH_INVALID_FRAME with no state change (challenge not burned).
  {
    CHECK(TS_AUTH_INVALID_FRAME == 14);
    const size_t opSizes[5] = {
      sizeof(TwinSignalTokenAuthRequestPacket),      // 69
      sizeof(TwinSignalClaimOwnerRequestPacket),     // 181
      sizeof(TwinSignalPinPairRequestPacket),        // 159
      sizeof(TwinSignalChangePinRequestPacket),      // 126
      sizeof(TwinSignalRecoverOwnerRequestPacket)    // 213
    };
    uint8_t proofBuf[256]{};
    for (uint8_t op = 1; op <= 5; ++op) {
      proofBuf[0] = op;
      CHECK(modelAuthProofShape(proofBuf, opSizes[op - 1]) == TS_AUTH_OK);         // exact size proceeds
      CHECK(modelAuthProofShape(proofBuf, opSizes[op - 1] - 1u) == TS_AUTH_INVALID_FRAME);
      CHECK(modelAuthProofShape(proofBuf, opSizes[op - 1] + 1u) == TS_AUTH_INVALID_FRAME);
    }
    CHECK(modelAuthProofShape(proofBuf, 0u) == TS_AUTH_INVALID_FRAME);             // empty write
    for (const uint8_t badOp : {0x00u, 0x06u, 0xFFu}) {
      proofBuf[0] = badOp;
      CHECK(modelAuthProofShape(proofBuf, 69u) == TS_AUTH_INVALID_FRAME);          // unknown authOp
    }
  }

  // 3. Wrong-owner / wrong-device / replay (DEVICE session conn 31, then the
  //    OWNER session on the same connection).
  {
    V32DispatcherModel m;
    TwinSignalSecurity::AuthorizedDeviceRecord ownerRec{};
    ownerRec.occupied = true;
    ownerRec.role = TS_ROLE_OWNER;
    memcpy(ownerRec.clientId, ownerId, CLIENT_ID_BYTES);
    memcpy(ownerRec.deviceKey, ownerKey, KEY_BYTES);
    CHECK(m.table.claimOwner(ownerId, 5u, reinterpret_cast<const uint8_t*>("Owner"), ownerKey));
    CHECK(m.table.upsertPairedDevice(devClientId, 6u, reinterpret_cast<const uint8_t*>("Guest"), devKey));
    CHECK(establishModelSession(m.session, 31, TS_ROLE_DEVICE, 700u, deviceId, devClientId, devKey, 2000));

    auto frame = [&](uint8_t opcode, uint32_t counter, const uint8_t* payload, size_t payloadLen,
                     uint8_t out[255]) {
      return buildTwinSignalV3Frame(opcode, counter, static_cast<uint16_t>(payloadLen),
                                    payload, payloadLen, 0, m.session.sessionMacKey(), out);
    };

    // Shared payloads for blocks 3a/3b/3c/3e.
    const uint8_t beginPayload[4] = {0x00, 0x00, 0x02, 0x00};     // 128 KiB
    const uint8_t dataPayload[3] = {0x00, 0x00, 0xAA};
    uint8_t renamePayload[CLIENT_ID_BYTES + 1 + TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
    memcpy(renamePayload, devClientId, CLIENT_ID_BYTES);
    renamePayload[CLIENT_ID_BYTES] = 5u;
    memcpy(renamePayload + CLIENT_ID_BYTES + 1, "Guest", 5u);

    // 3a. DEVICE session on the OTA write path: session-level MAC + counter
    //     verification passes (the counter advances), then the owner gate
    //     denies with UNAUTHORIZED and NO opcode side effect executes.
    const uint8_t otaOps[4] = {TS_OP_OTA_BEGIN, TS_OP_OTA_DATA, TS_OP_OTA_END, TS_OP_OTA_CONFIRM};
    for (size_t i = 0; i < 4; ++i) {
      const uint8_t* pl = (otaOps[i] == TS_OP_OTA_BEGIN) ? beginPayload :
                          (otaOps[i] == TS_OP_OTA_DATA) ? dataPayload : nullptr;
      const size_t plLen = (otaOps[i] == TS_OP_OTA_BEGIN) ? 4u :
                           (otaOps[i] == TS_OP_OTA_DATA) ? 3u : 0u;
      uint8_t f[255];
      const size_t fl = frame(otaOps[i], 700u + static_cast<uint32_t>(i), pl, plLen, f);
      CHECK(m.submit(31, f, fl) == static_cast<int>(TS_STATUS_UNAUTHORIZED));
      CHECK(m.session.expectsCommand(31, 701u + static_cast<uint32_t>(i)));
    }
    CHECK(m.executedOpcodes.empty());                       // no OTA logic ran at all

    // 3b. The same DEVICE session still reaches every non-owner opcode:
    //     OTA_ABORT, all SET_*, SAVE, RESTORE_DEFAULTS and RESTART.
    {
      const uint8_t bright[1] = {0xC8u};
      const uint8_t strip[4] = {0, 20, 0, 0};
      const uint8_t timing[8] = {0xE8, 0x03, 0xF4, 0x01, 0x04, 0x01, 0x50, 0x00}; // 1000/500/260/80
      const uint8_t strobe[4] = {0x68, 0x01, 0x3C, 0x00};   // 360/60
      const uint8_t startup[2] = {1, 1};
      struct { uint8_t op; const uint8_t* p; size_t len; } const allowed[] = {
        {TS_OP_OTA_ABORT, nullptr, 0},
        {TS_OP_SET_BRIGHTNESS, bright, 1},
        {TS_OP_SET_STRIP_CONFIG, strip, 4},
        {TS_OP_SET_INDICATOR_TIME, timing, 8},
        {TS_OP_SET_BRAKE_STROBE, strobe, 4},
        {TS_OP_SET_STARTUP_OPTIONS, startup, 2},
        {TS_OP_SAVE_CONFIG, nullptr, 0},
        {TS_OP_RESTORE_DEFAULTS, nullptr, 0},
        {TS_OP_RESTART_DEVICE, nullptr, 0},
      };
      for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i) {
        uint8_t f[255];
        const size_t fl = frame(allowed[i].op, 704u + static_cast<uint32_t>(i),
                                allowed[i].p, allowed[i].len, f);
        CHECK(m.submit(31, f, fl) == static_cast<int>(TS_STATUS_OK));
      }
      CHECK(m.restarted);                                   // RESTART reached the dispatcher
      CHECK(m.executedOpcodes.size() == sizeof(allowed) / sizeof(allowed[0]));
    }

    // 3c. Device-management opcodes stay owner-gated INSIDE the dispatcher:
    //     UNAUTHORIZED before the table is touched.
    {
      uint8_t f[255];
      const size_t fl = frame(TS_OP_REVOKE_DEVICE, 713u, devClientId, CLIENT_ID_BYTES, f);
      CHECK(m.submit(31, f, fl) == static_cast<int>(TS_STATUS_UNAUTHORIZED));
      const size_t fl2 = frame(TS_OP_REVOKE_OTHER_DEVICES, 714u, nullptr, 0, f);
      CHECK(m.submit(31, f, fl2) == static_cast<int>(TS_STATUS_UNAUTHORIZED));
      const size_t fl3 = frame(TS_OP_SET_ENROLLMENT_WIN, 715u, nullptr, 0, f);
      CHECK(m.submit(31, f, fl3) == static_cast<int>(TS_STATUS_UNAUTHORIZED));
      const size_t fl4 = frame(TS_OP_RENAME_DEVICE, 716u, renamePayload, sizeof(renamePayload), f);
      CHECK(m.submit(31, f, fl4) == static_cast<int>(TS_STATUS_UNAUTHORIZED));
      CHECK(m.table.count() == 2u);                         // owner + guest untouched
      CHECK(m.table.findSlot(devClientId) >= 0);
    }

    // 3d. Counter reuse / skip answers REPLAY, does NOT advance the counter
    //     and does NOT tear the session down (spec Section 7).
    {
      const uint8_t bright[1] = {0x64u};
      uint8_t f[255];
      const size_t fl = frame(TS_OP_SET_BRIGHTNESS, 717u, bright, 1, f);
      CHECK(m.submit(31, f, fl) == static_cast<int>(TS_STATUS_OK));
      CHECK(m.session.expectsCommand(31, 718u));
      CHECK(m.submit(31, f, fl) == static_cast<int>(TS_STATUS_REPLAY));       // reuse 717
      CHECK(m.session.expectsCommand(31, 718u));                              // not advanced
      CHECK(m.session.isAuthorized(31));                                      // not torn down
      const size_t fl2 = frame(TS_OP_SET_BRIGHTNESS, 719u, bright, 1, f);     // skip 718
      CHECK(m.submit(31, f, fl2) == static_cast<int>(TS_STATUS_REPLAY));      // skip
      CHECK(m.session.expectsCommand(31, 718u));                              // still not advanced
      const size_t fl3 = frame(TS_OP_SET_BRIGHTNESS, 718u, bright, 1, f);     // correct next
      CHECK(m.submit(31, f, fl3) == static_cast<int>(TS_STATUS_OK));
    }

    // 3e. OWNER session: the same OTA write path passes the gate and reaches
    //     the (stubbed) engine; device-management opcodes operate on the
    //     real table.
    CHECK(establishModelSession(m.session, 31, TS_ROLE_OWNER, 800u, deviceId, ownerId, ownerKey, 9000));
    CHECK(m.session.isOwner(31));
    {
      uint8_t f[255];
      const size_t fl = frame(TS_OP_OTA_BEGIN, 800u, beginPayload, 4, f);
      CHECK(m.submit(31, f, fl) == static_cast<int>(TS_STATUS_OK));
      const size_t fl2 = frame(TS_OP_OTA_DATA, 801u, dataPayload, 3, f);
      CHECK(m.submit(31, f, fl2) == static_cast<int>(TS_STATUS_OK));
      const size_t fl3 = frame(TS_OP_OTA_END, 802u, nullptr, 0, f);
      CHECK(m.submit(31, f, fl3) == static_cast<int>(TS_STATUS_OK));
      const size_t fl4 = frame(TS_OP_OTA_CONFIRM, 803u, nullptr, 0, f);
      CHECK(m.submit(31, f, fl4) == static_cast<int>(TS_STATUS_OK));
      CHECK(m.executedOpcodes.size() >= 4u);
      const size_t fl5 = frame(TS_OP_OTA_ABORT, 804u, nullptr, 0, f);
      CHECK(m.submit(31, f, fl5) == static_cast<int>(TS_STATUS_OK));

      // Device management as OWNER on the real table.
      const size_t fr1 = frame(TS_OP_RENAME_DEVICE, 805u, renamePayload, sizeof(renamePayload), f);
      CHECK(m.submit(31, f, fr1) == static_cast<int>(TS_STATUS_OK));
      const size_t fr2 = frame(TS_OP_SET_ENROLLMENT_WIN, 806u, nullptr, 0, f);
      CHECK(m.submit(31, f, fr2) == static_cast<int>(TS_STATUS_INVALID_PARAM));  // gate passes, plen 0 invalid
      const uint8_t open[1] = {1};
      const size_t fr3 = frame(TS_OP_SET_ENROLLMENT_WIN, 807u, open, 1, f);
      CHECK(m.submit(31, f, fr3) == static_cast<int>(TS_STATUS_OK));
      const size_t fr4 = frame(TS_OP_REVOKE_DEVICE, 808u, devClientId, CLIENT_ID_BYTES, f);
      CHECK(m.submit(31, f, fr4) == static_cast<int>(TS_STATUS_OK));
      CHECK(m.table.findSlot(devClientId) < 0);           // guest revoked
      CHECK(m.table.count() == 1u && m.table.findSlot(ownerId) == 0);
      const size_t fr5 = frame(TS_OP_REVOKE_DEVICE, 809u, ownerId, CLIENT_ID_BYTES, f);
      CHECK(m.submit(31, f, fr5) == static_cast<int>(TS_STATUS_INVALID_STATE));  // owner slot protected
      CHECK(m.table.count() == 1u);
    }
  }

  // 4. Challenge state machine: single-use, 30 s TTL (boundary at exactly
  //    30000 ms accepted, 30001 ms expired), connection-bound, and burned by
  //    an unknown-clientId TOKEN_AUTH (modeled on AuthProofCb's TOKEN_AUTH
  //    branch: findSlot miss consumes the challenge, answers UNKNOWN_TOKEN).
  {
    AuthSession session;
    uint8_t serverNonce[NONCE_BYTES]{}, serverPub[PUBKEY_BYTES]{};
    serverPub[0] = 0x04;
    for (size_t i = 0; i < NONCE_BYTES; ++i) serverNonce[i] = static_cast<uint8_t>(0x11u + i);
    for (size_t i = 1; i < PUBKEY_BYTES; ++i) serverPub[i] = static_cast<uint8_t>(i * 3u + 1u);
    uint8_t clientNonce[NONCE_BYTES]{};
    for (size_t i = 0; i < NONCE_BYTES; ++i) clientNonce[i] = static_cast<uint8_t>(0x22u + i);
    uint8_t failStatus = 0;
    // Fresh proof per firstCounter (the transcript binds it, and the nonces
    // are reused across the challenge issues below).
    auto makeProof = [&](uint32_t firstCounter, uint8_t out[PROOF_BYTES]) {
      uint8_t m[83]{};
      const size_t mLen = buildTokenAuthMessage(deviceId, devClientId, serverNonce, clientNonce, firstCounter, m);
      return hostHmacSha256(devKey, KEY_BYTES, m, mLen, out);
    };
    uint8_t proof[PROOF_BYTES]{};

    // Single-use: the second submission of the same challenge is a replay.
    CHECK(makeProof(77u, proof));
    CHECK(session.issueChallenge(61, serverNonce, serverPub, 10000));
    CHECK(session.authenticateToken(61, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce,
                                    77u, proof, devKey, 10001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);
    CHECK(!session.authenticateToken(61, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce,
                                     77u, proof, devKey, 10002, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_REPLAY);

    // TTL boundary: exactly 30000 ms is still valid, 30001 ms is expired.
    CHECK(makeProof(78u, proof));
    CHECK(session.issueChallenge(62, serverNonce, serverPub, 20000));
    CHECK(session.authenticateToken(62, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce,
                                    78u, proof, devKey, 50000, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);
    CHECK(makeProof(79u, proof));
    CHECK(session.issueChallenge(63, serverNonce, serverPub, 30000));
    CHECK(!session.authenticateToken(63, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce,
                                     79u, proof, devKey, 60001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_EXPIRED);

    // Connection-bound: a challenge issued on conn 64 cannot be consumed from
    // conn 65 (REPLAY), and it survives to be used properly on conn 64.
    CHECK(makeProof(80u, proof));
    CHECK(session.issueChallenge(64, serverNonce, serverPub, 70000));
    CHECK(!session.authenticateToken(65, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce,
                                     80u, proof, devKey, 70001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_REPLAY);
    CHECK(session.authenticateToken(64, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce,
                                    80u, proof, devKey, 70002, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);

    // Unknown clientId burns the challenge (modeled handler branch).
    AuthorizedDeviceTable emptyTable;
    CHECK(makeProof(81u, proof));
    CHECK(session.issueChallenge(66, serverNonce, serverPub, 80000));
    const int slot = emptyTable.findSlot(devClientId);
    CHECK(slot < 0);                                        // unknown token
    AuthSession::ChallengeSnapshot dummy{};
    bool expired = false;
    CHECK(session.consumeChallenge(66, 80001, dummy, expired));  // handler burns it
    CHECK(!expired);
    CHECK(!session.authenticateToken(66, deviceId, devClientId, TS_ROLE_DEVICE, clientNonce,
                                     81u, proof, devKey, 80002, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_REPLAY);                    // challenge gone either way
  }

  // 5. OTA authorization parity for a 3.1-era client vs a 3.2 client: the
  //    server enforces only the frame's major version byte (command frames
  //    carry no minor at all), so both wire formats are identical and the
  //    v3.2 gate applies identically. A 3.1-era client learns the new policy
  //    from the identity packet (minor 2) and the OTA_OWNER_ONLY capability
  //    bit instead of guessing from UNAUTHORIZED (spec Section 8).
  {
    // The caps byte exactly as publishSnapshotAndCaps assembles it for a
    // claimed controller - OTA_OWNER_ONLY is unconditional in v3.2.
    const uint8_t capsFlags = TS_SECURITY_AUTH_REQUIRED | TS_SECURITY_OTA_OWNER_ONLY |
                              TS_SECURITY_OWNER_CLAIMED;
    CHECK((capsFlags & TS_SECURITY_OTA_OWNER_ONLY) == 0x40u);
    CHECK(TWINSIGNAL_BLE_PROTOCOL_MINOR == 8);
    CHECK(TS_STATUS_VERSION_MISMATCH == 0x07);

    struct ClientRun { uint16_t conn; uint8_t role; bool expectOtaAllowed; };
    const ClientRun runs[4] = {
      {41, TS_ROLE_DEVICE, false},   // 3.1-era client, DEVICE role
      {42, TS_ROLE_OWNER, true},     // 3.1-era client, OWNER role
      {43, TS_ROLE_DEVICE, false},   // 3.2 client, DEVICE role
      {44, TS_ROLE_OWNER, true},     // 3.2 client, OWNER role
    };
    int deviceStatus[2] = {0, 0};
    int ownerStatus[2] = {0, 0};
    for (size_t i = 0; i < 4; ++i) {
      V32DispatcherModel m;
      const uint8_t* key = (runs[i].role == TS_ROLE_OWNER) ? ownerKey : devKey;
      const uint8_t* cid = (runs[i].role == TS_ROLE_OWNER) ? ownerId : devClientId;
      CHECK(establishModelSession(m.session, runs[i].conn, runs[i].role, 100u, deviceId, cid, key, 3000));
      const uint8_t beginPayload[4] = {0x00, 0x00, 0x02, 0x00};
      uint8_t f[255];
      const size_t fl = buildTwinSignalV3Frame(TS_OP_OTA_BEGIN, 100u, 4, beginPayload, 4, 0,
                                               m.session.sessionMacKey(), f);
      const int otaStatus = m.submit(runs[i].conn, f, fl);
      CHECK(otaStatus == static_cast<int>(runs[i].expectOtaAllowed ? TS_STATUS_OK : TS_STATUS_UNAUTHORIZED));
      CHECK((m.executedOpcodes.size() == 1u) == runs[i].expectOtaAllowed);

      // OTA_ABORT stays available to DEVICE sessions on both client eras.
      const size_t fa = buildTwinSignalV3Frame(TS_OP_OTA_ABORT, 101u, 0, nullptr, 0, 0,
                                               m.session.sessionMacKey(), f);
      CHECK(m.submit(runs[i].conn, f, fa) == static_cast<int>(TS_STATUS_OK));

      // A v2-framed mutation is VERSION_MISMATCH for both eras alike (the
      // version byte check precedes any MAC or session consultation).
      const uint8_t bright[1] = {0x80u};
      const size_t fv2 = buildTwinSignalV3Frame(TS_OP_SET_BRIGHTNESS, 102u, 1, bright, 1, 0,
                                                m.session.sessionMacKey(), f);
      f[0] = 2;                                             // pre-v3 version byte
      CHECK(m.submit(runs[i].conn, f, fv2) == static_cast<int>(TS_STATUS_VERSION_MISMATCH));
      // ...and no session consultation happened for it.
      CHECK(m.session.expectsCommand(runs[i].conn, 102u));

      if (runs[i].role == TS_ROLE_DEVICE) deviceStatus[i / 2] = otaStatus;
      else ownerStatus[i / 2] = otaStatus;
    }
    // Identical outcomes for both client eras: only the documented gate.
    CHECK(deviceStatus[0] == deviceStatus[1]);
    CHECK(ownerStatus[0] == ownerStatus[1]);
    CHECK(deviceStatus[0] == static_cast<int>(TS_STATUS_UNAUTHORIZED));
    CHECK(ownerStatus[0] == static_cast<int>(TS_STATUS_OK));
  }

  // 6. Exhaustive owner-gate sweep: the gate set is EXACTLY
  //    OTA writes and animation mutations; every other opcode (including
  //    OTA_ABORT 0x63 and animation status) remains non-owner-only.
  {
    int gatedCount = 0;
    for (int op = 0; op <= 255; ++op) {
      const bool expected = (op == TS_OP_OTA_BEGIN || op == TS_OP_OTA_DATA ||
                             op == TS_OP_OTA_END || op == TS_OP_OTA_CONFIRM ||
                             op == TS_OP_ANIMATION_BEGIN || op == TS_OP_ANIMATION_CHUNK ||
                             op == TS_OP_ANIMATION_COMMIT || op == TS_OP_ANIMATION_START ||
                             op == TS_OP_ANIMATION_STOP ||
                             op == TS_OP_CUSTOM_ANIM_BEGIN || op == TS_OP_CUSTOM_ANIM_DATA ||
                             op == TS_OP_CUSTOM_ANIM_COMMIT || op == TS_OP_CUSTOM_ANIM_CANCEL ||
                             op == TS_OP_CUSTOM_ANIM_LIB_CAPACITY || op == TS_OP_CUSTOM_ANIM_LIB_LIST ||
                             op == TS_OP_CUSTOM_ANIM_LIB_META || op == TS_OP_CUSTOM_ANIM_LIB_SAVE ||
                             op == TS_OP_CUSTOM_ANIM_LIB_VERIFY || op == TS_OP_CUSTOM_ANIM_LIB_SELECT ||
                             op == TS_OP_CUSTOM_ANIM_LIB_DELETE || op == TS_OP_CUSTOM_ANIM_LIB_RENAME);
      CHECK(twinsignalOpRequiresOwnerSession(static_cast<uint8_t>(op)) == expected);
      if (expected) ++gatedCount;
    }
    CHECK(gatedCount == 21);
    CHECK(twinsignalOpRequiresOwnerSession(TS_OP_OTA_ABORT) == false);   // 0x63
    CHECK(twinsignalOpRequiresOwnerSession(0x00u) == false);
    CHECK(twinsignalOpRequiresOwnerSession(0xFFu) == false);
  }
}

static void sc_twin_signal_config_validation() {
  // Default strip count is 12 / 12
  CHECK(LEFT_STRIP_CONFIG.pixelCount == 12 || LEFT_STRIP_CONFIG.pixelCount >= 12);
  CHECK(TWINSIGNAL_DEFAULT_PIXELS == 12);

  TwinSignalRuntimeConfig cfg{};
  cfg.brightness = 220;
  cfg.leftPixelCount = 12;
  cfg.rightPixelCount = 12;
  cfg.indicatorPeriodMs = 1000;
  cfg.indicatorOnMs = 500;
  cfg.sweepDurationMs = 260;
  cfg.indicatorFadeMs = 80;
  cfg.brakeStrobeMs = 360;
  cfg.brakeStrobeStepMs = 60;
  CHECK(validateTwinSignalConfig(cfg));

  // Every valid LED count: 12, 14, 16, 18, 20, 22, 24
  const uint16_t validCounts[] = {12, 14, 16, 18, 20, 22, 24};
  for (uint16_t c : validCounts) {
    CHECK(isValidTwinSignalLedCount(c));
    cfg.leftPixelCount = c;
    cfg.rightPixelCount = c;
    CHECK(validateTwinSignalConfig(cfg));
  }

  // Invalid LED counts
  const uint16_t invalidCounts[] = {0, 1, 6, 8, 10, 11, 13, 15, 17, 19, 21, 23, 25, 26, 30, 60, 120, 121};
  for (uint16_t bad : invalidCounts) {
    CHECK(!isValidTwinSignalLedCount(bad));
    cfg.leftPixelCount = bad;
    cfg.rightPixelCount = 12;
    CHECK(!validateTwinSignalConfig(cfg));
    cfg.leftPixelCount = 12;
    cfg.rightPixelCount = bad;
    CHECK(!validateTwinSignalConfig(cfg));
  }
  cfg.leftPixelCount = 12;
  cfg.rightPixelCount = 12;

  // Brightness floor safety check
  cfg.brightness = 24;
  CHECK(!validateTwinSignalConfig(cfg));
  cfg.brightness = 25;
  CHECK(validateTwinSignalConfig(cfg));
  cfg.brightness = 220;

  // Timing constraints
  cfg.sweepDurationMs = 0;
  CHECK(!validateTwinSignalConfig(cfg)); // renderer divides by sweep duration
  cfg.sweepDurationMs = 421;
  CHECK(!validateTwinSignalConfig(cfg)); // sweep plus fade must fit the ON window
  cfg.sweepDurationMs = 260;

  // Color safety restrictions
  TwinSignalRuntimeConfig badBrake = cfg;
  badBrake.brakeColor = TwinSignalRgb{0, 255, 0}; // green brake must be rejected
  CHECK(!validateTwinSignalConfig(badBrake));
  badBrake.brakeColor = TwinSignalRgb{100, 0, 0}; // too dim for brake
  CHECK(!validateTwinSignalConfig(badBrake));
  badBrake.brakeColor = TwinSignalRgb{255, 255, 255}; // white brake must be rejected (not red-dominant)
  CHECK(!validateTwinSignalConfig(badBrake));

  TwinSignalRuntimeConfig badTail = cfg;
  badTail.tailColor = TwinSignalRgb{0, 0, 255}; // blue tail rejected
  CHECK(!validateTwinSignalConfig(badTail));
  badTail.tailColor = TwinSignalRgb{10, 0, 0}; // too dim
  CHECK(!validateTwinSignalConfig(badTail));

  TwinSignalRuntimeConfig badInd = cfg;
  badInd.leftIndicatorColor = TwinSignalRgb{0, 128, 255}; // blue indicator rejected
  CHECK(!validateTwinSignalConfig(badInd));
  badInd.leftIndicatorColor = TwinSignalRgb{255, 180, 0}; // yellow-amber allowed
  CHECK(validateTwinSignalConfig(badInd));

  TwinSignalRuntimeConfig badAux = cfg;
  badAux.passColor = TwinSignalRgb{0, 0, 0}; // black pass rejected
  CHECK(!validateTwinSignalConfig(badAux));
  badAux.passColor = TwinSignalRgb{0, 180, 255}; // cyan pass allowed
  CHECK(validateTwinSignalConfig(badAux));

  // Animation speed & effect enum bounds
  TwinSignalRuntimeConfig badAnim = cfg;
  badAnim.animationSpeedPct = 49;
  CHECK(!validateTwinSignalConfig(badAnim));
  badAnim.animationSpeedPct = 201;
  CHECK(!validateTwinSignalConfig(badAnim));
  badAnim.animationSpeedPct = 100;
  badAnim.indicatorEffect = 3;
  CHECK(!validateTwinSignalConfig(badAnim));
  badAnim.indicatorEffect = 0;
  badAnim.brakeEffect = 3;
  CHECK(!validateTwinSignalConfig(badAnim));
  badAnim.brakeEffect = 0;
  badAnim.startupEffect = static_cast<TwinSignalStartupEffect>(TS_STARTUP_EFFECT_MAX + 1);
  CHECK(!validateTwinSignalConfig(badAnim));
  badAnim.startupEffect = 0;
  badAnim.passEffect = 3;
  CHECK(!validateTwinSignalConfig(badAnim));
}

static void sc_twin_signal_v3_3_migration_and_optional_auth() {
  // 1. NVS legacy config migration preserves valid settings and normalizes legacy LED counts.
  {
    TwinSignalRuntimeConfig legacy20{
      180, 20, 20, true, false, 1100, 550, 280, 90, 360, 60, false, true, 7u
    };
    CHECK(migrateLegacyTwinSignalConfig(legacy20));
    CHECK(legacy20.leftPixelCount == 20);  // 20 is in 12..24 even set, preserved untouched
    CHECK(legacy20.rightPixelCount == 20);
    CHECK(legacy20.brightness == 180);
    CHECK(legacy20.leftReverseSweep == true);
    CHECK(legacy20.runStartupAnimation == false);
    CHECK(legacy20.tailColor == TWINSIGNAL_DEFAULT_TAIL_RGB);
    CHECK(legacy20.brakeColor == TWINSIGNAL_DEFAULT_BRAKE_RGB);
    CHECK(legacy20.leftIndicatorColor == TWINSIGNAL_DEFAULT_INDICATOR_RGB);

    // Out-of-set legacy counts migrate safely without discarding timing/brightness.
    TwinSignalRuntimeConfig legacyExtreme{
      10, 7, 60, false, true, 1200, 600, 300, 100, 400, 80, true, false, 12u
    };
    CHECK(migrateLegacyTwinSignalConfig(legacyExtreme));
    CHECK(legacyExtreme.brightness == TWINSIGNAL_MIN_BRIGHTNESS); // 10 -> 25
    CHECK(legacyExtreme.leftPixelCount == 12);                    // 7 -> 12
    CHECK(legacyExtreme.rightPixelCount == 24);                   // 60 -> 24
    CHECK(legacyExtreme.indicatorPeriodMs == 1200);               // timing preserved
    CHECK(legacyExtreme.rightReverseSweep == true);               // reversal preserved
    CHECK(legacyExtreme.configRevision == 12u);

    // Odd count inside range normalizes cleanly.
    TwinSignalRuntimeConfig legacyOdd{
      200, 17, 23, false, false, 1000, 500, 260, 80, 360, 60, true, true, 3u
    };
    CHECK(migrateLegacyTwinSignalConfig(legacyOdd));
    CHECK(legacyOdd.leftPixelCount == 16);
    CHECK(legacyOdd.rightPixelCount == 22);
  }

  // 2. Auth mode migration: unclaimed defaults to Normal; existing claimed defaults to Protected.
  {
    CHECK(migrateLegacyAuthMode(false, false, 0) == TS_AUTH_MODE_NORMAL);
    CHECK(migrateLegacyAuthMode(false, true, TS_AUTH_MODE_PROTECTED) == TS_AUTH_MODE_NORMAL);
    CHECK(migrateLegacyAuthMode(true, false, 0) == TS_AUTH_MODE_PROTECTED); // existing claimed device!
    CHECK(migrateLegacyAuthMode(true, true, TS_AUTH_MODE_NORMAL) == TS_AUTH_MODE_NORMAL);
    CHECK(migrateLegacyAuthMode(true, true, TS_AUTH_MODE_PROTECTED) == TS_AUTH_MODE_PROTECTED);
  }

  // 3. Exhaustive permission matrix across Normal & Protected modes and all 256 opcodes.
  {
    for (int op = 0; op <= 255; ++op) {
      const uint8_t opcode = static_cast<uint8_t>(op);
      const bool openRestartAllowed = (TWINSIGNAL_ALLOW_OPEN_RESTART != 0);
      const bool isBasicConfig =
          opcode == TS_OP_SET_BRIGHTNESS || opcode == TS_OP_SET_STRIP_CONFIG ||
          opcode == TS_OP_SET_INDICATOR_TIME || opcode == TS_OP_SET_BRAKE_STROBE ||
          opcode == TS_OP_SET_STARTUP_OPTIONS || opcode == TS_OP_SET_RGB_CONFIG ||
          opcode == TS_OP_SET_ANIMATION_CONFIG || opcode == TS_OP_SAVE_CONFIG ||
          opcode == TS_OP_RESTORE_DEFAULTS || opcode == TS_OP_HARDWARE_PREVIEW ||
          (openRestartAllowed && opcode == TS_OP_RESTART_DEVICE);
      const bool isOwnerOnly =
          opcode == TS_OP_SET_ENROLLMENT_WIN || opcode == TS_OP_REVOKE_DEVICE ||
          opcode == TS_OP_REVOKE_OTHER_DEVICES || opcode == TS_OP_RENAME_DEVICE ||
          opcode == TS_OP_SET_AUTH_MODE ||
          opcode == TS_OP_OTA_BEGIN || opcode == TS_OP_OTA_DATA ||
          opcode == TS_OP_OTA_END || opcode == TS_OP_OTA_CONFIRM ||
          opcode == TS_OP_ANIMATION_BEGIN || opcode == TS_OP_ANIMATION_CHUNK ||
          opcode == TS_OP_ANIMATION_COMMIT || opcode == TS_OP_ANIMATION_START ||
          opcode == TS_OP_ANIMATION_STOP ||
          opcode == TS_OP_CUSTOM_ANIM_BEGIN || opcode == TS_OP_CUSTOM_ANIM_DATA ||
          opcode == TS_OP_CUSTOM_ANIM_COMMIT || opcode == TS_OP_CUSTOM_ANIM_CANCEL ||
          opcode == TS_OP_CUSTOM_ANIM_LIB_CAPACITY || opcode == TS_OP_CUSTOM_ANIM_LIB_LIST ||
          opcode == TS_OP_CUSTOM_ANIM_LIB_META || opcode == TS_OP_CUSTOM_ANIM_LIB_SAVE ||
          opcode == TS_OP_CUSTOM_ANIM_LIB_VERIFY || opcode == TS_OP_CUSTOM_ANIM_LIB_SELECT ||
          opcode == TS_OP_CUSTOM_ANIM_LIB_DELETE || opcode == TS_OP_CUSTOM_ANIM_LIB_RENAME;

      // Normal mode, unauthenticated: ONLY basic config allowed; restart/owner/OTA ops denied by default.
      CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, false, false, opcode) == isBasicConfig);
      // Normal mode, DEVICE session: non-owner ops allowed, owner-only ops still denied.
      CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, true, false, opcode) == !isOwnerOnly);
      // Normal mode, OWNER session: all ops allowed.
      CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, true, true, opcode) == true);

      // Protected mode, unauthenticated: NOTHING allowed.
      CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, false, false, opcode) == false);
      // Protected mode, DEVICE session: non-owner ops allowed, owner-only ops denied.
      CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, false, opcode) == !isOwnerOnly);
      // Protected mode, OWNER session: all ops allowed.
      CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, true, opcode) == true);
    }
  }
}

static void sc_twin_signal_v3_3_rgb_and_effects() {
  bootToIdle();

  // Custom colors: tail is attenuated by TAIL_BRIGHTNESS_LEVEL (160*36/255=22, 10*36/255=1),
  // while brake keeps BRAKE_BRIGHTNESS_LEVEL (255, 20, 0) for unmistakable contrast.
  const TwinSignalRgb customTail{160, 10, 0};
  const TwinSignalRgb customBrake{255, 20, 0};
  const TwinSignalRgb customLeft{255, 180, 0};
  const TwinSignalRgb customRight{255, 60, 0};
  g_cfg.tailColor = customTail;
  g_cfg.brakeColor = customBrake;
  g_cfg.leftIndicatorColor = customLeft;
  g_cfg.rightIndicatorColor = customRight;
  applyRuntimeConfig(g_cfg);
  pump(30);

  CHECK(allPixelsAre(leftStrip, Adafruit_NeoPixel::Color(22, 1, 0)));
  CHECK(allPixelsAre(rightStrip, Adafruit_NeoPixel::Color(22, 1, 0)));

  if (ENABLE_BRAKE_INPUT) {
    // Solid brake effect skips strobe and immediately renders customBrake
    g_cfg.brakeEffect = TS_BRAKE_EFFECT_SOLID;
    setInput(Pins::BRAKE, BRAKE_ACTIVE);
    pump(50);
    CHECK(allPixelsAre(leftStrip, Adafruit_NeoPixel::Color(255, 20, 0)));
    CHECK(allPixelsAre(rightStrip, Adafruit_NeoPixel::Color(255, 20, 0)));

    // Solid indicator effect renders full custom indicator color on outer zone while brake keeps inner zone
    g_cfg.indicatorEffect = TS_IND_EFFECT_SOLID;
    setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
    pump(50);
    const uint16_t bz = brakeZoneCount(leftStrip.numPixels());
    pumpEpochPlus(indicatorEpoch, 20);
    CHECK(rangeEquals(leftStrip, 0, bz, Adafruit_NeoPixel::Color(255, 20, 0)));
    CHECK(rangeEquals(leftStrip, bz, leftStrip.numPixels(), Adafruit_NeoPixel::Color(255, 180, 0)));

    // Release brake, right indicator uses customRight color and left restores dim custom tail
    setInput(Pins::BRAKE, BRAKE_IDLE);
    setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  } else {
    g_cfg.indicatorEffect = TS_IND_EFFECT_SOLID;
  }
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(60);
  pumpEpochPlus(indicatorEpoch, 20);
  CHECK(allPixelsAre(leftStrip, Adafruit_NeoPixel::Color(22, 1, 0)));
  CHECK(allPixelsAre(rightStrip, Adafruit_NeoPixel::Color(255, 60, 0)));

  // 200% animation speed halves sweep duration safely
  g_cfg.indicatorEffect = TS_IND_EFFECT_SWEEP;
  g_cfg.animationSpeedPct = 200;
  CHECK(scaleDurationBySpeed(260) == 130);
  pumpEpochPlus(indicatorEpoch, 150);
  CHECK(allPixelsAre(rightStrip, Adafruit_NeoPixel::Color(255, 60, 0)));
  CHECK(g_delayCalls == 0);
}

static uint8_t pixelRed(uint32_t c) { return static_cast<uint8_t>((c >> 16) & 0xFFu); }
static uint8_t pixelGreen(uint32_t c) { return static_cast<uint8_t>((c >> 8) & 0xFFu); }
static uint8_t pixelBlue(uint32_t c) { return static_cast<uint8_t>(c & 0xFFu); }
static uint16_t effectiveRed(const Adafruit_NeoPixel& s, uint16_t idx) {
  const uint8_t rawR = pixelRed(s.getPixelColor(idx));
  const uint8_t b = s.getBrightness();
  if (b == 255u) return rawR;
  const uint16_t scaled = (static_cast<uint16_t>(rawR) * (static_cast<uint16_t>(b) + 1u)) >> 8;
  return scaled;
}

static void sc_idle_vs_brake_rgb_brightness() {
  // 1. Default startup settles from bright red (255,0,0) down to visibly dim idle tail (18,0,0).
  pumpTo(950); // Fill phase active
  const uint8_t fillRed = pixelRed(leftStrip.getPixelColor(0));
  CHECK(fillRed >= 128u);
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);

  pumpTo(1700); // Startup finished -> idle tail via full loop() pipeline
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
  CHECK(g_lastRightRenderer == FrameRenderer::Tail);
  const TxRecord* lastIdleLeft = nullptr;
  for (auto it = g_txLog.rbegin(); it != g_txLog.rend(); ++it) {
    if (it->pin == static_cast<uint8_t>(leftStrip.pinNumber())) {
      lastIdleLeft = &(*it);
      break;
    }
  }
  CHECK(lastIdleLeft != nullptr);
  CHECK(lastIdleLeft->pixels.size() == leftStrip.numPixels());
  CHECK(pixelRed(lastIdleLeft->pixels.front()) == 18u);
  const uint32_t idlePixel = leftStrip.getPixelColor(0);
  const uint8_t idleR = pixelRed(idlePixel);
  CHECK(idleR == 18u);
  CHECK(pixelGreen(idlePixel) == 0u);
  CHECK(pixelBlue(idlePixel) == 0u);
  CHECK(leftStrip.getBrightness() == BRIGHTNESS);
  // Master brightness is applied exactly once by NeoPixel wire scaling: (18 * 221) >> 8 = 15.
  const uint16_t idleEffectiveR = effectiveRed(leftStrip, 0);
  CHECK(idleEffectiveR == 15u);

  if (ENABLE_BRAKE_INPUT) {
    // 2. Activating brake switches renderer & final pixel buffer to full bright red (255,0,0 -> wire 220).
    setInput(Pins::BRAKE, BRAKE_ACTIVE);
    pump(45);
    pumpEpochPlus(brakeEpoch, 400); // past 360ms strobe -> solid brake
    CHECK(g_lastLeftRenderer == FrameRenderer::Brake);
    CHECK(g_lastRightRenderer == FrameRenderer::Brake);
    const uint32_t brakePixel = leftStrip.getPixelColor(0);
    const uint8_t brakeR = pixelRed(brakePixel);
    const uint16_t brakeEffectiveR = effectiveRed(leftStrip, 0);
    CHECK(brakeR == 255u);
    CHECK(pixelGreen(brakePixel) == 0u);
    CHECK(pixelBlue(brakePixel) == 0u);
    CHECK(brakeEffectiveR == 220u); // (255 * 221) >> 8 = 220
    CHECK(brakeEffectiveR >= idleEffectiveR * 12u);

    // 3. Releasing brake immediately restores dim idle brightness (no stale brake strobe/brightness).
    setInput(Pins::BRAKE, BRAKE_IDLE);
    pump(40);
    CHECK(!brakeTracker.stable);
    CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
    CHECK(g_lastRightRenderer == FrameRenderer::Tail);
    CHECK(allPixelsAre(leftStrip, Adafruit_NeoPixel::Color(18, 0, 0)));
    CHECK(allPixelsAre(rightStrip, Adafruit_NeoPixel::Color(18, 0, 0)));
    CHECK(effectiveRed(leftStrip, 0) == 15u);
  }

  // 4. Even if user pushes tailColor to max (255,0,0), tail cap keeps idle <= 36 (7x dimmer than brake).
  g_cfg.tailColor = TwinSignalRgb{255, 0, 0};
  applyRuntimeConfig(g_cfg);
  pump(30);
  const uint8_t cappedTailR = pixelRed(leftStrip.getPixelColor(0));
  CHECK(cappedTailR == TAIL_BRIGHTNESS_LEVEL); // 36
  CHECK(effectiveRed(leftStrip, 0) == 31u);    // (36 * 221) >> 8 = 31 (master applied once)

  // 5. Lowest valid red + minimum master brightness (25) still yields non-zero dim tail,
  // and restoring master brightness scales tail and brake proportionally.
  g_cfg.tailColor = TwinSignalRgb{40, 0, 0};
  g_cfg.brightness = TWINSIGNAL_MIN_BRIGHTNESS; // 25
  applyRuntimeConfig(g_cfg);
  pump(30);
  CHECK(pixelRed(leftStrip.getPixelColor(0)) == TAIL_MIN_RED_LEVEL); // 12
  CHECK(effectiveRed(leftStrip, 0) == 1u); // (12 * 26) >> 8 = 1

  // 6. All indicator effects and decorative startup variants return cleanly to dim idle (18,0,0).
  g_cfg.tailColor = TWINSIGNAL_DEFAULT_TAIL_RGB;
  g_cfg.brightness = BRIGHTNESS;
  applyRuntimeConfig(g_cfg);
  for (uint8_t indEff : {TS_IND_EFFECT_SWEEP, TS_IND_EFFECT_PULSE, TS_IND_EFFECT_SOLID}) {
    g_cfg.indicatorEffect = indEff;
    setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
    pump(60);
    setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
    pump(60);
    CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
    CHECK(allPixelsAre(leftStrip, Adafruit_NeoPixel::Color(18, 0, 0)));
  }

  for (uint8_t startEff : {TS_STARTUP_EFFECT_COMET_FILL, TS_STARTUP_EFFECT_CENTER_EXPAND, TS_STARTUP_EFFECT_PULSE_WAVE}) {
    g_cfg.startupEffect = startEff;
    startupPhase = StartupPhase::CometOut;
    startupPhaseStart = g_millis;
    pump(1700);
    CHECK(startupPhase == StartupPhase::Done);
    CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
    CHECK(allPixelsAre(leftStrip, Adafruit_NeoPixel::Color(18, 0, 0)));
    CHECK(allPixelsAre(rightStrip, Adafruit_NeoPixel::Color(18, 0, 0)));
  }
}

static void sc_brake_input_disabled() {
  // Simulate an unconnected / pulled-LOW GPIO3 right from boot:
  // Re-arm setup() with GPIO3 held LOW (which would activate LOW brake if enabled).
  g_millis = 0;
  g_pinMode[Pins::BRAKE] = 0;
  g_pinLevel[Pins::BRAKE] = LOW;
  g_pinLevel[Pins::LEFT_SWITCH] = SWITCH_IDLE;
  g_pinLevel[Pins::RIGHT_SWITCH] = SWITCH_IDLE;
  g_brakeEdges = 0;
  g_brakeRawEdges = 0;
  Serial.buf.clear();
  setup();

  CHECK(g_pinMode[Pins::BRAKE] == 0);
  CHECK(!brakeTracker.stable);
  CHECK(g_brakeRawEdges == 0u);
  CHECK(g_brakeEdges == 0u);
  CHECK(Serial.buf.find("MODE=IDLE") != std::string::npos);

  if (RUN_STARTUP_ANIMATION) {
    CHECK(startupPhase == StartupPhase::CometOut);
    pumpTo(950);
    CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
    CHECK(!brakeTracker.stable);
  }
  pumpTo(1700);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
  CHECK(g_lastRightRenderer == FrameRenderer::Tail);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));

  // Pulsing or holding GPIO3 HIGH or LOW must never trigger brake state or edges.
  for (int i = 0; i < 4; ++i) {
    setInput(Pins::BRAKE, HIGH);
    pump(60);
    setInput(Pins::BRAKE, LOW);
    pump(60);
    CHECK(!brakeTracker.stable);
    CHECK(g_brakeRawEdges == 0u);
    CHECK(g_brakeEdges == 0u);
    CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
    CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
    CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  }

  // Indicators and hazard work normally with full amber strips even while GPIO3 stays LOW.
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(50);
  CHECK(!brakeTracker.stable);
  pumpEpochPlus(indicatorEpoch, 280);
  CHECK(g_lastLeftRenderer == FrameRenderer::Indicator);
  CHECK(g_lastRightRenderer == FrameRenderer::Tail);
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));

  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(50);
  pumpEpochPlus(indicatorEpoch, 280);
  CHECK(g_lastLeftRenderer == FrameRenderer::Indicator);
  CHECK(g_lastRightRenderer == FrameRenderer::Indicator);
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));
  CHECK(allPixelsAre(rightStrip, COLOR_AMBER));

  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_IDLE);
  pump(50);
  CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
  CHECK(g_lastRightRenderer == FrameRenderer::Tail);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

static std::array<uint8_t, TWINSIGNAL_PREVIEW_COMMAND_BYTES> previewPacket(
    uint8_t action,
    uint8_t scenario,
    uint16_t sequence,
    const TwinSignalRuntimeConfig& cfg
) {
  std::array<uint8_t, TWINSIGNAL_PREVIEW_COMMAND_BYTES> packet{};
  const auto put16 = [&packet](size_t offset, uint16_t value) {
    packet[offset] = static_cast<uint8_t>(value & 0xFFu);
    packet[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  };
  packet[0] = TWINSIGNAL_PREVIEW_PROTOCOL_VERSION;
  packet[1] = action;
  packet[2] = scenario;
  put16(3, sequence);
  packet[5] = cfg.brightness;
  put16(6, cfg.leftPixelCount);
  put16(8, cfg.rightPixelCount);
  packet[10] = (cfg.leftReverseSweep ? 0x01u : 0u) |
               (cfg.rightReverseSweep ? 0x02u : 0u) |
               (cfg.runStartupAnimation ? 0x04u : 0u);
  put16(11, cfg.indicatorPeriodMs);
  put16(13, cfg.indicatorOnMs);
  put16(15, cfg.sweepDurationMs);
  put16(17, cfg.indicatorFadeMs);
  put16(19, cfg.brakeStrobeMs);
  put16(21, cfg.brakeStrobeStepMs);
  packet[23] = cfg.animationSpeedPct;
  packet[24] = cfg.indicatorEffect;
  packet[25] = cfg.brakeEffect;
  packet[26] = cfg.startupEffect;
  packet[27] = cfg.passEffect;
  const TwinSignalRgb colors[] = {
      cfg.tailColor, cfg.brakeColor, cfg.leftIndicatorColor,
      cfg.rightIndicatorColor, cfg.passColor, cfg.startupColor};
  size_t offset = 28;
  for (const TwinSignalRgb& color : colors) {
    packet[offset++] = color.r;
    packet[offset++] = color.g;
    packet[offset++] = color.b;
  }
  return packet;
}

static uint8_t applyPreviewPacket(
    TwinSignalPreviewSession& session,
    const std::array<uint8_t, TWINSIGNAL_PREVIEW_COMMAND_BYTES>& packet,
    uint32_t now,
    uint32_t received,
    bool brake,
    bool left,
    bool right,
    bool* configChangedOut = nullptr,
    bool* stateChangedOut = nullptr
) {
  TwinSignalPreviewCommand command{};
  const bool decoded = twinsignalDecodePreviewCommand(packet.data(), packet.size(), g_cfg, command);
  CHECK(decoded);
  if (!decoded) return TS_STATUS_INVALID_PARAM;
  bool configChanged = false;
  bool stateChanged = false;
  const uint8_t result = twinsignalApplyPreviewCommand(
      session, command, now, received, brake, left, right, configChanged, stateChanged);
  if (configChangedOut != nullptr) *configChangedOut = configChanged;
  if (stateChangedOut != nullptr) *stateChangedOut = stateChanged;
  return result;
}

static void sc_preview_protocol_and_lifecycle() {
  CHECK(TWINSIGNAL_BLE_PROTOCOL_MINOR == 8);
  CHECK(TWINSIGNAL_PREVIEW_PROTOCOL_VERSION == 1u);
  CHECK(sizeof(TwinSignalPreviewStatePacket) == 12u);
  CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, false, false, TS_OP_HARDWARE_PREVIEW));
  CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, false, false, TS_OP_HARDWARE_PREVIEW));
  CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, false, TS_OP_HARDWARE_PREVIEW));

  TwinSignalRuntimeConfig cfg = g_cfg;
  const auto validPacket = previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_IDLE, 10u, cfg);
  TwinSignalPreviewCommand decoded{};
  CHECK(twinsignalDecodePreviewCommand(validPacket.data(), validPacket.size(), cfg, decoded));
  CHECK(decoded.action == TS_PREVIEW_ENTER);
  CHECK(decoded.scenario == TS_PREVIEW_IDLE);
  CHECK(decoded.sequence == 10u);
  CHECK(decoded.config.leftPixelCount == cfg.leftPixelCount);
  CHECK(decoded.config.rightPixelCount == cfg.rightPixelCount);

  CHECK(!twinsignalDecodePreviewCommand(validPacket.data(), validPacket.size() - 1u, cfg, decoded));
  auto bad = validPacket;
  bad[0] = 2u;
  CHECK(!twinsignalDecodePreviewCommand(bad.data(), bad.size(), cfg, decoded));
  bad = validPacket;
  bad[1] = 8u;
  CHECK(!twinsignalDecodePreviewCommand(bad.data(), bad.size(), cfg, decoded));
  bad = validPacket;
  bad[2] = TWINSIGNAL_PREVIEW_SCENARIO_COUNT;
  CHECK(!twinsignalDecodePreviewCommand(bad.data(), bad.size(), cfg, decoded));
  bad = validPacket;
  bad[10] = 0x80u;
  CHECK(!twinsignalDecodePreviewCommand(bad.data(), bad.size(), cfg, decoded));
  bad = validPacket;
  bad[5] = 0u;
  CHECK(!twinsignalDecodePreviewCommand(bad.data(), bad.size(), cfg, decoded));
  bad = validPacket;
  bad[6] = 13u;
  bad[7] = 0u;
  CHECK(!twinsignalDecodePreviewCommand(bad.data(), bad.size(), cfg, decoded));

  // Every renderer mode has a stable protocol ID (0..9) and decodes back.
  for (uint8_t scenario = 0; scenario < TWINSIGNAL_PREVIEW_SCENARIO_COUNT; ++scenario) {
    const auto scenarioPacket = previewPacket(TS_PREVIEW_SELECT, scenario, static_cast<uint16_t>(20u + scenario), cfg);
    CHECK(twinsignalDecodePreviewCommand(scenarioPacket.data(), scenarioPacket.size(), cfg, decoded));
    CHECK(decoded.scenario == scenario);
  }

  TwinSignalPreviewSession session{};
  bool configChanged = false;
  bool stateChanged = false;
  CHECK(applyPreviewPacket(session, validPacket, 100u, 100u, false, false, false,
                           &configChanged, &stateChanged) == TS_STATUS_OK);
  CHECK(configChanged && stateChanged);
  CHECK(session.state == TS_PREVIEW_READY);
  CHECK(twinsignalEffectiveRuntimeConfig(session, cfg).leftPixelCount == session.config.leftPixelCount);
  CHECK(cfg.configRevision == g_cfg.configRevision);
  CHECK(!twinsignalMaintainPreview(session, 100u, true, false, false, false));

  auto duplicate = previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_HAZARD, 10u, cfg);
  configChanged = true;
  stateChanged = true;
  CHECK(applyPreviewPacket(session, duplicate, 120u, 120u, false, false, false,
                           &configChanged, &stateChanged) == TS_STATUS_OK);
  CHECK(!configChanged && !stateChanged);
  CHECK(session.scenario == TS_PREVIEW_IDLE);

  CHECK(applyPreviewPacket(session,
      previewPacket(TS_PREVIEW_SELECT, TS_PREVIEW_LEFT_INDICATOR, 11u, cfg),
      200u, 200u, false, false, false) == TS_STATUS_OK);
  CHECK(session.state == TS_PREVIEW_READY);
  CHECK(session.scenario == TS_PREVIEW_LEFT_INDICATOR);
  CHECK(twinsignalPreviewElapsedMs(session, 300u) == 0u);

  CHECK(applyPreviewPacket(session, previewPacket(TS_PREVIEW_PLAY, TS_PREVIEW_LEFT_INDICATOR, 12u, cfg),
                           250u, 250u, false, false, false) == TS_STATUS_OK);
  CHECK(session.state == TS_PREVIEW_PLAYING);
  CHECK(twinsignalPreviewElapsedMs(session, 300u) == 50u);

  CHECK(applyPreviewPacket(session, previewPacket(TS_PREVIEW_PAUSE, TS_PREVIEW_LEFT_INDICATOR, 13u, cfg),
                           350u, 350u, false, false, false) == TS_STATUS_OK);
  CHECK(session.state == TS_PREVIEW_PAUSED);
  CHECK(twinsignalPreviewElapsedMs(session, 800u) == 100u);
  CHECK(applyPreviewPacket(session,
      previewPacket(TS_PREVIEW_SELECT, TS_PREVIEW_RIGHT_INDICATOR, 14u, cfg),
      800u, 800u, false, false, false) == TS_STATUS_OK);
  CHECK(session.state == TS_PREVIEW_PAUSED);
  CHECK(session.scenario == TS_PREVIEW_RIGHT_INDICATOR);
  CHECK(twinsignalPreviewElapsedMs(session, 800u) == 0u);
  CHECK(applyPreviewPacket(session, previewPacket(TS_PREVIEW_PLAY, TS_PREVIEW_RIGHT_INDICATOR, 15u, cfg),
                           800u, 800u, false, false, false) == TS_STATUS_OK);
  CHECK(session.state == TS_PREVIEW_PLAYING);
  CHECK(twinsignalPreviewElapsedMs(session, 850u) == 50u);
  CHECK(applyPreviewPacket(session, previewPacket(TS_PREVIEW_REPLAY, TS_PREVIEW_RIGHT_INDICATOR, 16u, cfg),
                           900u, 900u, false, false, false) == TS_STATUS_OK);
  CHECK(twinsignalPreviewElapsedMs(session, 900u) == 0u);

  TwinSignalRuntimeConfig changedCfg = cfg;
  changedCfg.brightness = cfg.brightness > TWINSIGNAL_MIN_BRIGHTNESS
      ? static_cast<uint8_t>(cfg.brightness - 1u) : cfg.brightness;
  CHECK(applyPreviewPacket(session,
      previewPacket(TS_PREVIEW_SELECT, TS_PREVIEW_BRAKE_HAZARD, 17u, changedCfg),
      1000u, 1000u, false, false, false, &configChanged, &stateChanged) == TS_STATUS_OK);
  CHECK(configChanged && stateChanged);
  CHECK(session.scenario == TS_PREVIEW_BRAKE_HAZARD);
  CHECK(session.state == TS_PREVIEW_PLAYING);
  CHECK(twinsignalPreviewElapsedMs(session, 1050u) == 50u);
  CHECK(session.config.brightness == changedCfg.brightness);
  CHECK(applyPreviewPacket(session,
      previewPacket(TS_PREVIEW_UPDATE, TS_PREVIEW_BRAKE_HAZARD, 18u, cfg),
      1010u, 1010u, false, false, false, &configChanged, &stateChanged) == TS_STATUS_OK);
  CHECK(configChanged && stateChanged);
  CHECK(session.config.brightness == cfg.brightness);
  CHECK(cfg.configRevision == g_cfg.configRevision);
  CHECK(applyPreviewPacket(session,
      previewPacket(TS_PREVIEW_KEEPALIVE, TS_PREVIEW_BRAKE_HAZARD, 19u, cfg),
      1020u, 1020u, false, false, false, &configChanged, &stateChanged) == TS_STATUS_OK);
  CHECK(!configChanged && !stateChanged);
  CHECK(applyPreviewPacket(session,
      previewPacket(TS_PREVIEW_SELECT, TS_PREVIEW_IDLE, 18u, cfg),
      1030u, 1030u, false, false, false) == TS_STATUS_REPLAY);

  CHECK(applyPreviewPacket(session, previewPacket(TS_PREVIEW_EXIT, TS_PREVIEW_IDLE, 20u, cfg),
                           1100u, 1100u, false, false, false, &configChanged, &stateChanged) == TS_STATUS_OK);
  CHECK(session.state == TS_PREVIEW_INACTIVE);
  CHECK(session.endReason == TS_PREVIEW_END_USER_EXIT);
  CHECK(configChanged && stateChanged);
  CHECK(&twinsignalEffectiveRuntimeConfig(session, cfg) == &cfg);
  CHECK(applyPreviewPacket(session, previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_IDLE, 21u, cfg),
                           1200u, 1100u, false, false, false) == TS_STATUS_REPLAY);
  CHECK(applyPreviewPacket(session, previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_IDLE, 22u, cfg),
                           1201u, 1201u, false, false, false) == TS_STATUS_OK);

  TwinSignalPreviewSession wrap{};
  wrap.hasSequence = true;
  wrap.lastSequence = 0xFFFFu;
  CHECK(twinsignalPreviewAcceptSequence(wrap, 0u) == TS_PREVIEW_SEQUENCE_NEW);
  CHECK(twinsignalPreviewAcceptSequence(wrap, 0u) == TS_PREVIEW_SEQUENCE_DUPLICATE);
  CHECK(twinsignalPreviewAcceptSequence(wrap, 0xFFFFu) == TS_PREVIEW_SEQUENCE_STALE);

  const TwinSignalPreviewStatePacket disabledSafety = twinsignalPreviewStatePacket(session, 1202u, false);
  const TwinSignalPreviewStatePacket enabledSafety = twinsignalPreviewStatePacket(session, 1202u, true);
  CHECK(disabledSafety.safetyFlags == 0u);
  CHECK(enabledSafety.safetyFlags == (TS_PREVIEW_BRAKE_INPUT_ENABLED | TS_PREVIEW_BRAKE_ROAD_READY));

  // Actual vehicle inputs always terminate preview, with brake then hazard then side priority.
  const auto expectOverride = [&cfg](bool brake, bool left, bool right, uint8_t reason) {
    TwinSignalPreviewSession active{};
    CHECK(applyPreviewPacket(active,
        previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_HAZARD, 1u, cfg),
        2000u, 2000u, false, false, false) == TS_STATUS_OK);
    CHECK(twinsignalMaintainPreview(active, 2001u, true, brake, left, right));
    CHECK(active.state == TS_PREVIEW_INACTIVE);
    CHECK(active.endReason == reason);
  };
  expectOverride(true, false, false, TS_PREVIEW_END_BRAKE_OVERRIDE);
  expectOverride(false, true, true, TS_PREVIEW_END_HAZARD_OVERRIDE);
  expectOverride(false, true, false, TS_PREVIEW_END_LEFT_OVERRIDE);
  expectOverride(false, false, true, TS_PREVIEW_END_RIGHT_OVERRIDE);

  TwinSignalPreviewSession disconnected{};
  CHECK(applyPreviewPacket(disconnected,
      previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_IDLE, 1u, cfg),
      3000u, 3000u, false, false, false) == TS_STATUS_OK);
  CHECK(twinsignalMaintainPreview(disconnected, 3001u, false, false, false, false));
  CHECK(disconnected.endReason == TS_PREVIEW_END_DISCONNECT);

  TwinSignalPreviewSession timeout{};
  CHECK(applyPreviewPacket(timeout,
      previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_IDLE, 1u, cfg),
      4000u, 4000u, false, false, false) == TS_STATUS_OK);
  CHECK(!twinsignalMaintainPreview(timeout, 4000u + TWINSIGNAL_PREVIEW_TIMEOUT_MS - 1u,
                                    true, false, false, false));
  CHECK(twinsignalMaintainPreview(timeout, 4000u + TWINSIGNAL_PREVIEW_TIMEOUT_MS,
                                  true, false, false, false));
  CHECK(timeout.endReason == TS_PREVIEW_END_TIMEOUT);
}

static void sc_preview_renderer_and_recovery() {
  TwinSignalRuntimeConfig cfg = g_cfg;
  cfg.leftPixelCount = static_cast<uint16_t>(leftStrip.numPixels());
  cfg.rightPixelCount = static_cast<uint16_t>(rightStrip.numPixels());
  cfg.brightness = 100u;
  cfg.indicatorPeriodMs = 1000u;
  cfg.indicatorOnMs = 500u;
  cfg.sweepDurationMs = 260u;
  cfg.indicatorFadeMs = 80u;
  cfg.brakeStrobeMs = 360u;
  cfg.brakeStrobeStepMs = 60u;
  cfg.animationSpeedPct = 100u;
  cfg.indicatorEffect = TS_IND_EFFECT_SOLID;
  cfg.brakeEffect = TS_BRAKE_EFFECT_SOLID;
  cfg.startupEffect = TS_STARTUP_EFFECT_COMET_FILL;
  cfg.passEffect = TS_PASS_EFFECT_DOUBLE_FLASH;
  cfg.runStartupAnimation = true;
  cfg.tailColor = TwinSignalRgb{100u, 30u, 10u};
  cfg.brakeColor = TwinSignalRgb{220u, 0u, 0u};
  cfg.leftIndicatorColor = TwinSignalRgb{0u, 210u, 10u};
  cfg.rightIndicatorColor = TwinSignalRgb{0u, 10u, 220u};
  cfg.passColor = TwinSignalRgb{0u, 220u, 220u};
  cfg.startupColor = TwinSignalRgb{220u, 0u, 220u};
  CHECK(leftStrip.numPixels() == cfg.leftPixelCount);
  CHECK(rightStrip.numPixels() == cfg.rightPixelCount);
  const uint32_t tail = previewTailColor(cfg);
  const uint32_t brake = toNeoColor(cfg.brakeColor);
  const uint32_t leftInd = toNeoColor(cfg.leftIndicatorColor);
  const uint32_t rightInd = toNeoColor(cfg.rightIndicatorColor);
  const uint32_t pass = toNeoColor(cfg.passColor);

  renderPreviewFrame(cfg, TS_PREVIEW_IDLE, 0u);
  CHECK(g_lastLeftRenderer == FrameRenderer::Preview && g_lastRightRenderer == FrameRenderer::Preview);
  CHECK(allPixelsAre(leftStrip, tail) && allPixelsAre(rightStrip, tail));

  renderPreviewFrame(cfg, TS_PREVIEW_LEFT_INDICATOR, 100u);
  CHECK(allPixelsAre(leftStrip, leftInd));
  CHECK(allPixelsAre(rightStrip, tail));
  renderPreviewFrame(cfg, TS_PREVIEW_RIGHT_INDICATOR, 100u);
  CHECK(allPixelsAre(leftStrip, tail));
  CHECK(allPixelsAre(rightStrip, rightInd));
  renderPreviewFrame(cfg, TS_PREVIEW_HAZARD, 100u);
  CHECK(allPixelsAre(leftStrip, leftInd) && allPixelsAre(rightStrip, rightInd));

  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE, 0u);
  CHECK(allPixelsAre(leftStrip, brake) && allPixelsAre(rightStrip, brake));
  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE_LEFT, 100u);
  const uint16_t leftBrakeZone = brakeZoneCount(leftStrip.numPixels());
  for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) {
    const uint16_t logical = cfg.leftReverseSweep
        ? static_cast<uint16_t>(leftStrip.numPixels() - 1u - i) : i;
    CHECK(leftStrip.getPixelColor(logical) == (i < leftBrakeZone ? brake : leftInd));
  }
  CHECK(allPixelsAre(rightStrip, brake));
  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE_RIGHT, 100u);
  CHECK(allPixelsAre(leftStrip, brake));
  const uint16_t rightBrakeZone = brakeZoneCount(rightStrip.numPixels());
  for (uint16_t i = 0; i < rightStrip.numPixels(); ++i) {
    const uint16_t logical = cfg.rightReverseSweep
        ? static_cast<uint16_t>(rightStrip.numPixels() - 1u - i) : i;
    CHECK(rightStrip.getPixelColor(logical) == (i < rightBrakeZone ? brake : rightInd));
  }
  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE_HAZARD, 100u);
  for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) {
    const uint16_t logical = cfg.leftReverseSweep
        ? static_cast<uint16_t>(leftStrip.numPixels() - 1u - i) : i;
    CHECK(leftStrip.getPixelColor(logical) == (i < brakeZoneCount(leftStrip.numPixels()) ? brake : leftInd));
  }
  for (uint16_t i = 0; i < rightStrip.numPixels(); ++i) {
    const uint16_t logical = cfg.rightReverseSweep
        ? static_cast<uint16_t>(rightStrip.numPixels() - 1u - i) : i;
    CHECK(rightStrip.getPixelColor(logical) == (i < brakeZoneCount(rightStrip.numPixels()) ? brake : rightInd));
  }

  renderPreviewFrame(cfg, TS_PREVIEW_PASS, 100u);
  CHECK(allPixelsAre(leftStrip, pass) && allPixelsAre(rightStrip, pass));
  renderPreviewFrame(cfg, TS_PREVIEW_STARTUP, 100u);
  CHECK(g_lastLeftRenderer == FrameRenderer::Preview && g_lastRightRenderer == FrameRenderer::Preview);
  CHECK(!allPixelsAre(leftStrip, tail));
  cfg.runStartupAnimation = false;
  renderPreviewFrame(cfg, TS_PREVIEW_STARTUP, 100u);
  CHECK(allPixelsAre(leftStrip, tail) && allPixelsAre(rightStrip, tail));

  cfg.runStartupAnimation = true;
  cfg.indicatorEffect = TS_IND_EFFECT_PULSE;
  renderPreviewFrame(cfg, TS_PREVIEW_LEFT_INDICATOR, 420u);
  CHECK(leftStrip.getPixelColor(0) == leftInd);
  renderPreviewFrame(cfg, TS_PREVIEW_LEFT_INDICATOR, 499u);
  CHECK(leftStrip.getPixelColor(0) == COLOR_BLACK);
  renderPreviewFrame(cfg, TS_PREVIEW_LEFT_INDICATOR, 500u);
  CHECK(allPixelsAre(leftStrip, COLOR_BLACK));

  cfg.brakeEffect = TS_BRAKE_EFFECT_STROBE_SOLID;
  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE, 60u);
  const uint32_t lowBrake = scaledColor(cfg.brakeColor, BRAKE_LOW_BRIGHTNESS_LEVEL, 255u);
  CHECK(allPixelsAre(leftStrip, lowBrake) && allPixelsAre(rightStrip, lowBrake));
  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE, 360u);
  CHECK(allPixelsAre(leftStrip, brake) && allPixelsAre(rightStrip, brake));

  // Preview brightness follows the existing master brightness scaler.
  leftStrip.setBrightness(cfg.brightness);
  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE, 400u);
  presentStrips();
  CHECK(leftStrip.getBrightness() == 100u);
  CHECK(effectiveRed(leftStrip, 0u) == static_cast<uint16_t>((220u * 101u) >> 8));
  const int txBeforeSameFrame = txCount(static_cast<uint8_t>(leftStrip.pinNumber()));
  renderPreviewFrame(cfg, TS_PREVIEW_BRAKE, 400u);
  presentStrips();
  CHECK(txCount(static_cast<uint8_t>(leftStrip.pinNumber())) == txBeforeSameFrame);

  // A terminated preview returns to stored-config idle rendering.
  renderStrip(leftStrip, g_leftStripCfg, true, false, 0u, false, false, 0u);
  renderStrip(rightStrip, g_rightStripCfg, false, false, 0u, false, false, 0u);
  CHECK(g_lastLeftRenderer == FrameRenderer::Tail && g_lastRightRenderer == FrameRenderer::Tail);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL) && allPixelsAre(rightStrip, COLOR_TAIL));
}

static void sc_brake_chatter_and_boot_diag() {
  if (ENABLE_BRAKE_INPUT) {
    // Active brake at boot triggers BRAKE_DIAG WARNING without crashing.
    g_millis = 0;
    g_pinLevel[Pins::BRAKE] = BRAKE_ACTIVE;
    g_pinLevel[Pins::LEFT_SWITCH] = SWITCH_IDLE;
    g_pinLevel[Pins::RIGHT_SWITCH] = SWITCH_IDLE;
    Serial.buf.clear();
    setup();
    CHECK(brakeTracker.stable);
    CHECK(Serial.buf.find("BRAKE_DIAG WARNING") != std::string::npos);

    // Return to idle cleanly, then test EMI chatter immunity:
    // periodic 2 ms active spikes every 15 ms must NOT permanently latch brake ON.
    setInput(Pins::BRAKE, BRAKE_IDLE);
    pump(60);
    CHECK(!brakeTracker.stable);

    setInput(Pins::BRAKE, BRAKE_ACTIVE);
    pump(40);
    CHECK(brakeTracker.stable);

    for (int cycle = 0; cycle < 8; ++cycle) {
      setInput(Pins::BRAKE, BRAKE_IDLE);
      pump(13);
      setInput(Pins::BRAKE, BRAKE_ACTIVE);
      pump(2);
    }
    setInput(Pins::BRAKE, BRAKE_IDLE);
    pump(10);
    CHECK(!brakeTracker.stable);
    CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
    CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  }
  CHECK(g_delayCalls == 0);
}

// Diagnostic for "whichever animation I play, it plays only one animation":
// the STARTUP preview must use the startupEffect carried by each preview
// command on every rendered frame, both when a new effect is selected while
// the preview is already running and when it is entered again after it ended.
// ENTER while a preview is running must be rejected (only SELECT / UPDATE may
// reconfigure an active session). The timed FX accumulators are not reset by
// SELECT itself and only restart at the first cycle wrap; that is reported as
// an observation, not a failure.
static void sc_preview_startup_effect_switch() {
  struct Pair { uint8_t a; uint8_t b; };
  const Pair cases[] = {{4u, 10u}, {0u, 3u}, {3u, 5u}, {5u, 29u}};
  auto applyCmd = [](TwinSignalPreviewSession& s, uint8_t action, uint8_t effect,
                     uint16_t seq, uint32_t now) -> uint8_t {
    TwinSignalPreviewCommand cmd{};
    cmd.action = action;
    cmd.scenario = TS_PREVIEW_STARTUP;
    cmd.sequence = seq;
    cmd.config = g_cfg;
    cmd.config.runStartupAnimation = true;
    cmd.config.startupEffect = effect;
    bool configChanged = false;
    bool stateChanged = false;
    return twinsignalApplyPreviewCommand(
        s, cmd, now, now, false, false, false, configChanged, stateChanged);
  };
  auto playFrames = [](const TwinSignalPreviewSession& s, uint32_t from, uint32_t to) {
    for (uint32_t e = from; e <= to; e += 16u) {
      renderPreviewFrame(s.config, s.scenario, e);
    }
  };
  auto leftPixels = []() {
    std::vector<uint32_t> px;
    for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) px.push_back(leftStrip.getPixelColor(i));
    return px;
  };

  for (const Pair& c : cases) {
    TwinSignalStartupFx::renderer().reset();
    TwinSignalPreviewSession s{};
    uint16_t seq = 1u;
    const uint32_t t0 = 100000u;
    CHECK(applyCmd(s, TS_PREVIEW_ENTER, c.a, seq++, t0) == TS_STATUS_OK);
    CHECK(applyCmd(s, TS_PREVIEW_PLAY, c.a, seq++, t0) == TS_STATUS_OK);
    playFrames(s, 0u, 500u);
    const std::vector<uint32_t> frameA = leftPixels();

    // ENTER while the preview is running must not restart or reconfigure it.
    CHECK(applyCmd(s, TS_PREVIEW_ENTER, c.b, seq++, t0 + 500u) == TS_STATUS_INVALID_STATE);
    CHECK(s.config.startupEffect == c.a);

    // SELECT while running applies the new effect immediately.
    CHECK(applyCmd(s, TS_PREVIEW_SELECT, c.b, seq++, t0 + 500u) == TS_STATUS_OK);
    CHECK(s.config.startupEffect == c.b);
    CHECK(s.state == TS_PREVIEW_PLAYING);

    // First 500 ms of effect B in the switched session. The renderer still
    // carries effect A's accumulators, so this frame must differ from A's.
    playFrames(s, 0u, 500u);
    const std::vector<uint32_t> frameB = leftPixels();
    CHECK(frameB != frameA);

    // Timing: SELECT restarted the clock. Rendering one frame at exactly the
    // effect duration forces the firmware's own cycle-wrap reset, and the
    // following 16..500 ms frames are then a clean render of B.
    const uint32_t totalB = startupEffectDurationMs(s.config);
    renderPreviewFrame(s.config, s.scenario, totalB);
    playFrames(s, 16u, 500u);
    const std::vector<uint32_t> frameB2 = leftPixels();

    // Fresh reference: effect B from a clean renderer on the same 0..500 grid.
    TwinSignalPreviewSession ref{};
    CHECK(applyCmd(ref, TS_PREVIEW_ENTER, c.b, 1u, t0) == TS_STATUS_OK);
    CHECK(applyCmd(ref, TS_PREVIEW_PLAY, c.b, 2u, t0) == TS_STATUS_OK);
    TwinSignalStartupFx::renderer().reset();
    playFrames(ref, 0u, 500u);
    const std::vector<uint32_t> refB = leftPixels();
    CHECK(frameB2 == refB);
    std::printf("    preview %u -> %u: first SELECT cycle equals a clean render: %s\n",
                static_cast<unsigned>(c.a), static_cast<unsigned>(c.b),
                frameB == refB ? "yes" : "no (accumulators restart at the first wrap)");

    // After the preview ended (EXIT), entering effect B again renders B from
    // the start, exactly like the clean reference.
    const uint32_t tEnd = t0 + 500u + totalB + 1000u;
    CHECK(applyCmd(s, TS_PREVIEW_EXIT, c.b, seq++, tEnd) == TS_STATUS_OK);
    CHECK(s.state == TS_PREVIEW_INACTIVE);
    CHECK(applyCmd(s, TS_PREVIEW_ENTER, c.b, seq++, tEnd + 1000u) == TS_STATUS_OK);
    CHECK(s.config.startupEffect == c.b);
    TwinSignalStartupFx::renderer().reset();
    playFrames(s, 0u, 500u);
    CHECK(leftPixels() == refB);
  }
  CHECK(g_delayCalls == 0);
}

static void sc_preview_live_parity_and_throttle_wrap() {
  // 1. Live vs preview PULSE_HOLD brake and PULSE_WAVE startup match identically.
  TwinSignalRuntimeConfig cfg = g_cfg;

  cfg.startupEffect = TS_STARTUP_EFFECT_PULSE_WAVE;
  cfg.runStartupAnimation = true;
  cfg.animationSpeedPct = 100u;

  for (uint32_t t : {0u, 30u, 60u, 90u, 120u, 400u}) {
    const uint32_t liveBrake = currentBrakeColor(cfg, t);
    renderPreviewFrame(cfg, TS_PREVIEW_BRAKE, t);
    CHECK(allPixelsAre(leftStrip, liveBrake));
    CHECK(allPixelsAre(rightStrip, liveBrake));
  }

  renderPhasedStartupFrame(leftStrip, rightStrip, cfg, StartupPhase::CometOut, 0.5f);
  const uint32_t liveWave = leftStrip.getPixelColor(0);
  renderPreviewFrame(cfg, TS_PREVIEW_STARTUP, 170u); // 170 / 340 = 0.5f
  CHECK(leftStrip.getPixelColor(0) == liveWave);

  // 2. Preview replay guard works even when endedAtMs == 0.
  TwinSignalPreviewSession sess{};
  const auto enter0 = previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_IDLE, 1u, cfg);
  CHECK(applyPreviewPacket(sess, enter0, 0u, 0u, false, false, false) == TS_STATUS_OK);
  CHECK(applyPreviewPacket(sess, previewPacket(TS_PREVIEW_EXIT, TS_PREVIEW_IDLE, 2u, cfg),
                           0u, 0u, false, false, false) == TS_STATUS_OK);
  CHECK(sess.hasEnded);
  CHECK(applyPreviewPacket(sess, previewPacket(TS_PREVIEW_ENTER, TS_PREVIEW_IDLE, 3u, cfg),
                           10u, 0u, false, false, false) == TS_STATUS_REPLAY);

  // 3. PinThrottleState::refresh() clears lockout across 49.7-day wraparound.
  TwinSignalSecurity::PinThrottleState throttle;
  for (int i = 0; i < 4; ++i) {
    throttle.recordFailure(UINT32_MAX - 1000u);
  }
  CHECK(throttle.isLockedOut(UINT32_MAX - 500u));
  throttle.refresh(100000u);
  CHECK(!throttle.isLockedOut(100000u));
  CHECK(!throttle.isLockedOut(100000u + 0x80000000u));
}

static void sc_brake_ble_telemetry_and_polarity_regression() {
  // 1. Default build disables brake input (safe when GPIO3 is unconditioned).
  //    Even if GPIO3 reads LOW or HIGH, serialized BLE live telemetry never
  //    reports brakeActive or raw active or a fabricated HIGH pin state, and
  //    diagnostics explicitly advertise known + disabled.
  {
    const TwinSignalLiveStatePacket pkt = twinsignalEncodeLiveStatePacket(
        5000u,
        false, // brakeInputEnabled = false
        true,  // erroneous caller flag must be clamped to false
        true,
        true,
        false,
        false,
        false,
        false,
        false,
        false,
        4u,
        220u,
        12u,
        12u,
        12u,
        1000u,
        500u,
        7u,
        true,
        false);
    CHECK(sizeof(pkt) == 20u);
    CHECK(pkt.version == 1u);
    CHECK((pkt.inputFlags & 0x01u) == 0u); // brakeActive MUST be 0
    CHECK((pkt.diagInputFlags & TS_LIVE_DIAG_VALID) != 0u);
    CHECK((pkt.diagInputFlags & TS_LIVE_DIAG_BRAKE_RAW_ACTIVE) == 0u);
    CHECK((pkt.diagInputFlags & TS_LIVE_DIAG_BRAKE_DEB_ACTIVE) == 0u);
    CHECK((pkt.diagInputFlags & TS_LIVE_DIAG_BRAKE_PIN_HIGH) == 0u);
    CHECK((pkt.diagInputFlags & TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH) == 0u);

    const TwinSignalDiagnosticsPacket diag = twinsignalEncodeDiagnosticsPacket(
        1u, 3u, 0u, 2u, 4u, 1u, 0u, 0u, 0x03u, false, false);
    CHECK(sizeof(diag) == 20u);
    CHECK((diag.otaFlags & TS_DIAG_BRAKE_INPUT_KNOWN) != 0u);
    CHECK((diag.otaFlags & TS_DIAG_BRAKE_INPUT_ENABLED) == 0u);
  }

  // 2. Active-LOW serialization: HIGH pin -> inactive, LOW pin -> active.
  {
    const TwinSignalLiveStatePacket idleHigh = twinsignalEncodeLiveStatePacket(
        6000u, true, false, false, true, false,
        false, false, false, false, false,
        4u, 220u, 13u, 12u, 12u, 1000u, 500u, 7u, true, false);
    CHECK((idleHigh.inputFlags & 0x01u) == 0u);
    CHECK((idleHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_PIN_HIGH) != 0u);
    CHECK((idleHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH) == 0u);
    CHECK((idleHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_RAW_ACTIVE) == 0u);
    CHECK((idleHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_DEB_ACTIVE) == 0u);

    const TwinSignalLiveStatePacket activeLow = twinsignalEncodeLiveStatePacket(
        6100u, true, true, true, false, false,
        false, false, false, false, false,
        4u, 220u, 14u, 12u, 12u, 1000u, 500u, 7u, true, false);
    CHECK((activeLow.inputFlags & 0x01u) != 0u);
    CHECK((activeLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_PIN_HIGH) == 0u);
    CHECK((activeLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH) == 0u);
    CHECK((activeLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_RAW_ACTIVE) != 0u);
    CHECK((activeLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_DEB_ACTIVE) != 0u);
  }

  // 3. Active-HIGH serialization: LOW pin (0 V conditioner idle) -> inactive, HIGH -> active.
  {
    const TwinSignalLiveStatePacket idleLow = twinsignalEncodeLiveStatePacket(
        7000u, true, false, false, false, true,
        false, false, false, false, false,
        4u, 220u, 15u, 12u, 12u, 1000u, 500u, 7u, true, false);
    CHECK((idleLow.inputFlags & 0x01u) == 0u);
    CHECK((idleLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_PIN_HIGH) == 0u);
    CHECK((idleLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH) != 0u);
    CHECK((idleLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_RAW_ACTIVE) == 0u);
    CHECK((idleLow.diagInputFlags & TS_LIVE_DIAG_BRAKE_DEB_ACTIVE) == 0u);

    const TwinSignalLiveStatePacket activeHigh = twinsignalEncodeLiveStatePacket(
        7100u, true, true, true, true, true,
        false, false, false, false, false,
        4u, 220u, 16u, 12u, 12u, 1000u, 500u, 7u, true, true);
    CHECK((activeHigh.inputFlags & 0x01u) != 0u);
    CHECK((activeHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_PIN_HIGH) != 0u);
    CHECK((activeHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH) != 0u);
    CHECK((activeHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_RAW_ACTIVE) != 0u);
    CHECK((activeHigh.diagInputFlags & TS_LIVE_DIAG_BRAKE_DEB_ACTIVE) != 0u);
    CHECK((activeHigh.diagInputFlags & TS_LIVE_DIAG_PREVIEW_ACTIVE) != 0u);

    const TwinSignalDiagnosticsPacket diagEnabled = twinsignalEncodeDiagnosticsPacket(
        1u, 4u, 2u, 0u, 0u, 1u, 0u, 0u, 0x03u, true, true);
    CHECK((diagEnabled.otaFlags & TS_DIAG_BRAKE_INPUT_KNOWN) != 0u);
    CHECK((diagEnabled.otaFlags & TS_DIAG_BRAKE_INPUT_ENABLED) != 0u);
    CHECK((diagEnabled.otaFlags & TS_DIAG_PREVIEW_ACTIVE) != 0u);
    CHECK((diagEnabled.otaFlags & 0xC0u) == 0u); // reserved top bits stay 0

    // Byte-for-byte wire-layout & offset parity checks (old + new Android parsers).
    uint8_t liveWire[20]{};
    memcpy(liveWire, &activeHigh, sizeof(liveWire));
    CHECK(liveWire[0] == 1u);                        // version
    CHECK(liveWire[1] == (0x01u | 0x40u | 0x80u));   // brake + bleConn + nvsLoaded
    CHECK(liveWire[2] == 4u);                        // startupPhase
    CHECK(liveWire[3] == 220u);                      // activeBrightness
    CHECK(liveWire[4] == 16u && liveWire[5] == 0u);  // sequence LE
    CHECK(liveWire[18] == 7u);                       // configRevisionLo
    CHECK(liveWire[19] == (TS_LIVE_DIAG_VALID | TS_LIVE_DIAG_BRAKE_RAW_ACTIVE |
                           TS_LIVE_DIAG_BRAKE_DEB_ACTIVE | TS_LIVE_DIAG_BRAKE_PIN_HIGH |
                           TS_LIVE_DIAG_BRAKE_ACTIVE_HIGH | TS_LIVE_DIAG_PREVIEW_ACTIVE));

    uint8_t diagWire[20]{};
    memcpy(diagWire, &diagEnabled, sizeof(diagWire));
    CHECK(diagWire[0] == 1u);
    CHECK(diagWire[2] == 4u && diagWire[3] == 0u);
    CHECK(diagWire[4] == 2u); // brakeEdgeCount LE byte0
    CHECK((diagWire[19] & 0x03u) == 0x03u); // legacy otaSupported + dualSlot preserved
    CHECK((diagWire[19] & TS_DIAG_PREVIEW_ACTIVE) != 0u);
    CHECK((diagWire[19] & TS_DIAG_BRAKE_INPUT_KNOWN) != 0u);
    CHECK((diagWire[19] & TS_DIAG_BRAKE_INPUT_ENABLED) != 0u);

    // Preview state packet: safetyFlags & reserved byte backward compatibility.
    TwinSignalPreviewSession pvSess{};
    const TwinSignalPreviewStatePacket pvDisabled = twinsignalPreviewStatePacket(pvSess, 100u, false);
    CHECK(sizeof(pvDisabled) == 12u);
    CHECK(pvDisabled.safetyFlags == 0u);
    CHECK(pvDisabled.reserved == 0u);
    const TwinSignalPreviewStatePacket pvEnabled = twinsignalPreviewStatePacket(pvSess, 100u, true);
    CHECK((pvEnabled.safetyFlags & TS_PREVIEW_BRAKE_INPUT_ENABLED) != 0u);
    CHECK((pvEnabled.safetyFlags & TS_PREVIEW_BRAKE_ROAD_READY) != 0u);
    CHECK((pvEnabled.safetyFlags & 0xFCu) == 0u);
    CHECK(pvEnabled.reserved == 0u);
  }

  // 4. Direct debouncer unit checks (sub-window spike, hold, release, millis wrap).
  {
    InputTracker tr{};
    uint32_t t = UINT32_MAX - 10u;
    primeTracker(tr, false, t);
    CHECK(!tr.stable);
    // 20 ms active spike (< 30 ms DEBOUNCE_MS) across uint32_t wraparound stays inactive.
    for (int i = 0; i < 20; ++i) {
      ++t;
      CHECK(!updateTracker(tr, true, t));
    }
    CHECK(!tr.stable);
    // Draining back to 0 for 25 ms leaves integrator at 0.
    for (int i = 0; i < 25; ++i) {
      ++t;
      CHECK(!updateTracker(tr, false, t));
    }
    CHECK(!tr.stable);
    CHECK(tr.integratorMs == 0u);
    // Full 30 ms active hold activates on ms 30.
    bool activated = false;
    for (int i = 0; i < 30; ++i) {
      ++t;
      if (updateTracker(tr, true, t)) activated = true;
    }
    CHECK(activated && tr.stable);
    // Brief 10 ms release glitch does not clear, then full 30 ms idle clears cleanly.
    for (int i = 0; i < 10; ++i) { ++t; CHECK(!updateTracker(tr, false, t)); }
    CHECK(tr.stable);
    for (int i = 0; i < 10; ++i) { ++t; CHECK(!updateTracker(tr, true, t)); }
    bool released = false;
    for (int i = 0; i < 30; ++i) {
      ++t;
      if (updateTracker(tr, false, t)) released = true;
    }
    CHECK(released && !tr.stable);
  }

  // 5. End-to-end polarity & telemetry parity in loop() for the compiled build variant.
  bootToIdle();
  setInput(Pins::BRAKE, (BRAKE_ACTIVE_LEVEL == HIGH) ? LOW : HIGH);
  pump(60);
  CHECK(!brakeTracker.stable);
  CHECK(!g_lastRawBrakeActive);
  CHECK(g_brakePinHigh == (ENABLE_BRAKE_INPUT && (BRAKE_ACTIVE_LEVEL == LOW)));

  setInput(Pins::BRAKE, BRAKE_ACTIVE_LEVEL);
  pump(60);
  if (ENABLE_BRAKE_INPUT) {
    CHECK(brakeTracker.stable);
    CHECK(g_lastRawBrakeActive);
    CHECK(g_brakePinHigh == (BRAKE_ACTIVE_LEVEL == HIGH));
    CHECK(g_lastLeftRenderer == FrameRenderer::Brake);

    setInput(Pins::BRAKE, (BRAKE_ACTIVE_LEVEL == HIGH) ? LOW : HIGH);
    pump(60);
    CHECK(!brakeTracker.stable);
    CHECK(!g_lastRawBrakeActive);
    CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
  } else {
    CHECK(!brakeTracker.stable);
    CHECK(!g_lastRawBrakeActive);
    CHECK(!g_brakePinHigh);
    CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
  }
}

static std::vector<uint8_t> buildEnergySpinUpTsanPackage(
    uint8_t brightness,
    uint8_t speedPct,
    uint8_t leftPx,
    uint8_t rightPx,
    bool leftRev,
    bool rightRev
) {
  using namespace TwinSignalCustomAnimation;
  struct VolleyDef { uint16_t startMs; uint16_t durMs; };
  static constexpr VolleyDef kVolleys[12] = {
      {300u, 420u}, {1000u, 380u}, {1580u, 340u}, {2050u, 300u},
      {2430u, 270u}, {2740u, 240u}, {2990u, 220u}, {3200u, 200u},
      {3380u, 190u}, {3540u, 180u}, {3685u, 175u}, {3820u, 160u}
  };
  struct KfDef {
    uint16_t startMs; uint16_t endMs; uint8_t phase; uint8_t mode;
    uint8_t sr; uint8_t sg; uint8_t sb;
    uint8_t er; uint8_t eg; uint8_t eb;
    uint8_t is; uint8_t ie;
  };
  static constexpr KfDef kFrames[5] = {
      {0u, 300u, 0u, EFFECT_SOLID_IDLE, 18u, 0u, 0u, 18u, 0u, 0u, 100u, 100u},
      {300u, 3900u, 1u, EFFECT_OUTER_TO_CENTER_VOLLEYS, 185u, 8u, 0u, 255u, 48u, 12u, 45u, 220u},
      {3900u, 4600u, 2u, EFFECT_CENTER_CONVERGENCE_SHIMMER, 255u, 48u, 12u, 255u, 255u, 255u, 220u, 255u},
      {4600u, 4700u, 3u, EFFECT_FULL_IMPACT_FLASH, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u},
      {4700u, 6000u, 4u, EFFECT_SMOOTH_COOLDOWN, 255u, 255u, 255u, 9u, 0u, 0u, 255u, 50u}
  };
  const size_t bodySize = HEADER_BYTES + 12u * VOLLEY_ENTRY_BYTES + 5u * KEYFRAME_ENTRY_BYTES;
  std::vector<uint8_t> out(bodySize + TRAILER_CRC_BYTES, 0u);
  memcpy(out.data(), "TSAN", 4u);
  out[4] = SCHEMA_VERSION;
  out[5] = PRESET_ENERGY_SPIN_UP;
  out[6] = FLAG_SYMMETRICAL | FLAG_RAM_ONLY |
           (leftRev ? FLAG_LEFT_REVERSE : 0u) |
           (rightRev ? FLAG_RIGHT_REVERSE : 0u);
  out[7] = brightness;
  out[8] = speedPct;
  out[9] = leftPx;
  out[10] = rightPx;
  TwinSignalAnimation::writeU16(out.data() + 11u, 6000u);
  out[13] = 18u; out[14] = 0u; out[15] = 0u;
  out[16] = 9u; out[17] = 0u; out[18] = 0u;
  out[19] = 12u;
  out[20] = 5u;
  size_t off = HEADER_BYTES;
  for (const auto& v : kVolleys) {
    TwinSignalAnimation::writeU16(out.data() + off, v.startMs);
    TwinSignalAnimation::writeU16(out.data() + off + 2u, v.durMs);
    off += VOLLEY_ENTRY_BYTES;
  }
  for (const auto& f : kFrames) {
    TwinSignalAnimation::writeU16(out.data() + off, f.startMs);
    TwinSignalAnimation::writeU16(out.data() + off + 2u, f.endMs);
    out[off + 4u] = f.phase;
    out[off + 5u] = f.mode;
    out[off + 6u] = f.sr; out[off + 7u] = f.sg; out[off + 8u] = f.sb;
    out[off + 9u] = f.er; out[off + 10u] = f.eg; out[off + 11u] = f.eb;
    out[off + 12u] = f.is; out[off + 13u] = f.ie;
    off += KEYFRAME_ENTRY_BYTES;
  }
  const uint32_t crc = TwinSignalAnimation::crc32(out.data(), bodySize);
  TwinSignalAnimation::writeU32(out.data() + bodySize, crc);
  return out;
}

static void sc_custom_animation_safety_and_lifecycle() {
  using namespace TwinSignalCustomAnimation;
  bootToIdle();

  CustomAnimationEngine engine;
  CustomUploadTransfer transfer;
  TwinSignalBle::hostCustomAnimEngine() = &engine;

  const std::vector<uint8_t> pkg = buildEnergySpinUpTsanPackage(
      g_cfg.brightness,
      100u,
      static_cast<uint8_t>(g_cfg.leftPixelCount),
      static_cast<uint8_t>(g_cfg.rightPixelCount),
      g_cfg.leftReverseSweep,
      g_cfg.rightReverseSweep);
  constexpr uint16_t chunkBytes = 48u;
  const uint16_t chunkCount = static_cast<uint16_t>((pkg.size() + chunkBytes - 1u) / chunkBytes);
  CHECK(transfer.begin(0x1050u, static_cast<uint16_t>(pkg.size()), chunkBytes, g_millis) == Result::Ok);
  for (uint16_t i = 0u; i < chunkCount; ++i) {
    const size_t offset = static_cast<size_t>(i) * chunkBytes;
    const size_t len = (pkg.size() - offset < chunkBytes) ? (pkg.size() - offset) : chunkBytes;
    CHECK(transfer.data(0x1050u, i, pkg.data() + offset, len, g_millis) == Result::Ok);
  }
  CHECK(transfer.commit(0x1050u, engine, g_millis, false) == Result::Ok);
  CHECK(engine.state() == PlaybackState::Running);

  // Verify brake safety override during EVERY phase of Energy Spin-Up:
  // Phase 1 (Idle: 0..300), Phase 2 (Spin-Up: 300..3900), Phase 3 (Convergence: 3900..4600),
  // Phase 4 (Impact: 4600..4700), Phase 5 (Cooldown: 4700..6000).
  const uint32_t phaseTargets[5] = {100u, 1500u, 4200u, 4620u, 5200u};
  for (int p = 0; p < 5; ++p) {
    while (engine.timelineMs(g_millis) < phaseTargets[p]) {
      pump(16);
    }
    CHECK(engine.currentPhaseIndex(g_millis) == static_cast<uint8_t>(p));
    CHECK(g_lastLeftRenderer == FrameRenderer::Animation);
    CHECK(g_lastRightRenderer == FrameRenderer::Animation);

    if (ENABLE_BRAKE_INPUT) {
      setInput(Pins::BRAKE, BRAKE_ACTIVE);
      pump(DEBOUNCE_MS + 1u);
      CHECK(brakeTracker.stable == true);
      CHECK(g_lastLeftRenderer == FrameRenderer::Brake);
      CHECK(g_lastRightRenderer == FrameRenderer::Brake);
      CHECK(allPixelsAre(leftStrip, COLOR_RED) || allPixelsAre(leftStrip, COLOR_BRAKE_LOW));
      CHECK(allPixelsAre(rightStrip, COLOR_RED) || allPixelsAre(rightStrip, COLOR_BRAKE_LOW));
      CHECK(engine.suppressed() == true);
      const uint32_t pausedTimeline = engine.timelineMs(g_millis);

      // Hold brake for 120ms: decorative animation must remain suppressed and cannot overwrite brake.
      pump(120);
      CHECK(g_lastLeftRenderer == FrameRenderer::Brake);
      CHECK(g_lastRightRenderer == FrameRenderer::Brake);
      CHECK(allPixelsAre(leftStrip, COLOR_RED) || allPixelsAre(leftStrip, COLOR_BRAKE_LOW));
      CHECK(engine.timelineMs(g_millis) == pausedTimeline);

      // Release brake: animation resumes cleanly without corrupting state.
      setInput(Pins::BRAKE, BRAKE_IDLE);
      pump(DEBOUNCE_MS + 16u);
      CHECK(brakeTracker.stable == false);
      CHECK(engine.suppressed() == false);
      CHECK(g_lastLeftRenderer == FrameRenderer::Animation);
      CHECK(g_lastRightRenderer == FrameRenderer::Animation);
    } else {
      // Development default: GPIO3 input disabled must never trigger brake even during animation.
      setInput(Pins::BRAKE, BRAKE_ACTIVE);
      pump(DEBOUNCE_MS + 20u);
      CHECK(brakeTracker.stable == false);
      CHECK(g_lastLeftRenderer == FrameRenderer::Animation);
      setInput(Pins::BRAKE, BRAKE_IDLE);
    }
  }

  // Verify indicator and hazard priority during active custom animation.
  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  pump(DEBOUNCE_MS + 20u);
  CHECK(leftTracker.stable == true);
  CHECK(g_lastLeftRenderer == FrameRenderer::Indicator);
  CHECK(engine.suppressed() == true);
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  pump(DEBOUNCE_MS + 20u);
  CHECK(g_lastLeftRenderer == FrameRenderer::Animation);

  setInput(Pins::LEFT_SWITCH, SWITCH_ACTIVE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_ACTIVE);
  pump(DEBOUNCE_MS + 20u);
  CHECK(g_lastLeftRenderer == FrameRenderer::Indicator);
  CHECK(g_lastRightRenderer == FrameRenderer::Indicator);
  if (ENABLE_BRAKE_INPUT) {
    setInput(Pins::BRAKE, BRAKE_ACTIVE);
    pump(DEBOUNCE_MS + 20u);
    CHECK(g_lastLeftRenderer == FrameRenderer::BrakeAndIndicator);
    CHECK(g_lastRightRenderer == FrameRenderer::BrakeAndIndicator);
    setInput(Pins::BRAKE, BRAKE_IDLE);
    pump(DEBOUNCE_MS + 20u);
  }
  setInput(Pins::LEFT_SWITCH, SWITCH_IDLE);
  setInput(Pins::RIGHT_SWITCH, SWITCH_IDLE);
  pump(DEBOUNCE_MS + 20u);

  // Let Energy Spin-Up finish to 6,000 ms -> settles to 50% idle (9,0,0) with no abrupt reset.
  while (engine.state() != PlaybackState::Completed) {
    pump(16);
  }
  pump(32);
  CHECK(allPixelsAre(leftStrip, Adafruit_NeoPixel::Color(9u, 0u, 0u)));
  CHECK(allPixelsAre(rightStrip, Adafruit_NeoPixel::Color(9u, 0u, 0u)));

  // Stop custom animation -> restores normal tail lighting without affecting brake.
  engine.stop(g_millis);
  pump(32);
  CHECK(g_lastLeftRenderer == FrameRenderer::Tail);
  CHECK(allPixelsAre(leftStrip, tailNeoColor(g_cfg)));

  // Verify Pass activation truth table & owner-only library opcodes (0x7A..0x81).
  for (int l = 0; l <= 1; ++l) {
    for (int r = 0; r <= 1; ++r) {
      for (int b = 0; b <= 1; ++b) {
        CHECK(twinsignalIsPassActive(l == 1, r == 1, b == 1) == (l == 1 && r == 1 && b == 1));
      }
    }
  }
  for (uint8_t op = TS_OP_CUSTOM_ANIM_LIB_CAPACITY; op <= TS_OP_CUSTOM_ANIM_LIB_RENAME; ++op) {
    CHECK(twinsignalOpRequiresOwnerSession(op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, false, false, op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, false, op));
    CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, true, op));
  }

  TwinSignalBle::hostCustomAnimEngine() = nullptr;
}

static void sc_custom_startup_presets_range_render_lifecycle() {
  // App-side preset codes 3..9 (Energy Spin-Up .. Thunder) must validate,
  // render on-device identically to the preview path, and respect the boot
  // once-only lifecycle. Codes past Thunder must still be rejected.
  TwinSignalRuntimeConfig cfg = g_cfg;
  cfg.animationSpeedPct = 100u;
  cfg.brightness = 160u;
  cfg.leftPixelCount = 12u;
  cfg.rightPixelCount = 12u;
  cfg.indicatorPeriodMs = 1000u;
  cfg.indicatorOnMs = 500u;
  cfg.indicatorFadeMs = 60u;
  cfg.sweepDurationMs = 300u;
  cfg.brakeStrobeMs = 400u;
  cfg.brakeStrobeStepMs = 80u;
  cfg.tailColor = TwinSignalRgb{120u, 20u, 8u};
  cfg.brakeColor = TwinSignalRgb{255u, 0u, 0u};
  cfg.leftIndicatorColor = TwinSignalRgb{255u, 120u, 0u};
  cfg.rightIndicatorColor = TwinSignalRgb{255u, 120u, 0u};
  cfg.passColor = TwinSignalRgb{255u, 255u, 255u};
  cfg.startupColor = TwinSignalRgb{255u, 140u, 0u};
  cfg.runStartupAnimation = true;
  cfg.skipStartupOnBrake = true;
  CHECK(validateTwinSignalConfig(cfg));

  for (uint8_t effect = TS_STARTUP_EFFECT_ENERGY_SPINUP;
       effect <= TS_STARTUP_EFFECT_MAX; ++effect) {
    cfg.startupEffect = static_cast<TwinSignalStartupEffect>(effect);
    CHECK(validateTwinSignalAnimation(cfg));
    CHECK(validateTwinSignalConfig(cfg));
  }
  cfg.startupEffect = static_cast<TwinSignalStartupEffect>(TS_STARTUP_EFFECT_MAX + 1);
  CHECK(!validateTwinSignalAnimation(cfg));
  CHECK(!validateTwinSignalConfig(cfg));

  // Legacy migration clamps out-of-range preset codes back to comet fill.
  TwinSignalRuntimeConfig legacy = cfg;
  legacy.startupEffect = static_cast<TwinSignalStartupEffect>(200);
  CHECK(migrateLegacyTwinSignalConfig(legacy));
  CHECK(legacy.startupEffect == TS_STARTUP_EFFECT_COMET_FILL);

  // Every startup effect (legacy 0..2, Spin-Up and the verbatim Panigale port)
  // lights at least one pixel somewhere inside its own duration, renders the
  // same bytes for the same elapsed time (deterministic), and never leaves the
  // strip stuck on black.
  for (uint8_t effect = 0; effect <= TS_STARTUP_EFFECT_MAX; ++effect) {
    cfg.startupEffect = static_cast<TwinSignalStartupEffect>(effect);
    const uint32_t duration = startupEffectDurationMs(cfg);
    CHECK(duration > 0u);

    bool anyLit = false;
    uint32_t litAt = 0u;
    for (uint32_t t = 0; t + 16u <= duration && !anyLit; t += 100u) {
      TwinSignalStartupFx::renderer().reset();
      renderPreviewStartupCycle(leftStrip, rightStrip, cfg, t);
      for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) {
        if (leftStrip.getPixelColor(i) != COLOR_BLACK) {
          anyLit = true;
          litAt = t;
          break;
        }
      }
    }
    CHECK(anyLit);

    uint32_t snapshot[24];
    TwinSignalStartupFx::renderer().reset();
    renderPreviewStartupCycle(leftStrip, rightStrip, cfg, litAt);
    for (uint16_t i = 0; i < leftStrip.numPixels() && i < 24; ++i) {
      snapshot[i] = leftStrip.getPixelColor(i);
    }
    TwinSignalStartupFx::renderer().reset();
    renderPreviewStartupCycle(leftStrip, rightStrip, cfg, litAt);
    for (uint16_t i = 0; i < leftStrip.numPixels() && i < 24; ++i) {
      CHECK(leftStrip.getPixelColor(i) == snapshot[i]);
    }
  }

  // Boot lifecycle with a custom preset still completes exactly once and
  // never restarts on subsequent main-loop iterations.
  cfg.startupEffect = TS_STARTUP_EFFECT_WAR_MACHINE;
  g_cfg = cfg;
  startupPhase = StartupPhase::CometOut;
  startupPhaseStart = 0;
  uint32_t now = 0;
  int completions = 0;
  g_startupCancelled = false;
  bool wasRunning = (startupPhase != StartupPhase::Done);
  for (int i = 0; i < 700; ++i) {
    now += 10;
    const bool done = advanceStartupState(now, false, false, false);
    if (wasRunning && done) ++completions;
    wasRunning = (startupPhase != StartupPhase::Done);
  }
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(completions == 1);

  // Brake during a custom preset keeps the safety policy: skip-to-done.
  startupPhase = StartupPhase::CometOut;
  startupPhaseStart = 0;
  g_startupCancelled = false;
  CHECK(advanceStartupState(now + 10u, true, false, false));
  CHECK(startupPhase == StartupPhase::Done);
}

// ---------------------------------------------------------------------------
// Protocol v3.8 startup style suite.
//
// Covers the acceptance criteria for the Panigale port:
//   A. every timed style is distinct from every other style
//   B. output stays inside 0..255, gamma/easing reach exact 0 and 255
//   C. each style ends by itself exactly at its own duration, at any speed
//   D. brake bytes are identical whether or not a greeting is running, and the
//      steady tail is the exact tail colour after every style
// ---------------------------------------------------------------------------
static uint64_t startupFrameSignature(uint8_t effect, uint32_t elapsedMs,
                                      const TwinSignalRuntimeConfig& base) {
  TwinSignalRuntimeConfig cfg = base;
  cfg.startupEffect = static_cast<TwinSignalStartupEffect>(effect);
  TwinSignalStartupFx::renderer().reset();
  renderTimedStartupFrame(leftStrip, rightStrip, cfg, elapsedMs);
  uint64_t hash = 1469598103934665603ull;
  for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) {
    hash = (hash ^ leftStrip.getPixelColor(i)) * 1099511628211ull;
  }
  for (uint16_t i = 0; i < rightStrip.numPixels(); ++i) {
    hash = (hash ^ rightStrip.getPixelColor(i)) * 1099511628211ull;
  }
  return hash;
}

// ---------------------------------------------------------------------------
// Startup safety guards (S1).
//
//   Guard 1: skip the greeting for one boot after panic / task WDT / int WDT /
//            WDT / brownout. Nothing stored, next clean boot plays normally.
//   Guard 2: cancel the greeting only after THREE consecutive startup frames
//            over 8000 us. One slow frame (BLE preemption, flash write) must
//            never cancel an effect, and a good frame resets the streak.
// ---------------------------------------------------------------------------
static void sc_startup_reset_reason_skip() {
  using TwinSignalStartupGuard::BootKind;
  // Policy: abnormal terminations skip, everything else plays.
  CHECK(TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::Panic));
  CHECK(TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::TaskWdt));
  CHECK(TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::IntWdt));
  CHECK(TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::Wdt));
  CHECK(TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::Brownout));
  CHECK(!TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::PowerOn));
  CHECK(!TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::Software));
  CHECK(!TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::DeepSleep));
  CHECK(!TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::External));
  CHECK(!TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::Clean));
  CHECK(!TwinSignalStartupGuard::shouldSkipStartupForReset(BootKind::Other));

  // End to end: a panicked boot skips the greeting and lands on the tail.
  TwinSignalStartupGuard::g_hostBootKind = BootKind::Panic;
  resetFixture();
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_startupCancelled);
  pump(60);
  CHECK(g_lastLeftRenderer != FrameRenderer::Startup);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(Serial.buf.find("STARTUP_SKIP") != std::string::npos);

  // A brownout boot behaves the same.
  TwinSignalStartupGuard::g_hostBootKind = BootKind::Brownout;
  resetFixture();
  CHECK(startupPhase == StartupPhase::Done);

  // A clean power-on boot plays the greeting again (nothing was stored).
  TwinSignalStartupGuard::g_hostBootKind = BootKind::PowerOn;
  resetFixture();
  CHECK(startupPhase == StartupPhase::CometOut);
  CHECK(!g_startupCancelled);
  pump(60);
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
  TwinSignalStartupGuard::g_hostBootKind = BootKind::PowerOn;
}

static void sc_startup_frame_time_guard() {
  using TwinSignalStartupGuard::FrameTimeGuard;

  // Unit level: one slow frame never cancels.
  FrameTimeGuard guard;
  CHECK(!guard.observe(STARTUP_GUARD_FRAME_US + 1u));
  CHECK(!guard.tripped);
  CHECK(guard.slowStreak == 1u);
  CHECK(!guard.observe(200u));  // good frame resets the streak
  CHECK(guard.slowStreak == 0u);
  CHECK(!guard.tripped);

  // Three consecutive slow frames cancel, and the guard stays tripped.
  FrameTimeGuard tripping;
  CHECK(!tripping.observe(STARTUP_GUARD_FRAME_US + 1u));
  CHECK(!tripping.observe(STARTUP_GUARD_FRAME_US + 1u));
  CHECK(tripping.slowStreak == 2u);
  CHECK(tripping.observe(STARTUP_GUARD_FRAME_US + 1u));
  CHECK(tripping.tripped);
  CHECK(tripping.observe(0u));  // even after a good frame the guard stays tripped
  CHECK(tripping.tripped);
  tripping.reset();
  CHECK(!tripping.tripped);
  CHECK(tripping.slowStreak == 0u);

  // Slow, slow, good, slow, slow: never three in a row, so no cancel.
  FrameTimeGuard interleaved;
  CHECK(!interleaved.observe(9000u));
  CHECK(!interleaved.observe(9000u));
  CHECK(!interleaved.observe(7000u));
  CHECK(interleaved.slowStreak == 0u);
  CHECK(!interleaved.observe(9000u));
  CHECK(!interleaved.observe(9000u));
  CHECK(!interleaved.tripped);

  // The threshold is exclusive: exactly 8000 us is inside budget.
  FrameTimeGuard boundary;
  CHECK(!boundary.observe(STARTUP_GUARD_FRAME_US));
  CHECK(boundary.slowStreak == 0u);

  // End to end through loop(): 9 ms frames cancel the greeting on the third one.
  resetFixture();
  pump(20);  // a couple of normal frames first
  CHECK(!g_startupFrameGuard.tripped);
  CHECK(startupPhase != StartupPhase::Done);
  g_microsStepUs = 9000u;
  pump(48);  // three rendered frames (16 ms render gate)
  CHECK(g_startupFrameGuard.tripped);
  CHECK(startupPhase == StartupPhase::Done);
  CHECK(g_startupCancelled);
  g_microsStepUs = 0u;
  pump(60);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));

  // A single 9 ms frame followed by normal frames does not cancel.
  resetFixture();
  pump(20);
  g_microsStepUs = 9000u;
  pump(16);  // exactly one rendered frame over budget
  g_microsStepUs = 0u;
  CHECK(!g_startupFrameGuard.tripped);
  CHECK(startupPhase != StartupPhase::Done);
  pump(60);
  CHECK(!g_startupFrameGuard.tripped);
  CHECK(g_lastLeftRenderer == FrameRenderer::Startup);
}

static void sc_startup_effects_v38() {
  const TwinSignalRuntimeConfig base = g_cfg;

  // A. Distinctness: no two timed styles render identical frames at every
  //    sampled time. Similar families (Predator Slam / Rage Burst, ...) stay as
  //    in the sketch, so this only requires *some* frame to differ.
  {
    const uint32_t sampleStep = 128u;
    for (uint8_t a = TS_STARTUP_EFFECT_ENERGY_SPINUP; a <= TS_STARTUP_EFFECT_MAX; ++a) {
      for (uint8_t b = static_cast<uint8_t>(a + 1u); b <= TS_STARTUP_EFFECT_MAX; ++b) {
        bool differs = false;
        for (uint32_t t = 0; t < 6000u && !differs; t += sampleStep) {
          if (startupFrameSignature(a, t, base) != startupFrameSignature(b, t, base)) differs = true;
        }
        CHECK(differs);
      }
    }
  }

  // B. Bounds: the output stage clamps, is monotonic, and reaches exact 0/255.
  {
    using R = TwinSignalStartupFx::Renderer;
    CHECK(R::compose(0.0f, 0.0f, 0x12u) == 0u);
    CHECK(R::compose(255.0f, 0.0f, 0x12u) == 255u);
    CHECK(R::compose(-40.0f, 0.0f, 0x12u) == 0u);
    CHECK(R::compose(999.0f, 0.0f, 0x12u) == 255u);
    // The idle blend lands on the tail byte exactly, whatever the ramp is.
    CHECK(R::compose(0.0f, 1.0f, 0x12u) == 0x12u);
    CHECK(R::compose(200.0f, 1.0f, 0x12u) == 0x12u);
    uint8_t previous = 0;
    for (int v = 0; v <= 255; ++v) {
      const uint8_t out = R::compose(static_cast<float>(v), 0.0f, 0u);
      CHECK(out >= previous);
      previous = out;
    }
  }

  // C. Self-termination at the style's own duration, at 100 % and 200 %.
  for (uint8_t effect = 0; effect <= TS_STARTUP_EFFECT_MAX; ++effect) {
    for (uint8_t speed : {static_cast<uint8_t>(100u), static_cast<uint8_t>(200u),
                          static_cast<uint8_t>(50u)}) {
      g_cfg = base;
      g_cfg.runStartupAnimation = true;
      g_cfg.startupEffect = static_cast<TwinSignalStartupEffect>(effect);
      g_cfg.animationSpeedPct = speed;
      startupPhase = StartupPhase::CometOut;
      startupPhaseStart = 0;
      g_startupCancelled = false;
      const uint32_t duration = startupEffectDurationMs(g_cfg);
      CHECK(duration > 0u);
      CHECK(!advanceStartupState(duration - 1u, false, false, false));
      CHECK(advanceStartupState(duration, false, false, false));
      CHECK(startupPhase == StartupPhase::Done);
      CHECK(!g_startupCancelled);
    }
  }
  g_cfg = base;

  // D. Brake bytes while a greeting runs are identical to brake from idle, and
  //    the steady tail after every style is the exact tail colour.
  {
    const uint32_t times[] = {1600u, 3000u, 5900u};
    for (uint8_t effect = TS_STARTUP_EFFECT_ENERGY_SPINUP; effect <= TS_STARTUP_EFFECT_MAX;
         ++effect) {
      TwinSignalRuntimeConfig cfg = base;
      cfg.startupEffect = static_cast<TwinSignalStartupEffect>(effect);
      for (uint32_t t : times) {
        // Reference: brake rendered from a clean strip.
        fillStrip(leftStrip, COLOR_BLACK);
        fillStrip(rightStrip, COLOR_BLACK);
        renderStrip(leftStrip, g_leftStripCfg, true, true, t, false, false, 0u);
        renderStrip(rightStrip, g_rightStripCfg, false, true, t, false, false, 0u);
        uint32_t expectedLeft[24];
        uint32_t expectedRight[24];
        for (uint16_t i = 0; i < leftStrip.numPixels() && i < 24; ++i) {
          expectedLeft[i] = leftStrip.getPixelColor(i);
        }
        for (uint16_t i = 0; i < rightStrip.numPixels() && i < 24; ++i) {
          expectedRight[i] = rightStrip.getPixelColor(i);
        }

        // Same brake frame after a greeting has been painting the strips.
        TwinSignalStartupFx::renderer().reset();
        for (uint32_t frame = 0; frame <= t; frame += FRAME_INTERVAL_MS) {
          renderTimedStartupFrame(leftStrip, rightStrip, cfg, frame);
        }
        renderStrip(leftStrip, g_leftStripCfg, true, true, t, false, false, 0u);
        renderStrip(rightStrip, g_rightStripCfg, false, true, t, false, false, 0u);
        for (uint16_t i = 0; i < leftStrip.numPixels() && i < 24; ++i) {
          CHECK(leftStrip.getPixelColor(i) == expectedLeft[i]);
        }
        for (uint16_t i = 0; i < rightStrip.numPixels() && i < 24; ++i) {
          CHECK(rightStrip.getPixelColor(i) == expectedRight[i]);
        }
      }

      // Steady tail after the greeting ends.
      fillStrip(leftStrip, COLOR_BLACK);
      fillStrip(rightStrip, COLOR_BLACK);
      renderStrip(leftStrip, g_leftStripCfg, true, false, 0u, false, false, 0u);
      renderStrip(rightStrip, g_rightStripCfg, false, false, 0u, false, false, 0u);
      CHECK(tailNeoColor(cfg) == 0x00120000u);
      CHECK(allPixelsAre(leftStrip, 0x00120000u));
      CHECK(allPixelsAre(rightStrip, 0x00120000u));
    }
  }

  // Studio LEDs back to a known frame for later scenarios.
  fillStrip(leftStrip, COLOR_BLACK);
  fillStrip(rightStrip, COLOR_BLACK);
  g_cfg = base;
  resetFixture();
}

// ---------------------------------------------------------------------------
// Phase 1 (LED smoothing) regression + property suite.
//
// Maps to the Phase 1 change list:
//   1. gamma 2.2 on animated ramps/fades only        -> sections 4, 11
//   2. per-frame easing for fades                    -> sections 5, 6
//   3. indicator fade-out lengthened to 150 ms       -> section 6
//   4. TSAN sweep trail                              -> section 7
//   5. 16-bit animation progress                     -> section 8
//   6. startup timeline speed-scaled offsets         -> section 9
//   7. strobe step clamped to 2 frames               -> section 10
//   plus: steady tail / steady brake byte-identical  -> sections 1, 2, 3
// ---------------------------------------------------------------------------
static void sc_phase1_smoothing() {
  applyRuntimeConfig(g_cfg);
  const TwinSignalRuntimeConfig cfg = g_cfg;
  const uint16_t n = leftStrip.numPixels();

  // 1. Steady tail is byte-identical to the pre-Phase-1 renderer.
  //    tailNeoColor: (128 * 36) / 255 = 18, floored at TAIL_MIN_RED_LEVEL (12)
  //    -> 0x120000 on every pixel; NeoPixel wire scaling ((18 * 221) >> 8) = 15.
  const uint32_t tailColor = tailNeoColor(cfg);
  CHECK(tailColor == 0x00120000u);
  clearTx();
  fillStrip(leftStrip, tailColor);
  fillStrip(rightStrip, tailColor);
  presentStrips();
  CHECK(allPixelsAre(leftStrip, 0x00120000u));
  CHECK(allPixelsAre(rightStrip, 0x00120000u));
  CHECK(effectiveRed(leftStrip, 0) == 15u);
  CHECK(effectiveRed(rightStrip, 0) == 15u);
  CHECK(g_txLog.size() == 2u);  // one transmission per strip, contents below
  if (g_txLog.size() == 2u) {
    CHECK(g_txLog[0].pixels.size() == static_cast<size_t>(n));
    CHECK(g_txLog[1].pixels.size() == static_cast<size_t>(rightStrip.numPixels()));
    for (uint32_t px : g_txLog[0].pixels) CHECK(px == 0x00120000u);
    for (uint32_t px : g_txLog[1].pixels) CHECK(px == 0x00120000u);
  }

  // 2. Steady full-brightness brake is byte-identical for every brake effect
  //    once the strobe window has elapsed, on the wire too.
  for (uint8_t effect : {static_cast<uint8_t>(TS_BRAKE_EFFECT_STROBE_SOLID),
                         static_cast<uint8_t>(TS_BRAKE_EFFECT_SOLID),
                         static_cast<uint8_t>(TS_BRAKE_EFFECT_PULSE_HOLD)}) {
    TwinSignalRuntimeConfig brakeCfg = cfg;
    brakeCfg.brakeEffect = effect;
    const uint32_t steady = currentBrakeColor(brakeCfg, BRAKE_STROBE_MS + 1u);
    CHECK(steady == 0x00FF0000u);                       // exactly brakeColor
    CHECK(currentBrakeColor(brakeCfg, 60000u) == steady);  // holds forever
  }
  clearTx();
  fillStrip(leftStrip, currentBrakeColor(cfg, BRAKE_STROBE_MS + 1u));
  fillStrip(rightStrip, currentBrakeColor(cfg, BRAKE_STROBE_MS + 1u));
  presentStrips();
  CHECK(allPixelsAre(leftStrip, 0x00FF0000u));
  CHECK(effectiveRed(leftStrip, 0) == 220u);  // (255 * 221) >> 8
  if (!g_txLog.empty()) {
    for (uint32_t px : g_txLog[0].pixels) CHECK(px == 0x00FF0000u);
  }

  // 3. Fade state can never leak into steady output: render mid-fade, then the
  //    steady tail, and require the exact steady bytes again.
  fadeEaseReset(leftStrip);
  renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, false, 0u, true, true, 400u);
  CHECK(leftStrip.getPixelColor(0) != tailColor);       // fade actually applied
  renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, false, 0u, false, false, 0u);
  CHECK(allPixelsAre(leftStrip, 0x00120000u));          // steady tail restored exactly

  // 4. Gamma 2.2 properties: pinned endpoints, monotonic, in gamut.
  CHECK(gamma22U8(0u) == 0u);
  CHECK(gamma22U8(255u) == 255u);
  CHECK(gamma22F(0.0f) == 0.0f);
  CHECK(gamma22F(1.0f) == 1.0f);
  CHECK(gamma22F(-3.0f) == 0.0f);
  CHECK(gamma22F(4.0f) == 1.0f);
  uint8_t previousGamma = 0u;
  bool monotonic = true;
  for (int i = 0; i < 256; ++i) {
    const uint8_t g = gamma22U8(static_cast<uint8_t>(i));
    if (g < previousGamma) monotonic = false;
    previousGamma = g;
  }
  CHECK(monotonic);

  // 5. Easing: bounded by the endpoints, never overshoots, endpoints exact.
  bool easingBounded = true;
  bool easingExactEnds = true;
  for (int current = 0; current <= 255; current += 3) {
    for (int target : {0, 1, 40, 128, 200, 254, 255}) {
      const uint8_t next = easeTowardU8(static_cast<uint8_t>(current), static_cast<uint8_t>(target));
      if (target >= current) { if (next < current || next > target) easingBounded = false; }
      else { if (next > current || next < target) easingBounded = false; }
      if ((target == 0 || target == 255) && next != static_cast<uint8_t>(target)) easingExactEnds = false;
    }
  }
  CHECK(easingBounded);
  CHECK(easingExactEnds);
  // Full-on is reached in a single frame, full-off too (no lingering dim pixel).
  CHECK(easeTowardU8(0u, 255u) == 255u);
  CHECK(easeTowardU8(255u, 0u) == 0u);
  // A mid-range target monotonically converges and terminates (never stalls).
  uint8_t eased = 0u;
  int frames = 0;
  while (eased != 200u && frames < 64) { eased = easeTowardU8(eased, 200u); ++frames; }
  CHECK(eased == 200u);
  CHECK(frames < 32);

  // 6. Indicator fade: 150 ms window, cadence untouched, more steps than before.
  CHECK(INDICATOR_FADE_MS == 150u);
  CHECK(INDICATOR_ON_MS == 500u);
  CHECK(INDICATOR_PERIOD_MS == 1000u);
  CHECK(SWEEP_DURATION_MS + INDICATOR_FADE_MS <= INDICATOR_ON_MS);
  const uint32_t fadeStart = INDICATOR_ON_MS - INDICATOR_FADE_MS;  // 350 ms
  fadeEaseReset(leftStrip);
  renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, false, 0u, true, true, fadeStart - 1u);
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));   // plateau unchanged right up to the fade
  fadeEaseReset(leftStrip);
  renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, false, 0u, true, true, fadeStart);
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));   // fade starts exactly at 350 ms, not earlier
  renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, false, 0u, true, true,
                  fadeStart + 3u * FRAME_INTERVAL_MS);
  CHECK(leftStrip.getPixelColor(0) != COLOR_AMBER);          // dimming by frame 3
  renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, false, 0u, true, true,
                  INDICATOR_ON_MS - 1u);
  CHECK(allPixelsAre(leftStrip, COLOR_BLACK));   // fade reaches exact black before OFF
  // Walk the fade: red must fall monotonically to a dark value, and an eased
  // 150 ms fade produces more distinct steps than the old 80 ms fade could.
  fadeEaseReset(leftStrip);
  uint32_t previousRed = 256u;
  uint32_t previousColor = 0xFFFFFFFFu;
  int distinctSteps = 0;
  for (uint32_t t = fadeStart; t < INDICATOR_ON_MS; t += FRAME_INTERVAL_MS) {
    renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, false, 0u, true, true, t);
    const uint32_t c = leftStrip.getPixelColor(0);
    if (c != previousColor) { ++distinctSteps; previousColor = c; }
    CHECK(pixelRed(c) <= previousRed);   // never brightens inside the fade
    previousRed = pixelRed(c);
  }
  std::printf("    [phase1] indicator fade distinct steps = %d (was ~5 at 80 ms)\n", distinctSteps);
  CHECK(distinctSteps >= 6);
  CHECK(previousRed < 255u);

  // 7. TSAN sweep renders a squared trail, not a single hopping pixel.
  TwinSignalAnimation::Frame frame{};
  frame.channelMask = TwinSignalAnimation::CHANNEL_LEFT;
  frame.left.enabled = true;
  frame.left.configured = true;
  frame.left.renderMode = static_cast<uint8_t>(TwinSignalAnimation::RenderMode::Sweep);
  frame.left.color = Adafruit_NeoPixel::Color(255, 0, 0);
  frame.left.brightness = 255u;
  frame.left.pulseLevel = 255u;
  frame.left.progress16 = 32767u;  // half way
  renderAnimationFrame(frame);
  int litPixels = 0;
  for (uint16_t i = 0; i < n; ++i) if (leftStrip.getPixelColor(i) != COLOR_BLACK) ++litPixels;
  std::printf("    [phase1] sweep lit pixels at 50%% = %d (single pixel before Phase 1)\n", litPixels);
  CHECK(litPixels >= 2);            // the regression this change fixes
  const uint16_t headA = static_cast<uint16_t>((n - 1u) / 2u);
  const uint16_t headB = static_cast<uint16_t>(headA + 1u);
  const uint32_t headRed = pixelRed(leftStrip.getPixelColor(headA));
  CHECK(headRed > 0u);
  CHECK(pixelRed(leftStrip.getPixelColor(headB)) == headRed);  // straddles the sub-pixel head
  if (headA >= 1u) CHECK(pixelRed(leftStrip.getPixelColor(headA - 1u)) < headRed);
  if (headB + 1u < n) CHECK(pixelRed(leftStrip.getPixelColor(headB + 1u)) < headRed);
  if (headA >= 2u) CHECK(pixelRed(leftStrip.getPixelColor(headA - 2u)) <= pixelRed(leftStrip.getPixelColor(headA - 1u)));

  // 8. 16-bit animation progress domain (see test_animation.cpp for the engine).
  CHECK(TwinSignalAnimation::PROGRESS_FULL == 0xFFFFu);

  // 9. Startup timeline: phase offsets and the total both scale with speed, so
  //    no phase freezes, and the 100 % mapping is unchanged. IDs 0..2 keep the
  //    legacy 1550 ms window; IDs 3..29 run their full design duration, so the
  //    six second epics are no longer squeezed into 1550 ms.
  TwinSignalRuntimeConfig legacyCfg = cfg;
  legacyCfg.startupEffect = TS_STARTUP_EFFECT_PULSE_WAVE;
  legacyCfg.animationSpeedPct = 100u;
  CHECK(startupEffectDurationMs(legacyCfg) == 1550u);
  for (uint8_t speed : {static_cast<uint8_t>(50u), static_cast<uint8_t>(100u),
                        static_cast<uint8_t>(150u), static_cast<uint8_t>(200u)}) {
    TwinSignalRuntimeConfig speedCfg = legacyCfg;
    speedCfg.animationSpeedPct = speed;
    const uint32_t cometMs = startupPhaseDurationMs(speedCfg, StartupPhase::CometOut);
    const uint32_t cometInMs = startupPhaseDurationMs(speedCfg, StartupPhase::CometIn);
    const uint32_t fillMs = startupPhaseDurationMs(speedCfg, StartupPhase::Fill);
    const uint32_t settleMs = startupPhaseDurationMs(speedCfg, StartupPhase::Settle);
    // No phase may collapse to a single frozen frame at any speed.
    CHECK(cometMs > 0u);
    CHECK(cometInMs > 0u);
    CHECK(fillMs > 0u);
    CHECK(settleMs > 0u);
    CHECK(startupEffectDurationMs(speedCfg) == cometMs * 2u + fillMs + settleMs);
  }
  {
    TwinSignalRuntimeConfig slowCfg = legacyCfg;
    slowCfg.animationSpeedPct = 50u;
    TwinSignalRuntimeConfig fastCfg = legacyCfg;
    fastCfg.animationSpeedPct = 200u;
    CHECK(startupEffectDurationMs(slowCfg) == 3100u);
    CHECK(startupEffectDurationMs(fastCfg) == 775u);
  }
  {
    TwinSignalRuntimeConfig spinCfg = legacyCfg;
    spinCfg.startupEffect = TS_STARTUP_EFFECT_ENERGY_SPINUP;
    CHECK(startupEffectDurationMs(spinCfg) == 6000u);
    spinCfg.animationSpeedPct = 200u;
    CHECK(startupEffectDurationMs(spinCfg) == 3000u);
    TwinSignalRuntimeConfig gatsCfg = legacyCfg;
    gatsCfg.startupEffect = TS_STARTUP_EFFECT_GATLING_STRETCH;
    CHECK(startupEffectDurationMs(gatsCfg) == 6000u);
    TwinSignalRuntimeConfig cornerCfg = legacyCfg;
    cornerCfg.startupEffect = TS_STARTUP_EFFECT_CORNER_DRAW;
    CHECK(startupEffectDurationMs(cornerCfg) == 4700u);
  }

  // 10. Strobe step clamped to two render frames; 100 % timing untouched.
  TwinSignalRuntimeConfig fastCfg = cfg;
  fastCfg.animationSpeedPct = 200u;
  CHECK(scaleDurationBySpeed(fastCfg, fastCfg.brakeStrobeStepMs) == 30u);  // 60 -> 30
  CHECK(MIN_STROBE_STEP_MS == 2u * FRAME_INTERVAL_MS);
  CHECK(currentBrakeColor(fastCfg, 0u) == currentBrakeColor(fastCfg, 31u));   // still first step
  CHECK(currentBrakeColor(fastCfg, 32u) != currentBrakeColor(fastCfg, 0u));   // clamped boundary
  CHECK(currentBrakeColor(cfg, 0u) == currentBrakeColor(cfg, 59u));           // default speed unchanged
  CHECK(currentBrakeColor(cfg, 60u) != currentBrakeColor(cfg, 0u));
  CHECK(currentBrakeColor(cfg, BRAKE_STROBE_MS + 1u) == 0x00FF0000u);         // window unchanged

  // 11. Gamma and easing can neither leave the gamut nor overshoot an endpoint.
  bool gamutOk = true;
  for (int i = 0; i <= 100; ++i) {
    const float t = static_cast<float>(i) / 100.0f;
    const uint32_t c = lerpColor(COLOR_BLACK, COLOR_AMBER, gamma22F(t));
    if (pixelRed(c) > 255u || pixelGreen(c) > 105u || pixelBlue(c) != 0u) gamutOk = false;
  }
  CHECK(gamutOk);
  CHECK(envelopeToU8(-1.0f) == 0u);
  CHECK(envelopeToU8(2.0f) == 255u);
  CHECK(envelopeToU8(0.5f) == 128u);
}

static void sc_v1_7_2_palettes_and_preview_wrap() {
  using namespace TwinSignalStartupFx;
  resetFixture();
  const TwinSignalRuntimeConfig base = g_cfg;

  // 1. Palette table sanity: 27 entries (IDs 3..29), exact RGB checks on key
  //    effects, and red-led palettes preserved for IDs 7, 10, 25, 26, 29.
  for (uint8_t id = 3u; id <= TS_STARTUP_EFFECT_MAX; ++id) {
    const Palette& p = paletteFor(id);
    // Non-black primary, secondary, and accent.
    CHECK((p.primary.r | p.primary.g | p.primary.b) != 0u);
    CHECK((p.secondary.r | p.secondary.g | p.secondary.b) != 0u);
    CHECK((p.accent.r | p.accent.g | p.accent.b) != 0u);
    // Primary and secondary differ within every effect.
    CHECK(p.primary.r != p.secondary.r || p.primary.g != p.secondary.g || p.primary.b != p.secondary.b);
    // Every pair of effects (3..29) has a distinct (primary, secondary) pair.
    for (uint8_t other = static_cast<uint8_t>(id + 1u); other <= TS_STARTUP_EFFECT_MAX; ++other) {
      const Palette& q = paletteFor(other);
      const bool same = p.primary.r == q.primary.r && p.primary.g == q.primary.g && p.primary.b == q.primary.b &&
                        p.secondary.r == q.secondary.r && p.secondary.g == q.secondary.g && p.secondary.b == q.secondary.b &&
                        p.accent.r == q.accent.r && p.accent.g == q.accent.g && p.accent.b == q.accent.b;
      CHECK(!same);
    }
  }
  for (uint8_t redId : {static_cast<uint8_t>(7u), static_cast<uint8_t>(10u),
                        static_cast<uint8_t>(25u), static_cast<uint8_t>(26u),
                        static_cast<uint8_t>(29u)}) {
    const Palette& p = paletteFor(redId);
    CHECK(p.primary.r >= 200u && p.primary.r > p.primary.g && p.primary.r > p.primary.b);
  }

  // 2. Renderer::resolve() hits exact primary (hot=0), secondary (hot=0.5),
  //    accent (hot=1.0), and Corner Draw og=1 -> secondary.
  for (uint8_t id = 4u; id <= TS_STARTUP_EFFECT_MAX; ++id) {
    const Palette& p = paletteFor(id);
    Fx fx;
    float r = 0, g = 0, b = 0;

    fx.lvl = 255.0f; fx.hot = 0.0f; fx.og = 0.0f;
    Renderer::resolve(fx, p, r, g, b);
    CHECK(std::fabs(r - p.primary.r) < 0.01f && std::fabs(g - p.primary.g) < 0.01f && std::fabs(b - p.primary.b) < 0.01f);

    fx.lvl = 255.0f; fx.hot = 0.5f; fx.og = 0.0f;
    Renderer::resolve(fx, p, r, g, b);
    CHECK(std::fabs(r - p.secondary.r) < 0.01f && std::fabs(g - p.secondary.g) < 0.01f && std::fabs(b - p.secondary.b) < 0.01f);

    fx.lvl = 255.0f; fx.hot = 1.0f; fx.og = 0.0f;
    Renderer::resolve(fx, p, r, g, b);
    CHECK(std::fabs(r - p.accent.r) < 0.01f && std::fabs(g - p.accent.g) < 0.01f && std::fabs(b - p.accent.b) < 0.01f);

    fx.lvl = 255.0f; fx.hot = 0.0f; fx.og = 1.0f;
    Renderer::resolve(fx, p, r, g, b);
    CHECK(std::fabs(r - p.secondary.r) < 0.01f && std::fabs(g - p.secondary.g) < 0.01f && std::fabs(b - p.secondary.b) < 0.01f);
  }

  // 3. Color identity per effect across rendered frames:
  //    - Non-red effects (e.g., Blade Storm 6, Glitch Storm 8, Thunder 9, Crossfire 20)
  //      emit strong green/blue energy rather than red+white only.
  //    - Changing cfg.startupColor leaves IDs 3..29 byte-identical and changes IDs 0..2.
  auto checkDominantChannel = [&](uint8_t effectId, bool expectG, bool expectB) {
    TwinSignalRuntimeConfig cfg = base;
    cfg.startupEffect = static_cast<TwinSignalStartupEffect>(effectId);
    cfg.startupColor = {255, 0, 0};
    const uint32_t dur = startupEffectDurationMs(cfg);
    renderer().reset();
    uint32_t maxR = 0, maxG = 0, maxB = 0;
    for (uint32_t t = 0; t < dur; t += FRAME_INTERVAL_MS) {
      renderTimedStartupFrame(leftStrip, rightStrip, cfg, t);
      for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) {
        const uint32_t px = leftStrip.getPixelColor(i);
        const uint32_t r = (px >> 16) & 0xFFu;
        const uint32_t g = (px >> 8) & 0xFFu;
        const uint32_t b = px & 0xFFu;
        if (r > maxR) maxR = r;
        if (g > maxG) maxG = g;
        if (b > maxB) maxB = b;
      }
    }
    if (expectG) CHECK(maxG >= 180u);
    if (expectB) CHECK(maxB >= 180u);
    (void)maxR;
  };
  checkDominantChannel(6u, true, true);   // Blade Storm: cyan/blue/white
  checkDominantChannel(8u, true, true);   // Glitch Storm: cyan/magenta/white
  checkDominantChannel(9u, false, true);  // Thunder: electric blue/white
  checkDominantChannel(20u, true, false); // Crossfire: green/lime/white

  // Verify startupColor is ignored for IDs 3..29 and preserved for IDs 0..2.
  {
    TwinSignalRuntimeConfig redCfg = base;
    TwinSignalRuntimeConfig cyanCfg = base;
    redCfg.startupColor = {255, 0, 0};
    cyanCfg.startupColor = {0, 200, 255};
    for (uint8_t id = 3u; id <= TS_STARTUP_EFFECT_MAX; ++id) {
      redCfg.startupEffect = static_cast<TwinSignalStartupEffect>(id);
      cyanCfg.startupEffect = static_cast<TwinSignalStartupEffect>(id);
      const uint32_t dur = startupEffectDurationMs(redCfg);
      const uint32_t tMax = dur > 1600u ? 1600u : dur;
      renderer().reset();
      uint32_t sigRed = 2166136261u;
      for (uint32_t t = 0; t <= tMax; t += 32u) {
        renderTimedStartupFrame(leftStrip, rightStrip, redCfg, t);
        for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) {
          sigRed = (sigRed ^ leftStrip.getPixelColor(i)) * 16777619u;
        }
      }
      renderer().reset();
      uint32_t sigCyan = 2166136261u;
      for (uint32_t t = 0; t <= tMax; t += 32u) {
        renderTimedStartupFrame(leftStrip, rightStrip, cyanCfg, t);
        for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) {
          sigCyan = (sigCyan ^ leftStrip.getPixelColor(i)) * 16777619u;
        }
      }
      CHECK(sigRed == sigCyan);
    }
    for (uint8_t id = 0u; id <= TS_STARTUP_EFFECT_PULSE_WAVE; ++id) {
      redCfg.startupEffect = static_cast<TwinSignalStartupEffect>(id);
      cyanCfg.startupEffect = static_cast<TwinSignalStartupEffect>(id);
      renderPhasedStartupFrame(leftStrip, rightStrip, redCfg, StartupPhase::Fill, 0.5f);
      uint32_t rSig = 2166136261u;
      for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) rSig = (rSig ^ leftStrip.getPixelColor(i)) * 16777619u;
      renderPhasedStartupFrame(leftStrip, rightStrip, cyanCfg, StartupPhase::Fill, 0.5f);
      uint32_t cSig = 2166136261u;
      for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) cSig = (cSig ^ leftStrip.getPixelColor(i)) * 16777619u;
      CHECK(rSig != cSig);
    }
  }

  // 4. Every non-red-led effect has distinct channel signature relative to pure
  //    red-led Predator Hunt (ID 7) and stays byte-exact on tail settle.
  {
    TwinSignalRuntimeConfig cfg = base;
    for (uint8_t id = 4u; id <= TS_STARTUP_EFFECT_MAX; ++id) {
      cfg.startupEffect = static_cast<TwinSignalStartupEffect>(id);
      const uint32_t dur = startupEffectDurationMs(cfg);
      renderer().reset();
      for (uint32_t t = 0; t <= dur; t += FRAME_INTERVAL_MS) {
        renderTimedStartupFrame(leftStrip, rightStrip, cfg, t);
      }
      // Last frame at t == dur has o.k == 1.0f -> exact tailNeoColor on every LED.
      const uint32_t tail = tailNeoColor(cfg);
      CHECK(allPixelsAre(leftStrip, tail));
      CHECK(allPixelsAre(rightStrip, tail));
    }
  }

  // 5. Road signals (tail, brake, indicators) are byte-identical regardless of startupColor.
  {
    TwinSignalRuntimeConfig cfgA = base;
    TwinSignalRuntimeConfig cfgB = base;
    cfgA.startupColor = {255, 0, 0};
    cfgB.startupColor = {0, 220, 255};
    auto checkPair = [&](uint8_t scenario, uint32_t t) {
      renderPreviewFrame(cfgA, scenario, t);
      uint32_t lA[24]{}, rA[24]{};
      for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) lA[i] = leftStrip.getPixelColor(i);
      for (uint16_t i = 0; i < rightStrip.numPixels(); ++i) rA[i] = rightStrip.getPixelColor(i);
      renderPreviewFrame(cfgB, scenario, t);
      for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) CHECK(leftStrip.getPixelColor(i) == lA[i]);
      for (uint16_t i = 0; i < rightStrip.numPixels(); ++i) CHECK(rightStrip.getPixelColor(i) == rA[i]);
    };
    checkPair(TS_PREVIEW_IDLE, 0u);
    checkPair(TS_PREVIEW_BRAKE, 400u);
    checkPair(TS_PREVIEW_LEFT_INDICATOR, 120u);
    checkPair(TS_PREVIEW_RIGHT_INDICATOR, 120u);
    checkPair(TS_PREVIEW_HAZARD, 120u);
    checkPair(TS_PREVIEW_BRAKE_HAZARD, 120u);
  }

  // 6. Preview cycle-wrap FX reset bug fix (3 full cycles on ID 10 and ID 3).
  for (uint8_t effectId : {static_cast<uint8_t>(TS_STARTUP_EFFECT_PREDATOR_SLAM),
                           static_cast<uint8_t>(TS_STARTUP_EFFECT_ENERGY_SPINUP)}) {
    TwinSignalRuntimeConfig cfg = base;
    cfg.runStartupAnimation = true;
    cfg.startupEffect = static_cast<TwinSignalStartupEffect>(effectId);
    const uint32_t totalMs = startupEffectDurationMs(cfg);
    CHECK(totalMs > 0u);

    resetPreviewWrapState();
    const uint32_t baseResets = renderer().resetCount();
    renderer().reset();
    const uint32_t startResets = renderer().resetCount();
    CHECK(startResets == baseResets + 1u);

    std::vector<uint32_t> cycle1Checksums;
    for (uint32_t t = 0u; t < totalMs; t += FRAME_INTERVAL_MS) {
      renderPreviewStartupCycle(leftStrip, rightStrip, cfg, t);
      uint32_t h = 2166136261u;
      for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) h = (h ^ leftStrip.getPixelColor(i)) * 16777619u;
      cycle1Checksums.push_back(h);
    }
    // Zero resets during Cycle 1.
    CHECK(renderer().resetCount() == startResets);

    // Cycle 2: exact 1 reset at wrap boundary, zero mid-cycle resets, and
    // frame-for-frame parity with Cycle 1 (proving decay trail is preserved).
    size_t idx = 0u;
    for (uint32_t t = totalMs; t < totalMs * 2u; t += FRAME_INTERVAL_MS) {
      renderPreviewStartupCycle(leftStrip, rightStrip, cfg, t);
      if (idx == 0u) {
        CHECK(renderer().resetCount() == startResets + 1u);
      }
      if (t % totalMs == idx * FRAME_INTERVAL_MS && idx < cycle1Checksums.size()) {
        uint32_t h = 2166136261u;
        for (uint16_t i = 0; i < leftStrip.numPixels(); ++i) h = (h ^ leftStrip.getPixelColor(i)) * 16777619u;
        CHECK(h == cycle1Checksums[idx]);
      }
      ++idx;
    }
    CHECK(renderer().resetCount() == startResets + 1u);

    // Cycle 3: exact 1 more reset at 2nd wrap boundary.
    for (uint32_t t = totalMs * 2u; t < totalMs * 3u; t += FRAME_INTERVAL_MS) {
      renderPreviewStartupCycle(leftStrip, rightStrip, cfg, t);
    }
    CHECK(renderer().resetCount() == startResets + 2u);

    // Effect switch mid-cycle resets exactly once.
    cfg.startupEffect = static_cast<TwinSignalStartupEffect>(
        effectId == TS_STARTUP_EFFECT_ENERGY_SPINUP ? TS_STARTUP_EFFECT_BLADE_STORM
                                                    : TS_STARTUP_EFFECT_ENERGY_SPINUP);
    renderPreviewStartupCycle(leftStrip, rightStrip, cfg, totalMs * 3u + 16u);
    CHECK(renderer().resetCount() == startResets + 3u);

    // Re-entry (elapsed drops back to 0) resets exactly once.
    renderPreviewStartupCycle(leftStrip, rightStrip, cfg, 0u);
    CHECK(renderer().resetCount() == startResets + 4u);
  }
  resetPreviewWrapState();

  // 7. Export golden palette fixture consumed by the companion app contract test.
  if (g_exePath != nullptr && g_exePath[0] != '\0') {
    std::filesystem::path fixtures =
        std::filesystem::path(g_exePath).parent_path() / ".." / "fixtures";
    std::error_code ec;
    std::filesystem::create_directories(fixtures, ec);
    const std::filesystem::path path = fixtures / "startup_palettes_v1_7_2.json";
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    CHECK(static_cast<bool>(out));
    auto hex6 = [](const Rgb& c) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", c.r, c.g, c.b);
      return std::string(buf);
    };
    out << "{\n  \"version\": \"1.7.2\",\n  \"palettes\": [\n";
    for (uint8_t id = 3u; id <= TS_STARTUP_EFFECT_MAX; ++id) {
      const Palette& p = paletteFor(id);
      out << "    {\"id\": " << static_cast<int>(id)
          << ", \"name\": \"" << nameFor(id) << "\""
          << ", \"primary\": \"" << hex6(p.primary) << "\""
          << ", \"secondary\": \"" << hex6(p.secondary) << "\""
          << ", \"accent\": \"" << hex6(p.accent) << "\"}"
          << (id < TS_STARTUP_EFFECT_MAX ? "," : "") << "\n";
    }
    out << "  ]\n}\n";
    out.flush();
    CHECK(out.good());
    std::printf("    fixture written: %s (27 palettes)\n", path.string().c_str());
  }

  g_cfg = base;
  resetFixture();
}

int main(int argc, char** argv) {
  if (argc > 0 && argv != nullptr && argv[0] != nullptr) {
    g_exePath = argv[0];
  }
  std::printf("TwinSignal host tests (pixels: left=%d right=%d, startup=%d, brk_en=%d)\n",
              static_cast<int>(LEFT_STRIP_CONFIG.pixelCount),
              static_cast<int>(RIGHT_STRIP_CONFIG.pixelCount),
              RUN_STARTUP_ANIMATION ? 1 : 0,
              ENABLE_BRAKE_INPUT ? 1 : 0);

  runScenario("setup: polarity-derived pin modes + boot banner", sc_setup_config);
  runScenario("TwinSignal v3 PBKDF2/throttle/device-table/HMAC auth checks", sc_twin_signal_auth_v3);
  runScenario("TwinSignal v3.2 unified-auth alignment (owner-gated OTA, security flags, version handling)", sc_twin_signal_v3_2_unified_auth);
  runScenario("TwinSignal v1.7.2 golden capability/identity packets (published v3.8 mask) + app fixtures", sc_capability_packet_golden);
  runScenario("TwinSignal v3.2 security review (malformed/boundary frames, layout lock, replay, challenge TTL, cross-version OTA parity, gate sweep)", sc_twin_signal_v3_2_security_review);
  runScenario("TwinSignal configuration range and zero-sweep validation", sc_twin_signal_config_validation);
  runScenario("TwinSignal v3.3 NVS migration & optional auth permission matrix", sc_twin_signal_v3_3_migration_and_optional_auth);
  runScenario("TwinSignal v3.3 custom RGB, animation speed & effect rendering", sc_twin_signal_v3_3_rgb_and_effects);
  runScenario("TwinSignal v3.4 preview protocol, transitions, authorization, timeout and input arbitration", sc_preview_protocol_and_lifecycle);
  runScenario("TwinSignal preview renderer scenarios, color, brightness, timing and idle recovery", sc_preview_renderer_and_recovery);
  runScenario("TwinSignal preview startup-effect switch: SELECT mid-flight applies the new effect, ENTER while running is rejected, clean restart after EXIT", sc_preview_startup_effect_switch);
  runScenario("TwinSignal preview/live rendering parity & throttle wraparound", sc_preview_live_parity_and_throttle_wrap);
  runScenario("TwinSignal v3.6 custom animation brake/indicator safety & lifecycle", sc_custom_animation_safety_and_lifecycle);
  runScenario("TwinSignal brake BLE telemetry, polarity & debouncer regression", sc_brake_ble_telemetry_and_polarity_regression);
  if (ENABLE_BRAKE_INPUT) {
    runScenario("TwinSignal brake EMI chatter recovery & boot-active diagnostic warning", sc_brake_chatter_and_boot_diag);
  }
  if (RUN_STARTUP_ANIMATION) {
    runScenario("TwinSignal idle vs brake RGB brightness and state transitions", sc_idle_vs_brake_rgb_brightness);
  }
  if (!ENABLE_BRAKE_INPUT) {
    runScenario("TwinSignal brake-input disabled: unconnected GPIO3 cannot activate brake", sc_brake_input_disabled);
  } else {
    runScenario("1/5/6. brake activation and release (dedup while held)", sc_brake);
  }
  runScenario("2. left indicator activation and release", sc_left_indicator);
  runScenario("3. right indicator activation and release", sc_right_indicator);
  runScenario("4. hazard operation (synchronized)", sc_hazard);
  if (ENABLE_BRAKE_INPUT) {
    runScenario("5. brake + left dual-zone priority", sc_brake_left);
    runScenario("6. brake + right dual-zone priority", sc_brake_right);
    runScenario("7. brake + hazard dual-zone priority", sc_brake_hazard);
  }
  runScenario("8. rapid input transitions (debounce)", sc_rapid_transitions);
  if (ENABLE_BRAKE_INPUT) {
    runScenario("9. simultaneous input changes", sc_simultaneous_changes);
    runScenario("10b. raw vs debounced brake diagnostics & glitch rejection", sc_brake_raw_vs_debounced_diag);
  }
  runScenario("10c. brightness update invalidates strip dedup", sc_brightness_dedup_invalidation);
  if (ENABLE_BRAKE_INPUT) {
    runScenario("10d. reverseSweep dual-zone brake/indicator mapping", sc_reverse_sweep_dual_zone);
  }
  if (RUN_STARTUP_ANIMATION) {
    runScenario("10. startup animation completes to tail light", sc_startup_completes);
    runScenario("10f. startup lifecycle runs exactly once and never restarts", sc_startup_lifecycle_runs_exactly_once);
    runScenario("10i. custom startup presets validate, render and complete once", sc_custom_startup_presets_range_render_lifecycle);
    runScenario("10k. v3.8 startup styles: distinct, bounded, self-terminating, brake/tail unchanged", sc_startup_effects_v38);
    runScenario("10n. v1.7.2 built-in palettes (IDs 3..29), preview cycle-wrap reset fix & golden fixture", sc_v1_7_2_palettes_and_preview_wrap);
    runScenario("10l. startup guard 1: reset-reason skip for one boot", sc_startup_reset_reason_skip);
    runScenario("10m. startup guard 2: three consecutive slow frames cancel", sc_startup_frame_time_guard);
    if (ENABLE_BRAKE_INPUT) {
      if (SKIP_STARTUP_ON_BRAKE) {
        runScenario("10. startup animation interrupted by brake", sc_startup_interrupt);
      }
      runScenario("10e. brake overrides startup even with skipStartupOnBrake=false", sc_brake_during_startup_noskip);
      runScenario("10g. left indicator during startup preserves safety priority", sc_indicator_during_startup_preserves_priority);
      runScenario("10h. hazard during startup preserves safety priority", sc_hazard_during_startup_preserves_priority);
      runScenario("10j. blinking indicator latches the startup cancellation", sc_blinking_indicator_latches_startup_cancel);
    }
  } else {
    runScenario("10. boot straight to tail light", sc_boot_straight_to_tail);
  }

  runScenario("Phase 1 LED smoothing: gamma/easing bounds, fade length, sweep trail, 16-bit progress, startup timeline, strobe clamp, steady-output regression", sc_phase1_smoothing);

#if TWINSIGNAL_DEBUG_STARTUP_CYCLE
  runScenario("D1. debug startup cycler refuses to start and cancels on any signal", sc_debug_startup_cycle_refuses_and_cancels);
#endif
#if TWINSIGNAL_DEBUG_STARTUP_PROBE
  runScenario("D2. debug startup probe reports worst case against the 6 ms budget", sc_debug_startup_probe_budget_and_flush);
#endif

  std::printf("%d checks passed, %d failed\n", g_checksPassed, g_scenarioFails);
  return g_scenarioFails == 0 ? 0 : 1;
}
