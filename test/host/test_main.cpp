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
//        transmission dedup, RUN_STARTUP_ANIMATION=false boot path.

#include "Arduino.h"
#include "Adafruit_NeoPixel.h"

#include <cstdio>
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
  g_pinLevel[Pins::BRAKE] = HIGH; // pull-up idle: brake inactive
  g_txLog.clear();
  Serial.buf.clear();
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
  setInput(Pins::BRAKE, LOW);
  pump(100); // debounce (<= 48 ms incl. frame gate) + first strobe frames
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
  setInput(Pins::BRAKE, HIGH);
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
  setInput(Pins::LEFT_SWITCH, HIGH);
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
  setInput(Pins::LEFT_SWITCH, LOW);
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
  setInput(Pins::RIGHT_SWITCH, HIGH);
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

  setInput(Pins::RIGHT_SWITCH, LOW);
  pump(100);
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 4. Hazard operation --------------------------------------------------------------
static void sc_hazard() {
  bootToIdle();
  clearTx();
  setInput(Pins::LEFT_SWITCH, HIGH);
  setInput(Pins::RIGHT_SWITCH, HIGH);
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

  setInput(Pins::LEFT_SWITCH, LOW);
  setInput(Pins::RIGHT_SWITCH, LOW);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 5. Brake + left --------------------------------------------------------------------
static void sc_brake_left() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, LOW);
  setInput(Pins::LEFT_SWITCH, HIGH);
  pump(100);
  CHECK(brakeTracker.stable && leftTracker.stable);
  // Same-tick acceptance anchors both epochs to the same frame.
  CHECK(brakeEpoch == indicatorEpoch);

  pumpEpochPlus(indicatorEpoch, 30); // ON: left sweeps, right brakes
  CHECK((leftStrip.getPixelColor(0) & 0xFF0000u) > 0);
  CHECK(leftStrip.getPixelColor(0) != COLOR_RED); // amber content, not brake red
  CHECK(rightStrip.getPixelColor(0) == COLOR_RED);

  pumpEpochPlus(indicatorEpoch, 90); // ON continues; brake strobe low phase on right
  CHECK((leftStrip.getPixelColor(0) & 0x00FF00u) > 0); // amber green channel present
  CHECK(rightStrip.getPixelColor(0) == COLOR_BRAKE_LOW);

  pumpEpochPlus(indicatorEpoch, 560); // OFF interval: brake takes over on BOTH sides
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  pumpEpochPlus(indicatorEpoch, 1010); // next ON: sweep again
  CHECK((leftStrip.getPixelColor(0) & 0xFF0000u) > 0);
  CHECK(leftStrip.getPixelColor(0) != COLOR_RED);
  CHECK(rightStrip.getPixelColor(0) == COLOR_RED);

  setInput(Pins::BRAKE, HIGH);
  setInput(Pins::LEFT_SWITCH, LOW);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 6. Brake + right (mirror of brake + left) --------------------------------------------
static void sc_brake_right() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, LOW);
  setInput(Pins::RIGHT_SWITCH, HIGH);
  pump(100);
  CHECK(brakeEpoch == indicatorEpoch);

  pumpEpochPlus(indicatorEpoch, 30);
  CHECK((rightStrip.getPixelColor(0) & 0xFF0000u) > 0);
  CHECK(rightStrip.getPixelColor(0) != COLOR_RED);
  CHECK(leftStrip.getPixelColor(0) == COLOR_RED);

  pumpEpochPlus(indicatorEpoch, 90);
  CHECK(rightStrip.getPixelColor(0) != COLOR_RED);
  CHECK(leftStrip.getPixelColor(0) == COLOR_BRAKE_LOW);

  pumpEpochPlus(indicatorEpoch, 560);
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  setInput(Pins::BRAKE, HIGH);
  setInput(Pins::RIGHT_SWITCH, LOW);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
  CHECK(g_delayCalls == 0);
}

// 7. Brake + hazard -----------------------------------------------------------------
static void sc_brake_hazard() {
  bootToIdle();
  clearTx();
  setInput(Pins::BRAKE, LOW);
  setInput(Pins::LEFT_SWITCH, HIGH);
  setInput(Pins::RIGHT_SWITCH, HIGH);
  pump(100);
  CHECK(brakeEpoch == indicatorEpoch);

  pumpEpochPlus(indicatorEpoch, 130); // ON: amber wins on both sides
  CHECK((leftStrip.getPixelColor(0) & 0xFF0000u) > 0);
  CHECK((rightStrip.getPixelColor(0) & 0xFF0000u) > 0);
  if (leftStrip.numPixels() == rightStrip.numPixels()) {
    CHECK(stripsIdentical(leftStrip, rightStrip));
  }

  pumpEpochPlus(indicatorEpoch, 560); // OFF: brake red on both sides
  CHECK(allPixelsAre(leftStrip, COLOR_RED));
  CHECK(allPixelsAre(rightStrip, COLOR_RED));

  setInput(Pins::BRAKE, HIGH);
  setInput(Pins::LEFT_SWITCH, LOW);
  setInput(Pins::RIGHT_SWITCH, LOW);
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

  // Toggle the left switch every 16 ms for ~320 ms: the frame gate samples
  // raw inputs every 16 ms, so this flips the raw reading at every frame -
  // worst-case chatter, always below the 30 ms debounce window.
  for (int i = 0; i < 20; ++i) {
    setInput(Pins::LEFT_SWITCH, (i % 2 == 0) ? HIGH : LOW);
    pump(16);
  }
  CHECK(!leftTracker.stable);
  CHECK(countOccurrence(Serial.buf, "MODE=LEFT") == 0);
  CHECK(g_delayCalls == 0);

  // A held change past the debounce window is accepted exactly once.
  setInput(Pins::LEFT_SWITCH, HIGH);
  pump(100);
  CHECK(leftTracker.stable);
  CHECK(countOccurrence(Serial.buf, "MODE=LEFT") == 1);

  // The accepted edge started a fresh ON phase: sweep reaches full amber
  // inside the 260..420 ms plateau.
  const uint32_t epoch = indicatorEpoch;
  pumpEpochPlus(epoch, 300);
  CHECK(allPixelsAre(leftStrip, COLOR_AMBER));

  // Rapid ON->OFF->ON within one debounce window: still one accepted edge.
  Serial.buf.clear();
  clearTx();
  setInput(Pins::LEFT_SWITCH, LOW);
  pump(10);
  setInput(Pins::LEFT_SWITCH, HIGH);
  pump(200);
  CHECK(leftTracker.stable);
  CHECK(countOccurrence(Serial.buf, "MODE=LEFT") == 0); // no new accepted edge
  CHECK(g_delayCalls == 0);
}

// 9. Simultaneous input changes -------------------------------------------------------
static void sc_simultaneous_changes() {
  bootToIdle();
  clearTx();
  // All three inputs change on the same tick (brake + both indicators).
  setInput(Pins::BRAKE, LOW);
  setInput(Pins::LEFT_SWITCH, HIGH);
  setInput(Pins::RIGHT_SWITCH, HIGH);
  pump(100);
  CHECK(brakeTracker.stable && leftTracker.stable && rightTracker.stable);
  CHECK(Serial.buf.find("MODE=HAZARD") != std::string::npos);
  CHECK(brakeEpoch == indicatorEpoch); // deterministic: both anchored to the same frame

  pumpEpochPlus(indicatorEpoch, 130); // hazard sweep on both, phase-locked
  CHECK((leftStrip.getPixelColor(0) & 0xFF0000u) > 0);
  CHECK((rightStrip.getPixelColor(0) & 0xFF0000u) > 0);
  if (leftStrip.numPixels() == rightStrip.numPixels()) {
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

  setInput(Pins::BRAKE, LOW);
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
  setInput(Pins::BRAKE, HIGH);
  pump(100);
  CHECK(allPixelsAre(leftStrip, COLOR_TAIL));
  CHECK(allPixelsAre(rightStrip, COLOR_TAIL));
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
  CHECK(g_pinMode[Pins::BRAKE] == INPUT_PULLUP);
  CHECK(g_pinMode[Pins::LEFT_SWITCH] == INPUT_PULLDOWN);
  CHECK(g_pinMode[Pins::RIGHT_SWITCH] == INPUT_PULLDOWN);
  CHECK(Serial.open);
  CHECK(Serial.buf.find("ready") != std::string::npos);
}

static bool verifyAuthFixture(
    const uint8_t* key, size_t keyLen, const uint8_t* message, size_t messageLen,
    const uint8_t proof[TwinSignalSecurity::PROOF_BYTES]
) {
  static const uint8_t expectedMessage[] = {
    'T','w','i','n','S','i','g','n','a','l',' ','B','L','E',' ','A','u','t','h',' ','v','2',0,2,
    1,2,3,4,5,6,
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
    0xA0,0xA1,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,0xA8,0xA9,0xAA,0xAB,0xAC,0xAD,0xAE,0xAF,
    0x12,0x34,0x56,0x78
  };
  if (keyLen != TwinSignalSecurity::KEY_BYTES || key[0] != 0x5A ||
      messageLen != sizeof(expectedMessage) || memcmp(message, expectedMessage, sizeof(expectedMessage)) != 0) {
    return false;
  }
  for (size_t i = 0; i < TwinSignalSecurity::PROOF_BYTES; ++i) {
    if (proof[i] != static_cast<uint8_t>(0x80 + i)) return false;
  }
  return true;
}

static void sc_twin_signal_auth_session() {
  using namespace TwinSignalSecurity;
  AuthSession session;
  uint8_t serverNonce[NONCE_BYTES];
  uint8_t clientNonce[NONCE_BYTES];
  uint8_t deviceId[DEVICE_ID_BYTES] = {1, 2, 3, 4, 5, 6};
  uint8_t key[KEY_BYTES];
  uint8_t proof[PROOF_BYTES];
  for (size_t i = 0; i < NONCE_BYTES; ++i) {
    serverNonce[i] = static_cast<uint8_t>(i);
    clientNonce[i] = static_cast<uint8_t>(0xA0 + i);
  }
  memset(key, 0x5A, sizeof(key));
  for (size_t i = 0; i < PROOF_BYTES; ++i) proof[i] = static_cast<uint8_t>(0x80 + i);

  CHECK(session.issueChallenge(7, serverNonce, 1000));
  CHECK(!session.authenticate(8, deviceId, clientNonce, 0x78563412u, proof, key, sizeof(key), 1001, true, true, verifyAuthFixture));
  CHECK(session.isAuthorized(7) == false);
  CHECK(session.authenticate(7, deviceId, clientNonce, 0x78563412u, proof, key, sizeof(key), 1002, true, true, verifyAuthFixture));
  CHECK(session.isAuthorized(7));
  CHECK(!session.authenticate(7, deviceId, clientNonce, 0x78563412u, proof, key, sizeof(key), 1003, true, true, verifyAuthFixture));

  CHECK(!session.consumeCommand(8, 0x78563412u));
  CHECK(!session.consumeCommand(7, 0x78563413u));
  CHECK(session.consumeCommand(7, 0x78563412u));
  CHECK(!session.consumeCommand(7, 0x78563412u));
  CHECK(session.consumeCommand(7, 0x78563413u));
  session.reset();
  CHECK(!session.isAuthorized(7));

  CHECK(session.issueChallenge(7, serverNonce, 2000));
  CHECK(!session.authenticate(7, deviceId, clientNonce, 0x1234u, proof, key, sizeof(key), 32001, true, true, verifyAuthFixture));
  CHECK(!session.authenticate(7, deviceId, clientNonce, 0x1234u, proof, key, sizeof(key), 32002, true, true, verifyAuthFixture));

  CHECK(session.issueChallenge(7, serverNonce, 40000));
  CHECK(!session.authenticate(7, deviceId, clientNonce, 0x1234u, proof, key, sizeof(key), 40001, false, true, verifyAuthFixture));
  CHECK(!session.isAuthorized(7));

  CHECK(session.issueChallenge(7, serverNonce, 50000));
  proof[0] ^= 0x01;
  CHECK(!session.authenticate(7, deviceId, clientNonce, 0x1234u, proof, key, sizeof(key), 50001, true, true, verifyAuthFixture));
  CHECK(!session.authenticate(7, deviceId, clientNonce, 0x1234u, proof, key, sizeof(key), 50002, true, true, verifyAuthFixture));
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
  g_scenarioName = "TwinSignal v2 auth/session/replay checks";
  sc_twin_signal_auth_session();
  if (g_scenarioFails == 0) std::printf("PASS: TwinSignal v2 auth/session/replay checks\n");
  g_scenarioName = "";
  runScenario("TwinSignal configuration range and zero-sweep validation", sc_twin_signal_config_validation);
  runScenario("1/5/6. brake activation and release (dedup while held)", sc_brake);
  runScenario("2. left indicator activation and release", sc_left_indicator);
  runScenario("3. right indicator activation and release", sc_right_indicator);
  runScenario("4. hazard operation (synchronized)", sc_hazard);
  runScenario("5. brake + left priority", sc_brake_left);
  runScenario("6. brake + right priority", sc_brake_right);
  runScenario("7. brake + hazard priority", sc_brake_hazard);
  runScenario("8. rapid input transitions (debounce)", sc_rapid_transitions);
  runScenario("9. simultaneous input changes", sc_simultaneous_changes);
  if (RUN_STARTUP_ANIMATION) {
    runScenario("10. startup animation completes to tail light", sc_startup_completes);
    if (SKIP_STARTUP_ON_BRAKE) {
      runScenario("10. startup animation interrupted by brake", sc_startup_interrupt);
    }
  } else {
    runScenario("10. boot straight to tail light", sc_boot_straight_to_tail);
  }

  std::printf("%d checks passed, %d failed\n", g_checksPassed, g_scenarioFails);
  return g_scenarioFails == 0 ? 0 : 1;
}
