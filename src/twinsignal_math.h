// Shared scalar math helpers used by the lighting engine and the custom
// animation renderer. Identical curves were previously duplicated in
// twinsignal_lighting.h and twinsignal_custom_animation.h.
// SPDX-License-Identifier: Apache-2.0
#pragma once

inline float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

inline float smoothstep(float v) {
  const float t = clamp01(v);
  return t * t * (3.0f - 2.0f * t);
}
