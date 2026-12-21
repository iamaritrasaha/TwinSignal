// TwinSignal unified live + hardware-preview LED rendering engine.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Adafruit_NeoPixel.h>
#include <math.h>
#include <stdint.h>
#include "twinsignal_config.h"
#include "twinsignal_math.h"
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
// Phase 1: per-frame fade easing
//
// A fade driven by a 0..255 envelope can drop tens of code values between two
// 16 ms frames (the 150 ms indicator fade-out moves ~13 codes per frame at the
// bright end). This one-byte-per-strip state lets the renderer move toward the
// frame's target envelope instead of snapping to it, spreading each 8-bit step
// over several frames.
//
// The state is reset by every non-fade renderer, so fade residue can never
// reach the steady tail, the brake renderer, an indicator plateau or a
// completed startup. Full-on and full-off stay exactly reachable: easeTowardU8
// snaps at 0 and 255, and every fade target that reaches its end passes those.
// ---------------------------------------------------------------------------
constexpr uint8_t FADE_TAG_NONE = 0u;
constexpr uint8_t FADE_TAG_INDICATOR = 1u;
constexpr uint8_t FADE_TAG_STARTUP_SETTLE = 2u;
constexpr uint8_t FADE_TAG_ANIMATION = 3u;
constexpr uint8_t FADE_EASE_DIVISOR = 4u;  // ~1/4 of the remaining distance per frame

struct FadeEaseState {
  uint8_t value;
  uint8_t tag;
  bool primed;
};

inline FadeEaseState& fadeEaseState(const Adafruit_NeoPixel& strip) {
  static FadeEaseState leftState{0u, FADE_TAG_NONE, false};
  static FadeEaseState rightState{0u, FADE_TAG_NONE, false};
  return (&strip == &leftStrip) ? leftState : rightState;
}

inline void fadeEaseReset(const Adafruit_NeoPixel& strip) {
  FadeEaseState& state = fadeEaseState(strip);
  state.tag = FADE_TAG_NONE;
  state.primed = false;
  state.value = 0u;
}

// Eases the 0..255 fade envelope toward this frame's target. The first frame of
// a fade (or a change of fade tag) primes the state, so a fade always starts at
// its own target rather than easing in from the previous effect's residue.
inline uint8_t fadeEaseEnvelope(const Adafruit_NeoPixel& strip, uint8_t tag, uint8_t target) {
  FadeEaseState& state = fadeEaseState(strip);
  if (!state.primed || state.tag != tag) {
    state.primed = true;
    state.tag = tag;
    state.value = target;
    return target;
  }
  state.value = easeTowardU8(state.value, target, FADE_EASE_DIVISOR);
  return state.value;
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
  const uint32_t scaledStepMs = scaleDurationBySpeed(cfg, cfg.brakeStrobeStepMs);
  // Phase 1: a strobe half-period below two render frames aliases into an
  // irregular blink at high animation speed. Clamp only the strobe *step*; the
  // strobe window, the colours and the steady brake output are unchanged, and
  // the default 100 % step (60 ms) is already above the clamp.
  const uint32_t stepMs = scaledStepMs < MIN_STROBE_STEP_MS ? MIN_STROBE_STEP_MS : scaledStepMs;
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
    // Phase 1: smoothstep shapes the fade, per-frame easing spreads its 8-bit
    // steps across frames, and gamma 2.2 keeps the perceived fade linear.
    // Envelope 0 maps to exact black, so the ON -> OFF handoff is unchanged.
    const uint8_t target = envelopeToU8(smoothstep(fadeT));
    const uint8_t eased = fadeEaseEnvelope(strip, FADE_TAG_INDICATOR, target);
    const uint32_t fadeColor = lerpColor(indicatorColor, COLOR_BLACK,
                                        gamma22F(static_cast<float>(eased) / 255.0f));
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverseSweep),
        fadeColor);
    }
    return;
  }

  if (cfg.indicatorEffect == TS_IND_EFFECT_SOLID) {
    fadeEaseReset(strip);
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
    fadeEaseReset(strip);
    // Phase 1: gamma on the uniform black -> indicator luminance ramp. Exact at
    // both ends, so the fully-on plateau still emits indicatorColor unchanged.
    const uint32_t pulseColor = lerpColor(COLOR_BLACK, indicatorColor, gamma22F(progress));
    for (uint16_t i = 0; i < zoneCount; ++i) {
      strip.setPixelColor(
        physicalPixelIndex(static_cast<uint16_t>(startLogical + i), count, reverseSweep),
        pulseColor);
    }
    return;
  }

  // Sweep: the moving head keeps its existing linear sub-pixel coverage curve.
  // Gamma here would reshape the head geometry of every sweep (and of the
  // comet/fill startup ramps) rather than correcting a luminance fade, which is
  // outside the Phase 1 smoothing scope.
  fadeEaseReset(strip);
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
    fadeEaseReset(strip);  // steady tail / steady brake: no fade state may leak
    if (brake) {
      fillStrip(strip, currentBrakeColor(cfg, brakeElapsedMs));
      return FrameRenderer::Brake;
    }
    fillStrip(strip, tailNeoColor(cfg));
    return FrameRenderer::Tail;
  }

  if (!indicatorPulse) {
    fadeEaseReset(strip);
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
    fadeEaseReset(strip);
    fillStrip(strip, COLOR_BLACK);
    return;
  }
  const uint16_t count = strip.numPixels();
  const uint8_t brightness = static_cast<uint8_t>(
      (static_cast<uint16_t>(channel.brightness) * channel.pulseLevel) / 255u);
  const uint8_t mode = channel.renderMode;
  // Phase 1: 16-bit authoring progress (0..65535) replaces the old 0..1000
  // permille scale. The wire package format is unchanged - only the internal
  // interpreter resolution, so a long fade is no longer quantised to
  // duration/1000 and a sweep head can sit between pixels.
  const uint16_t progress = channel.progress16;
  const float progress01 = static_cast<float>(progress) / 65535.0f;
  uint32_t color = channel.color;
  if (mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::Fade)) {
    // Per-frame easing + gamma on the from -> to colour fade.
    const uint8_t target = envelopeToU8(progress01);
    const uint8_t eased = fadeEaseEnvelope(strip, FADE_TAG_ANIMATION, target);
    color = lerpColor(channel.fromColor, channel.color,
                      gamma22F(static_cast<float>(eased) / 255.0f));
  } else {
    fadeEaseReset(strip);
  }

  for (uint16_t logical = 0u; logical < count; ++logical) {
    uint32_t pixel = color;
    if (mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::Sweep)) {
      // Phase 1: a squared trail behind a sub-pixel head (same falloff as
      // renderCometStrip) instead of a single lit pixel hopping between LEDs.
      const float span = (count > 1u) ? static_cast<float>(count - 1u) : 0.0f;
      const float forwardHead = progress01 * span;
      const float head = channel.reverse ? (span - forwardHead) : forwardHead;
      const float tailWidth = COMET_TAIL_FRACTION * static_cast<float>(count);
      const float dist = fabsf(static_cast<float>(logical) - head);
      const float intensity = clamp01(1.0f - (dist / (tailWidth > 0.0f ? tailWidth : 1.0f)));
      pixel = lerpColor(COLOR_BLACK, color, intensity * intensity);
    } else if (mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::Fill) ||
               mode == static_cast<uint8_t>(TwinSignalAnimation::RenderMode::ReverseFill)) {
      const uint16_t filled = static_cast<uint16_t>(
          (static_cast<uint32_t>(progress) * count) / 65535u);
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
  // Phase 1: uniform luminance oscillation -> gamma 2.2. Exact at both ends
  // (envelope 0 = black, envelope 1 = exact startupColor).
  fillStrip(strip, lerpColor(COLOR_BLACK, baseColor, gamma22F(smoothstep(intensity))));
}

// Phase 1: startup settle blend (bright startup colour -> dim running tail).
// Eased per strip and gamma-corrected. Envelope 255 yields exactly the tail
// colour, so the first steady-tail frame after startup is unchanged.
inline void fillSettle(Adafruit_NeoPixel& left, Adafruit_NeoPixel& right,
                       const TwinSignalRuntimeConfig& cfg, float t) {
  const uint32_t from = toNeoColor(cfg.startupColor);
  const uint32_t to = tailNeoColor(cfg);
  const uint8_t target = envelopeToU8(smoothstep(t));
  const uint8_t easedLeft = fadeEaseEnvelope(left, FADE_TAG_STARTUP_SETTLE, target);
  const uint8_t easedRight = fadeEaseEnvelope(right, FADE_TAG_STARTUP_SETTLE, target);
  fillStrip(left, lerpColor(from, to, gamma22F(static_cast<float>(easedLeft) / 255.0f)));
  fillStrip(right, lerpColor(from, to, gamma22F(static_cast<float>(easedRight) / 255.0f)));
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

// ---------------------------------------------------------------------------
// Custom startup presets (TS_STARTUP_EFFECT 3..9)
//
// Procedural ports of the PulseShift phone renderers in
// EnergySpinUpAnimation.kt so device output matches the preview. All custom
// presets run on the app's flat 1550 ms startup cycle (2x340 comet + 420 fill
// + 450 settle, speed-normalized); renderCustomStartupFrame receives that
// scaled cycle value. Safety arbitration (brake/indicator priority) is
// unchanged: these only render when the caller allows startup output.
// ---------------------------------------------------------------------------

// Energy Spin-Up: 6000 ms timeline (compressed to its first 1550 ms here).
// Twelve accelerating volleys sweep from tail to center between 300 and
// 3980 ms; convergence shimmer, white impact and cooldown start later and are
// unreachable inside the 1550 ms cycle, matching the phone preview exactly.
struct TwinSignalVolley { uint16_t startMs; uint16_t endMs; };
constexpr TwinSignalVolley kCustomVolleys[12] = {
    {300, 720}, {1000, 1380}, {1580, 1920}, {2050, 2350}, {2430, 2700},
    {2740, 2980}, {2990, 3210}, {3200, 3400}, {3380, 3570}, {3540, 3720},
    {3685, 3860}, {3820, 3980},
};

inline uint32_t spinUpBackground(uint32_t idle, float p1, float normPos) {
  const uint32_t deepGlowPeak = Adafruit_NeoPixel::Color(185, 8, 0);
  const float centerWeightedGlow = smoothstep(p1) * (0.78f + 0.22f * (1.0f - normPos));
  return lerpColor(idle, deepGlowPeak, centerWeightedGlow);
}

inline uint32_t spinUpVolleyBlend(uint32_t background, float p1, float normPos, uint32_t timelineMs) {
  const uint32_t volleyCoreStart = Adafruit_NeoPixel::Color(255, 22, 4);
  const uint32_t volleyCorePeak = Adafruit_NeoPixel::Color(255, 64, 18);
  float volleyAlpha = 0.0f;
  for (const auto& volley : kCustomVolleys) {
    if (timelineMs < volley.startMs || timelineMs >= volley.endMs) continue;
    const float vp = static_cast<float>(timelineMs - volley.startMs) /
                     static_cast<float>(volley.endMs - volley.startMs);
    const float headPos = 1.0f - vp;
    float spatialAlpha;
    if (normPos < headPos) {
      spatialAlpha = clamp01(1.0f - (headPos - normPos) / 0.10f);
    } else {
      spatialAlpha = powf(clamp01(1.0f - (normPos - headPos) / 0.34f), 1.6f);
    }
    const float entryEnvelope = smoothstep(vp / 0.08f);
    const float contribution = spatialAlpha * entryEnvelope;
    if (contribution > volleyAlpha) volleyAlpha = contribution;
  }
  if (volleyAlpha <= 0.0f) return background;
  const float volleyStrength = 0.72f + 0.28f * p1;
  const uint32_t coreColor = lerpColor(volleyCoreStart, volleyCorePeak, p1);
  return lerpColor(background, coreColor, clamp01(volleyAlpha * volleyStrength));
}

inline void renderSpinUpStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg,
                              bool reverse, uint32_t timelineMs) {
  const uint16_t count = strip.numPixels();
  if (count == 0u) return;
  const uint32_t idle = tailNeoColor(cfg);
  const uint32_t deepGlowPeak = Adafruit_NeoPixel::Color(185, 8, 0);
  const float p1 = smoothstep(clamp01(static_cast<float>(timelineMs) / 3900.0f));
  for (uint16_t i = 0; i < count; ++i) {
    const float normPos = (count > 1u) ? static_cast<float>(i) / static_cast<float>(count - 1u) : 0.0f;
    uint32_t color;
    if (timelineMs < 300u) {
      color = idle;
    } else if (timelineMs < 3900u) {
      color = spinUpVolleyBlend(spinUpBackground(idle, p1, normPos), p1, normPos, timelineMs);
    } else {
      color = lerpColor(idle, deepGlowPeak, smoothstep(p1) * (0.78f + 0.22f * (1.0f - normPos)));
    }
    strip.setPixelColor(physicalPixelIndex(i, count, reverse), color);
  }
}

inline void renderGatlingStretchStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg,
                                      bool reverse, uint32_t t) {
  const uint16_t count = strip.numPixels();
  const uint32_t tail = tailNeoColor(cfg);
  const uint32_t burst = Adafruit_NeoPixel::Color(255, 120, 20);
  const uint32_t core = Adafruit_NeoPixel::Color(255, 240, 200);
  const float cycle = static_cast<float>(t % 800u) / 800.0f;
  const float stretchHead = (static_cast<float>(t) / 4000.0f) * static_cast<float>(count);
  for (uint16_t i = 0; i < count; ++i) {
    const float dist = fabsf(static_cast<float>(i) - stretchHead * cycle);
    const uint32_t color = (dist < 2.5f) ? lerpColor(burst, core, 1.0f - dist / 2.5f) : tail;
    strip.setPixelColor(physicalPixelIndex(i, count, reverse), color);
  }
}

inline uint32_t warMachineColor(const TwinSignalRuntimeConfig& cfg, uint32_t t) {
  const uint32_t armorRed = lerpColor(tailNeoColor(cfg), Adafruit_NeoPixel::Color(220, 10, 0), 0.6f);
  const uint32_t metallicWhite = Adafruit_NeoPixel::Color(240, 245, 255);
  const float rawPulse = clamp01(sinf((static_cast<float>(t) / 300.0f) * 3.14159265f));
  // Phase 1: whole-strip luminance pulse -> gamma 2.2 so the dim half of the
  // cycle no longer steps between widely spaced code values.
  const float pulsePhase = gamma22F(rawPulse);
  const uint32_t blend = lerpColor(armorRed, metallicWhite, pulsePhase * 0.7f);
  if (t >= 3200u && t < 3900u) return blend;
  return lerpColor(tailNeoColor(cfg), blend, pulsePhase);
}

inline void renderBladeStormStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg,
                                  bool reverse, uint32_t t) {
  const uint16_t count = strip.numPixels();
  const uint32_t tail = tailNeoColor(cfg);
  const uint32_t cyan = Adafruit_NeoPixel::Color(0, 220, 255);
  const uint32_t white = Adafruit_NeoPixel::Color(255, 255, 255);
  const float pos = static_cast<float>(t % 1200u) / 1200.0f;
  const float head = pos * static_cast<float>(count);
  for (uint16_t i = 0; i < count; ++i) {
    const float dist = fabsf(static_cast<float>(i) - head);
    const uint32_t color = (dist < 1.8f) ? lerpColor(cyan, white, 1.0f - dist / 1.8f) : tail;
    strip.setPixelColor(physicalPixelIndex(i, count, reverse), color);
  }
}

inline void renderPredatorHuntStrip(Adafruit_NeoPixel& strip, const TwinSignalRuntimeConfig& cfg,
                                    uint32_t t) {
  const uint16_t count = strip.numPixels();
  const uint32_t tail = tailNeoColor(cfg);
  const uint32_t core = Adafruit_NeoPixel::Color(255, 0, 30);
  const uint32_t glow = Adafruit_NeoPixel::Color(255, 180, 180);
  const float scanPos = fabsf(sinf((static_cast<float>(t) / 1500.0f) * 3.14159265f));
  const float head = scanPos * static_cast<float>(count - 1u);
  for (uint16_t i = 0; i < count; ++i) {
    const float dist = fabsf(static_cast<float>(i) - head);
    strip.setPixelColor(i, (dist < 1.5f) ? lerpColor(core, glow, 1.0f - dist / 1.5f) : tail);
  }
}

inline uint32_t glitchStormColor(const TwinSignalRuntimeConfig& cfg, uint32_t t, uint16_t i,
                                 uint8_t seed) {
  const uint32_t tail = tailNeoColor(cfg);
  const uint32_t palette[3] = {
      Adafruit_NeoPixel::Color(0, 255, 230),
      Adafruit_NeoPixel::Color(255, 0, 180),
      Adafruit_NeoPixel::Color(255, 255, 255),
  };
  const uint32_t step = t / 90u;
  if (((step + i * 7u + seed) % 5u) == 0u) {
    return palette[(step + i) % 3u];
  }
  return tail;
}

inline void renderThunderFrame(Adafruit_NeoPixel& left, Adafruit_NeoPixel& right, uint32_t t) {
  const bool strike = (t >= 600u && t < 720u) || (t >= 1100u && t < 1180u) ||
                      (t >= 1900u && t < 2080u);
  const uint32_t color = strike
      ? (((t / 50u) % 2u == 0u) ? Adafruit_NeoPixel::Color(255, 255, 255)
                                : Adafruit_NeoPixel::Color(120, 200, 255))
      : COLOR_BLACK;
  fillStrip(left, color);
  fillStrip(right, color);
}

inline void renderCustomStartupFrame(Adafruit_NeoPixel& left, Adafruit_NeoPixel& right,
                                     const TwinSignalRuntimeConfig& cfg, uint32_t scaledCycleMs) {
  const uint32_t t = scaledCycleMs;
  switch (cfg.startupEffect) {
    case TS_STARTUP_EFFECT_ENERGY_SPINUP:
      renderSpinUpStrip(left, cfg, g_leftStripCfg.reverseSweep, t);
      renderSpinUpStrip(right, cfg, g_rightStripCfg.reverseSweep, t);
      break;
    case TS_STARTUP_EFFECT_GATLING_STRETCH:
      renderGatlingStretchStrip(left, cfg, g_leftStripCfg.reverseSweep, t);
      renderGatlingStretchStrip(right, cfg, g_rightStripCfg.reverseSweep, t);
      break;
    case TS_STARTUP_EFFECT_WAR_MACHINE: {
      const uint32_t color = warMachineColor(cfg, t);
      fillStrip(left, color);
      fillStrip(right, color);
      break;
    }
    case TS_STARTUP_EFFECT_BLADE_STORM:
      renderBladeStormStrip(left, cfg, g_leftStripCfg.reverseSweep, t);
      renderBladeStormStrip(right, cfg, g_rightStripCfg.reverseSweep, t);
      break;
    case TS_STARTUP_EFFECT_PREDATOR_HUNT:
      renderPredatorHuntStrip(left, cfg, t);
      renderPredatorHuntStrip(right, cfg, t);
      break;
    case TS_STARTUP_EFFECT_GLITCH_STORM:
      for (uint16_t i = 0; i < left.numPixels(); ++i) {
        left.setPixelColor(i, glitchStormColor(cfg, t, i, 1u));
        right.setPixelColor(i, glitchStormColor(cfg, t, i, 2u));
      }
      break;
    case TS_STARTUP_EFFECT_THUNDER:
      renderThunderFrame(left, right, t);
      break;
    default:
      break;
  }
}

// Reconstruct the app's flat speed-scaled startup cycle from the phase cursor:
// sum of the preceding phase durations plus the in-phase fraction of the current
// phase, all scaled by the animation speed setting.
//
// Phase 1 fix: the preceding-phase offsets used to be summed from the UNSCALED
// base durations while only the total was speed-scaled, so at speeds above
// 100 % the cursor ran past the scaled total and the Fill and Settle phases
// rendered one frozen frame (the clamp). Offsets, the in-phase fraction and the
// total now all use the same scaled phase durations, and the total is the sum
// of the real phase durations (the actual startup window), so no clamp can bite
// mid-phase. The base durations are read from the compile-time constants instead
// of a duplicated literal table, so they can no longer drift. At 100 % speed the
// mapping is byte-identical to the previous implementation (0..1550 ms).
inline uint32_t customStartupCycleMs(const TwinSignalRuntimeConfig& cfg, StartupPhase phase, float t) {
  static constexpr uint32_t kPhaseBaseMs[4] = {
      STARTUP_COMET_MS, STARTUP_COMET_MS, STARTUP_FILL_MS, STARTUP_SETTLE_MS};
  uint32_t offset = 0u;
  uint32_t total = 0u;
  for (int i = 0; i < 4; ++i) {
    const uint32_t scaledPhase = scaleDurationBySpeed(cfg, kPhaseBaseMs[i]);
    total += scaledPhase;
    if (i < static_cast<int>(phase)) offset += scaledPhase;
  }
  if (phase == StartupPhase::Done) return total;
  const int index = static_cast<int>(phase);
  if (index < 0 || index > 3) return total;
  const uint32_t scaledPhase = scaleDurationBySpeed(cfg, kPhaseBaseMs[index]);
  const uint32_t scaled = offset + static_cast<uint32_t>(clamp01(t) * static_cast<float>(scaledPhase) + 0.5f);
  return (scaled > total) ? total : scaled;
}

inline void renderStartupFrame(Adafruit_NeoPixel& left, Adafruit_NeoPixel& right,
                               const TwinSignalRuntimeConfig& cfg, StartupPhase phase, float t) {
  if (cfg.startupEffect >= TS_STARTUP_EFFECT_ENERGY_SPINUP &&
      phase != StartupPhase::Done) {
    renderCustomStartupFrame(left, right, cfg, customStartupCycleMs(cfg, phase, t));
    return;
  }
  const uint32_t startupColor = toNeoColor(cfg.startupColor);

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
        fillSettle(left, right, cfg, t);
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
        fillSettle(left, right, cfg, t);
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
      fillSettle(left, right, cfg, t);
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
