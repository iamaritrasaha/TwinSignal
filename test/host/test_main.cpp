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
//  12. LED count boundaries                  (variant builds 1/1, 7/33, 60/60 px)
//  plus: polarity-derived pin modes, non-blocking operation (no delay()),
//        transmission dedup, brightness/config refresh, dual-zone brake priority,
//        raw vs debounced brake diagnostics, RUN_STARTUP_ANIMATION=false boot path,
//        and Protocol v3 PBKDF2/throttle/device-table/HMAC-session security tests.

#include "Arduino.h"
#include "Adafruit_NeoPixel.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// --- shim glue ---------------------------------------------------------------
SerialShim Serial;
uint32_t g_millis = 0;
uint32_t g_delayCalls = 0;
uint8_t g_pinMode[32] = {0};
uint8_t g_pinLevel[32] = {0};
std::vector<TxRecord> g_txLog;

void Adafruit_NeoPixel::show() {
  g_txLog.push_back(TxRecord{g_millis, static_cast<uint8_t>(_pin), _pixels});
}

// --- firmware under test -----------------------------------------------------
#include "../../TwinSignal.ino"
#include "../../src/twinsignal_auth_session.h"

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
  for (int i = 0; i < 32; ++i) { g_pinMode[i] = 0; g_pinLevel[i] = LOW; }
  g_pinLevel[Pins::BRAKE] = BRAKE_IDLE;
  g_pinLevel[Pins::LEFT_SWITCH] = SWITCH_IDLE;
  g_pinLevel[Pins::RIGHT_SWITCH] = SWITCH_IDLE;
  g_pinLevel[Pins::BOOT_BUTTON] = HIGH;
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
  brakeTracker = InputTracker{false, false, 0};
  leftTracker = InputTracker{false, false, 0};
  rightTracker = InputTracker{false, false, 0};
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
  CHECK(g_pinMode[Pins::BRAKE] == ((BRAKE_ACTIVE_LEVEL == LOW) ? INPUT_PULLUP : INPUT_PULLDOWN));
  CHECK(g_pinMode[Pins::LEFT_SWITCH] == ((SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP));
  CHECK(g_pinMode[Pins::RIGHT_SWITCH] == ((SWITCH_ACTIVE_LEVEL == HIGH) ? INPUT_PULLDOWN : INPUT_PULLUP));
  CHECK(g_pinMode[Pins::BOOT_BUTTON] == INPUT_PULLUP);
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

  // 3. AuthorizedDeviceTable limits, updates, label sanitization, revocation.
  {
    AuthorizedDeviceTable table;
    uint8_t ids[MAX_DEVICES + 1][CLIENT_ID_BYTES]{};
    uint8_t key[KEY_BYTES]{};
    memset(key, 0x3C, sizeof(key));
    for (size_t i = 0; i <= MAX_DEVICES; ++i) {
      memset(ids[i], static_cast<uint8_t>(i + 1), CLIENT_ID_BYTES);
    }
    for (size_t i = 0; i < MAX_DEVICES; ++i) {
      const char* lbl = "Phone\x01Test";
      CHECK(table.upsert(ids[i], static_cast<uint8_t>(strlen(lbl)),
                         reinterpret_cast<const uint8_t*>(lbl), key));
    }
    CHECK(table.count() == MAX_DEVICES);
    // 9th unique clientId is rejected when full.
    CHECK(!table.upsert(ids[MAX_DEVICES], 3, reinterpret_cast<const uint8_t*>("New"), key));
    // Re-pairing existing device succeeds without consuming another slot.
    CHECK(table.upsert(ids[2], 7, reinterpret_cast<const uint8_t*>("MyPhone"), key));
    CHECK(table.count() == MAX_DEVICES);
    const int slot2 = table.findSlot(ids[2]);
    CHECK(slot2 >= 0);
    CHECK(table.getSlot(static_cast<size_t>(slot2))->labelLen == 7);
    // Revoke one slot opens capacity; revokeOthers leaves only caller.
    CHECK(table.revoke(ids[0]));
    CHECK(table.count() == MAX_DEVICES - 1);
    CHECK(table.upsert(ids[MAX_DEVICES], 3, reinterpret_cast<const uint8_t*>("New"), key));
    CHECK(table.count() == MAX_DEVICES);
    CHECK(table.revokeOthers(ids[2]) == MAX_DEVICES - 1);
    CHECK(table.count() == 1);
    CHECK(table.findSlot(ids[2]) >= 0);
  }

  // 4. AuthSession v3 token auth, challenge TTL, same-conn PIN change preservation, MAC/anti-replay.
  {
    AuthSession session;
    const uint8_t deviceId[DEVICE_ID_BYTES] = {0x11,0x22,0x33,0x44,0x55,0x66};
    uint8_t clientId[CLIENT_ID_BYTES]{};
    uint8_t deviceKey[KEY_BYTES]{};
    uint8_t serverNonce[NONCE_BYTES]{};
    uint8_t clientNonce[NONCE_BYTES]{};
    uint8_t serverPub[PUBKEY_BYTES]{};
    serverPub[0] = 0x04;
    for (size_t i = 0; i < CLIENT_ID_BYTES; ++i) clientId[i] = static_cast<uint8_t>(0x30 + i);
    for (size_t i = 0; i < KEY_BYTES; ++i) deviceKey[i] = static_cast<uint8_t>(0x50 + i);
    for (size_t i = 0; i < NONCE_BYTES; ++i) {
      serverNonce[i] = static_cast<uint8_t>(0x70 + i);
      clientNonce[i] = static_cast<uint8_t>(0x90 + i);
    }
    for (size_t i = 1; i < PUBKEY_BYTES; ++i) serverPub[i] = static_cast<uint8_t>(i);

    const uint32_t firstCounter = 100u;
    uint8_t msg[83]{};
    const size_t msgLen = buildTokenAuthMessage(deviceId, clientId, serverNonce, clientNonce, firstCounter, msg);
    uint8_t proof[PROOF_BYTES]{};
    CHECK(hostHmacSha256(deviceKey, KEY_BYTES, msg, msgLen, proof));

    uint8_t failStatus = 0;
    CHECK(session.issueChallenge(7, serverNonce, serverPub, 1000));
    CHECK(!session.authenticateToken(8, deviceId, clientId, clientNonce, firstCounter, proof, deviceKey, 1001, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_REPLAY);
    CHECK(!session.isAuthorized(7));

    // Valid token auth succeeds.
    CHECK(session.authenticateToken(7, deviceId, clientId, clientNonce, firstCounter, proof, deviceKey, 1002, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_OK);
    CHECK(session.isAuthorized(7));
    CHECK(session.isAuthorizedClient(clientId));

    // Replay of same challenge fails.
    CHECK(!session.authenticateToken(7, deviceId, clientId, clientNonce, firstCounter, proof, deviceKey, 1003, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_REPLAY);

    // Same connection issuing a new challenge (e.g. CHANGE_PIN) MUST NOT revoke existing auth.
    CHECK(session.issueChallenge(7, serverNonce, serverPub, 1100));
    CHECK(session.isAuthorized(7));

    // Authenticated command MAC + monotonic counter anti-replay.
    const uint8_t frameBody[10] = {3, TS_OP_SET_BRIGHTNESS, 100,0,0,0, 1,0, 0, 42};
    uint8_t fullMac[PROOF_BYTES]{};
    CHECK(hostHmacSha256(session.sessionMacKey(), KEY_BYTES, frameBody, sizeof(frameBody), fullMac));
    uint8_t macTag[CMD_MAC_BYTES]{};
    memcpy(macTag, fullMac, CMD_MAC_BYTES);

    uint8_t rej = 0;
    // Wrong conn rejected without burning counter.
    CHECK(!session.verifyAndConsumeCommand(9, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_UNAUTHORIZED);
    // Tampered MAC rejected without burning counter.
    macTag[0] ^= 0xFFu;
    CHECK(!session.verifyAndConsumeCommand(7, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_UNAUTHORIZED);
    macTag[0] ^= 0xFFu;
    // Wrong counter rejected as replay without burning expected counter.
    CHECK(!session.verifyAndConsumeCommand(7, 101u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_REPLAY);
    // Valid command at exact counter 100 succeeds and advances counter to 101.
    CHECK(session.verifyAndConsumeCommand(7, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_OK);
    CHECK(!session.verifyAndConsumeCommand(7, 100u, frameBody, sizeof(frameBody), macTag, hostHmacSha256, rej));
    CHECK(rej == TS_STATUS_REPLAY);

    // Issuing challenge on a DIFFERENT connection revokes conn 7 authorization.
    CHECK(session.issueChallenge(12, serverNonce, serverPub, 2000));
    CHECK(!session.isAuthorized(7));
    // Expired challenge (> 30s) returns TS_AUTH_EXPIRED.
    CHECK(!session.authenticateToken(12, deviceId, clientId, clientNonce, firstCounter, proof, deviceKey, 35000, hostHmacSha256, failStatus));
    CHECK(failStatus == TS_AUTH_EXPIRED);
  }
}

static void sc_twin_signal_config_validation() {
  TwinSignalRuntimeConfig cfg{};
  cfg.brightness = 220;
  cfg.leftPixelCount = 20;
  cfg.rightPixelCount = 20;
  cfg.indicatorPeriodMs = 1000;
  cfg.indicatorOnMs = 500;
  cfg.sweepDurationMs = 260;
  cfg.indicatorFadeMs = 80;
  cfg.brakeStrobeMs = 360;
  cfg.brakeStrobeStepMs = 60;
  CHECK(validateTwinSignalConfig(cfg));
  cfg.sweepDurationMs = 0;
  CHECK(!validateTwinSignalConfig(cfg)); // renderer divides by sweep duration
  cfg.sweepDurationMs = 421;
  CHECK(!validateTwinSignalConfig(cfg)); // sweep plus fade must fit the ON window
  cfg.sweepDurationMs = 260;
  cfg.leftPixelCount = 121;
  CHECK(!validateTwinSignalConfig(cfg));
}

int main() {
  std::printf("TwinSignal host tests (pixels: left=%d right=%d, startup=%d)\n",
              static_cast<int>(LEFT_STRIP_CONFIG.pixelCount),
              static_cast<int>(RIGHT_STRIP_CONFIG.pixelCount),
              RUN_STARTUP_ANIMATION ? 1 : 0);

  runScenario("setup: polarity-derived pin modes + boot banner", sc_setup_config);
  g_scenarioName = "TwinSignal v3 PBKDF2/throttle/device-table/HMAC auth checks";
  sc_twin_signal_auth_v3();
  if (g_scenarioFails == 0) std::printf("PASS: TwinSignal v3 PBKDF2/throttle/device-table/HMAC auth checks\n");
  g_scenarioName = "";
  runScenario("TwinSignal configuration range and zero-sweep validation", sc_twin_signal_config_validation);
  runScenario("1/5/6. brake activation and release (dedup while held)", sc_brake);
  runScenario("2. left indicator activation and release", sc_left_indicator);
  runScenario("3. right indicator activation and release", sc_right_indicator);
  runScenario("4. hazard operation (synchronized)", sc_hazard);
  runScenario("5. brake + left dual-zone priority", sc_brake_left);
  runScenario("6. brake + right dual-zone priority", sc_brake_right);
  runScenario("7. brake + hazard dual-zone priority", sc_brake_hazard);
  runScenario("8. rapid input transitions (debounce)", sc_rapid_transitions);
  runScenario("9. simultaneous input changes", sc_simultaneous_changes);
  runScenario("10b. raw vs debounced brake diagnostics & glitch rejection", sc_brake_raw_vs_debounced_diag);
  runScenario("10c. brightness update invalidates strip dedup", sc_brightness_dedup_invalidation);
  runScenario("10d. reverseSweep dual-zone brake/indicator mapping", sc_reverse_sweep_dual_zone);
  if (RUN_STARTUP_ANIMATION) {
    runScenario("10. startup animation completes to tail light", sc_startup_completes);
    if (SKIP_STARTUP_ON_BRAKE) {
      runScenario("10. startup animation interrupted by brake", sc_startup_interrupt);
    }
    runScenario("10e. brake overrides startup even with skipStartupOnBrake=false", sc_brake_during_startup_noskip);
  } else {
    runScenario("10. boot straight to tail light", sc_boot_straight_to_tail);
  }

  std::printf("%d checks passed, %d failed\n", g_checksPassed, g_scenarioFails);
  return g_scenarioFails == 0 ? 0 : 1;
}
