// Fixed-memory v3.6 custom TSAN animation parser, upload staging, and renderer.
// Matches PulseShift Android TwinSignalAnimationPackageSerializer & EnergySpinUpRenderer.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <Adafruit_NeoPixel.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "twinsignal_animation.h"
#include "twinsignal_ble_protocol.h"
#include "twinsignal_config.h"

namespace TwinSignalCustomAnimation {

inline constexpr uint8_t SCHEMA_VERSION = 1u;
inline constexpr uint8_t HEADER_BYTES = 21u;
inline constexpr uint8_t VOLLEY_ENTRY_BYTES = 4u;
inline constexpr uint8_t KEYFRAME_ENTRY_BYTES = 14u;
inline constexpr uint8_t TRAILER_CRC_BYTES = 4u;
inline constexpr size_t MIN_PACKAGE_BYTES =
    HEADER_BYTES + KEYFRAME_ENTRY_BYTES + TRAILER_CRC_BYTES;  // 39 B
inline constexpr size_t MAX_PACKAGE_BYTES = 2048u;
inline constexpr uint8_t MAX_VOLLEYS = 64u;
inline constexpr uint8_t MAX_FRAMES = 64u;
inline constexpr uint16_t MIN_DURATION_MS = 100u;
inline constexpr uint16_t MAX_DURATION_MS = 30000u;
inline constexpr uint16_t MIN_FRAME_DURATION_MS = 20u;
inline constexpr uint8_t MAX_CHUNK_BYTES = TWINSIGNAL_CMD_V3_MAX_PAYLOAD - 4u;  // 215 B

inline constexpr uint8_t PRESET_ENERGY_SPIN_UP = 1u;
inline constexpr uint8_t PRESET_COMET_FILL = 2u;
inline constexpr uint8_t PRESET_CENTER_EXPAND = 3u;
inline constexpr uint8_t PRESET_PULSE_WAVE = 4u;

inline constexpr uint8_t FLAG_SYMMETRICAL = 0x01u;
inline constexpr uint8_t FLAG_RAM_ONLY = 0x02u;
inline constexpr uint8_t FLAG_LEFT_REVERSE = 0x04u;
inline constexpr uint8_t FLAG_RIGHT_REVERSE = 0x08u;
inline constexpr uint8_t FLAG_KNOWN_MASK = 0x0Fu;

enum EffectMode : uint8_t {
  EFFECT_SOLID_IDLE = 0u,
  EFFECT_OUTER_TO_CENTER_VOLLEYS = 1u,
  EFFECT_CENTER_CONVERGENCE_SHIMMER = 2u,
  EFFECT_FULL_IMPACT_FLASH = 3u,
  EFFECT_SMOOTH_COOLDOWN = 4u,
  EFFECT_BUILTIN_EFFECT = 5u
};

enum class PlaybackState : uint8_t {
  Empty = 0,
  Stopped = 1,
  Running = 2,
  Completed = 3
};

using Result = TwinSignalAnimation::Result;

struct Volley {
  uint16_t startMs = 0u;
  uint16_t durationMs = 0u;
};

struct Keyframe {
  uint16_t startMs = 0u;
  uint16_t endMs = 0u;
  uint8_t phaseIndex = 0u;
  uint8_t effectMode = 0u;
  TwinSignalRgb startColor{};
  TwinSignalRgb endColor{};
  uint8_t intensityStart = 0u;
  uint8_t intensityEnd = 0u;
};

struct Package {
  uint8_t presetCode = 0u;
  uint8_t flags = 0u;
  uint8_t brightness = BRIGHTNESS;
  uint8_t speedPct = TWINSIGNAL_DEFAULT_ANIMATION_SPEED_PCT;
  uint8_t leftPixelCount = TWINSIGNAL_DEFAULT_PIXELS;
  uint8_t rightPixelCount = TWINSIGNAL_DEFAULT_PIXELS;
  bool leftReverseSweep = false;
  bool rightReverseSweep = false;
  uint16_t totalDurationMs = 0u;
  TwinSignalRgb idleColor{};
  TwinSignalRgb cooldownTarget{};
  uint8_t volleyCount = 0u;
  uint8_t keyframeCount = 0u;
  uint32_t crc32 = 0u;
  Volley volleys[MAX_VOLLEYS]{};
  Keyframe keyframes[MAX_FRAMES]{};
};

inline float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

inline float smoothstep(float v) {
  const float t = clamp01(v);
  return t * t * (3.0f - 2.0f * t);
}

inline uint8_t lerpChannel(uint8_t from, uint8_t to, float t) {
  const float p = clamp01(t);
  const long rounded = lroundf(static_cast<float>(from) + static_cast<float>(to - from) * p);
  if (rounded <= 0L) return 0u;
  if (rounded >= 255L) return 255u;
  return static_cast<uint8_t>(rounded);
}

inline TwinSignalRgb lerpRgb(const TwinSignalRgb& from, const TwinSignalRgb& to, float t) {
  const float p = clamp01(t);
  return TwinSignalRgb{
      lerpChannel(from.r, to.r, p),
      lerpChannel(from.g, to.g, p),
      lerpChannel(from.b, to.b, p)
  };
}

inline Result parsePackage(const uint8_t* bytes, size_t length, Package& out) {
  if (bytes == nullptr || length < MIN_PACKAGE_BYTES || length > MAX_PACKAGE_BYTES) {
    return Result::InvalidPackage;
  }
  if (memcmp(bytes, "TSAN", 4u) != 0) {
    return Result::InvalidPackage;
  }
  if (bytes[4] != SCHEMA_VERSION) {
    return Result::UnsupportedVersion;
  }

  const uint8_t presetCode = bytes[5];
  const uint8_t flags = bytes[6];
  const uint8_t brightness = bytes[7];
  const uint8_t speedPct = bytes[8];
  const uint8_t leftPx = bytes[9];
  const uint8_t rightPx = bytes[10];
  const uint16_t totalDurationMs = TwinSignalAnimation::readU16(bytes + 11u);
  const TwinSignalRgb idleColor{bytes[13], bytes[14], bytes[15]};
  const TwinSignalRgb cooldownTarget{bytes[16], bytes[17], bytes[18]};
  const uint8_t volleyCount = bytes[19];
  const uint8_t keyframeCount = bytes[20];

  if (presetCode < PRESET_ENERGY_SPIN_UP || presetCode > PRESET_PULSE_WAVE) {
    return Result::InvalidPackage;
  }
  if ((flags & static_cast<uint8_t>(~FLAG_KNOWN_MASK)) != 0u ||
      (flags & FLAG_SYMMETRICAL) == 0u) {
    return Result::InvalidPackage;
  }
  if (brightness < TWINSIGNAL_MIN_BRIGHTNESS) {
    return Result::InvalidPackage;
  }
  if (speedPct < TWINSIGNAL_MIN_ANIMATION_SPEED_PCT ||
      speedPct > TWINSIGNAL_MAX_ANIMATION_SPEED_PCT) {
    return Result::InvalidPackage;
  }
  if (!isValidTwinSignalLedCount(leftPx) || !isValidTwinSignalLedCount(rightPx)) {
    return Result::InvalidPackage;
  }
  if (totalDurationMs < MIN_DURATION_MS || totalDurationMs > MAX_DURATION_MS) {
    return Result::InvalidPackage;
  }
  if (volleyCount > MAX_VOLLEYS || keyframeCount == 0u || keyframeCount > MAX_FRAMES) {
    return Result::InvalidPackage;
  }

  const size_t expectedSize = HEADER_BYTES +
                              static_cast<size_t>(volleyCount) * VOLLEY_ENTRY_BYTES +
                              static_cast<size_t>(keyframeCount) * KEYFRAME_ENTRY_BYTES +
                              TRAILER_CRC_BYTES;
  if (expectedSize != length) {
    return Result::InvalidPackage;
  }

  const uint32_t expectedCrc = TwinSignalAnimation::crc32(bytes, length - TRAILER_CRC_BYTES);
  const uint32_t actualCrc = TwinSignalAnimation::readU32(bytes + length - TRAILER_CRC_BYTES);
  if (expectedCrc != actualCrc) {
    return Result::ChecksumMismatch;
  }

  Package candidate{};
  candidate.presetCode = presetCode;
  candidate.flags = flags;
  candidate.brightness = brightness;
  candidate.speedPct = speedPct;
  candidate.leftPixelCount = leftPx;
  candidate.rightPixelCount = rightPx;
  candidate.leftReverseSweep = (flags & FLAG_LEFT_REVERSE) != 0u;
  candidate.rightReverseSweep = (flags & FLAG_RIGHT_REVERSE) != 0u;
  candidate.totalDurationMs = totalDurationMs;
  candidate.idleColor = idleColor;
  candidate.cooldownTarget = cooldownTarget;
  candidate.volleyCount = volleyCount;
  candidate.keyframeCount = keyframeCount;
  candidate.crc32 = actualCrc;

  size_t offset = HEADER_BYTES;
  uint16_t prevStart = 0u;
  for (uint8_t i = 0u; i < volleyCount; ++i) {
    const uint16_t startMs = TwinSignalAnimation::readU16(bytes + offset);
    const uint16_t durationMs = TwinSignalAnimation::readU16(bytes + offset + 2u);
    offset += VOLLEY_ENTRY_BYTES;
    if (durationMs < MIN_FRAME_DURATION_MS || startMs >= totalDurationMs) {
      return Result::InvalidPackage;
    }
    if (i > 0u && startMs < prevStart) {
      return Result::InvalidPackage;
    }
    prevStart = startMs;
    candidate.volleys[i] = Volley{startMs, durationMs};
  }

  uint32_t expectedStart = 0u;
  for (uint8_t i = 0u; i < keyframeCount; ++i) {
    const uint8_t* raw = bytes + offset;
    offset += KEYFRAME_ENTRY_BYTES;
    const uint16_t startMs = TwinSignalAnimation::readU16(raw);
    const uint16_t endMs = TwinSignalAnimation::readU16(raw + 2u);
    const uint8_t phaseIndex = raw[4];
    const uint8_t effectMode = raw[5];
    const TwinSignalRgb startColor{raw[6], raw[7], raw[8]};
    const TwinSignalRgb endColor{raw[9], raw[10], raw[11]};
    const uint8_t intensityStart = raw[12];
    const uint8_t intensityEnd = raw[13];

    if (effectMode > EFFECT_BUILTIN_EFFECT) {
      return Result::InvalidPackage;
    }
    if (startMs != expectedStart || endMs <= startMs ||
        static_cast<uint16_t>(endMs - startMs) < MIN_FRAME_DURATION_MS ||
        endMs > totalDurationMs) {
      return Result::InvalidPackage;
    }
    expectedStart = endMs;
    candidate.keyframes[i] = Keyframe{
        startMs,
        endMs,
        phaseIndex,
        effectMode,
        startColor,
        endColor,
        intensityStart,
        intensityEnd
    };
  }

  if (expectedStart != totalDurationMs) {
    return Result::InvalidPackage;
  }

  out = candidate;
  return Result::Ok;
}

class CustomAnimationEngine {
 public:
  CustomAnimationEngine() = default;

  Result commitAndActivate(
      const uint8_t* bytes,
      size_t length,
      uint32_t nowMs,
      bool suppressOutput,
      bool loop = false
  ) {
    const uint8_t next = static_cast<uint8_t>(activeIndex_ ^ 1u);
    const Result res = parsePackage(bytes, length, packages_[next]);
    if (res != Result::Ok) {
      lastResult_ = res;
      return res;
    }
    memcpy(activeRaw_, bytes, length);
    activeRawLen_ = length;
    activeIndex_ = next;
    loaded_ = true;
    loop_ = loop;
    state_ = PlaybackState::Running;
    playbackStartMs_ = nowMs;
    suppressed_ = suppressOutput;
    suppressedSinceMs_ = nowMs;
    lastElapsedMs_ = 0u;
    lastResult_ = Result::Ok;
    return Result::Ok;
  }

  bool restart(uint32_t nowMs, bool suppressOutput, bool loop) {
    if (!loaded_) return false;
    loop_ = loop;
    state_ = PlaybackState::Running;
    playbackStartMs_ = nowMs;
    suppressed_ = suppressOutput;
    suppressedSinceMs_ = nowMs;
    lastElapsedMs_ = 0u;
    lastResult_ = Result::Ok;
    return true;
  }

  void setLoop(bool loop) { loop_ = loop; }
  bool loop() const { return loop_; }
  const uint8_t* activeRawBytes() const { return activeRawLen_ > 0u ? activeRaw_ : nullptr; }
  size_t activeRawLength() const { return activeRawLen_; }

  void stop(uint32_t nowMs) {
    if (state_ == PlaybackState::Running) {
      lastElapsedMs_ = timelineMs(nowMs);
    }
    if (loaded_) {
      state_ = PlaybackState::Stopped;
    }
    suppressed_ = false;
    lastResult_ = Result::Ok;
  }

  void tick(uint32_t nowMs, bool suppressOutput) {
    setSuppressed(nowMs, suppressOutput);
    if (!loaded_ || state_ != PlaybackState::Running || suppressed_) {
      return;
    }
    const Package& pkg = packages_[activeIndex_];
    if (loop_) {
      return;
    }
    const uint32_t t = timelineMs(nowMs);
    if (t >= pkg.totalDurationMs) {
      lastElapsedMs_ = pkg.totalDurationMs;
      state_ = PlaybackState::Completed;
    }
  }

  bool isActive() const {
    return loaded_ && (state_ == PlaybackState::Running || state_ == PlaybackState::Completed);
  }

  bool render(
      uint32_t nowMs,
      Adafruit_NeoPixel& leftStrip,
      Adafruit_NeoPixel& rightStrip,
      uint8_t hardwareMasterBrightness
  ) const {
    if (!isActive()) {
      return false;
    }
    const Package& pkg = packages_[activeIndex_];
    const uint32_t t = timelineMs(nowMs);
    renderStrip(leftStrip, pkg, pkg.leftReverseSweep, t, hardwareMasterBrightness);
    renderStrip(rightStrip, pkg, pkg.rightReverseSweep, t, hardwareMasterBrightness);
    return true;
  }

  PlaybackState state() const { return state_; }
  bool loaded() const { return loaded_; }
  bool suppressed() const { return suppressed_; }
  uint8_t presetCode() const { return loaded_ ? packages_[activeIndex_].presetCode : 0u; }
  uint32_t crc32() const { return loaded_ ? packages_[activeIndex_].crc32 : 0u; }
  uint8_t currentPhaseIndex(uint32_t nowMs) const {
    if (!loaded_) return 0u;
    const Package& pkg = packages_[activeIndex_];
    const uint32_t t = timelineMs(nowMs);
    const uint8_t idx = keyframeIndexAt(pkg, t);
    return pkg.keyframes[idx].phaseIndex;
  }
  uint32_t timelineMs(uint32_t nowMs) const {
    if (!loaded_) return 0u;
    const Package& pkg = packages_[activeIndex_];
    if (state_ == PlaybackState::Completed) return pkg.totalDurationMs;
    if (state_ == PlaybackState::Stopped) return lastElapsedMs_;
    const uint32_t effectiveNow = suppressed_ ? suppressedSinceMs_ : nowMs;
    const uint32_t wallElapsed = effectiveNow - playbackStartMs_;
    const uint64_t scaled = (static_cast<uint64_t>(wallElapsed) * pkg.speedPct) / 100ull;
    if (loop_ && pkg.totalDurationMs > 0u) {
      return static_cast<uint32_t>(scaled % pkg.totalDurationMs);
    }
    return scaled >= pkg.totalDurationMs ? pkg.totalDurationMs : static_cast<uint32_t>(scaled);
  }
  Result lastResult() const { return lastResult_; }

  static TwinSignalRgb sampleSpinUpPixel(
      const Package& pkg,
      const Keyframe& kf,
      float normPos,
      uint32_t tMs
  ) {
    const uint32_t kfDur = kf.endMs > kf.startMs ? static_cast<uint32_t>(kf.endMs - kf.startMs) : 1u;
    const float p1 = clamp01(static_cast<float>(tMs >= kf.startMs ? (tMs - kf.startMs) : 0u) /
                             static_cast<float>(kfDur));
    const float glowCurve = smoothstep(p1);
    const float centerWeightedGlow = glowCurve * (0.78f + 0.22f * (1.0f - normPos));
    const TwinSignalRgb background = lerpRgb(pkg.idleColor, kf.startColor, centerWeightedGlow);

    float volleyAlpha = 0.0f;
    for (uint8_t v = 0u; v < pkg.volleyCount; ++v) {
      const Volley& volley = pkg.volleys[v];
      const uint32_t vEnd = static_cast<uint32_t>(volley.startMs) + volley.durationMs;
      if (tMs < volley.startMs || tMs >= vEnd) continue;
      const float vp = static_cast<float>(tMs - volley.startMs) /
                       static_cast<float>(volley.durationMs > 0u ? volley.durationMs : 1u);
      const float headPos = 1.0f - vp;
      float spatialAlpha = 0.0f;
      if (normPos < headPos) {
        const float aheadDist = headPos - normPos;
        spatialAlpha = clamp01(1.0f - aheadDist / 0.10f);
      } else {
        const float trailDist = normPos - headPos;
        const float base = clamp01(1.0f - trailDist / 0.34f);
        spatialAlpha = base > 0.0f ? powf(base, 1.6f) : 0.0f;
      }
      const float entryEnvelope = smoothstep(clamp01(vp / 0.08f));
      const float contribution = spatialAlpha * entryEnvelope;
      if (contribution > volleyAlpha) {
        volleyAlpha = contribution;
      }
    }

    if (volleyAlpha <= 0.0f) return background;
    const float volleyStrength = 0.72f + 0.28f * p1;
    const bool isEnergyDefault =
        (kf.endColor.r == 255u && kf.endColor.g == 48u && kf.endColor.b == 12u);
    const TwinSignalRgb coreStart = isEnergyDefault ? TwinSignalRgb{255u, 22u, 4u} : kf.startColor;
    const TwinSignalRgb corePeak = isEnergyDefault ? TwinSignalRgb{255u, 64u, 18u} : kf.endColor;
    const TwinSignalRgb coreColor = lerpRgb(coreStart, corePeak, p1);
    return lerpRgb(background, coreColor, clamp01(volleyAlpha * volleyStrength));
  }

  static TwinSignalRgb sampleConvergencePixel(
      const Keyframe& kf,
      float normPos,
      uint32_t tMs
  ) {
    static constexpr float kPiOver3 = 1.0471975512f;
    const uint32_t kfDur = kf.endMs > kf.startMs ? static_cast<uint32_t>(kf.endMs - kf.startMs) : 1u;
    const float p2 = clamp01(static_cast<float>(tMs >= kf.startMs ? (tMs - kf.startMs) : 0u) /
                             static_cast<float>(kfDur));
    const float expandReach = smoothstep(clamp01(p2 / 0.70f));
    const float coreMask = smoothstep(clamp01((expandReach * 1.30f - normPos) / 0.30f));

    const float wave = 0.5f + 0.5f * sinf((normPos * 12.0f - p2 * 26.0f) * kPiOver3);
    const float shimmerDecay = 1.0f - smoothstep(clamp01((p2 - 0.75f) / 0.25f));

    const bool isEnergyDefault =
        (kf.startColor.r == 255u && kf.startColor.g == 48u && kf.startColor.b == 12u &&
         kf.endColor.r == 255u && kf.endColor.g == 255u && kf.endColor.b == 255u);
    const TwinSignalRgb shimmerLow{255u, 198u, 150u};
    const TwinSignalRgb outerStart = isEnergyDefault ? TwinSignalRgb{200u, 12u, 0u} : kf.startColor;
    const TwinSignalRgb outerEnd = isEnergyDefault ? TwinSignalRgb{255u, 112u, 36u} : kf.endColor;

    const TwinSignalRgb shimmerHighlight = lerpRgb(
        shimmerLow, kf.endColor, 1.0f - shimmerDecay * 0.35f * (1.0f - wave));
    const TwinSignalRgb outerHotRed = lerpRgb(outerStart, outerEnd, p2);
    return lerpRgb(outerHotRed, shimmerHighlight, coreMask);
  }

 private:
  Package packages_[2]{};
  uint8_t activeRaw_[MAX_PACKAGE_BYTES]{};
  size_t activeRawLen_ = 0u;
  uint8_t activeIndex_ = 0u;
  bool loaded_ = false;
  bool loop_ = false;
  bool suppressed_ = false;
  uint32_t playbackStartMs_ = 0u;
  uint32_t suppressedSinceMs_ = 0u;
  uint32_t lastElapsedMs_ = 0u;
  PlaybackState state_ = PlaybackState::Empty;
  Result lastResult_ = Result::Ok;

  void setSuppressed(uint32_t nowMs, bool suppress) {
    if (suppress && !suppressed_) {
      suppressed_ = true;
      suppressedSinceMs_ = nowMs;
    } else if (!suppress && suppressed_) {
      const uint32_t pausedFor = nowMs - suppressedSinceMs_;
      playbackStartMs_ += pausedFor;
      suppressed_ = false;
    }
  }

  static uint8_t keyframeIndexAt(const Package& pkg, uint32_t tMs) {
    for (uint8_t i = 0u; i < pkg.keyframeCount; ++i) {
      if (tMs >= pkg.keyframes[i].startMs && tMs < pkg.keyframes[i].endMs) {
        return i;
      }
    }
    return static_cast<uint8_t>(pkg.keyframeCount - 1u);
  }

  static TwinSignalRgb sampleBuiltinPixel(
      const Package& pkg,
      const Keyframe& kf,
      uint8_t kfIndex,
      float normPos,
      uint16_t logical,
      uint16_t count,
      uint32_t tMs
  ) {
    const uint32_t kfDur = kf.endMs > kf.startMs ? static_cast<uint32_t>(kf.endMs - kf.startMs) : 1u;
    const float localT = clamp01(static_cast<float>(tMs >= kf.startMs ? (tMs - kf.startMs) : 0u) /
                                 static_cast<float>(kfDur));
    const bool isSettle = (kfIndex + 1u == pkg.keyframeCount) && (pkg.keyframeCount >= 2u);
    if (isSettle) {
      return lerpRgb(kf.startColor, kf.endColor, smoothstep(localT));
    }

    if (pkg.presetCode == PRESET_CENTER_EXPAND) {
      const float center = (static_cast<float>(count) - 1.0f) * 0.5f;
      const float maxRadius = center + 0.5f;
      const float reach = smoothstep(localT) * maxRadius;
      const float dist = fabsf(static_cast<float>(logical) - center);
      const float cov = clamp01(reach - dist + 0.5f);
      return lerpRgb(TwinSignalRgb{0u, 0u, 0u}, kf.startColor, cov);
    }

    if (pkg.presetCode == PRESET_PULSE_WAVE) {
      const float intensity = 0.5f - 0.5f * cosf(localT * 6.2831853f);
      return lerpRgb(TwinSignalRgb{0u, 0u, 0u}, kf.startColor, smoothstep(intensity));
    }

    // PRESET_COMET_FILL (default built-in)
    if (kfIndex == 0u) {
      const float head = smoothstep(localT) * (count > 1u ? static_cast<float>(count - 1u) : 1.0f);
      const float tailWidth = COMET_TAIL_FRACTION * static_cast<float>(count);
      const float dist = fabsf(static_cast<float>(logical) - head);
      const float intensity = clamp01(1.0f - (dist / (tailWidth > 0.0f ? tailWidth : 1.0f)));
      return lerpRgb(TwinSignalRgb{0u, 0u, 0u}, kf.startColor, intensity * intensity);
    }
    const float head = smoothstep(localT) * static_cast<float>(count);
    const float cov = clamp01(head - static_cast<float>(logical));
    return lerpRgb(TwinSignalRgb{0u, 0u, 0u}, kf.startColor, cov);
  }

  static uint32_t encodeScaledPixel(
      const TwinSignalRgb& c,
      uint8_t pkgBrightness,
      uint8_t hwMasterBrightness
  ) {
    if (pkgBrightness < hwMasterBrightness && hwMasterBrightness > 0u) {
      const uint8_t r = static_cast<uint8_t>(
          (static_cast<uint16_t>(c.r) * pkgBrightness + (hwMasterBrightness / 2u)) / hwMasterBrightness);
      const uint8_t g = static_cast<uint8_t>(
          (static_cast<uint16_t>(c.g) * pkgBrightness + (hwMasterBrightness / 2u)) / hwMasterBrightness);
      const uint8_t b = static_cast<uint8_t>(
          (static_cast<uint16_t>(c.b) * pkgBrightness + (hwMasterBrightness / 2u)) / hwMasterBrightness);
      return Adafruit_NeoPixel::Color(r, g, b);
    }
    return Adafruit_NeoPixel::Color(c.r, c.g, c.b);
  }

  static void renderStrip(
      Adafruit_NeoPixel& strip,
      const Package& pkg,
      bool reverseSweep,
      uint32_t tMs,
      uint8_t hwMasterBrightness
  ) {
    const uint16_t count = strip.numPixels();
    if (count == 0u) return;

    const uint8_t kfIdx = keyframeIndexAt(pkg, tMs);
    const Keyframe& kf = pkg.keyframes[kfIdx];
    const uint32_t kfDur = kf.endMs > kf.startMs ? static_cast<uint32_t>(kf.endMs - kf.startMs) : 1u;
    const float kfProgress = clamp01(static_cast<float>(tMs >= kf.startMs ? (tMs - kf.startMs) : 0u) /
                                     static_cast<float>(kfDur));

    if (kf.effectMode == EFFECT_SOLID_IDLE) {
      const TwinSignalRgb solid = lerpRgb(kf.startColor, kf.endColor, smoothstep(kfProgress));
      const uint32_t packed = encodeScaledPixel(solid, pkg.brightness, hwMasterBrightness);
      for (uint16_t i = 0u; i < count; ++i) {
        strip.setPixelColor(i, packed);
      }
      return;
    }

    if (kf.effectMode == EFFECT_FULL_IMPACT_FLASH) {
      const TwinSignalRgb impactColor = lerpRgb(kf.startColor, kf.endColor, smoothstep(kfProgress));
      const uint32_t packed = encodeScaledPixel(impactColor, pkg.brightness, hwMasterBrightness);
      for (uint16_t i = 0u; i < count; ++i) {
        strip.setPixelColor(i, packed);
      }
      return;
    }

    if (kf.effectMode == EFFECT_SMOOTH_COOLDOWN) {
      const float rProgress = smoothstep(kfProgress);
      const float gProgress = smoothstep(clamp01(kfProgress / 0.78f));
      const float bProgress = smoothstep(clamp01(kfProgress / 0.65f));
      const TwinSignalRgb cooled{
          lerpChannel(kf.startColor.r, kf.endColor.r, rProgress),
          lerpChannel(kf.startColor.g, kf.endColor.g, gProgress),
          lerpChannel(kf.startColor.b, kf.endColor.b, bProgress)
      };
      const uint32_t packed = encodeScaledPixel(cooled, pkg.brightness, hwMasterBrightness);
      for (uint16_t i = 0u; i < count; ++i) {
        strip.setPixelColor(i, packed);
      }
      return;
    }

    for (uint16_t logical = 0u; logical < count; ++logical) {
      const float normPos = (count <= 1u)
                                ? 0.0f
                                : static_cast<float>(logical) / static_cast<float>(count - 1u);
      TwinSignalRgb pixel = pkg.idleColor;
      if (kf.effectMode == EFFECT_OUTER_TO_CENTER_VOLLEYS) {
        pixel = sampleSpinUpPixel(pkg, kf, normPos, tMs);
      } else if (kf.effectMode == EFFECT_CENTER_CONVERGENCE_SHIMMER) {
        const TwinSignalRgb convColor = sampleConvergencePixel(kf, normPos, tMs);
        if (kfIdx > 0u && pkg.keyframes[kfIdx - 1u].effectMode == EFFECT_OUTER_TO_CENTER_VOLLEYS) {
          const Keyframe& prevKf = pkg.keyframes[kfIdx - 1u];
          const uint32_t spinEndMs = prevKf.endMs > 0u ? (prevKf.endMs - 1u) : 0u;
          const TwinSignalRgb spinEndColor = sampleSpinUpPixel(pkg, prevKf, normPos, spinEndMs);
          const float handoffBlend = smoothstep(clamp01(kfProgress / 0.13f));
          pixel = lerpRgb(spinEndColor, convColor, handoffBlend);
        } else {
          pixel = convColor;
        }
      } else if (kf.effectMode == EFFECT_BUILTIN_EFFECT) {
        pixel = sampleBuiltinPixel(pkg, kf, kfIdx, normPos, logical, count, tMs);
      }

      const uint16_t physical =
          reverseSweep ? static_cast<uint16_t>(count - 1u - logical) : logical;
      strip.setPixelColor(
          physical, encodeScaledPixel(pixel, pkg.brightness, hwMasterBrightness));
    }
  }
};

class CustomUploadTransfer {
 public:
  Result begin(uint16_t transferId, uint16_t totalLength, uint16_t chunkBytes, uint32_t nowMs) {
    if (transferId == 0u || totalLength < MIN_PACKAGE_BYTES || totalLength > MAX_PACKAGE_BYTES ||
        chunkBytes == 0u || chunkBytes > MAX_CHUNK_BYTES) {
      return Result::InvalidChunk;
    }
    const uint16_t chunkCount = static_cast<uint16_t>(
        (static_cast<uint32_t>(totalLength) + chunkBytes - 1u) / chunkBytes);
    if (chunkCount == 0u || chunkCount > MAX_PACKAGE_BYTES) {
      return Result::InvalidChunk;
    }
    reset();
    transferId_ = transferId;
    totalLength_ = totalLength;
    chunkBytes_ = chunkBytes;
    chunkCount_ = chunkCount;
    active_ = true;
    lastActivityMs_ = nowMs;
    return Result::Ok;
  }

  Result data(uint16_t transferId, uint16_t chunkIndex, const uint8_t* bytes, size_t length, uint32_t nowMs) {
    if (!active_) return Result::InvalidState;
    if (transferId != transferId_) return Result::TransferMismatch;
    if (chunkIndex >= chunkCount_ || bytes == nullptr) return Result::InvalidChunk;

    const size_t offset = static_cast<size_t>(chunkIndex) * chunkBytes_;
    const size_t expected = (totalLength_ - offset < chunkBytes_)
                                ? (totalLength_ - offset)
                                : chunkBytes_;
    if (length != expected) return Result::InvalidChunk;

    const uint8_t mask = static_cast<uint8_t>(1u << (chunkIndex & 7u));
    uint8_t& slot = received_[chunkIndex >> 3u];
    if ((slot & mask) != 0u) {
      if (memcmp(package_ + offset, bytes, length) != 0) {
        return Result::InvalidChunk;
      }
    } else {
      memcpy(package_ + offset, bytes, length);
      slot = static_cast<uint8_t>(slot | mask);
      ++receivedCount_;
    }
    lastActivityMs_ = nowMs;
    return Result::Ok;
  }

  Result commit(uint16_t transferId, CustomAnimationEngine& engine, uint32_t nowMs, bool suppressOutput) {
    if (!active_) return Result::InvalidState;
    if (transferId != transferId_) return Result::TransferMismatch;
    if (receivedCount_ != chunkCount_) return Result::IncompleteTransfer;
    const Result res = engine.commitAndActivate(package_, totalLength_, nowMs, suppressOutput);
    reset();
    return res;
  }

  bool cancel() {
    const bool wasActive = active_;
    reset();
    return wasActive;
  }

  bool expire(uint32_t nowMs) {
    if (active_ && static_cast<uint32_t>(nowMs - lastActivityMs_) >= TIMEOUT_MS) {
      reset();
      return true;
    }
    return false;
  }

  void disconnect() { reset(); }
  bool active() const { return active_; }
  uint16_t transferId() const { return transferId_; }
  uint16_t chunkCount() const { return chunkCount_; }
  uint16_t receivedCount() const { return receivedCount_; }
  bool isCompleteFor(uint16_t tid) const {
    return active_ && tid == transferId_ && receivedCount_ == chunkCount_;
  }
  const uint8_t* stagedBytes() const { return package_; }
  uint16_t stagedLength() const { return totalLength_; }
  void finish() { reset(); }
  uint16_t firstMissingChunk() const {
    for (uint16_t i = 0u; i < chunkCount_; ++i) {
      if ((received_[i >> 3u] & static_cast<uint8_t>(1u << (i & 7u))) == 0u) {
        return i;
      }
    }
    return chunkCount_;
  }

  void acknowledgement(uint8_t out[8]) const {
    TwinSignalAnimation::writeU16(out, transferId_);
    TwinSignalAnimation::writeU16(out + 2u, firstMissingChunk());
    TwinSignalAnimation::writeU16(out + 4u, chunkCount_);
    out[6] = active_ ? 1u : 0u;
    out[7] = 0u;
  }

  static constexpr uint32_t TIMEOUT_MS = 30000u;

 private:
  uint8_t package_[MAX_PACKAGE_BYTES]{};
  uint8_t received_[(MAX_PACKAGE_BYTES + 7u) / 8u]{};
  uint32_t lastActivityMs_ = 0u;
  uint16_t transferId_ = 0u;
  uint16_t totalLength_ = 0u;
  uint16_t chunkBytes_ = 0u;
  uint16_t chunkCount_ = 0u;
  uint16_t receivedCount_ = 0u;
  bool active_ = false;

  void reset() {
    active_ = false;
    transferId_ = 0u;
    lastActivityMs_ = 0u;
    totalLength_ = 0u;
    chunkBytes_ = 0u;
    chunkCount_ = 0u;
    receivedCount_ = 0u;
    memset(received_, 0, sizeof(received_));
  }
};

} // namespace TwinSignalCustomAnimation
