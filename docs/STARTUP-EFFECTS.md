# TwinSignal Startup Effects (firmware v1.7.0, protocol v3.8)

This is the contract for the startup greeting: every effect ID, its name, its
duration at 100 % animation speed, and the firmware function that renders it.
The Android catalog (Part B) mirrors exactly this table.

Protocol facts: `startupEffect` in `LIGHTING_EXT` (offset 4) now accepts `0..29`.
Capability bit `TS_FEATURE_STARTUP_EFFECTS_30 = 0x00040000` (v3.8). Protocol minor
`8`. Everything else about the packet is unchanged and IDs `0..9` keep their
previous meaning and frames.

## Effects

| ID | Name | ms | Renderer |
|---|---|---|---|
| 0 | Comet Fill | 1550 | `renderPhasedStartupFrame` -> `renderCometStrip` |
| 1 | Center Expand | 1550 | `renderPhasedStartupFrame` -> `renderCenterExpandStrip` |
| 2 | Pulse Wave | 1550 | `renderPhasedStartupFrame` -> `renderPulseWaveStrip` |
| 3 | Energy Spin-Up | 6000 | `renderSpinUpStrip` |
| 4 | Gatling Stretch | 6000 | `TwinSignalStartupFx::sGatling` |
| 5 | War Machine | 6000 | `sWar` |
| 6 | Blade Storm | 6000 | `sBladeStorm` |
| 7 | Predator Hunt | 6000 | `sHunt` |
| 8 | Glitch Storm | 6000 | `sGlitchStorm` |
| 9 | Thunder | 6000 | `sThunder` |
| 10 | Predator Slam | 2400 | `sSlam` |
| 11 | Glitch | 2700 | `sGlitch` |
| 12 | Volley Fire | 2900 | `sVolley` |
| 13 | Rage Burst | 2400 | `sRage` |
| 14 | Hyper Scan | 2700 | `sHyper` |
| 15 | Ignition Crank | 2900 | `sCrank` |
| 16 | Blade Cross | 2500 | `sBladeCross` |
| 17 | Lightning | 2500 | `sLightning` |
| 18 | Piston | 2700 | `sPiston` |
| 19 | Shutter Slam | 2500 | `sShutter` |
| 20 | Crossfire | 2900 | `sCrossfire` |
| 21 | Burst Fire | 3100 | `sBurst` |
| 22 | Twin Barrel | 3000 | `sTwin` |
| 23 | Ricochet | 2600 | `sRico` |
| 24 | Katana Strike | 2400 | `sKatana` |
| 25 | Lock-On | 2650 | `sLockOn` |
| 26 | Sniper | 2600 | `sSniper` |
| 27 | Caution Stripes | 2700 | `sStripes` |
| 28 | Impact | 2500 | `sImpact` |
| 29 | Corner Draw | 4700 | `sCorner` |

Durations are the sketch `STARTS[]` values and scale with `animationSpeedPct`
(50-200 %): the total *and* the internal phase offsets scale, so no style can
freeze at any speed. IDs 0-2 keep the legacy 1550 ms window.

## Rendering model

IDs 4-29 use the sketch's own model, startup only:

- per-LED `Fx {lvl, hot, k, og}`, resolved to a linear RGB target
- float accumulators per LED per channel, updated with the sketch's
  `approach()` rule (instant rise, exponential fall)
- the sketch decay is a per-10 ms fraction; frames run at 16 ms here, so
  `dec16 = 1 - (1 - dec10)^1.6` keeps the same wall-clock half-life
- gamma 2.2 is applied at output **on the animated ramp only**, then the idle
  blend toward `tailNeoColor()` is applied, so the settle lands on the exact
  steady-tail bytes and full on / full off stay reachable

RAM cost: `float m_cur[2][24][3]` = 576 B plus the volley and slash tables
(~80 B) and the `decayFor16ms` table (404 B). No heap.

## Bench sheet

Trigger any effect without the bike in three ways:

1. **App preview** - `PREVIEW` scenario `TS_PREVIEW_STARTUP` renders the selected
   effect on the strip in a loop. Safe: preview commands are owner-gated and
   preview ends on any brake/indicator input.
2. **Debug cycler** - build with
   `-DTWINSIGNAL_DEBUG_STARTUP_CYCLE=1 -DTWINSIGNAL_DEBUG_STARTUP_TOOLS_AUTOSTART=1`.
   It plays IDs 0-29 in order with a 700 ms gap and prints the ID, name and
   duration on serial. It refuses to start while a real brake or indicator
   signal is present and cancels the instant one appears. A
   `TWIN_PRODUCTION_BUILD=1` build refuses to compile with it enabled.
3. **Config write** - set `startupEffect` over BLE (`LIGHTING_EXT`), power-cycle
   and watch the greeting.

| Effect | What to look for | Failure that is NOT software |
|---|---|---|
| 0-2 Comet/Center/Pulse | Smooth comet head, symmetric fill, no visible stepping at 50 % speed | Whole strip washing to a wrong hue, first LED stuck bright |
| 3 Energy Spin-Up | Twelve accelerating volleys tail -> center, then a white impact and a cooldown that settles to the tail colour with no jump | A brightness jump on the last frame, or the strip staying dark after the impact |
| 4-9 the six second epics | Distinct motion for the full ~6 s, no repeat of a 1.55 s excerpt, decay visibly trails | Flicker only on the first or last LED, or colour break-up that changes with supply voltage |
| 10-29 shorter styles | Each one recognisably its own pattern; no two look identical | Identical-looking pairs here are a firmware bug, not wiring |
| Any | At 200 % speed the animation is faster, never frozen | Freezing at a phase boundary is the old speed bug |
| Any | Brake press mid-greeting: full brake in the same frame, greeting never returns | Brake delayed by a frame or the greeting restarting afterwards |

**Telling software from the 3.3 V electrical problem.** The 3.3 V data line into a
5 V strip is not physically qualified. Electrical symptoms are supply and level
related: the *first* LED brighter or wrong, flicker that follows throttle or
voltage, colour break-up after a few LEDs, or the strip dropping frames when the
engine revs. Software symptoms are deterministic: the same frame bytes for the
same `t` (tests 10i/10k assert this), identical repeats, and a wrong look that
does not change with supply voltage or temperature. If a frame looks wrong but
`renderTimedStartupFrame` produces the expected bytes on the host, measure the
data line before changing firmware.

## Debug frame-time probe

`-DTWINSIGNAL_DEBUG_STARTUP_PROBE=1` (with `..._TOOLS_AUTOSTART=1` to arm it)
wraps `renderStartupFrame()` in `micros()` and prints, per effect, the frame
count, worst case and mean, against a 6000 us budget. The ESP32-C3 has no FPU, so
measure on the target rather than trusting host timings. Probe lines look like:

```
STARTUP_PROBE id=4 name=Gatling Stretch frames=375 max_us=... avg_us=... budget_us=6000
STARTUP_PROBE worst id=.. max_us=.. verdict=PASS
```

## Safety (unchanged and proven by tests)

- Brake beats everything. A brake press at any moment of a 6000 ms greeting
  renders full brake in the same loop pass, and the brake bytes are identical to
  brake from idle (test 10k, all styles, three sample times each).
- Cancellation **latches**: the first brake (with `skipStartupOnBrake`), the
  first indicator or a hazard ends the greeting for good. It never resumes,
  including in the OFF phase of a blinking indicator (tests 10g/10h/10j).
- The steady tail after every style is exactly `0x00120000` (test 10k).
- Startup never blocks: no `delay()` anywhere in the path, and the probe/cycler
  are excluded from production builds.
