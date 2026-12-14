// TwinSignal unified live + hardware-preview LED rendering engine.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Adafruit_NeoPixel.h>
#include <math.h>
#include <stdint.h>
#include "twinsignal_config.h"
#include "twinsignal_preview.h"
#include "twinsignal_animation.h"

// Shared sketch globals defined in TwinSignal.ino.
extern Adafruit_NeoPixel leftStrip;
extern Adafruit_NeoPixel rightStrip;
extern TwinSignalRuntimeConfig g_cfg;
extern StripConfig g_leftStripCfg;
extern StripConfig g_rightStripCfg;
extern bool g_forceStripRefresh;
extern uint32_t leftSignature;
extern uint32_t rightSignature;
extern StartupPhase startupPhase;
extern uint32_t startupPhaseStart;
extern FrameRenderer g_lastLeftRenderer;
extern FrameRenderer g_lastRightRenderer;

// ---------------------------------------------------------------------------
// Math & color helpers
// ---------------------------------------------------------------------------

inline float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

inline float smoothstep(float t) {
  t = clamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

inline uint32_t lerpColor(uint32_t from, uint32_t to, float t) {
  t = clamp01(t);
  const int32_t r1 = static_cast<int32_t>((from >> 16) & 0xFFu);
  const int32_t g1 = static_cast<int32_t>((from >> 8) & 0xFFu);
  const int32_t b1 = static_cast<int32_t>(from & 0xFFu);
  const int32_t r2 = static_cast<int32_t>((to >> 16) & 0xFFu);
  const int32_t g2 = static_cast<int32_t>((to >> 8) & 0xFFu);
  const int32_t b2 = static_cast<int32_t>(to & 0xFFu);
  const uint8_t r = static_cast<uint8_t>(static_cast<float>(r1) + static_cast<float>(r2 - r1) * t + 0.5f);
  const uint8_t g = static_cast<uint8_t>(static_cast<float>(g1) + static_cast<float>(g2 - g1) * t + 0.5f);
  const uint8_t b = static_cast<uint8_t>(static_cast<float>(b1) + static_cast<float>(b2 - b1) * t + 0.5f);
  return Adafruit_NeoPixel::Color(r, g, b);
}

inline uint32_t toNeoColor(const TwinSignalRgb& c) {
  return Adafruit_NeoPixel::Color(c.r, c.g, c.b);
}

inline uint32_t scaledColor(const TwinSignalRgb& c, uint8_t num, uint8_t den) {
  if (den == 0u) return COLOR_BLACK;
  const uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(c.r) * num) / den);
  const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(c.g) * num) / den);
  const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(c.b) * num) / den);
  return Adafruit_NeoPixel::Color(r, g, b);
}

inline uint32_t tailNeoColor(const TwinSignalRuntimeConfig& cfg) {
  uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(cfg.tailColor.r) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(cfg.tailColor.g) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(cfg.tailColor.b) * TAIL_BRIGHTNESS_LEVEL) / 255u);
  if (r < TAIL_MIN_RED_LEVEL) r = TAIL_MIN_RED_LEVEL;
  return Adafruit_NeoPixel::Color(r, g, b);
}

inline uint32_t tailNeoColor() {
  return tailNeoColor(g_cfg);
}

inline uint32_t previewTailColor(const TwinSignalRuntimeConfig& cfg) {
  return tailNeoColor(cfg);
}

inline uint32_t brakeNeoColor(const TwinSignalRuntimeConfig& cfg) {
  return scaledColor(cfg.brakeColor, BRAKE_BRIGHTNESS_LEVEL, 255u);
}

inline uint32_t brakeLowNeoColor(const TwinSignalRuntimeConfig& cfg) {
  return scaledColor(cfg.brakeColor, BRAKE_LOW_BRIGHTNESS_LEVEL, 255u);
}

inline uint32_t scaleDurationBySpeed(const TwinSignalRuntimeConfig& cfg, uint32_t baseMs) {
  const uint32_t speed = cfg.animationSpeedPct < TWINSIGNAL_MIN_ANIMATION_SPEED_PCT
                           ? TWINSIGNAL_DEFAULT_ANIMATION_SPEED_PCT
                           : cfg.animationSpeedPct;
  const uint32_t scaled = (baseMs * 100u + (speed / 2u)) / speed;
  return scaled == 0u ? 1u : scaled;
}

inline uint32_t scaleDurationBySpeed(uint32_t baseMs) {
  return scaleDurationBySpeed(g_cfg, baseMs);
}

// ---------------------------------------------------------------------------
// Strip buffer & presentation helpers
// ---------------------------------------------------------------------------

inline void fillStrip(Adafruit_NeoPixel& strip, uint32_t color) {
  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    strip.setPixelColor(i, color);
  }
}

// FNV-1a over brightness, pixel count, and packed pixel values.
inline uint32_t stripSignature(Adafruit_NeoPixel& strip) {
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

inline void showIfChanged(Adafruit_NeoPixel& strip, uint32_t& lastSignature, bool forceRefresh) {
  const uint32_t signature = stripSignature(strip);
  if (!forceRefresh && signature == lastSignature) return;
  lastSignature = signature;
  strip.show();
}

inline void presentStrips() {
  const bool force = g_forceStripRefresh;
  g_forceStripRefresh = false;
  showIfChanged(leftStrip, leftSignature, force);
  showIfChanged(rightStrip, rightSignature, force);
}

// ---------------------------------------------------------------------------
// Geometry & signal zone rendering
// ---------------------------------------------------------------------------

inline uint16_t physicalPixelIndex(uint16_t logicalIndex, uint16_t count, bool reverseSweep) {
  return reverseSweep ? static_cast<uint16_t>(count - 1u - logicalIndex) : logicalIndex;
}

// Inner pixels dedicated to brake illumination when brake + indicator coexist.
inline uint16_t brakeZoneCount(uint16_t totalPixels) {
  if (totalPixels <= 1u) return totalPixels;
  return static_cast<uint16_t>(totalPixels / 2u);
}

inline uint32_t currentBrakeColor(const TwinSignalRuntimeConfig& cfg, uint32_t brakeElapsedMs) {
  const uint32_t fullColor = brakeNeoColor(cfg);
  if (cfg.brakeEffect == TS_BRAKE_EFFECT_SOLID || brakeElapsedMs >= cfg.brakeStrobeMs) {
    return fullColor;
  }
  const uint32_t lowColor = brakeLowNeoColor(cfg);
  const uint32_t stepMs = scaleDurationBySpeed(cfg, cfg.brakeStrobeStepMs);
  if (cfg.brakeEffect == TS_BRAKE_EFFECT_PULSE_HOLD) {
    const uint32_t cycle = stepMs * 2u;
    const uint32_t pos = brakeElapsedMs % cycle;
    const float half = static_cast<float>(stepMs);
    const float t = (pos < stepMs) ? (static_cast<float>(pos) / half)
                                   : (1.0f - static_cast<float>(pos - stepMs) / half);
    return lerpColor(lowColor, fullColor, smoothstep(t));
  }
  const uint32_t step = brakeElapsedMs / stepMs;
  return ((step % 2u) == 0u) ? fullColor : lowColor;
}

inline void setIndicatorRange(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg,
                              bool reverseSweep, uint32_t indicatorColor, uint32_t pulseElapsedMs,
                              uint16_t startLogical, uint16_t zoneCount) {
  if (zoneCount == 0u) return;
  const uint16_t count = strip.numPixels();
  const uint32_t fadeStart = (cfg.indicatorOnMs > cfg.indicatorFadeMs)
                               ? static_cast<uint32_t>(cfg.indicatorOnMs - cfg.indicatorFadeMs)
                               : 0u;

  if (pulseElapsedMs >= fadeStart) {
    const uint32_t fadeDenom = cfg.indicatorFadeMs > 0u ? cfg.indicatorFadeMs : 1u;
    const float fadeT = static_cast<float>(pulseElapsedMs - fadeStart) / static_cast<float>(fadeDenom);
    const uint32_t fadeColor = lerpColor(indicatorColor, COLOR_BLACK, smoothstep(fadeT));
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverseSweep),
        fadeColor);
    }
    return;
  }

  if (cfg.indicatorEffect == TS_IND_EFFECT_SOLID) {
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverseSweep),
        indicatorColor);
    }
    return;
  }

  uint32_t effectiveSweepMs = scaleDurationBySpeed(cfg, cfg.sweepDurationMs);
  if (fadeStart > 0u && effectiveSweepMs > fadeStart) {
    effectiveSweepMs = fadeStart;
  }
  if (effectiveSweepMs == 0u) effectiveSweepMs = 1u;

  const float progress = smoothstep(
    static_cast<float>(pulseElapsedMs) / static_cast<float>(effectiveSweepMs));

  if (cfg.indicatorEffect == TS_IND_EFFECT_PULSE) {
    const uint32_t pulseColor = lerpColor(COLOR_BLACK, indicatorColor, progress);
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverseSweep),
        pulseColor);
    }
    return;
  }

  const float head = progress * static_cast<float>(zoneCount);
  for (uint16_t i = 0; i < zoneCount; ++i) {
    const uint16_t pixel = physicalPixelIndex(
      static_cast<uint16_t>(startLogical + i), count, reverseSweep);
    strip.setPixelColor(pixel, lerpColor(COLOR_BLACK, indicatorColor, clamp01(head - static_cast<float>(i))));
  }
}

inline FrameRenderer renderSideStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg,
                                     bool reverseSweep, bool isLeft,
                                     bool brake, uint32_t brakeElapsedMs,
                                     bool indicatorSelected, bool indicatorPulse, uint32_t pulseElapsedMs) {
  const uint16_t count = strip.numPixels();
  if (!indicatorSelected) {
    if (brake) {
      fillStrip(strip, currentBrakeColor(cfg, brakeElapsedMs));
      return FrameRenderer::Brake;
    }
    fillStrip(strip, tailNeoColor(cfg));
    return FrameRenderer::Tail;
  }

  if (!indicatorPulse) {
    if (brake) {
      fillStrip(strip, currentBrakeColor(cfg, brakeElapsedMs));
      return FrameRenderer::Brake;
    }
    fillStrip(strip, COLOR_BLACK);
    return FrameRenderer::IndicatorOffBlack;
  }

  const uint32_t indColor = toNeoColor(isLeft ? cfg.leftIndicatorColor : cfg.rightIndicatorColor);
  if (!brake) {
    setIndicatorRange(strip, cfg, reverseSweep, indColor, pulseElapsedMs, 0u, count);
    return FrameRenderer::Indicator;
  }

  const uint16_t innerBrakeCount = brakeZoneCount(count);
  const uint32_t brakeColor = currentBrakeColor(cfg, brakeElapsedMs);
  for (uint16_t i = 0; i < innerBrakeCount; ++i) {
    strip.setPixelColor(physicalPixelIndex(i, count, reverseSweep), brakeColor);
  }
  const uint16_t outerIndicatorCount = static_cast<uint16_t>(count - innerBrakeCount);
  setIndicatorRange(strip, cfg, reverseSweep, indColor, pulseElapsedMs, innerBrakeCount, outerIndicatorCount);
  return FrameRenderer::BrakeAndIndicator;
}

inline void renderStrip(Adafruit_NeoPixel& strip, const StripConfig& cfg, bool isLeft,
                        bool brake, uint32_t brakeElapsedMs,
                        bool indicatorSelected, bool indicatorPulse, uint32_t pulseElapsedMs) {
  const FrameRenderer renderer = renderSideStrip(
    strip, g_cfg, cfg.reverseSweep, isLeft,
    brake, brakeElapsedMs, indicatorSelected, indicatorPulse, pulseElapsedMs);
  if (isLeft) {
    g_lastLeftRenderer = renderer;
  } else {
    g_lastRightRenderer = renderer;
  }
}

inline uint32_t animationOutputColor(uint32_t color, uint8_t brightness) {
  const uint8_t r = static_cast<uint8_t>((((color >> 16u) & 0xFFu) * brightness) / 255u);
  const uint8_t g = static_cast<uint8_t>((((color >> 8u) & 0xFFu) * brightness) / 255u);
  const uint8_t b = static_cast<uint8_t>(((color & 0xFFu) * brightness) / 255u);
  return Adafruit_NeoPixel::Color(r, g, b);
}

inline void renderAnimationSide(Adafruit_NeoPixel& strip,
                                const TwinSignalAnimation::ChannelFrame& channel,
                                bool reverseSweep) {
  if (!channel.enabled) {
    fillStrip(strip, COLOR_BLACK);
    return;
  }
  const uint16_t count = strip.numPixels();
  const uint8_t brightness = static_cast<uint8_t>(
      (static_cast<uint16_t>(channel.brightness) * channel.pulseLevel) / 255u);
  const uint8_t mode = channel.renderMode;
  const uint16_t progress = channel.progressPermille;
  const float progress01 = static_cast<float>(progress) / 1000.0f;
  const uint32_t color = (mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::Fade))
                           ? lerpColor(channel.fromColor, channel.color, progress01)
                           : channel.color;

  for (uint16_t logical = 0u; logical < count; ++logical) {
    uint32_t pixel = color;
    if (mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::Sweep)) {
      const uint16_t forwardHead = (count == 0u) ? 0u : static_cast<uint16_t>(
          (static_cast<uint32_t>(progress) * (count - 1u)) / 1000u);
      const uint16_t head = channel.reverse
                              ? static_cast<uint16_t>(count - 1u - forwardHead)
                              : forwardHead;
      pixel = (logical == head) ? color : COLOR_BLACK;
    } else if (mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::Fill) ||
               mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::ReverseFill)) {
      const uint16_t filled = static_cast<uint16_t>(
          (static_cast<uint32_t>(progress) * count) / 1000u);
      const bool reverse = channel.reverse ||
                           mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::ReverseFill);
      const uint16_t progressIndex = reverse
                                       ? static_cast<uint16_t>(count - 1u - logical)
                                       : logical;
      pixel = (progressIndex < filled) ? color : COLOR_BLACK;
    }
    strip.setPixelColor(
        physicalPixelIndex(logical, count, reverseSweep),
        animationOutputColor(pixel, brightness));
  }
}

inline void renderAnimationFrame(const TwinSignalAnimation::Frame& frame) {
  if ((frame.channelMask & TwinSignalAnimation::CHANNEL_LEFT) != 0u) {
    renderAnimationSide(leftStrip, frame.left, g_leftStripCfg.reverseSweep);
    g_lastLeftRenderer = FrameRenderer::Animation;
  } else {
    fillStrip(leftStrip, tailNeoColor());
    g_lastLeftRenderer = FrameRenderer::Tail;
  }
  if ((frame.channelMask & TwinSignalAnimation::CHANNEL_RIGHT) != 0u) {
    renderAnimationSide(rightStrip, frame.right, g_rightStripCfg.reverseSweep);
    g_lastRightRenderer = FrameRenderer::Animation;
  } else {
    fillStrip(rightStrip, tailNeoColor());
    g_lastRightRenderer = FrameRenderer::Tail;
  }
}

// ---------------------------------------------------------------------------
// Unified startup & preview animation rendering
// ---------------------------------------------------------------------------

inline void renderCometStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg, float norm) {
  const uint16_t count = strip.numPixels();
  if (count == 0u) return;
  const float countF = static_cast<float>(count);
  const float head = norm * (countF - 1.0f);
  const float tailWidth = COMET_TAIL_FRACTION * countF;
  const uint32_t baseColor = toNeoColor(cfg.startupColor);

  for (uint16_t i = 0; i < count; ++i) {
    const float dist = fabsf(static_cast<float>(i) - head);
    const float intensity = clamp01(1.0f - (dist / tailWidth));
    strip.setPixelColor(i, lerpColor(COLOR_BLACK, baseColor, intensity * intensity));
  }
}

inline void renderCenterExpandStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg, float progress) {
  const uint16_t n = strip.numPixels();
  const float center = (static_cast<float>(n) - 1.0f) * 0.5f;
  const float maxRadius = center + 0.5f;
  const float reach = smoothstep(progress) * maxRadius;
  const uint32_t baseColor = toNeoColor(cfg.startupColor);
  for (uint16_t i = 0; i < n; ++i) {
    const float dist = fabsf(static_cast<float>(i) - center);
    const float cov = clamp01(reach - dist + 0.5f);
    strip.setPixelColor(i, lerpColor(COLOR_BLACK, baseColor, cov));
  }
}

inline void renderPulseWaveStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg, float phase) {
  const uint32_t baseColor = toNeoColor(cfg.startupColor);
  const float intensity = 0.5f - 0.5f * cosf(phase * 6.2831853f);
  fillStrip(strip, lerpColor(COLOR_BLACK, baseColor, smoothstep(intensity)));
}

inline void fillOutward(Adafruit_NeoPixel& strip, uint32_t fromColor, uint32_t toColor, float t) {
  const float head = t * static_cast<float>(strip.numPixels());
  for (uint16_t i = 0; i < strip.numPixels(); ++i) {
    const float coverage = clamp01(head - static_cast<float>(i));
    strip.setPixelColor(i, lerpColor(fromColor, toColor, coverage));
  }
}

inline uint32_t startupPhaseDurationMs(const TwinSignalRuntimeConfig& cfg, StartupPhase phase) {
  switch (phase) {
    case StartupPhase::CometOut:
    case StartupPhase::CometIn: return scaleDurationBySpeed(cfg, STARTUP_COMET_MS);
    case StartupPhase::Fill:    return scaleDurationBySpeed(cfg, STARTUP_FILL_MS);
    case StartupPhase::Settle:  return scaleDurationBySpeed(cfg, STARTUP_SETTLE_MS);
    case StartupPhase::Done:    return 0u;
  }
  return 0u;
}

inline uint32_t startupPhaseDurationMs(StartupPhase phase) {
  return startupPhaseDurationMs(g_cfg, phase);
}

inline StartupPhase startupNextPhase(StartupPhase phase) {
  switch (phase) {
    case StartupPhase::CometOut: return StartupPhase::CometIn;
    case StartupPhase::CometIn:  return StartupPhase::Fill;
    case StartupPhase::Fill:     return StartupPhase::Settle;
    default:                     return StartupPhase::Done;
  }
}

inline void renderStartupFrame(Adafruit_NeoPixel& left, Adafruit_NeoPixel& right,
                               const TwinSignalRuntimeConfig& cfg, StartupPhase phase, float t) {
  const uint32_t startupColor = toNeoColor(cfg.startupColor);
  const uint32_t tailColor = tailNeoColor(cfg);

  if (cfg.startupEffect == TS_STARTUP_EFFECT_CENTER_EXPAND) {
    switch (phase) {
      case StartupPhase::CometOut:
      case StartupPhase::Fill:
        renderCenterExpandStrip(left, cfg, t);
        renderCenterExpandStrip(right, cfg, t);
        break;
      case StartupPhase::CometIn:
        renderCenterExpandStrip(left, cfg, 1.0f - t);
        renderCenterExpandStrip(right, cfg, 1.0f - t);
        break;
      case StartupPhase::Settle: {
        const uint32_t c = lerpColor(startupColor, tailColor, smoothstep(t));
        fillStrip(left, c);
        fillStrip(right, c);
        break;
      }
      case StartupPhase::Done:
        break;
    }
    return;
  }

  if (cfg.startupEffect == TS_STARTUP_EFFECT_PULSE_WAVE) {
    switch (phase) {
      case StartupPhase::CometOut:
      case StartupPhase::CometIn:
      case StartupPhase::Fill:
        renderPulseWaveStrip(left, cfg, t);
        renderPulseWaveStrip(right, cfg, t);
        break;
      case StartupPhase::Settle: {
        const uint32_t c = lerpColor(startupColor, tailColor, smoothstep(t));
        fillStrip(left, c);
        fillStrip(right, c);
        break;
      }
      case StartupPhase::Done:
        break;
    }
    return;
  }

  switch (phase) {
    case StartupPhase::CometOut:
      renderCometStrip(left, cfg, smoothstep(t));
      renderCometStrip(right, cfg, smoothstep(t));
      break;
    case StartupPhase::CometIn:
      renderCometStrip(left, cfg, 1.0f - smoothstep(t));
      renderCometStrip(right, cfg, 1.0f - smoothstep(t));
      break;
    case StartupPhase::Fill: {
      const float s = smoothstep(t);
      fillOutward(left, COLOR_BLACK, startupColor, s);
      fillOutward(right, COLOR_BLACK, startupColor, s);
      break;
    }
    case StartupPhase::Settle: {
      const uint32_t c = lerpColor(startupColor, tailColor, smoothstep(t));
      fillStrip(left, c);
      fillStrip(right, c);
      break;
    }
    case StartupPhase::Done:
      break;
  }
}

inline void renderStartupFrame(StartupPhase phase, float t) {
  g_lastLeftRenderer = FrameRenderer::Startup;
  g_lastRightRenderer = FrameRenderer::Startup;
  renderStartupFrame(leftStrip, rightStrip, g_cfg, phase, t);
}

inline void renderPreviewStartupCycle(Adafruit_NeoPixel& left, Adafruit_NeoPixel& right,
                                      const TwinSignalRuntimeConfig& cfg, uint32_t elapsedMs) {
  if (!cfg.runStartupAnimation) {
    const uint32_t tail = tailNeoColor(cfg);
    fillStrip(left, tail);
    fillStrip(right, tail);
    return;
  }
  const uint32_t cometMs = startupPhaseDurationMs(cfg, StartupPhase::CometOut);
  const uint32_t fillMs = startupPhaseDurationMs(cfg, StartupPhase::Fill);
  const uint32_t settleMs = startupPhaseDurationMs(cfg, StartupPhase::Settle);
  const uint32_t phase2 = cometMs * 2u;
  const uint32_t phase3 = phase2 + fillMs;
  const uint32_t totalMs = phase3 + settleMs;
  const uint32_t cycle = totalMs > 0u ? (elapsedMs % totalMs) : 0u;

  if (cycle < cometMs) {
    renderStartupFrame(left, right, cfg, StartupPhase::CometOut,
                       static_cast<float>(cycle) / static_cast<float>(cometMs));
  } else if (cycle < phase2) {
    renderStartupFrame(left, right, cfg, StartupPhase::CometIn,
                       static_cast<float>(cycle - cometMs) / static_cast<float>(cometMs));
  } else if (cycle < phase3) {
    renderStartupFrame(left, right, cfg, StartupPhase::Fill,
                       static_cast<float>(cycle - phase2) / static_cast<float>(fillMs));
  } else {
    renderStartupFrame(left, right, cfg, StartupPhase::Settle,
                       static_cast<float>(cycle - phase3) / static_cast<float>(settleMs));
  }
}

inline void renderPreviewFrame(const TwinSignalRuntimeConfig& cfg, uint8_t scenario, uint32_t elapsedMs) {
  const uint32_t tail = tailNeoColor(cfg);
  if (scenario == TS_PREVIEW_STARTUP) {
    renderPreviewStartupCycle(leftStrip, rightStrip, cfg, elapsedMs);
  } else if (scenario == TS_PREVIEW_PASS) {
    const uint32_t cycleMs = scaleDurationBySpeed(cfg, 900u);
    const uint32_t phase = cycleMs > 0u ? (elapsedMs % cycleMs) : 0u;
    const uint32_t passColor = toNeoColor(cfg.passColor);
    if (cfg.passEffect == TS_PASS_EFFECT_DOUBLE_FLASH) {
      const uint32_t t1 = scaleDurationBySpeed(cfg, 140u);
      const uint32_t t2 = scaleDurationBySpeed(cfg, 240u);
      const uint32_t t3 = scaleDurationBySpeed(cfg, 380u);
      const uint32_t color = (phase < t1 || (phase >= t2 && phase < t3)) ? passColor : tail;
      fillStrip(leftStrip, color);
      fillStrip(rightStrip, color);
    } else if (cfg.passEffect == TS_PASS_EFFECT_SOLID_FLASH) {
      const uint32_t halfCycle = scaleDurationBySpeed(cfg, 450u);
      const uint32_t color = (phase < halfCycle) ? passColor : tail;
      fillStrip(leftStrip, color);
      fillStrip(rightStrip, color);
    } else {
      const uint32_t sweepMs = scaleDurationBySpeed(cfg, 420u);
      const float progress = clamp01(static_cast<float>(phase) / static_cast<float>(sweepMs));
      fillOutward(leftStrip, tail, passColor, progress);
      fillOutward(rightStrip, tail, passColor, progress);
    }
  } else {
    const bool brake = scenario == TS_PREVIEW_BRAKE || scenario == TS_PREVIEW_BRAKE_LEFT ||
                       scenario == TS_PREVIEW_BRAKE_RIGHT || scenario == TS_PREVIEW_BRAKE_HAZARD;
    const bool leftActive = scenario == TS_PREVIEW_LEFT_INDICATOR || scenario == TS_PREVIEW_HAZARD ||
                            scenario == TS_PREVIEW_BRAKE_LEFT || scenario == TS_PREVIEW_BRAKE_HAZARD;
    const bool rightActive = scenario == TS_PREVIEW_RIGHT_INDICATOR || scenario == TS_PREVIEW_HAZARD ||
                             scenario == TS_PREVIEW_BRAKE_RIGHT || scenario == TS_PREVIEW_BRAKE_HAZARD;
    const bool anyIndicator = leftActive || rightActive;
    const uint32_t periodMs = cfg.indicatorPeriodMs > 0u ? cfg.indicatorPeriodMs : 1u;
    const uint32_t phase = anyIndicator ? (elapsedMs % periodMs) : 0u;
    const bool pulseOn = anyIndicator && (phase < cfg.indicatorOnMs);
    const uint32_t pulseElapsed = pulseOn ? phase : 0u;
    renderSideStrip(leftStrip, cfg, cfg.leftReverseSweep, true, brake, elapsedMs, leftActive, pulseOn, pulseElapsed);
    renderSideStrip(rightStrip, cfg, cfg.rightReverseSweep, false, brake, elapsedMs, rightActive, pulseOn, pulseElapsed);
  }
  g_lastLeftRenderer = FrameRenderer::Preview;
  g_lastRightRenderer = FrameRenderer::Preview;
}

// Advances the startup state machine without blocking inputs or suppressing
// active braking. Returns true when startup is finished (or skipped).
inline bool advanceStartupState(uint32_t now, bool brakeActive) {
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
