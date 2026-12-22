// TwinSignal startup animation engine (protocol v3.8) - Panigale port.
// SPDX-License-Identifier: Apache-2.0
//
// Verbatim port of the 26 startup styles in the Panigale tail-light sketch
// (panigale_taillight.ino, STARTS[] table lines 514-528). One distinct function
// per style, original timelines, durations and decay values. Similar families
// (War/Ignition Crank/Rage opening, Hunt/Sniper/Lock-On, Thunder/Lightning/
// Impact, Glitch Storm/Glitch, Volley/Crossfire/Twin Barrel) are preserved as
// they are in the source - no artistic changes were made.
//
// MODEL
//   The sketch keeps a per-LED effect descriptor Fx{lvl, hot, k, og}, resolves
//   it to linear float RGB, then runs every channel through an asymmetric
//   follower approach(cur, target, dec): instant rise, exponential fall.
//   That follower is history dependent (overlapping hits sum under decay) and
//   cannot be expressed as a closed form, so the model is kept, startup only.
//   Live, brake and indicator rendering remain closed-form and untouched.
//
//   Two deliberate conversions to TwinSignal's 16 ms cadence and output stage:
//     - dec is a per-10 ms-frame fraction in the sketch, so it is rescaled to
//       one 16 ms frame with  dec16 = 1 - (1 - dec10)^1.6  (decayFor16ms).
//     - colour reaches the strip through TwinSignal's Phase 1 gamma 2.2 at
//       output instead of the sketch's gamma8 (2.6), and the "k" settle blends
//       into tailNeoColor() so the first steady-tail frame after startup is
//       byte-identical to the idle renderer.
//
// WHAT IS NOT PORTED: pin reads, debounce, Wi-Fi/web page, settings storage,
// brake/indicator/pass styles. This engine only renders; arbitration stays in
// TwinSignal.ino.
#pragma once

#include <Adafruit_NeoPixel.h>
#include <math.h>
#include <stdint.h>

#include "twinsignal_ble_protocol.h"
#include "twinsignal_config.h"
#include "twinsignal_math.h"

namespace TwinSignalStartupFx {

// ---------------------------------------------------------------------------
// Effect model (sketch struct Fx, unchanged)
//   lvl: intensity 0..255 of the effect colour
//   hot: mix toward white-hot      og: mix toward orange
//   k:   blend toward the idle running light (0 = effect, 1 = idle)
// ---------------------------------------------------------------------------
struct Fx {
  float lvl;
  float hot;
  float k;
  float og;
  Fx() : lvl(0.0f), hot(0.0f), k(0.0f), og(0.0f) {}
};

inline float clampF(float x, float a, float b) { return x < a ? a : (x > b ? b : x); }
inline float maxF(float a, float b) { return a > b ? a : b; }
inline int iabsI(int x) { return x < 0 ? -x : x; }

// sketch ease(): ease-out cubic, deliberately not smoothstep()
inline float easeOutCubic(float x) {
  x = clampF(x, 0.0f, 1.0f);
  const float u = 1.0f - x;
  return 1.0f - u * u * u;
}

// sketch hsh(): deterministic per (strip, led, block) hash in [0,1)
inline float hash01(int a, int b, int c) {
  const uint32_t x = (static_cast<uint32_t>(a * 131 + b * 17 + 1)) * 2654435761u ^
                     (static_cast<uint32_t>(c + 7)) * 40503u;
  return static_cast<float>(x % 1000u) / 1000.0f;
}

// ---------------------------------------------------------------------------
// Sub-32 ms guard
//
// The sketch renders every 10 ms, so a few of its windows are shorter than one
// 16 ms TwinSignal frame would resolve. The shortest window in the ported
// catalogue is 40 ms, so this guard currently changes nothing - it exists so a
// future edit cannot introduce sub-frame flicker.
// ---------------------------------------------------------------------------
inline uint32_t phaseLen(uint32_t p) {
  return p < MIN_STROBE_STEP_MS ? MIN_STROBE_STEP_MS : p;
}

inline bool pulseOn(uint32_t t, uint32_t t0, uint32_t p) {
  return (((t - t0) / phaseLen(p)) & 1u) == 0u;
}

inline void full(Fx& o, float hot) {
  o.lvl = 255.0f;
  o.hot = hot;
}

inline void hit(Fx& o, float k, float len) {
  if (k >= 0.0f && k < len) {
    const float f = 1.0f - k / len;
    o.lvl = maxF(o.lvl, 255.0f * f);
    o.hot = maxF(o.hot, f);
  }
}

inline void settle(Fx& o, uint32_t t, uint32_t t0, uint32_t t1) {
  o.k = easeOutCubic(static_cast<float>(t - t0) / static_cast<float>(t1 - t0));
}

// ---------------------------------------------------------------------------
// fastExpNeg: exp(-x) for x >= 0 without a per-LED expf (ESP32-C3 has no FPU).
//
// 65-entry table over [0,16] with linear interpolation. exp(-16) = 1.1e-7, so
// everything above 16 is 0. Worst-case absolute error is 0.008 of full scale
// (< 2 code values out of 255), i.e. visually identical to expf. The table is
// built once at begin(); it is 260 bytes of RAM on a device with 276 KB free.
// ---------------------------------------------------------------------------
inline float* expNegTable() {
  static float table[65];
  static bool ready = false;
  if (!ready) {
    for (int i = 0; i < 65; ++i) table[i] = expf(-0.25f * static_cast<float>(i));
    table[0] = 1.0f;
    ready = true;
  }
  return table;
}

inline float fastExpNeg(float x) {
  if (x <= 0.0f) return 1.0f;
  if (x >= 16.0f) return 0.0f;
  const float* table = expNegTable();
  const float pos = x * 4.0f;               // 1/0.25
  const int index = static_cast<int>(pos);
  const float frac = pos - static_cast<float>(index);
  const float a = table[index];
  return a + (table[index + 1] - a) * frac;
}

// sketch ringFx(): expanding gaussian ring
inline void ringFx(Fx& o, int d, int n, float a, float cross, float w2, float hotAmt) {
  const float r = a / cross * static_cast<float>(n + 2);
  const float dist = static_cast<float>(d) - r;
  const float w = fastExpNeg((dist * dist) / w2);
  o.lvl = maxF(o.lvl, 255.0f * w);
  o.hot = maxF(o.hot, hotAmt * w);
}

// ---------------------------------------------------------------------------
// Volley / slash timing tables (sketch initTables(), identical arithmetic)
// ---------------------------------------------------------------------------
inline uint16_t* volleyTimes() {
  static uint16_t table[24];
  return table;
}
inline int& volleyCount() {
  static int count = 0;
  return count;
}
inline uint16_t* slashTimes() {
  static uint16_t table[16];
  return table;
}
inline int& slashCount() {
  static int count = 0;
  return count;
}

inline void begin() {
  (void)expNegTable();
  float ti = 300.0f, iv = 700.0f;
  int vn = 0;
  uint16_t* vt = volleyTimes();
  while (iv >= 60.0f && vn < 24) {
    vt[vn++] = static_cast<uint16_t>(ti);
    ti += iv;
    iv *= 0.82f;
  }
  volleyCount() = vn;

  float tb = 250.0f, ib = 420.0f;
  int sn = 0;
  uint16_t* st = slashTimes();
  while (ib >= 110.0f && sn < 16) {
    st[sn++] = static_cast<uint16_t>(tb);
    tb += ib;
    ib *= 0.85f;
  }
  slashCount() = sn;
}

// ---------------------------------------------------------------------------
// The 26 startup styles. Signature: (strip 0/1, distance from centre, LED count,
// timeline ms, output Fx). Transcribed 1:1 from the sketch; only `S.leds`
// became `n` (TwinSignal allows asymmetric strips) and loop-invariant
// transcendentals are memoised per frame, which cannot change the result.
// ---------------------------------------------------------------------------

// --- 6-second epics ---
inline void sWar(int, int d, int n, uint32_t t, Fx& o) {
  const int B = (n + 3) / 4, bo = (n - 1 - d) / B;
  if (t >= 200 && t < 600 && pulseOn(t, 200, 100)) o.lvl = 60;
  if (t >= 800 && t < 1150 && pulseOn(t, 800, 70)) o.lvl = 110;
  if (t >= 1300 && t < 1600 && pulseOn(t, 1300, 50)) o.lvl = 170;
  if (t >= 1700 && t < 1800) full(o, 1);
  static const uint16_t RB[5][2] = {{1950, 200}, {2250, 150}, {2500, 110}, {2720, 80}, {2900, 60}};
  for (int i = 0; i < 5; i++) {
    const int a = static_cast<int>(t) - RB[i][0];
    const int du = RB[i][1];
    if (a >= 0) {
      if (a < du) {
        o.lvl = maxF(o.lvl, 255.0f * clampF(static_cast<float>(a) / du * (n + 1) - d, 0.0f, 1.0f));
        o.hot = 0.5f;
      } else if (a < du + 70) {
        full(o, 0.8f);
      }
    }
  }
  if (t >= 3170 && t < 4300) o.lvl = maxF(o.lvl, 50);
  static const uint16_t VT[3] = {3150, 3450, 3700};
  for (int i = 0; i < 3; i++) {
    const int a = static_cast<int>(t) - (VT[i] + bo * 40);
    if (a >= 0 && a < 70) full(o, 1);
  }
  static const uint16_t SL[2][2] = {{4300, 4480}, {4560, 4740}};
  for (int i = 0; i < 2; i++) {
    if (t >= SL[i][0] && t < SL[i][1]) {
      hit(o, static_cast<float>(t - SL[i][0]) / (SL[i][1] - SL[i][0]) * (n + 4) - (n - 1 - d), 4);
    }
  }
  if (t >= 4740 && t < 4840) {
    if (d < 4) full(o, 1);
  } else if (t >= 4840 && t < 5050) {
    const float l = clampF((t - 4840) / 210.0f * (n + 1) - d, 0.0f, 1.0f);
    o.lvl = 255.0f * l;
    o.hot = 0.8f * l;
  } else if (t >= 5050 && t < 5150) {
    full(o, 1);
  } else if (t >= 5150) {
    full(o, 0);
    settle(o, t, 5150, 6000);
  }
}

inline void sGatling(int, int d, int n, uint32_t t, Fx& o) {
  const int B = (n + 3) / 4, bo = (n - 1 - d) / B;
  if (t < 3900) {
    if (t >= 330) o.lvl = 40.0f + 70.0f * clampF((t - 300) / 3600.0f, 0.0f, 1.0f);
    const uint16_t* vt = volleyTimes();
    const int vn = volleyCount();
    for (int i = 0; i < vn; i++) {
      const int a = static_cast<int>(t) - (vt[i] + bo * 30);
      if (a >= 0 && a < 50) full(o, 1);
    }
  } else if (t < 4600) {
    // Loop invariant per band bo (4 distinct values): one sinf per band per frame
    // instead of one per LED. Identical value.
    static uint32_t cachedT = 0xFFFFFFFFu;
    static float bandSin[8] = {0};
    if (cachedT != t) {
      cachedT = t;
      const int bands = (n + 3) / 4 > 0 ? (n + 3) / 4 : 1;
      for (int b = 0; b < 8; ++b) {
        bandSin[b] = 0.5f + 0.5f * sinf(6.2831853f * (t / 60.0f - b * 0.25f));
      }
      (void)bands;
    }
    const int band = (bo >= 0 && bo < 8) ? bo : 0;
    full(o, 0.6f * bandSin[band]);
  } else if (t < 4700) {
    full(o, 1);
  } else {
    full(o, 0);
    settle(o, t, 4700, 6000);
  }
}

inline void sBladeStorm(int, int d, int n, uint32_t t, Fx& o) {
  const uint16_t* st = slashTimes();
  const int sn = slashCount();
  for (int i = 0; i < sn; i++) {
    if (t >= st[i] && t < st[i] + 160u) {
      hit(o, static_cast<float>(t - st[i]) / 160 * (n + 4) - (n - 1 - d), 4);
    }
  }
  static const uint16_t OUT[3][2] = {{2600, 2780}, {2860, 3040}, {3120, 3300}};
  for (int i = 0; i < 3; i++) {
    if (t >= OUT[i][0] && t < OUT[i][1]) {
      hit(o, static_cast<float>(t - OUT[i][0]) / (OUT[i][1] - OUT[i][0]) * (n + 4) - d, 4);
    }
  }
  if (t >= 3500 && t < 3680) hit(o, static_cast<float>(t - 3500) / 180 * (n + 4) - (n - 1 - d), 4);
  if (t >= 3680 && t < 3780 && d < 4) full(o, 1);
  static const uint16_t RG[3] = {3800, 4050, 4300};
  for (int i = 0; i < 3; i++) {
    const int a = static_cast<int>(t) - RG[i];
    if (a >= 0 && a < 450) ringFx(o, d, n, static_cast<float>(a), 350.0f, 1.4f, 0.9f);
  }
  if (t >= 4750 && t < 4850) {
    full(o, 1);
  } else if (t >= 4850) {
    full(o, 0);
    settle(o, t, 4850, 6000);
  }
}

inline void sHunt(int, int d, int n, uint32_t t, Fx& o) {
  if (t >= 200 && t < 2000) {
    const float p = static_cast<float>(n - 1) - (t - 200) / 1800.0f * (n - 1);
    if (static_cast<int>(p + 0.5f) == d) o.lvl = 120;
  } else if (t >= 2000 && t < 2600) {
    if (pulseOn(t, 2000, 100) && d >= n - 3) {
      o.lvl = 255;
      o.hot = 0.6f;
    }
  } else if (t >= 2700 && t < 3000) {
    int pos = (n - 3) - static_cast<int>((t - 2700) / 25);
    if (pos < 0) pos = 0;
    if (d >= pos && d < pos + 3) {
      o.lvl = 255;
      o.hot = 0.7f;
    }
  } else if (t >= 3000 && t < 3240) {
    if (pulseOn(t, 3000, 60) && d < 3) full(o, 1);
  } else if (t >= 3400 && t < 4650) {
    const int od = n - 1 - d;
    for (int k = 0; k < 4; k++) {
      const int tb = 3400 + k * 330;
      const float zone = (k + 1) / 4.0f * n;
      if (od < zone) {
        if (static_cast<int>(t) >= tb) o.lvl = maxF(o.lvl, 60);
        for (int r = 0; r < 3; r++) {
          const int a = static_cast<int>(t) - (tb + r * 80);
          if (a >= 0 && a < 50) full(o, 1);
        }
      }
    }
  } else if (t >= 4700 && t < 4780) {
    full(o, 1);
  } else if (t >= 4780 && t < 5200) {
    const float r = (t - 4780) / 420.0f * (n + 2);
    const float dist = static_cast<float>(d) - r;
    const float w = fastExpNeg((dist * dist) / 1.2f);
    o.lvl = maxF(d < r ? 50.0f : 0.0f, 255.0f * w);
    o.hot = 0.8f * w;
  } else if (t >= 5200) {
    o.lvl = 50;
    settle(o, t, 5200, 6000);
  }
}

inline void sGlitchStorm(int s, int d, int, uint32_t t, Fx& o) {
  const int b = static_cast<int>(t / 50);
  if (t < 200) return;
  if (t < 3600) {
    if (t > 900 && (t % 700) < 80) return;
    // Loop invariant: p depends only on t (powf memoised per frame, identical).
    static uint32_t cachedT = 0xFFFFFFFFu;
    static float cachedP = 0.0f;
    if (cachedT != t) {
      cachedT = t;
      cachedP = 0.1f + 0.7f * powf((t - 200) / 3400.0f, 1.5f);
    }
    const float p = cachedP;
    const float h = hash01(s, d, b);
    if (h < p) {
      o.lvl = 255;
      o.hot = (h < p * 0.3f) ? 0.8f : 0.0f;
    }
    return;
  }
  if (t < 4200) {
    if (((t - 3600) / 60) % 2 == static_cast<uint32_t>(s)) {
      o.lvl = 255;
      o.hot = 0.8f;
    }
    return;
  }
  if (t < 4300) return;
  if (t < 4420) {
    full(o, 1);
    return;
  }
  if (t < 4500) return;
  if (t < 4600) {
    full(o, 1);
    return;
  }
  if (t < 4650) return;
  full(o, 0);
  settle(o, t, 4650, 6000);
}

inline void sThunder(int s, int d, int n, uint32_t t, Fx& o) {
  if (t >= 200 && t < 1500) {
    const float p = (t - 200) / 1300.0f;
    if (d < 2) {
      o.lvl = 30.0f + 60.0f * p;
    } else if (hash01(s, d, static_cast<int>(t / 50)) < 0.05f + 0.1f * p) {
      o.lvl = 40;
    }
  }
  static const uint16_t BO[10][3] = {{1500, 12, 4}, {1650, 4, 5}, {1760, 9, 4}, {2000, 7, 7},
                                     {2100, 13, 3}, {2400, 3, 6}, {2480, 10, 5}, {2900, 6, 8},
                                     {3000, 12, 4}, {3250, 2, 5}};
  for (int i = 0; i < 10; i++) {
    if (t >= BO[i][0] && t < BO[i][0] + 50u && iabsI(d - static_cast<int>(BO[i][1])) <= static_cast<int>(BO[i][2]) &&
        hash01(s, d, i + 3) < 0.8f) {
      full(o, 1);
    }
  }
  if ((t >= 3500 && t < 3580) || (t >= 3650 && t < 3730) || (t >= 3800 && t < 3880)) full(o, 1);
  static const uint16_t RG[3] = {4000, 4250, 4500};
  for (int i = 0; i < 3; i++) {
    const int a = static_cast<int>(t) - RG[i];
    if (a >= 0 && a < 450) ringFx(o, d, n, static_cast<float>(a), 350.0f, 1.4f, 0.9f);
  }
  if (t >= 4900 && t < 4990) {
    full(o, 1);
  } else if (t >= 4990) {
    full(o, 0);
    settle(o, t, 4990, 6000);
  }
}

// --- shorter aggressive patterns ---
inline void sSlam(int, int d, int n, uint32_t t, Fx& o) {
  static const uint16_t SL[3][2] = {{200, 380}, {460, 640}, {720, 880}};
  for (int i = 0; i < 3; i++) {
    if (t >= SL[i][0] && t < SL[i][1]) {
      hit(o, static_cast<float>(t - SL[i][0]) / (SL[i][1] - SL[i][0]) * (n + 4) - d, 4);
    }
  }
  if (t >= 1000 && t < 1400 && pulseOn(t, 1000, 80)) {
    o.lvl = 255;
    o.hot = 0.6f;
  } else if (t >= 1500 && t < 1650) {
    full(o, 1);
  } else if (t >= 1730) {
    o.lvl = 0;
    settle(o, t, 1730, 2400);
  }
}

inline void sGlitch(int s, int d, int, uint32_t t, Fx& o) {
  const int b = static_cast<int>(t / 50);
  if (t < 200 || (t >= 1500 && t < 1560)) return;
  if (t < 1500) {
    const float p = 0.12f + 0.8f * (t - 200) / 1300.0f;
    const float h = hash01(s, d, b);
    if (h < p) {
      o.lvl = 255;
      o.hot = (h < p * 0.25f) ? 0.7f : 0.0f;
    }
    return;
  }
  if (t < 1700) {
    full(o, 1);
    return;
  }
  if (t < 2000) {
    const float p = 0.9f - 0.7f * (t - 1700) / 300.0f;
    const float h = hash01(s, d, b + 500);
    o.lvl = (h < p) ? 255.0f : 40.0f;
    return;
  }
  o.lvl = 40;
  settle(o, t, 2000, 2700);
}

inline void sVolley(int, int d, int n, uint32_t t, Fx& o) {
  const int B = (n + 3) / 4, bo = (n - 1 - d) / B;
  if (t >= 330) o.lvl = 50;
  for (int i = 0; i < 3; i++) {
    const int a = static_cast<int>(t) - (300 + i * 450 + bo * 45);
    if (a >= 0 && a < 70) {
      o.lvl = 255;
      o.hot = 1.0f - a / 140.0f;
    }
  }
  if (t >= 1750 && t < 2150) {
    o.lvl = 255;
    o.hot = 0.5f * (1.0f - (t - 1750) / 400.0f);
  } else if (t >= 2150) {
    full(o, 0);
    settle(o, t, 2150, 2900);
  }
}

inline void sRage(int, int d, int n, uint32_t t, Fx& o) {
  static const uint16_t RB[4][2] = {{200, 200}, {520, 150}, {800, 110}, {1030, 80}};
  for (int i = 0; i < 4; i++) {
    const int a = static_cast<int>(t) - RB[i][0];
    const int du = RB[i][1];
    if (a >= 0) {
      if (a < du) {
        o.lvl = maxF(o.lvl, 255.0f * clampF(static_cast<float>(a) / du * (n + 1) - d, 0.0f, 1.0f));
        o.hot = 0.5f;
      } else if (a < du + 70) {
        full(o, 0.8f);
      }
    }
  }
  if (t >= 1180 && t < 1600) {
    full(o, pulseOn(t, 1180, 60) ? 0.2f : 0.9f);
  } else if (t >= 1600) {
    const float e = easeOutCubic((t - 1600) / 800.0f);
    o.lvl = 255;
    o.hot = 0.9f * (1.0f - e);
    o.k = e;
  }
}

inline void sHyper(int s, int d, int n, uint32_t t, Fx& o) {
  const int M2 = 2 * n, q = (s == 0) ? (n - 1 - d) : (n + d);
  static const int16_t PS[3][3] = {{200, 550, 1}, {600, 950, -1}, {1000, 1350, 1}};
  for (int i = 0; i < 3; i++) {
    if (t >= static_cast<uint32_t>(PS[i][0]) && t < static_cast<uint32_t>(PS[i][1])) {
      const float p = static_cast<float>(t - PS[i][0]) / (PS[i][1] - PS[i][0]) * (M2 + 5);
      const float pq = static_cast<float>((PS[i][2] > 0) ? q : (M2 - 1 - q));
      hit(o, p - pq, 5);
    }
  }
  if (t >= 1450 && t < 1850) {
    if (((t - 1450) / 70) % 2 == static_cast<uint32_t>(s)) {
      o.lvl = 255;
      o.hot = 0.7f;
    }
  } else if (t >= 1850 && t < 1980) {
    full(o, 1);
  } else if (t >= 1980) {
    const float e = easeOutCubic((t - 1980) / 720.0f);
    o.lvl = 255;
    o.hot = 1.0f - e;
    o.k = e;
  }
}

inline void sCrank(int, int, int, uint32_t t, Fx& o) {
  if (t >= 200 && t < 600 && pulseOn(t, 200, 100)) o.lvl = 60;
  if (t >= 800 && t < 1150 && pulseOn(t, 800, 70)) o.lvl = 110;
  if (t >= 1300 && t < 1600 && pulseOn(t, 1300, 50)) o.lvl = 170;
  if (t >= 1750 && t < 1850) {
    full(o, 1);
  } else if (t >= 1850 && t < 2300) {
    full(o, pulseOn(t, 1850, 40) ? 0.2f : 0.7f);
  } else if (t >= 2300) {
    full(o, 0);
    settle(o, t, 2300, 2900);
  }
}

inline void sBladeCross(int, int d, int n, uint32_t t, Fx& o) {
  static const uint16_t SL[3][2] = {{200, 420}, {520, 740}, {840, 1060}};
  for (int i = 0; i < 3; i++) {
    if (t >= SL[i][0] && t < SL[i][1]) {
      hit(o, static_cast<float>(t - SL[i][0]) / (SL[i][1] - SL[i][0]) * (n + 4) - (n - 1 - d), 4);
    }
  }
  if (t >= 1060 && t < 1160) {
    if (d < 4) full(o, 1);
  } else if (t >= 1160 && t < 1400) {
    const float l = clampF((t - 1160) / 240.0f * (n + 1) - d, 0.0f, 1.0f);
    o.lvl = 255 * l;
    o.hot = 0.8f * l;
  } else if (t >= 1400 && t < 1800) {
    full(o, 0.3f);
  } else if (t >= 1800) {
    full(o, 0);
    settle(o, t, 1800, 2500);
  }
}

inline void sLightning(int s, int d, int, uint32_t t, Fx& o) {
  static const uint16_t BO[7][3] = {{250, 12, 4}, {420, 4, 5}, {520, 9, 4}, {800, 7, 7},
                                    {880, 13, 3}, {1200, 3, 6}, {1260, 10, 5}};
  for (int i = 0; i < 7; i++) {
    if (t >= BO[i][0] && t < BO[i][0] + 50u && iabsI(d - static_cast<int>(BO[i][1])) <= static_cast<int>(BO[i][2]) &&
        hash01(s, d, i + 3) < 0.8f) {
      full(o, 1);
    }
  }
  if ((t >= 1500 && t < 1580) || (t >= 1650 && t < 1730)) {
    full(o, 1);
  } else if (t >= 1750) {
    full(o, 0);
    settle(o, t, 1750, 2500);
  }
}

inline void sPiston(int s, int d, int n, uint32_t t, Fx& o) {
  static const uint16_t ST[6][3] = {{200, 500, 0}, {500, 800, 1}, {800, 1050, 0},
                                    {1050, 1300, 1}, {1300, 1500, 0}, {1500, 1700, 1}};
  for (int i = 0; i < 6; i++) {
    if (t >= ST[i][0] && t < ST[i][1]) {
      const float p = static_cast<float>(t - ST[i][0]) / (ST[i][1] - ST[i][0]);
      if (static_cast<int>(ST[i][2]) == s) {
        const float l = clampF(p * (n + 1) - d, 0.0f, 1.0f);
        o.lvl = 255 * l;
        o.hot = (l > 0.0f && l < 1.0f) ? 0.6f : 0.0f;
      } else if (i > 0) {
        o.lvl = (d < (1.0f - p) * (n + 1)) ? 255.0f : 0.0f;
      }
    }
  }
  if (t >= 1700 && t < 1800) {
    full(o, 1);
  } else if (t >= 1800 && t < 2000) {
    full(o, 0);
  } else if (t >= 2000) {
    full(o, 0);
    settle(o, t, 2000, 2700);
  }
}

inline void sShutter(int, int d, int n, uint32_t t, Fx& o) {
  const int K = (n + 2) / 3, bo = (n - 1 - d) / 3;
  const int ti = static_cast<int>(t), ton1 = 200 + bo * 90, toff = 750 + (K - 1 - bo) * 60,
            ton2 = 1250 + bo * 55;
  if (ti >= ton1 && ti < toff) {
    o.lvl = 255;
    o.hot = (ti - ton1 < 80) ? 1.0f : 0.0f;
  } else if (ti >= ton2 && ti < 1700) {
    o.lvl = 255;
    o.hot = (ti - ton2 < 60) ? 1.0f : 0.0f;
  } else if (ti >= 1700 && ti < 1800) {
    full(o, 1);
  } else if (ti >= 1800) {
    full(o, 0);
    settle(o, t, 1800, 2500);
  }
}

inline void sCrossfire(int, int d, int n, uint32_t t, Fx& o) {
  const int B = (n + 3) / 4, bo = (n - 1 - d) / B, bc = d / B;
  if (t >= 270) o.lvl = 40;
  for (int i = 0; i < 3; i++) {
    const int ti = 250 + i * 500;
    int a = static_cast<int>(t) - (ti + bo * 45);
    if (a >= 0 && a < 70) {
      o.lvl = 255;
      o.hot = 1.0f - a / 140.0f;
    }
    a = static_cast<int>(t) - (ti + 250 + bc * 45);
    if (a >= 0 && a < 70) {
      o.lvl = 255;
      o.hot = 1.0f - a / 140.0f;
    }
  }
  if (t >= 1850 && t < 2250) {
    o.lvl = 255;
    o.hot = 0.8f * (1.0f - (t - 1850) / 400.0f);
  } else if (t >= 2250) {
    full(o, 0);
    settle(o, t, 2250, 2900);
  }
}

inline void sBurst(int, int d, int n, uint32_t t, Fx& o) {
  const int od = n - 1 - d;
  for (int k = 0; k < 4; k++) {
    const int tb = 250 + k * 500;
    const float zone = (k + 1) / 4.0f * n;
    if (od < zone) {
      if (static_cast<int>(t) >= tb) o.lvl = maxF(o.lvl, 60);
      for (int r = 0; r < 3; r++) {
        const int a = static_cast<int>(t) - (tb + r * 100);
        if (a >= 0 && a < 60) full(o, 1);
      }
    }
  }
  if (t >= 2100 && t < 2400) {
    full(o, 0.3f);
  } else if (t >= 2400) {
    full(o, 0);
    settle(o, t, 2400, 3100);
  }
}

inline void sTwin(int s, int d, int n, uint32_t t, Fx& o) {
  const int B = (n + 3) / 4, bo = (n - 1 - d) / B;
  static const uint16_t SH[6][2] = {{250, 0}, {560, 1}, {870, 0}, {1130, 1}, {1360, 0}, {1560, 1}};
  for (int i = 0; i < 6; i++) {
    if (static_cast<int>(SH[i][1]) == s) {
      if (t >= SH[i][0] + 10u) o.lvl = maxF(o.lvl, 50);
      const int a = static_cast<int>(t) - (SH[i][0] + bo * 40);
      if (a >= 0 && a < 60) full(o, 1);
    }
  }
  if (t >= 1800 && t < 1950) {
    const int a = static_cast<int>(t) - (1800 + bo * 30);
    o.lvl = (a >= 0) ? 255.0f : maxF(o.lvl, 50);
    o.hot = (a >= 0 && a < 60) ? 1.0f : 0.0f;
  } else if (t >= 1950 && t < 2300) {
    full(o, 0.4f * (1.0f - (t - 1950) / 350.0f));
  } else if (t >= 2300) {
    full(o, 0);
    settle(o, t, 2300, 3000);
  }
}

inline void sRico(int s, int d, int n, uint32_t t, Fx& o) {
  const int M2 = 2 * n, q = (s == 0) ? (n - 1 - d) : (n + d);
  static const int16_t LG[5][3] = {{200, 600, 1}, {600, 940, -1}, {940, 1220, 1},
                                   {1220, 1440, -1}, {1440, 1600, 1}};
  for (int i = 0; i < 5; i++) {
    if (t >= static_cast<uint32_t>(LG[i][0]) && t < static_cast<uint32_t>(LG[i][1])) {
      const float fr = static_cast<float>(t - LG[i][0]) / (LG[i][1] - LG[i][0]);
      const float h = (LG[i][2] > 0) ? (-1.0f + fr * (M2 + 2)) : (M2 - fr * (M2 + 2));
      const float rel = (LG[i][2] > 0) ? (h - q) : (q - h);
      if (rel >= 0 && rel < 3) {
        full(o, 1);
      } else if (rel >= 3 && rel < 6) {
        o.lvl = maxF(o.lvl, 130);
        o.hot = 0.3f;
      }
    }
  }
  if (t >= 1650 && t < 1750) {
    full(o, 1);
  } else if (t >= 1750 && t < 1950) {
    full(o, 0.2f);
  } else if (t >= 1950) {
    full(o, 0);
    settle(o, t, 1950, 2600);
  }
}

inline void sKatana(int, int d, int n, uint32_t t, Fx& o) {
  if (t >= 200 && t < 800) {
    const float k = (t - 200) / 600.0f * (n + 8) - d;
    if (k >= 0 && k < 8) o.lvl = 90 * (1.0f - k / 8);
  } else if (t >= 800 && t < 1000) {
    o.lvl = 40;
  } else if (t >= 1000 && t < 1060) {
    full(o, 1);
  } else if (t >= 1160 && t < 1560) {
    const float k = (t - 1160) / 400.0f * (n + 1) - d;
    if (k >= 1) {
      o.lvl = 255;
    } else if (k >= 0) {
      full(o, 1);
    }
  } else if (t >= 1560 && t < 1700) {
    o.lvl = 255;
  } else if (t >= 1700) {
    full(o, 0);
    settle(o, t, 1700, 2400);
  }
}

inline void sLockOn(int, int d, int n, uint32_t t, Fx& o) {
  if (t >= 200 && t < 800) {
    if (pulseOn(t, 200, 100) && d >= n - 3) {
      o.lvl = 255;
      o.hot = 0.6f;
    }
  } else if (t >= 1000 && t < 1500) {
    int pos = (n - 3) - static_cast<int>((t - 1000) / 40);
    if (pos < 0) pos = 0;
    if (d >= pos && d < pos + 3) {
      o.lvl = 255;
      o.hot = 0.7f;
    }
  } else if (t >= 1500 && t < 1740) {
    if (pulseOn(t, 1500, 60) && d < 3) full(o, 1);
  } else if (t >= 1800 && t < 1880) {
    full(o, 1);
  } else if (t >= 1950) {
    o.lvl = 0;
    settle(o, t, 1950, 2650);
  }
}

inline void sSniper(int, int d, int n, uint32_t t, Fx& o) {
  if (t >= 200 && t < 1100) {
    const float p = static_cast<float>(n - 1) - (t - 200) / 900.0f * (n - 1);
    if (static_cast<int>(p + 0.5f) == d) o.lvl = 120;
  } else if (t >= 1100 && t < 1500) {
    if (d < 1) o.lvl = (t >= 1300 && t < 1360) ? 255.0f : 120.0f;
  } else if (t >= 1500 && t < 1560) {
    full(o, 1);
  } else if (t >= 1560 && t < 1900) {
    const float r = (t - 1560) / 340.0f * (n + 2);
    const float dist = static_cast<float>(d) - r;
    const float w = fastExpNeg((dist * dist) / 1.2f);
    o.lvl = maxF(d < r ? 50.0f : 0.0f, 255.0f * w);
    o.hot = 0.8f * w;
  } else if (t >= 1900) {
    o.lvl = 50;
    settle(o, t, 1900, 2600);
  }
}

// Bounded positive-wrap helper: replaces fmodf for the stripes pattern
// (identical result for the bounded ranges used here, no soft-float fmod call).
inline float wrapSix(float v) {
  while (v >= 6.0f) v -= 6.0f;
  while (v < 0.0f) v += 6.0f;
  return v;
}

inline void sStripes(int, int d, int, uint32_t t, Fx& o) {
  if (t >= 200 && t < 1200) {
    const float c = (t - 200) * 0.03f;
    if (wrapSix(static_cast<float>(d) + c) < 3.0f) {
      o.lvl = 255;
      o.hot = 0.5f;
    }
  } else if (t >= 1200 && t < 1700) {
    const float c = (t - 1200) * 0.06f;
    const float m = wrapSix(static_cast<float>(d) - c);
    if (m < 3.0f) {
      o.lvl = 255;
      o.hot = 0.5f;
    }
  } else if (t >= 1750 && t < 1850) {
    full(o, 1);
  } else if (t >= 1850 && t < 2000) {
    full(o, 0);
  } else if (t >= 2000) {
    full(o, 0);
    settle(o, t, 2000, 2700);
  }
}

inline void sImpact(int s, int d, int n, uint32_t t, Fx& o) {
  if (t >= 200 && t < 900) {
    const float p = (t - 200) / 700.0f;
    if (d < 2) {
      o.lvl = 40.0f + 80.0f * p;
    } else if (hash01(s, d, static_cast<int>(t / 50)) < 0.08f + 0.1f * p) {
      o.lvl = 45;
    }
  } else if (t >= 900 && t < 960) {
    full(o, 1);
  } else if (t >= 1020 && t < 1850) {
    static const uint16_t RG[3] = {1020, 1250, 1450};
    for (int i = 0; i < 3; i++) {
      const int a = static_cast<int>(t) - RG[i];
      if (a >= 0 && a < 450) ringFx(o, d, n, static_cast<float>(a), 350.0f, 1.4f, 0.9f);
    }
  } else if (t >= 1900 && t < 1960) {
    full(o, 1);
  } else if (t >= 1960) {
    full(o, 0);
    settle(o, t, 1960, 2500);
  }
}

inline void sCorner(int, int d, int n, uint32_t t, Fx& o) {
  const float u = (n > 1) ? static_cast<float>(d) / (n - 1) : 0.0f;
  float red = 0, wh = 0, og = 0;
  static const float CB[5][4] = {{600, 750, 0, 0.35f}, {820, 1000, 0, 0.55f}, {1060, 1250, 0, 0.70f},
                                 {1330, 1550, 0, 0.85f}, {1620, 1850, 0, 1.0f}};
  if (t < 150) {
    // nothing
  } else if (t < 250) {
    red = 120;
  } else if (t < 400) {
    // nothing
  } else if (t < 1850) {
    red = 35;
    for (int i = 0; i < 5; i++) {
      if (t >= CB[i][0] && t < CB[i][1]) {
        const float len = CB[i][2] + (CB[i][3] - CB[i][2]) * (t - CB[i][0]) / (CB[i][1] - CB[i][0]);
        wh = clampF((len - u) * n, 0.0f, 1.0f);
      }
    }
  } else if (t < 1900) {
    red = 35;
    wh = 0.4f;
  } else if (t < 2300) {
    red = 35;
    wh = 1;
  } else if (t < 2500) {
    red = 15;
  } else if (t < 3000) {
    red = 35 + 75.0f * (t - 2500) / 500.0f;
    og = clampF((static_cast<float>(t) - 2500 - (1 - u) * 150.0f) / 350.0f, 0.0f, 1.0f);
  } else if (t < 3500) {
    red = 110;
    wh = clampF((t - 3000) / 500.0f, 0.0f, 1.0f);
    og = 1 - wh;
  } else {
    red = 110;
    wh = 1;
  }
  o.lvl = red;
  o.hot = wh;
  o.og = og;
  if (t >= 4000) settle(o, t, 4000, 4700);
}

// ---------------------------------------------------------------------------
// Style table: effect ID 4..29 -> {duration, decay, function}
// Durations and decay values are the sketch STARTS[] values, unmodified.
// ---------------------------------------------------------------------------
struct Style {
  uint16_t durationMs;
  uint8_t decayPct10;  // sketch decay, percent per 10 ms frame
  void (*fn)(int, int, int, uint32_t, Fx&);
};

inline const Style* styleTable() {
  static const Style table[26] = {
      {6000, 50, sGatling},       // 4  Gatling Stretch
      {6000, 50, sWar},           // 5  War Machine
      {6000, 50, sBladeStorm},    // 6  Blade Storm
      {6000, 45, sHunt},          // 7  Predator Hunt
      {6000, 50, sGlitchStorm},   // 8  Glitch Storm
      {6000, 25, sThunder},       // 9  Thunder
      {2400, 50, sSlam},          // 10 Predator Slam
      {2700, 50, sGlitch},        // 11 Glitch
      {2900, 50, sVolley},        // 12 Volley Fire
      {2400, 50, sRage},          // 13 Rage Burst
      {2700, 50, sHyper},         // 14 Hyper Scan
      {2900, 40, sCrank},         // 15 Ignition Crank
      {2500, 50, sBladeCross},    // 16 Blade Cross
      {2500, 20, sLightning},     // 17 Lightning
      {2700, 50, sPiston},        // 18 Piston
      {2500, 50, sShutter},       // 19 Shutter Slam
      {2900, 50, sCrossfire},     // 20 Crossfire
      {3100, 50, sBurst},         // 21 Burst Fire
      {3000, 50, sTwin},          // 22 Twin Barrel
      {2600, 50, sRico},          // 23 Ricochet
      {2400, 35, sKatana},        // 24 Katana Strike
      {2650, 50, sLockOn},        // 25 Lock-On
      {2600, 45, sSniper},        // 26 Sniper
      {2700, 50, sStripes},       // 27 Caution Stripes
      {2500, 40, sImpact},        // 28 Impact
      {4700, 22, sCorner},        // 29 Corner Draw
  };
  return table;
}

// Returns nullptr for effect IDs handled outside this table (0..3).
inline const Style* styleFor(uint8_t effectId) {
  if (effectId < 4u || effectId > TS_STARTUP_EFFECT_MAX) return nullptr;
  return &styleTable()[effectId - 4u];
}

// ---------------------------------------------------------------------------
// Built-in per-effect RGB palettes for startup IDs 3..29 (v1.7.2).
// IDs 0..2 keep using cfg.startupColor unchanged. Stored startupColor remains
// in NVS and the protocol untouched; it is ignored for IDs 3..29.
// Road signals (tail, brake, left/right indicator) are never touched here.
// ---------------------------------------------------------------------------
struct Rgb {
  uint8_t r;
  uint8_t g;
  uint8_t b;
};

struct Palette {
  Rgb primary;
  Rgb secondary;
  Rgb accent;
};

inline const Palette* paletteTable() {
  static const Palette table[27] = {
      {{185, 8, 0},   {255, 64, 18},  {255, 220, 175}},  // 3  Energy Spin-Up   (#B90800 / #FF4012 / #FFDCAF)
      {{255, 120, 20},{255, 180, 40}, {255, 240, 200}},  // 4  Gatling Stretch  (#FF7814 / #FFB428 / #FFF0C8)
      {{220, 10, 0},  {110, 140, 180},{240, 245, 255}},  // 5  War Machine      (#DC0A00 / #6E8CB4 / #F0F5FF)
      {{0, 220, 255}, {0, 120, 255},  {255, 255, 255}},  // 6  Blade Storm      (#00DCFF / #0078FF / #FFFFFF)
      {{255, 0, 30},  {140, 0, 40},   {255, 180, 180}},  // 7  Predator Hunt    (#FF001E / #8C0028 / #FFB4B4)
      {{0, 255, 230}, {255, 0, 180},  {255, 255, 255}},  // 8  Glitch Storm     (#00FFE6 / #FF00B4 / #FFFFFF)
      {{40, 120, 255},{120, 200, 255},{255, 255, 255}},  // 9  Thunder          (#2878FF / #78C8FF / #FFFFFF)
      {{200, 0, 25},  {255, 60, 0},   {255, 210, 170}},  // 10 Predator Slam    (#C80019 / #FF3C00 / #FFD2AA)
      {{0, 255, 110}, {255, 0, 150},  {240, 255, 250}},  // 11 Glitch           (#00FF6E / #FF0096 / #F0FFFA)
      {{255, 90, 0},  {255, 190, 20}, {255, 245, 200}},  // 12 Volley Fire      (#FF5A00 / #FFBE14 / #FFF5C8)
      {{255, 12, 20}, {220, 0, 120},  {255, 200, 215}},  // 13 Rage Burst       (#FF0C14 / #DC0078 / #FFC8D7)
      {{20, 80, 255}, {0, 235, 255},  {230, 250, 255}},  // 14 Hyper Scan       (#1450FF / #00EBFF / #E6FAFF)
      {{255, 115, 0}, {255, 220, 0},  {255, 250, 215}},  // 15 Ignition Crank   (#FF7300 / #FFDC00 / #FFFAD7)
      {{0, 200, 170}, {0, 140, 255},  {230, 255, 250}},  // 16 Blade Cross      (#00C8AA / #008CFF / #E6FFFA)
      {{130, 50, 255},{90, 170, 255}, {255, 255, 255}},  // 17 Lightning        (#8232FF / #5AAAFF / #FFFFFF)
      {{230, 55, 0},  {255, 140, 20}, {255, 225, 165}},  // 18 Piston           (#E63700 / #FF8C14 / #FFE1A5)
      {{70, 130, 230},{160, 200, 255},{255, 255, 255}},  // 19 Shutter Slam     (#4682E6 / #A0C8FF / #FFFFFF)
      {{0, 220, 60},  {140, 255, 0},  {235, 255, 225}},  // 20 Crossfire        (#00DC3C / #8CFF00 / #EBFFE1)
      {{245, 70, 0},  {255, 165, 0},  {255, 238, 175}},  // 21 Burst Fire       (#F54600 / #FFA500 / #FFEEAF)
      {{215, 15, 15}, {255, 175, 10}, {255, 240, 210}},  // 22 Twin Barrel      (#D70F0F / #FFAF0A / #FFF0D2)
      {{255, 30, 145},{0, 220, 240},  {255, 235, 250}},  // 23 Ricochet         (#FF1E91 / #00DCF0 / #FFEBFA)
      {{90, 60, 255}, {180, 205, 255},{255, 255, 255}},  // 24 Katana Strike    (#5A3CFF / #B4CDFF / #FFFFFF)
      {{255, 0, 0},   {255, 120, 0},  {255, 230, 180}},  // 25 Lock-On          (#FF0000 / #FF7800 / #FFE6B4)
      {{225, 0, 45},  {255, 70, 110}, {255, 240, 245}},  // 26 Sniper           (#E1002D / #FF466E / #FFF0F5)
      {{255, 205, 0}, {255, 95, 0},   {255, 250, 210}},  // 27 Caution Stripes  (#FFCD00 / #FF5F00 / #FFFAD2)
      {{210, 0, 120}, {255, 110, 0},  {255, 240, 220}},  // 28 Impact           (#D20078 / #FF6E00 / #FFF0DC)
      {{255, 10, 10}, {255, 150, 20}, {255, 235, 200}},  // 29 Corner Draw      (#FF0A0A / #FF9614 / #FFEBC8)
  };
  return table;
}

inline const Palette& paletteFor(uint8_t effectId) {
  const uint8_t idx = (effectId >= 3u && effectId <= TS_STARTUP_EFFECT_MAX)
                          ? static_cast<uint8_t>(effectId - 3u)
                          : 0u;
  return paletteTable()[idx];
}

inline const char* nameFor(uint8_t effectId) {
  switch (effectId) {
    case 0: return "Comet Fill";
    case 1: return "Center Expand";
    case 2: return "Pulse Wave";
    case 3: return "Energy Spin-Up";
    case 4: return "Gatling Stretch";
    case 5: return "War Machine";
    case 6: return "Blade Storm";
    case 7: return "Predator Hunt";
    case 8: return "Glitch Storm";
    case 9: return "Thunder";
    case 10: return "Predator Slam";
    case 11: return "Glitch";
    case 12: return "Volley Fire";
    case 13: return "Rage Burst";
    case 14: return "Hyper Scan";
    case 15: return "Ignition Crank";
    case 16: return "Blade Cross";
    case 17: return "Lightning";
    case 18: return "Piston";
    case 19: return "Shutter Slam";
    case 20: return "Crossfire";
    case 21: return "Burst Fire";
    case 22: return "Twin Barrel";
    case 23: return "Ricochet";
    case 24: return "Katana Strike";
    case 25: return "Lock-On";
    case 26: return "Sniper";
    case 27: return "Caution Stripes";
    case 28: return "Impact";
    case 29: return "Corner Draw";
    default: return "Unknown";
  }
}

// ---------------------------------------------------------------------------
// Decay rescale: sketch dec is a fraction per 10 ms frame; TwinSignal renders
// every 16 ms. dec16 = 1 - (1 - dec10)^1.6 keeps the same wall-clock half-life.
// ---------------------------------------------------------------------------
inline float decayFor16ms(uint8_t decayPct10) {
  static float table[101];
  static bool ready = false;
  if (!ready) {
    for (int i = 0; i <= 100; ++i) {
      const float dec10 = static_cast<float>(i) / 100.0f;
      table[i] = 1.0f - powf(1.0f - dec10, 1.6f);
    }
    table[0] = 0.0f;
    table[100] = 1.0f;
    ready = true;
  }
  const uint8_t index = decayPct10 > 100u ? 100u : decayPct10;
  return table[index];
}

// sketch approach(): instant rise, exponential fall
inline void approach(float& cur, float target, float dec) {
  if (target >= cur) {
    cur = target;
  } else {
    cur += (target - cur) * dec;
  }
}

// ---------------------------------------------------------------------------
// Renderer: owns the per-LED linear accumulators and paints both strips.
//
// The accumulators are the only persistent state (576 B at 24 LEDs per side).
// They are cleared whenever startup begins or is cancelled, and the renderer
// never blends with anything outside its own frame, so it cannot tint the tail,
// the brake renderer or an indicator frame.
// ---------------------------------------------------------------------------
class Renderer {
 public:
  void reset() {
    ++m_resetCount;
    for (uint8_t s = 0; s < 2u; ++s) {
      for (uint16_t i = 0; i < TWINSIGNAL_MAX_PIXELS; ++i) {
        m_cur[s][i][0] = 0.0f;
        m_cur[s][i][1] = 0.0f;
        m_cur[s][i][2] = 0.0f;
      }
    }
  }

  uint32_t resetCount() const { return m_resetCount; }

  // Renders one startup frame. `elapsedMs` is the time since startup began.
  // Effects 4..29 use their built-in v1.7.2 Palette looked up once per frame;
  // `effectColor` (cfg.startupColor) is kept in protocol/NVS for IDs 0..2 and
  // ignored here.
  void render(uint8_t effectId, uint32_t elapsedMs, uint32_t effectColor, uint32_t tailColor,
              Adafruit_NeoPixel& left, Adafruit_NeoPixel& right, bool leftReverse, bool rightReverse) {
    (void)effectColor;
    const Style* style = styleFor(effectId);
    if (style == nullptr) return;
    const float dec = decayFor16ms(style->decayPct10);
    const Palette& pal = paletteFor(effectId);

    Adafruit_NeoPixel* strips[2] = {&left, &right};
    const bool reverse[2] = {leftReverse, rightReverse};
    for (uint8_t s = 0; s < 2u; ++s) {
      Adafruit_NeoPixel& strip = *strips[s];
      const uint16_t n = strip.numPixels();
      for (uint16_t i = 0; i < n; ++i) {
        const int d = reverse[s] ? static_cast<int>(i) : static_cast<int>(n - 1u - i);
        Fx o;
        style->fn(static_cast<int>(s), d, static_cast<int>(n), elapsedMs, o);

        float r = 0, g = 0, b = 0;
        resolve(o, pal, r, g, b);
        approach(m_cur[s][i][0], r, dec);
        approach(m_cur[s][i][1], g, dec);
        approach(m_cur[s][i][2], b, dec);
        strip.setPixelColor(i, Adafruit_NeoPixel::Color(compose(m_cur[s][i][0], o.k, (tailColor >> 16) & 0xFFu),
                                                       compose(m_cur[s][i][1], o.k, (tailColor >> 8) & 0xFFu),
                                                       compose(m_cur[s][i][2], o.k, tailColor & 0xFFu)));
      }
    }
  }

  // Palette resolver (v1.7.2):
  //   - When o.og > 0 (Corner Draw, ID 29), blend primary -> secondary (o.og)
  //     and then -> accent (o.hot), preserving the original corner-sweep timing.
  //   - Otherwise (IDs 4..28), map o.hot across primary (0.0) -> secondary (0.5)
  //     -> accent (1.0) so every effect renders all three colours from its own
  //     built-in palette with no per-LED transcendental math.
  // The idle blend (o.k) is applied at output, after gamma, so the settle lands
  // on the exact steady-tail bytes and gamma never touches the tail colour.
  static void resolve(const Fx& o, const Palette& pal, float& r, float& g, float& b) {
    const float k = o.lvl / 255.0f;
    float er = static_cast<float>(pal.primary.r) * k;
    float eg = static_cast<float>(pal.primary.g) * k;
    float eb = static_cast<float>(pal.primary.b) * k;
    const float og = clampF(o.og, 0.0f, 1.0f);
    const float hot = clampF(o.hot, 0.0f, 1.0f);
    if (og > 0.0f) {
      er = er * (1.0f - og) + static_cast<float>(pal.secondary.r) * og;
      eg = eg * (1.0f - og) + static_cast<float>(pal.secondary.g) * og;
      eb = eb * (1.0f - og) + static_cast<float>(pal.secondary.b) * og;
      if (hot > 0.0f) {
        er = er * (1.0f - hot) + static_cast<float>(pal.accent.r) * hot;
        eg = eg * (1.0f - hot) + static_cast<float>(pal.accent.g) * hot;
        eb = eb * (1.0f - hot) + static_cast<float>(pal.accent.b) * hot;
      }
    } else if (hot > 0.0f) {
      if (hot <= 0.5f) {
        const float m = hot * 2.0f;
        er = er * (1.0f - m) + static_cast<float>(pal.secondary.r) * m;
        eg = eg * (1.0f - m) + static_cast<float>(pal.secondary.g) * m;
        eb = eb * (1.0f - m) + static_cast<float>(pal.secondary.b) * m;
      } else {
        const float m = (hot - 0.5f) * 2.0f;
        er = static_cast<float>(pal.secondary.r) * (1.0f - m) + static_cast<float>(pal.accent.r) * m;
        eg = static_cast<float>(pal.secondary.g) * (1.0f - m) + static_cast<float>(pal.accent.g) * m;
        eb = static_cast<float>(pal.secondary.b) * (1.0f - m) + static_cast<float>(pal.accent.b) * m;
      }
    }
    r = er;
    g = eg;
    b = eb;
  }

  // Gamma 2.2 at output on the animated ramp only (Phase 1 curve), exact at 0
  // and 255, then the idle blend toward the steady-tail byte. k == 0 returns
  // the pure ramp byte and k == 1 returns the tail byte exactly.
  static uint8_t compose(float linear, float k, uint8_t tailByte) {
    const float normalised = clampF(linear, 0.0f, 255.0f) / 255.0f;
    const uint8_t ramp = static_cast<uint8_t>(gamma22F(normalised) * 255.0f + 0.5f);
    if (k <= 0.0f) return ramp;
    if (k >= 1.0f) return tailByte;
    const float blended = static_cast<float>(ramp) +
                          (static_cast<float>(tailByte) - static_cast<float>(ramp)) * k;
    return static_cast<uint8_t>(blended + 0.5f);
  }

 private:
  float m_cur[2][TWINSIGNAL_MAX_PIXELS][3];
  uint32_t m_resetCount = 0;
};

inline Renderer& renderer() {
  static Renderer instance;
  return instance;
}

}  // namespace TwinSignalStartupFx
