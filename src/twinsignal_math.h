// Shared scalar math helpers used by the lighting engine and the custom
// animation renderer. Identical curves were previously duplicated in
// twinsignal_lighting.h and twinsignal_custom_animation.h.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <math.h>
#include <stdint.h>

inline float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

inline float smoothstep(float v) {
  const float t = clamp01(v);
  return t * t * (3.0f - 2.0f * t);
}

// ---------------------------------------------------------------------------
// Gamma 2.2 envelope curve (Phase 1 smoothing)
//
// Applied ONLY to animated luminance/colour ramps (indicator fade-out and
// pulse, startup settle / pulse-wave / preset glows, uploaded-animation fade).
// Steady output - running tail, brake at any effect, indicator solid, full
// brightness ramps - never passes through this function, so those frames stay
// byte-identical to the pre-gamma renderer.
//
// The table is monotonic and pinned at both ends, therefore the curve is exact
// where it matters for correctness:
//   gamma(0)   == 0    -> a ramp's dark end stays exactly black
//   gamma(1.0) == 1.0f -> a completed ramp returns the exact target colour
// ---------------------------------------------------------------------------

inline const uint8_t *gamma22Table() {
  static uint8_t table[256];
  static bool ready = false;
  if (!ready) {
    for (int i = 0; i < 256; ++i) {
      const float v = powf(static_cast<float>(i) / 255.0f, 2.2f);
      int q = static_cast<int>(v * 255.0f + 0.5f);
      if (q < 0) q = 0;
      if (q > 255) q = 255;
      table[i] = static_cast<uint8_t>(q);
    }
    table[0] = 0u;
    table[255] = 255u;
    for (int i = 1; i < 256; ++i) {
      if (table[i] < table[i - 1]) table[i] = table[i - 1];  // enforce monotonicity
    }
    ready = true;
  }
  return table;
}

// Quantizes a 0..1 envelope to the 8-bit ramp domain (round-to-nearest).
inline uint8_t envelopeToU8(float t) {
  const float clamped = clamp01(t);
  return static_cast<uint8_t>(clamped * 255.0f + 0.5f);
}

// 8-bit gamma 2.2, exact at 0 and 255.
inline uint8_t gamma22U8(uint8_t v) {
  return gamma22Table()[v];
}

// 0..1 gamma 2.2, exact at 0.0f and 1.0f.
inline float gamma22F(float t) {
  return static_cast<float>(gamma22U8(envelopeToU8(t))) / 255.0f;
}

// ---------------------------------------------------------------------------
// One-frame easing for fades
//
// Moves `current` toward `target` by roughly 1/divisor of the remaining
// distance per frame, so an 8-bit step that would land in a single frame is
// spread across several. Full-off (0) and full-on (255) are always reached
// exactly and immediately, which keeps every "snap to black" / "snap to full
// colour" boundary in the firmware unchanged.
//
// The step is ceil() rather than trunc() so the value can never stall short of
// its target (truncation would freeze on a remaining distance of 1..3).
// ---------------------------------------------------------------------------
inline uint8_t easeTowardU8(uint8_t current, uint8_t target, uint8_t divisor = 4u) {
  if (target == 0u || target == 255u || target == current) return target;
  if (divisor == 0u) return target;
  const int16_t delta = static_cast<int16_t>(target) - static_cast<int16_t>(current);
  const int16_t magnitude = static_cast<int16_t>(delta < 0 ? -delta : delta);
  const int16_t step = static_cast<int16_t>((magnitude + divisor - 1) / divisor);
  int16_t next = static_cast<int16_t>(current) + (delta < 0 ? -step : step);
  if (next < 0) next = 0;
  if (next > 255) next = 255;
  return static_cast<uint8_t>(next);
}
