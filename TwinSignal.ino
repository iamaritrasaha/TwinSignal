// TwinSignal - dual-strip brake + turn-indicator firmware.
// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Aritra Saha
//
// Official hardware target: ESP32-C3 (RISC-V, single core, Wi-Fi + BLE),
// physically an ESP32-C3 Super Mini class development board.
//
// Non-blocking architecture:
//   - src/twinsignal_config.h   : pin map, -D TWIN_* defaults, static_asserts, palette
//   - src/twinsignal_inputs.h   : symmetric leaky-integrator debouncer
//   - src/twinsignal_lighting.h : unified live + hardware-preview LED engine
//   - src/twinsignal_ble.h      : NimBLE runtime config, auth, preview, OTA

#include <Adafruit_NeoPixel.h>
#include <math.h>
#ifdef ARDUINO_ARCH_ESP32
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif
#include "src/twinsignal_ble_protocol.h"
#include "src/twinsignal_ble.h"
#include "src/twinsignal_config.h"
#include "src/twinsignal_inputs.h"
#include "src/twinsignal_startup_guard.h"
#include "src/twinsignal_lighting.h"
#include "src/twinsignal_startup_probe.h"

// ---------------------------------------------------------------------------
// Hardware & runtime state
// ---------------------------------------------------------------------------

Adafruit_NeoPixel leftStrip(LEFT_STRIP_CONFIG.pixelCount, LEFT_STRIP_CONFIG.pin, LEFT_STRIP_CONFIG.colorOrder);
Adafruit_NeoPixel rightStrip(RIGHT_STRIP_CONFIG.pixelCount, RIGHT_STRIP_CONFIG.pin, RIGHT_STRIP_CONFIG.colorOrder);

TwinSignalRuntimeConfig g_cfg = makeDefaultRuntimeConfig();
StripConfig g_leftStripCfg = LEFT_STRIP_CONFIG;
StripConfig g_rightStripCfg = RIGHT_STRIP_CONFIG;

uint32_t g_brakeEdges = 0;
uint32_t g_brakeRawEdges = 0;
uint32_t g_leftEdges = 0;
uint32_t g_rightEdges = 0;
bool g_lastRawBrakeActive = false;
bool g_brakePinHigh = true;
bool g_forceStripRefresh = true;

InputTracker brakeTracker{ false, false, 0, 0, 0 };
InputTracker leftTracker{ false, false, 0, 0, 0 };
InputTracker rightTracker{ false, false, 0, 0, 0 };
uint32_t indicatorEpoch = 0;
uint32_t brakeEpoch = 0;
uint32_t lastFrame = 0;
uint32_t leftSignature = 0;
uint32_t rightSignature = 0;

StartupPhase startupPhase = StartupPhase::Done;
uint32_t startupPhaseStart = 0;
// Latches on the first brake / indicator / hazard signal for the lifetime of a
// greeting, so startup never resumes inside the OFF phase of a blinking
// indicator. Cleared only when a new greeting is armed in setup().
bool g_startupCancelled = false;
// Guard 2 state, defined once. See twinsignal_startup_guard.h.
TwinSignalStartupGuard::FrameTimeGuard g_startupFrameGuard;

FrameRenderer g_lastLeftRenderer = FrameRenderer::None;
FrameRenderer g_lastRightRenderer = FrameRenderer::None;
uint32_t g_lastLightingDebugMs = 0;
uint32_t g_lastDebugSignature = 0;

void applyRuntimeConfig(const TwinSignalRuntimeConfig &cfg) {
  g_leftStripCfg.pixelCount = cfg.leftPixelCount;
  g_leftStripCfg.reverseSweep = cfg.leftReverseSweep;
  g_rightStripCfg.pixelCount = cfg.rightPixelCount;
  g_rightStripCfg.reverseSweep = cfg.rightReverseSweep;
#ifdef ARDUINO_ARCH_ESP32
  // Blank old pixels before shrinking strip length so trailing LEDs cannot stay lit.
  if (leftStrip.numPixels() != cfg.leftPixelCount) {
    fillStrip(leftStrip, COLOR_BLACK);
    leftStrip.show();
    leftStrip.updateLength(cfg.leftPixelCount);
  }
  if (rightStrip.numPixels() != cfg.rightPixelCount) {
    fillStrip(rightStrip, COLOR_BLACK);
    rightStrip.show();
    rightStrip.updateLength(cfg.rightPixelCount);
  }
#endif
  leftStrip.setBrightness(cfg.brightness);
  rightStrip.setBrightness(cfg.brightness);
  g_forceStripRefresh = true;
}

// ---------------------------------------------------------------------------
// Serial diagnostics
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
    case FrameRenderer::Preview: return "PREVIEW_RENDERER";
    case FrameRenderer::Animation: return "ANIMATION_RENDERER";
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
  if ((sig == g_lastDebugSignature) && (nowMs - g_lastLightingDebugMs < 1000u)) return;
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
// Arduino entry points
// ---------------------------------------------------------------------------

void setup() {
  Serial.begin(115200);

#ifdef ARDUINO_ARCH_ESP32
  Serial.printf("Target: %s rev %u, %u core(s)\n",
                ESP.getChipModel(), ESP.getChipRevision(), ESP.getChipCores());
#endif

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
  leftSignature = stripSignature(leftStrip);
  rightSignature = stripSignature(rightStrip);

  const uint32_t now = millis();
  g_startupCancelled = false;
  g_startupFrameGuard.reset();
  TwinSignalStartupFx::renderer().reset();
  // Guard 1: a decorative greeting never survives a boot that ended in a panic,
  // a watchdog or a brownout. Nothing is stored, so the next clean boot plays.
  const TwinSignalStartupGuard::BootKind bootKind = TwinSignalStartupGuard::currentBootKind();
  const bool skipStartupThisBoot = TwinSignalStartupGuard::shouldSkipStartupForReset(bootKind);
  if (skipStartupThisBoot) {
    Serial.print(F("STARTUP_SKIP boot_kind="));
    Serial.println(static_cast<unsigned>(bootKind));
  }
  if (g_cfg.runStartupAnimation && !skipStartupThisBoot) {
    startupPhase = StartupPhase::CometOut;
    startupPhaseStart = now;
  } else {
    startupPhase = StartupPhase::Done;
    g_startupCancelled = true;
  }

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
  lastFrame = now - FRAME_INTERVAL_MS;

  const Inputs in{ brakeTracker.stable, leftTracker.stable, rightTracker.stable };
  printState(in);
  if (ENABLE_BRAKE_INPUT) {
    printBrakeDiag(initialBrakePin, initialBrakeActive, brakeTracker.stable);
    if (initialBrakeActive) {
      Serial.println("BRAKE_DIAG WARNING: GPIO3 active at boot - verify 4.7k pull-up and BRAKE_ACTIVE_LEVEL");
    }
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
  if constexpr (ENABLE_BRAKE_INPUT) {
    if constexpr (BRAKE_ACTIVE_LEVEL == HIGH) {
      Serial.println("TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH");
    } else {
      Serial.println("TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=LOW");
    }
  } else {
    if constexpr (BRAKE_ACTIVE_LEVEL == HIGH) {
      Serial.println("TWINSIGNAL_BUILD_CFG:brk_en=0;brk_lvl=HIGH");
    } else {
      Serial.println("TWINSIGNAL_BUILD_CFG:brk_en=0;brk_lvl=LOW");
    }
  }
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

// OTA transfer progress rendered on both strips: cyan fill bar while the
// transfer runs, solid green while the confirmed image waits to reboot, and a
// 2 s red blink when a started transfer is abandoned. Safety inputs always
// take the strips back (checked before calling this).
void renderOtaProgressFrame(const TwinSignalBle::OtaLedStatus& status, uint32_t nowMs) {
  const uint16_t n = leftStrip.numPixels();
  switch (status.phase) {
    case TwinSignalBle::OtaLedPhase::Progress: {
      const uint16_t lit = static_cast<uint16_t>(
          (static_cast<uint32_t>(n) * status.progressPercent + 50u) / 100u);
      const uint32_t filled = Adafruit_NeoPixel::Color(0, 160, 255);
      const uint32_t pending = Adafruit_NeoPixel::Color(0, 24, 48);
      for (uint16_t i = 0; i < n; ++i) {
        const uint32_t c = (i < lit) ? filled : pending;
        leftStrip.setPixelColor(i, c);
        rightStrip.setPixelColor(i, c);
      }
      break;
    }
    case TwinSignalBle::OtaLedPhase::Success:
      fillStrip(leftStrip, Adafruit_NeoPixel::Color(0, 255, 0));
      fillStrip(rightStrip, Adafruit_NeoPixel::Color(0, 255, 0));
      break;
    case TwinSignalBle::OtaLedPhase::Failed: {
      const uint32_t c = (((nowMs / 250u) % 2u) == 0u) ? Adafruit_NeoPixel::Color(255, 0, 0)
                                                       : COLOR_BLACK;
      fillStrip(leftStrip, c);
      fillStrip(rightStrip, c);
      break;
    }
    case TwinSignalBle::OtaLedPhase::None:
      break;
  }
}

void loop() {
  const uint32_t now = millis();

  // Sample and debounce inputs on every iteration for accurate edge timestamps.
  const int rawBrakePin = ENABLE_BRAKE_INPUT
                            ? digitalRead(Pins::BRAKE)
                            : ((BRAKE_ACTIVE_LEVEL == LOW) ? HIGH : LOW);
  const bool rawBrakeActive = ENABLE_BRAKE_INPUT && (rawBrakePin == BRAKE_ACTIVE_LEVEL);
  const bool rawLeftActive = readLogical(Pins::LEFT_SWITCH, SWITCH_ACTIVE_LEVEL);
  const bool rawRightActive = readLogical(Pins::RIGHT_SWITCH, SWITCH_ACTIVE_LEVEL);
  g_brakePinHigh = ENABLE_BRAKE_INPUT && (rawBrakePin == HIGH);

  if (ENABLE_BRAKE_INPUT && rawBrakeActive != g_lastRawBrakeActive) {
    g_lastRawBrakeActive = rawBrakeActive;
    ++g_brakeRawEdges;
    printBrakeDiag(rawBrakePin, rawBrakeActive, brakeTracker.stable);
  }

  const bool brakeChanged = updateTracker(brakeTracker, ENABLE_BRAKE_INPUT ? rawBrakeActive : false, now);
  const bool leftChanged = updateTracker(leftTracker, rawLeftActive, now);
  const bool rightChanged = updateTracker(rightTracker, rawRightActive, now);

  if (ENABLE_BRAKE_INPUT && brakeChanged) {
    ++g_brakeEdges;
    printBrakeDiag(rawBrakePin, rawBrakeActive, brakeTracker.stable);
  }
  if (leftChanged) ++g_leftEdges;
  if (rightChanged) ++g_rightEdges;

  TwinSignalBle::maintainPreview(
    now,
    ENABLE_BRAKE_INPUT,
    brakeTracker.stable,
    leftTracker.stable,
    rightTracker.stable,
    g_cfg,
    applyRuntimeConfig);

  TwinSignalBle::PreviewSnapshot preview{};
  const bool previewActive = TwinSignalBle::previewSnapshot(now, preview);
  TwinSignalBle::animationTick(
      now,
      !TwinSignalAnimation::canRenderDecorative(
          brakeTracker.stable,
          leftTracker.stable,
          rightTracker.stable,
          startupPhase != StartupPhase::Done,
          previewActive));

  // Anchor epochs before startup progression so activations during startup are preserved.
  if (brakeChanged && brakeTracker.stable) {
    brakeEpoch = now;
  }
  if (leftChanged || rightChanged) {
    indicatorEpoch = now;
  }

  const bool stateChanged = brakeChanged || leftChanged || rightChanged;
  if (!stateChanged && !g_forceStripRefresh && (now - lastFrame < FRAME_INTERVAL_MS)) {
#ifdef ARDUINO_ARCH_ESP32
    vTaskDelay(1);
#endif
    return;
  }
  lastFrame = now;

  const bool wasStartupRunning = (startupPhase != StartupPhase::Done);
  bool startupDone =
      advanceStartupState(now, brakeTracker.stable, leftTracker.stable, rightTracker.stable);
#if TWINSIGNAL_DEBUG_STARTUP_CYCLE
  // Bench cycler: plays each effect in turn. Refuses to start while a real
  // signal is present and cancels the moment one appears (see the header).
  TwinSignalStartupCycle::poll(now, brakeTracker.stable, leftTracker.stable, rightTracker.stable);
  startupDone = (startupPhase == StartupPhase::Done);
#endif
#if TWINSIGNAL_DEBUG_STARTUP_PROBE
  static uint32_t lastProbeFlushMs = now;
  if (wasStartupRunning && startupDone) TwinSignalStartupProbe::flush();
  TwinSignalStartupProbe::flushIfDue(now, lastProbeFlushMs);
#endif
  const Inputs in{ brakeTracker.stable, leftTracker.stable, rightTracker.stable };

  if (wasStartupRunning && startupDone && (in.left || in.right) && !(leftChanged || rightChanged)) {
    indicatorEpoch = now;
  }
  if (stateChanged) {
    printState(in);
  }

  const bool anyIndicator = in.left || in.right;
  const uint32_t turnElapsed = now - indicatorEpoch;
  const uint32_t phase = anyIndicator ? (turnElapsed % g_cfg.indicatorPeriodMs) : 0u;
  const bool indicatorPulse = anyIndicator && (phase < g_cfg.indicatorOnMs);
  const uint32_t pulseElapsed = indicatorPulse ? phase : 0u;
  const uint32_t brakeElapsed = in.brake ? (now - brakeEpoch) : 0u;

  bool telemetryIndicatorPulse = indicatorPulse;
  if (previewActive) {
    renderPreviewFrame(preview.config, preview.scenario, preview.elapsedMs);
    presentStrips();
  } else if (!startupDone && !in.brake && !in.left && !in.right) {
    // Startup greeting renders only while no safety input is active. Brake,
    // either indicator, or a hazard hand the strips to the safety renderer
    // immediately; the startup clock keeps advancing in the background and
    // still completes exactly once (never restarts) via advanceStartupState.
    //
    // Guard 2: measure this frame in production. Three consecutive oversize
    // frames cancel the greeting for this boot; one slow frame (BLE traffic, a
    // flash write on the same tick) only resets the streak, it never cancels.
    const uint32_t frameStartUs = micros();
    renderStartupFrame(now);
    const uint32_t frameUs = micros() - frameStartUs;
#if TWINSIGNAL_DEBUG_STARTUP_PROBE
    TwinSignalStartupProbe::record(g_cfg.startupEffect, frameUs);
#endif
    if (g_startupFrameGuard.observe(frameUs)) {
      g_startupCancelled = true;
      startupPhase = StartupPhase::Done;
      TwinSignalStartupFx::renderer().reset();
      startupDone = true;
    }
    presentStrips();
#if TWINSIGNAL_DEBUG_LIGHTING
    emitLightingDebugDiag(now, in, rawBrakePin, rawBrakeActive);
#endif
    telemetryIndicatorPulse = false;
  } else {
    // OTA transfer indication sits above idle/decorative output but below
    // brake, indicator and hazard rendering (which own the strips whenever
    // any safety input is active).
    const TwinSignalBle::OtaLedStatus otaLed = TwinSignalBle::otaLedStatus();
    const bool otaVisible =
        (otaLed.phase != TwinSignalBle::OtaLedPhase::None) && !in.brake && !in.left && !in.right;
    TwinSignalAnimation::Frame animationFrame{};
    if (otaVisible) {
      renderOtaProgressFrame(otaLed, now);
    } else if (TwinSignalAnimation::canRenderDecorative(
            in.brake, in.left, in.right, !startupDone, previewActive)) {
      if (TwinSignalBle::customAnimationRender(now, leftStrip, rightStrip, g_cfg)) {
        g_lastLeftRenderer = FrameRenderer::Animation;
        g_lastRightRenderer = FrameRenderer::Animation;
      } else if (TwinSignalBle::animationFrame(now, animationFrame)) {
        renderAnimationFrame(animationFrame);
      } else {
        renderStrip(leftStrip, g_leftStripCfg, true, in.brake, brakeElapsed, in.left, indicatorPulse, pulseElapsed);
        renderStrip(rightStrip, g_rightStripCfg, false, in.brake, brakeElapsed, in.right, indicatorPulse, pulseElapsed);
      }
    } else {
      renderStrip(leftStrip, g_leftStripCfg, true, in.brake, brakeElapsed, in.left, indicatorPulse, pulseElapsed);
      renderStrip(rightStrip, g_rightStripCfg, false, in.brake, brakeElapsed, in.right, indicatorPulse, pulseElapsed);
    }
    presentStrips();
#if TWINSIGNAL_DEBUG_LIGHTING
    emitLightingDebugDiag(now, in, rawBrakePin, rawBrakeActive);
#endif
  }

  TwinSignalBle::LiveTelemetry telemetry{};
  telemetry.nowMs = now;
  telemetry.brakeActive = in.brake;
  telemetry.brakeRawActive = rawBrakeActive;
  telemetry.brakePinHigh = g_brakePinHigh;
  telemetry.brakeActiveLevelHigh = (BRAKE_ACTIVE_LEVEL == HIGH);
  telemetry.leftActive = in.left;
  telemetry.leftRawActive = rawLeftActive;
  telemetry.rightActive = in.right;
  telemetry.rightRawActive = rawRightActive;
  telemetry.indicatorPulse = telemetryIndicatorPulse;
  telemetry.startupPhase = static_cast<uint8_t>(startupPhase);
  telemetry.brakeInputEnabled = ENABLE_BRAKE_INPUT;
  telemetry.brakeEdges = g_brakeEdges;
  telemetry.leftEdges = g_leftEdges;
  telemetry.rightEdges = g_rightEdges;
  TwinSignalBle::poll(telemetry, g_cfg, applyRuntimeConfig);
}
