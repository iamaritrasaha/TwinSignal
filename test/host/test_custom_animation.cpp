// v3.7 custom TSAN package parser, persistent library, upload transfer, renderer, and auth tests.
// SPDX-License-Identifier: Apache-2.0

#include "Arduino.h"
#include "Adafruit_NeoPixel.h"
#include "../../src/twinsignal_custom_animation.h"
#include "../../src/twinsignal_custom_anim_store.h"
#include "../../src/twinsignal_ble_protocol.h"

#include <cstdio>
#include <cstring>
#include <vector>

SerialShim Serial;
uint32_t g_millis = 0;
uint32_t g_delayCalls = 0;
uint8_t g_pinMode[32] = {0};
uint8_t g_pinLevel[32] = {0};
std::vector<TxRecord> g_txLog;
void Adafruit_NeoPixel::show() {
  g_txLog.push_back(TxRecord{g_millis, static_cast<uint8_t>(_pin), _pixels});
}

using namespace TwinSignalCustomAnimation;

namespace {

int checks = 0;
int failures = 0;

#define CHECK(cond) do { \
  ++checks; \
  if (!(cond)) { \
    ++failures; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
  } \
} while (0)

uint8_t pixelRed(uint32_t c) { return static_cast<uint8_t>((c >> 16u) & 0xFFu); }
uint8_t pixelGreen(uint32_t c) { return static_cast<uint8_t>((c >> 8u) & 0xFFu); }
uint8_t pixelBlue(uint32_t c) { return static_cast<uint8_t>(c & 0xFFu); }

void refreshCrc(std::vector<uint8_t>& pkg) {
  const size_t bodySize = pkg.size() - TRAILER_CRC_BYTES;
  const uint32_t crc = TwinSignalAnimation::crc32(pkg.data(), bodySize);
  TwinSignalAnimation::writeU32(pkg.data() + bodySize, crc);
}

std::vector<uint8_t> makeEnergySpinUp(
    uint8_t brightness = 220u,
    uint8_t speedPct = 100u,
    uint8_t leftPx = 12u,
    uint8_t rightPx = 12u,
    bool leftRev = false,
    bool rightRev = false
) {
  struct VolleyDef { uint16_t startMs; uint16_t durMs; };
  static constexpr VolleyDef kVolleys[12] = {
      {300u, 420u}, {1000u, 380u}, {1580u, 340u}, {2050u, 300u},
      {2430u, 270u}, {2740u, 240u}, {2990u, 220u}, {3200u, 200u},
      {3380u, 190u}, {3540u, 180u}, {3685u, 175u}, {3820u, 160u}
  };
  struct KfDef {
    uint16_t startMs; uint16_t endMs; uint8_t phase; uint8_t mode;
    uint8_t sr; uint8_t sg; uint8_t sb;
    uint8_t er; uint8_t eg; uint8_t eb;
    uint8_t is; uint8_t ie;
  };
  static constexpr KfDef kFrames[5] = {
      {0u, 300u, 0u, EFFECT_SOLID_IDLE, 18u, 0u, 0u, 18u, 0u, 0u, 100u, 100u},
      {300u, 3900u, 1u, EFFECT_OUTER_TO_CENTER_VOLLEYS, 185u, 8u, 0u, 255u, 48u, 12u, 45u, 220u},
      {3900u, 4600u, 2u, EFFECT_CENTER_CONVERGENCE_SHIMMER, 255u, 48u, 12u, 255u, 255u, 255u, 220u, 255u},
      {4600u, 4700u, 3u, EFFECT_FULL_IMPACT_FLASH, 255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u},
      {4700u, 6000u, 4u, EFFECT_SMOOTH_COOLDOWN, 255u, 255u, 255u, 9u, 0u, 0u, 255u, 50u}
  };

  const size_t bodySize = HEADER_BYTES + 12u * VOLLEY_ENTRY_BYTES + 5u * KEYFRAME_ENTRY_BYTES;
  std::vector<uint8_t> out(bodySize + TRAILER_CRC_BYTES, 0u);
  memcpy(out.data(), "TSAN", 4u);
  out[4] = SCHEMA_VERSION;
  out[5] = PRESET_ENERGY_SPIN_UP;
  out[6] = FLAG_SYMMETRICAL | FLAG_RAM_ONLY |
           (leftRev ? FLAG_LEFT_REVERSE : 0u) |
           (rightRev ? FLAG_RIGHT_REVERSE : 0u);
  out[7] = brightness;
  out[8] = speedPct;
  out[9] = leftPx;
  out[10] = rightPx;
  TwinSignalAnimation::writeU16(out.data() + 11u, 6000u);
  out[13] = 18u; out[14] = 0u; out[15] = 0u;
  out[16] = 9u; out[17] = 0u; out[18] = 0u;
  out[19] = 12u;
  out[20] = 5u;

  size_t off = HEADER_BYTES;
  for (const auto& v : kVolleys) {
    TwinSignalAnimation::writeU16(out.data() + off, v.startMs);
    TwinSignalAnimation::writeU16(out.data() + off + 2u, v.durMs);
    off += VOLLEY_ENTRY_BYTES;
  }
  for (const auto& f : kFrames) {
    TwinSignalAnimation::writeU16(out.data() + off, f.startMs);
    TwinSignalAnimation::writeU16(out.data() + off + 2u, f.endMs);
    out[off + 4u] = f.phase;
    out[off + 5u] = f.mode;
    out[off + 6u] = f.sr; out[off + 7u] = f.sg; out[off + 8u] = f.sb;
    out[off + 9u] = f.er; out[off + 10u] = f.eg; out[off + 11u] = f.eb;
    out[off + 12u] = f.is; out[off + 13u] = f.ie;
    off += KEYFRAME_ENTRY_BYTES;
  }
  refreshCrc(out);
  return out;
}

std::vector<uint8_t> makeMultiKeyframePackage(uint8_t keyframeCount, uint8_t volleyCount = 0u) {
  const size_t bodySize = HEADER_BYTES +
                          static_cast<size_t>(volleyCount) * VOLLEY_ENTRY_BYTES +
                          static_cast<size_t>(keyframeCount) * KEYFRAME_ENTRY_BYTES;
  std::vector<uint8_t> out(bodySize + TRAILER_CRC_BYTES, 0u);
  const uint16_t frameDur = 100u;
  const uint16_t totalDur = static_cast<uint16_t>(keyframeCount) * frameDur;
  memcpy(out.data(), "TSAN", 4u);
  out[4] = SCHEMA_VERSION;
  out[5] = PRESET_ENERGY_SPIN_UP;
  out[6] = FLAG_SYMMETRICAL | FLAG_RAM_ONLY;
  out[7] = 220u;
  out[8] = 100u;
  out[9] = 12u;
  out[10] = 12u;
  TwinSignalAnimation::writeU16(out.data() + 11u, totalDur);
  out[13] = 18u; out[14] = 0u; out[15] = 0u;
  out[16] = 9u; out[17] = 0u; out[18] = 0u;
  out[19] = volleyCount;
  out[20] = keyframeCount;

  size_t off = HEADER_BYTES;
  for (uint8_t v = 0u; v < volleyCount; ++v) {
    TwinSignalAnimation::writeU16(out.data() + off, static_cast<uint16_t>(v * 20u));
    TwinSignalAnimation::writeU16(out.data() + off + 2u, 20u);
    off += VOLLEY_ENTRY_BYTES;
  }
  for (uint8_t i = 0u; i < keyframeCount; ++i) {
    const uint16_t s = static_cast<uint16_t>(i * frameDur);
    const uint16_t e = static_cast<uint16_t>((i + 1u) * frameDur);
    TwinSignalAnimation::writeU16(out.data() + off, s);
    TwinSignalAnimation::writeU16(out.data() + off + 2u, e);
    out[off + 4u] = i;
    out[off + 5u] = EFFECT_SOLID_IDLE;
    out[off + 6u] = 18u; out[off + 7u] = 0u; out[off + 8u] = 0u;
    out[off + 9u] = 18u; out[off + 10u] = 0u; out[off + 11u] = 0u;
    out[off + 12u] = 100u; out[off + 13u] = 100u;
    off += KEYFRAME_ENTRY_BYTES;
  }
  refreshCrc(out);
  return out;
}

void testPackageValidationAndLimits() {
  const std::vector<uint8_t> valid = makeEnergySpinUp();
  CHECK(valid.size() == 143u);
  Package parsed{};
  CHECK(parsePackage(valid.data(), valid.size(), parsed) == Result::Ok);
  CHECK(parsed.presetCode == PRESET_ENERGY_SPIN_UP);
  CHECK(parsed.totalDurationMs == 6000u);
  CHECK(parsed.volleyCount == 12u);
  CHECK(parsed.keyframeCount == 5u);

  // Bad magic
  {
    auto bad = valid;
    bad[0] = 'X';
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);
  }
  // Bad schema version
  {
    auto bad = valid;
    bad[4] = 2u;
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::UnsupportedVersion);
  }
  // Bad CRC32
  {
    auto bad = valid;
    bad.back() ^= 0xFFu;
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::ChecksumMismatch);
  }
  // Unknown flags / missing symmetrical flag
  {
    auto bad = valid;
    bad[6] = 0x80u | FLAG_SYMMETRICAL;
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);
    bad[6] = FLAG_RAM_ONLY;
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);
  }
  // Bad brightness, speed, pixel count, duration, preset
  {
    auto bad = valid;
    bad[7] = 24u;
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);

    bad = valid;
    bad[8] = 49u;
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);

    bad = valid;
    bad[8] = 201u;
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);

    bad = valid;
    bad[9] = 13u; // odd pixel count
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);

    bad = valid;
    bad[10] = 26u; // > 24
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);

    bad = valid;
    bad[5] = 9u; // unsupported preset
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);
  }
  // Unsupported effectMode, non-contiguous timeline, short keyframe
  {
    auto bad = valid;
    const size_t kf0 = HEADER_BYTES + 12u * VOLLEY_ENTRY_BYTES;
    bad[kf0 + 5u] = 99u;
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);

    bad = valid;
    TwinSignalAnimation::writeU16(bad.data() + kf0 + 2u, 290u); // gap before kf1 start 300
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);

    bad = valid;
    TwinSignalAnimation::writeU16(bad.data() + kf0 + 2u, 10u); // < 20ms min
    TwinSignalAnimation::writeU16(bad.data() + kf0 + KEYFRAME_ENTRY_BYTES, 10u);
    refreshCrc(bad);
    CHECK(parsePackage(bad.data(), bad.size(), parsed) == Result::InvalidPackage);
  }
  // Max keyframes (64 accepted, 65 rejected)
  {
    auto maxKf = makeMultiKeyframePackage(MAX_FRAMES);
    CHECK(parsePackage(maxKf.data(), maxKf.size(), parsed) == Result::Ok);
    auto overKf = makeMultiKeyframePackage(MAX_FRAMES + 1u);
    CHECK(parsePackage(overKf.data(), overKf.size(), parsed) == Result::InvalidPackage);
  }
  // Max package size (2048 accepted, 2049 rejected)
  {
    // 21 + 64*4 + 64*14 + 4 = 21 + 256 + 896 + 4 = 1177 bytes; test exact 2048 ceiling via raw bounds check
    std::vector<uint8_t> tooBig(MAX_PACKAGE_BYTES + 1u, 0u);
    CHECK(parsePackage(tooBig.data(), tooBig.size(), parsed) == Result::InvalidPackage);
    CustomUploadTransfer transfer;
    CHECK(transfer.begin(1u, static_cast<uint16_t>(MAX_PACKAGE_BYTES), MAX_CHUNK_BYTES, 0u) == Result::Ok);
    CHECK(transfer.begin(2u, static_cast<uint16_t>(MAX_PACKAGE_BYTES + 1u), MAX_CHUNK_BYTES, 0u) == Result::InvalidChunk);
    CHECK(transfer.begin(3u, 143u, MAX_CHUNK_BYTES + 1u, 0u) == Result::InvalidChunk);
    CHECK(transfer.begin(4u, 143u, 0u, 0u) == Result::InvalidChunk);
    CHECK(transfer.begin(0u, 143u, 32u, 0u) == Result::InvalidChunk);
  }
}

void testUploadProtocolAtomicCommitCancelAndRecovery() {
  CustomAnimationEngine engine;
  CustomUploadTransfer transfer;

  const std::vector<uint8_t> pkg1 = makeEnergySpinUp(220u, 100u, 12u, 12u);
  const std::vector<uint8_t> pkg2 = makeEnergySpinUp(180u, 200u, 14u, 22u);

  // Upload pkg1 across 32-byte chunks (MTU 64 boundary -> 32B data chunks) out of order.
  constexpr uint16_t chunk32 = 32u;
  const uint16_t count1 = static_cast<uint16_t>((pkg1.size() + chunk32 - 1u) / chunk32);
  CHECK(transfer.begin(10u, static_cast<uint16_t>(pkg1.size()), chunk32, 100u) == Result::Ok);

  // Commit before any chunks -> IncompleteTransfer, engine remains Empty.
  CHECK(transfer.commit(10u, engine, 105u, false) == Result::IncompleteTransfer);
  CHECK(engine.state() == PlaybackState::Empty);
  CHECK(transfer.active());

  // Send chunks in reverse order, skip chunk 1 first to verify recovery.
  for (int i = count1 - 1; i >= 0; --i) {
    if (i == 1) continue;
    const size_t off = static_cast<size_t>(i) * chunk32;
    const size_t len = (pkg1.size() - off < chunk32) ? (pkg1.size() - off) : chunk32;
    CHECK(transfer.data(10u, static_cast<uint16_t>(i), pkg1.data() + off, len, 110u) == Result::Ok);
  }
  CHECK(transfer.firstMissingChunk() == 1u);
  CHECK(transfer.commit(10u, engine, 115u, false) == Result::IncompleteTransfer);
  CHECK(transfer.active()); // staging preserved for retry

  // Idempotent duplicate of chunk 0 succeeds; conflicting duplicate fails.
  CHECK(transfer.data(10u, 0u, pkg1.data(), chunk32, 116u) == Result::Ok);
  std::vector<uint8_t> badChunk(chunk32, 0xAAu);
  CHECK(transfer.data(10u, 0u, badChunk.data(), chunk32, 117u) == Result::InvalidChunk);

  // Supply missing chunk 1 and commit -> activates pkg1.
  CHECK(transfer.data(10u, 1u, pkg1.data() + chunk32, chunk32, 118u) == Result::Ok);
  CHECK(transfer.firstMissingChunk() == count1);
  CHECK(transfer.commit(10u, engine, 120u, false) == Result::Ok);
  CHECK(!transfer.active());
  CHECK(engine.state() == PlaybackState::Running);
  const uint32_t pkg1Crc = engine.crc32();

  // Start uploading pkg2 with MAX_CHUNK_BYTES (215), then CANCEL -> pkg1 stays intact!
  CHECK(transfer.begin(11u, static_cast<uint16_t>(pkg2.size()), MAX_CHUNK_BYTES, 200u) == Result::Ok);
  CHECK(transfer.data(11u, 0u, pkg2.data(), pkg2.size(), 205u) == Result::Ok);
  CHECK(transfer.cancel());
  CHECK(!transfer.active());
  CHECK(engine.crc32() == pkg1Crc);
  CHECK(engine.state() == PlaybackState::Running);

  // Start uploading corrupt pkg2 and COMMIT -> fails CRC, pkg1 stays intact!
  auto corrupt = pkg2;
  corrupt.back() ^= 0x01u;
  CHECK(transfer.begin(12u, static_cast<uint16_t>(corrupt.size()), MAX_CHUNK_BYTES, 300u) == Result::Ok);
  CHECK(transfer.data(12u, 0u, corrupt.data(), corrupt.size(), 305u) == Result::Ok);
  CHECK(transfer.commit(12u, engine, 310u, false) == Result::ChecksumMismatch);
  CHECK(engine.crc32() == pkg1Crc);
  CHECK(engine.state() == PlaybackState::Running);

  // Disconnect mid-upload -> clears staging, pkg1 stays intact.
  CHECK(transfer.begin(13u, static_cast<uint16_t>(pkg2.size()), 64u, 400u) == Result::Ok);
  CHECK(transfer.data(13u, 0u, pkg2.data(), 64u, 405u) == Result::Ok);
  transfer.disconnect();
  CHECK(!transfer.active());
  CHECK(engine.crc32() == pkg1Crc);

  // Timeout after 30,000 ms across uint32_t rollover -> clears staging, pkg1 stays intact.
  CHECK(transfer.begin(14u, static_cast<uint16_t>(pkg2.size()), 64u, 0xFFFFFFF0u) == Result::Ok);
  CHECK(!transfer.expire(0x00000100u));
  CHECK(transfer.expire(0x00007528u));
  CHECK(!transfer.active());
  CHECK(engine.crc32() == pkg1Crc);

  // Valid commit of pkg2 atomically replaces pkg1.
  CHECK(transfer.begin(15u, static_cast<uint16_t>(pkg2.size()), MAX_CHUNK_BYTES, 500u) == Result::Ok);
  CHECK(transfer.data(15u, 0u, pkg2.data(), pkg2.size(), 505u) == Result::Ok);
  CHECK(transfer.commit(15u, engine, 510u, false) == Result::Ok);
  CHECK(engine.crc32() != pkg1Crc);
}

void testEnergySpinUpRenderingParity() {
  CustomAnimationEngine engine;
  const std::vector<uint8_t> pkg = makeEnergySpinUp(220u, 100u, 12u, 12u, false, false);
  CHECK(engine.commitAndActivate(pkg.data(), pkg.size(), 1000u, false) == Result::Ok);

  Adafruit_NeoPixel left(12u, 4, NEO_GRB + NEO_KHZ800);
  Adafruit_NeoPixel right(12u, 5, NEO_GRB + NEO_KHZ800);

  // Phase 1: Idle (0..300 ms) -> (18, 0, 0)
  engine.tick(1250u, false);
  CHECK(engine.render(1250u, left, right, 220u));
  for (uint16_t i = 0u; i < 12u; ++i) {
    CHECK(left.getPixelColor(i) == Adafruit_NeoPixel::Color(18u, 0u, 0u));
    CHECK(right.getPixelColor(i) == left.getPixelColor(i));
  }

  // Phase 2: Spin-Up outer-to-center movement (first volley at 300ms, dur 420ms)
  engine.tick(1370u, false); // t=370ms: outer LED leads inner LED
  CHECK(engine.render(1370u, left, right, 220u));
  CHECK(pixelRed(left.getPixelColor(10u)) > pixelRed(left.getPixelColor(1u)) + 40u);
  CHECK(left.getPixelColor(10u) == right.getPixelColor(10u));

  engine.tick(1670u, false); // t=670ms: inner LED leads outer LED
  CHECK(engine.render(1670u, left, right, 220u));
  CHECK(pixelRed(left.getPixelColor(1u)) > pixelRed(left.getPixelColor(10u)) + 40u);

  // Red glow progression across Spin-Up (t=900 vs t=2000 vs t=3450)
  auto avgRed = [&left]() {
    uint32_t sum = 0u;
    for (uint16_t i = 0u; i < 12u; ++i) sum += pixelRed(left.getPixelColor(i));
    return sum;
  };
  engine.tick(1900u, false); engine.render(1900u, left, right, 220u);
  const uint32_t earlySum = avgRed();
  engine.tick(3000u, false); engine.render(3000u, left, right, 220u);
  const uint32_t midSum = avgRed();
  engine.tick(4450u, false); engine.render(4450u, left, right, 220u);
  const uint32_t lateSum = avgRed();
  CHECK(midSum > earlySum);
  CHECK(lateSum > midSum);

  // Phase 3: Convergence (3900..4600 ms): center heats white-hot first + shimmer
  engine.tick(5040u, false); // t=4040ms
  CHECK(engine.render(5040u, left, right, 220u));
  CHECK(pixelGreen(left.getPixelColor(0u)) > pixelGreen(left.getPixelColor(11u)) + 30u);
  CHECK(left.getPixelColor(0u) == right.getPixelColor(0u));

  engine.tick(5420u, false); // t=4420ms
  CHECK(engine.render(5420u, left, right, 220u));
  const uint32_t shimmerA0 = left.getPixelColor(0u);
  engine.tick(5480u, false); // t=4480ms
  CHECK(engine.render(5480u, left, right, 220u));
  const uint32_t shimmerB0 = left.getPixelColor(0u);
  CHECK(shimmerA0 != shimmerB0 || left.getPixelColor(3u) != shimmerA0);

  // Phase 4: Impact (4600..4700 ms): uniform pure white flash without flicker
  for (uint32_t t : {5600u, 5630u, 5660u, 5699u}) {
    engine.tick(t, false);
    CHECK(engine.render(t, left, right, 220u));
    for (uint16_t i = 0u; i < 12u; ++i) {
      CHECK(left.getPixelColor(i) == Adafruit_NeoPixel::Color(255u, 255u, 255u));
      CHECK(right.getPixelColor(i) == Adafruit_NeoPixel::Color(255u, 255u, 255u));
    }
  }

  // Phase 5: Cooldown (4700..6000 ms): monotonic fade to 50% idle (9, 0, 0)
  uint8_t prevR = 255u, prevG = 255u, prevB = 255u;
  for (uint32_t t = 5750u; t <= 7000u; t += 50u) {
    engine.tick(t, false);
    CHECK(engine.render(t, left, right, 220u));
    const uint32_t c = left.getPixelColor(0u);
    CHECK(pixelRed(c) <= prevR);
    CHECK(pixelGreen(c) <= prevG);
    CHECK(pixelBlue(c) <= prevB);
    prevR = pixelRed(c);
    prevG = pixelGreen(c);
    prevB = pixelBlue(c);
  }
  CHECK(engine.state() == PlaybackState::Completed);
  CHECK(left.getPixelColor(0u) == Adafruit_NeoPixel::Color(9u, 0u, 0u));
  CHECK(right.getPixelColor(11u) == Adafruit_NeoPixel::Color(9u, 0u, 0u));
}

void testAsymmetricalStripsReverseSweepAndSpeed() {
  CustomAnimationEngine engine;
  // Left=14px reversed, Right=22px forward, Speed=200%
  const std::vector<uint8_t> pkg = makeEnergySpinUp(110u, 200u, 14u, 22u, true, false);
  CHECK(engine.commitAndActivate(pkg.data(), pkg.size(), 0u, false) == Result::Ok);

  Adafruit_NeoPixel left(14u, 4, NEO_GRB + NEO_KHZ800);
  Adafruit_NeoPixel right(22u, 5, NEO_GRB + NEO_KHZ800);

  // At 200% speed, wall clock 185ms -> timeline 370ms (early volley).
  engine.tick(185u, false);
  CHECK(engine.render(185u, left, right, 220u));
  // Left is reversed, so outer end is physical index 1 (near 0) vs inner index 12 (near 13).
  CHECK(pixelRed(left.getPixelColor(1u)) > pixelRed(left.getPixelColor(12u)));
  // Right is forward, so outer end is physical index 19 (near 21) vs inner index 2 (near 0).
  CHECK(pixelRed(right.getPixelColor(19u)) > pixelRed(right.getPixelColor(2u)));
  // Brightness 110 vs master 220 halves pixel intensity safely without mutating master brightness.
  CHECK(pixelRed(right.getPixelColor(19u)) <= 130u);

  // At 200% speed, wall clock 2300ms -> timeline 4600ms (Impact).
  engine.tick(2300u, false);
  CHECK(engine.render(2300u, left, right, 220u));
  CHECK(left.getPixelColor(0u) == Adafruit_NeoPixel::Color(128u, 128u, 128u));
  CHECK(right.getPixelColor(21u) == Adafruit_NeoPixel::Color(128u, 128u, 128u));

  // At 200% speed, wall clock 3000ms -> timeline 6000ms (Completed).
  engine.tick(3000u, false);
  CHECK(engine.state() == PlaybackState::Completed);
}

void testV36ProtocolAndAuthPolicy() {
  CHECK(TWINSIGNAL_BLE_PROTOCOL_MAJOR == 3u);
  CHECK(TWINSIGNAL_BLE_PROTOCOL_MINOR == 8u);
  CHECK(TS_FEATURE_STARTUP_EFFECTS_30 == 0x00040000u);
  CHECK(TS_FEATURE_MASK_V3_8 == 0x0007FFFFu);
  CHECK(TS_FEATURE_CUSTOM_ANIMATION == 0x00010000u);
  CHECK(TS_FEATURE_CUSTOM_ANIM_LIBRARY == 0x00020000u);
  CHECK((TS_FEATURE_MASK_V3_5 & TS_FEATURE_CUSTOM_ANIMATION) == 0u);
  CHECK((TS_FEATURE_MASK_V3_6 & TS_FEATURE_CUSTOM_ANIM_LIBRARY) == 0u);
  CHECK(TS_FEATURE_MASK_V3_7 == 0x0003FFFFu);

  for (uint8_t op = TS_OP_CUSTOM_ANIM_BEGIN; op <= TS_OP_CUSTOM_ANIM_LIB_RENAME; ++op) {
    CHECK(twinsignalOpRequiresOwnerSession(op));
    CHECK(!twinsignalOpAllowedWithoutAuthInNormalMode(op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, false, false, op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, true, false, op));
    CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, true, true, op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, false, false, op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, false, op));
    CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, true, op));
  }

  // Mandatory Pass truth table: active ONLY when all 3 inputs are active simultaneously.
  for (int l = 0; l <= 1; ++l) {
    for (int r = 0; r <= 1; ++r) {
      for (int b = 0; b <= 1; ++b) {
        const bool expected = (l == 1 && r == 1 && b == 1);
        CHECK(twinsignalIsPassActive(l == 1, r == 1, b == 1) == expected);
      }
    }
  }
}

class SimulatedFlashBackend final : public FlashBackend {
 public:
  explicit SimulatedFlashBackend(size_t sectors)
      : sectors_(sectors), mem_(sectors * FLASH_SECTOR_BYTES, 0xFFu) {}

  bool isReady() const override { return ready_; }
  size_t sectorSize() const override { return FLASH_SECTOR_BYTES; }
  size_t sectorCount() const override { return sectors_; }

  bool read(size_t offset, uint8_t* dst, size_t len) override {
    if (!ready_ || dst == nullptr || offset + len > mem_.size()) return false;
    memcpy(dst, mem_.data() + offset, len);
    return true;
  }

  bool eraseSector(size_t sectorIndex) override {
    if (!ready_ || sectorIndex >= sectors_ || failErase_) return false;
    ++eraseCount_;
    memset(mem_.data() + sectorIndex * FLASH_SECTOR_BYTES, 0xFFu, FLASH_SECTOR_BYTES);
    return true;
  }

  bool write(size_t offset, const uint8_t* src, size_t len) override {
    if (!ready_ || src == nullptr || offset + len > mem_.size()) return false;
    ++writeCount_;
    if (abortWriteAfterBytes_ >= 0) {
      const size_t partial = static_cast<size_t>(abortWriteAfterBytes_) < len
                                 ? static_cast<size_t>(abortWriteAfterBytes_)
                                 : len;
      for (size_t i = 0u; i < partial; ++i) {
        mem_[offset + i] &= src[i];
      }
      abortWriteAfterBytes_ = -1;
      return false;
    }
    for (size_t i = 0u; i < len; ++i) {
      mem_[offset + i] &= src[i];
    }
    return true;
  }

  void corruptByte(size_t offset) {
    if (offset < mem_.size()) mem_[offset] ^= 0x55u;
  }

  void setAbortWriteAfterBytes(int bytes) { abortWriteAfterBytes_ = bytes; }
  void setFailErase(bool fail) { failErase_ = fail; }
  void setReady(bool r) { ready_ = r; }
  uint32_t eraseCount() const { return eraseCount_; }
  uint32_t writeCount() const { return writeCount_; }

 private:
  size_t sectors_;
  std::vector<uint8_t> mem_;
  bool ready_ = true;
  bool failErase_ = false;
  int abortWriteAfterBytes_ = -1;
  uint32_t eraseCount_ = 0u;
  uint32_t writeCount_ = 0u;
};

void makeAnimId(uint8_t seed, uint8_t out[LIB_ID_BYTES]) {
  for (uint8_t i = 0u; i < LIB_ID_BYTES; ++i) {
    out[i] = static_cast<uint8_t>(seed + i + 1u);
  }
}

void testPersistentFlashStoreLifecycleAndCrashRecovery() {
  // Too few sectors -> unavailable
  {
    SimulatedFlashBackend tinyFlash(2u);
    CustomAnimationStore store;
    CHECK(!store.init(&tinyFlash));
    CHECK(!store.isReady());
  }

  // Small 10-sector flash -> 2 ctrl + 4 A/B slots (derived from partition capacity)
  SimulatedFlashBackend flash(10u);
  CustomAnimationStore store;
  CHECK(store.init(&flash));
  CHECK(store.isReady());
  CHECK(store.totalSlots() == 4u);
  CHECK(store.usedSlots() == 0u);

  const std::vector<uint8_t> pkgA1 = makeEnergySpinUp(220u, 100u, 12u, 12u);
  const std::vector<uint8_t> pkgA2 = makeEnergySpinUp(180u, 150u, 14u, 14u);
  const std::vector<uint8_t> pkgB = makeMultiKeyframePackage(6u, 2u);
  const std::vector<uint8_t> pkgC = makeMultiKeyframePackage(8u, 1u);
  const std::vector<uint8_t> pkgD = makeMultiKeyframePackage(10u, 0u);
  const std::vector<uint8_t> pkgE = makeMultiKeyframePackage(12u, 0u);

  uint8_t idA[LIB_ID_BYTES]{}, idB[LIB_ID_BYTES]{}, idC[LIB_ID_BYTES]{},
      idD[LIB_ID_BYTES]{}, idE[LIB_ID_BYTES]{};
  makeAnimId(10u, idA);
  makeAnimId(30u, idB);
  makeAnimId(50u, idC);
  makeAnimId(70u, idD);
  makeAnimId(90u, idE);

  SaveOutcome saveOut{};
  const uint8_t nameA[] = "SpinUp Alpha";
  CHECK(store.saveAnimation(
            idA, nameA, 12u, pkgA1.data(), static_cast<uint16_t>(pkgA1.size()),
            0xFFu, true, 1000u, saveOut) == StoreResult::Ok);
  CHECK(saveOut.slotIndex == 0u);
  CHECK(saveOut.readbackVerified);
  CHECK(!saveOut.skippedIdentical);
  CHECK(store.usedSlots() == 1u);

  // Write-frequency protection: identical save skips flash erase & write!
  const uint32_t erasesBefore = flash.eraseCount();
  const uint32_t writesBefore = flash.writeCount();
  CHECK(store.saveAnimation(
            idA, nameA, 12u, pkgA1.data(), static_cast<uint16_t>(pkgA1.size()),
            0xFFu, true, 1001u, saveOut) == StoreResult::Ok);
  CHECK(saveOut.skippedIdentical);
  CHECK(flash.eraseCount() == erasesBefore);
  CHECK(flash.writeCount() == writesBefore);

  // Interrupted A/B write: simulate power cut mid-write during update of idA to pkgA2.
  flash.setAbortWriteAfterBytes(80);
  CHECK(store.saveAnimation(
            idA, nameA, 12u, pkgA2.data(), static_cast<uint16_t>(pkgA2.size()),
            0xFFu, true, 1002u, saveOut) == StoreResult::StorageError);

  // Reboot store from flash -> previous valid pkgA1 MUST survive intact!
  CustomAnimationStore rebooted1;
  CHECK(rebooted1.init(&flash));
  CHECK(rebooted1.usedSlots() == 1u);
  std::vector<uint8_t> readBack(MAX_PACKAGE_BYTES, 0u);
  uint16_t readLen = 0u;
  CHECK(rebooted1.readPackage(0u, readBack.data(), readBack.size(), readLen) == StoreResult::Ok);
  CHECK(readLen == pkgA1.size());
  CHECK(memcmp(readBack.data(), pkgA1.data(), pkgA1.size()) == 0);

  // Clean update of idA to pkgA2 succeeds on inactive half, then survives reboot.
  CHECK(rebooted1.saveAnimation(
            idA, nameA, 12u, pkgA2.data(), static_cast<uint16_t>(pkgA2.size()),
            0xFFu, true, 1003u, saveOut) == StoreResult::Ok);
  CHECK(saveOut.slotIndex == 0u);

  // Duplicate ID rejection if explicit slotHint != existing slot
  CHECK(rebooted1.saveAnimation(
            idA, nameA, 12u, pkgA2.data(), static_cast<uint16_t>(pkgA2.size()),
            1u, true, 1003u, saveOut) == StoreResult::DuplicateId);

  // Invalid package rejection
  auto badPkg = pkgB;
  badPkg.back() ^= 0xFFu;
  CHECK(rebooted1.saveAnimation(
            idB, reinterpret_cast<const uint8_t*>("Bad"), 3u,
            badPkg.data(), static_cast<uint16_t>(badPkg.size()),
            0xFFu, false, 1004u, saveOut) == StoreResult::ChecksumMismatch);

  // Fill remaining 3 slots -> verify StorageFull on 5th distinct ID
  CHECK(rebooted1.saveAnimation(
            idB, reinterpret_cast<const uint8_t*>("Beta"), 4u,
            pkgB.data(), static_cast<uint16_t>(pkgB.size()),
            0xFFu, false, 1005u, saveOut) == StoreResult::Ok);
  CHECK(rebooted1.saveAnimation(
            idC, reinterpret_cast<const uint8_t*>("Gamma"), 5u,
            pkgC.data(), static_cast<uint16_t>(pkgC.size()),
            0xFFu, false, 1006u, saveOut) == StoreResult::Ok);
  CHECK(rebooted1.saveAnimation(
            idD, reinterpret_cast<const uint8_t*>("Delta"), 5u,
            pkgD.data(), static_cast<uint16_t>(pkgD.size()),
            0xFFu, false, 1007u, saveOut) == StoreResult::Ok);
  CHECK(rebooted1.usedSlots() == 4u);
  CHECK(rebooted1.saveAnimation(
            idE, reinterpret_cast<const uint8_t*>("Epsilon"), 7u,
            pkgE.data(), static_cast<uint16_t>(pkgE.size()),
            0xFFu, false, 1008u, saveOut) == StoreResult::StorageFull);

  // Rename slot 1 ("Beta" -> "Beta Prime")
  CHECK(rebooted1.renameSlot(1u, reinterpret_cast<const uint8_t*>("Beta Prime"), 10u, 1009u) == StoreResult::Ok);
  CHECK(rebooted1.slot(1u)->nameLen == 10u);
  CHECK(memcmp(rebooted1.slot(1u)->name, "Beta Prime", 10u) == 0);

  // Select slot 0 for loop + boot restore, verify after reboot
  CHECK(rebooted1.setSelected(0u, LIB_PLAYBACK_FLAG_LOOP | LIB_PLAYBACK_FLAG_BOOT_RESTORE) == StoreResult::Ok);

  // Corrupt slot 2's active half on flash -> verify isolation without losing slots 0, 1, 3!
  const uint8_t corruptHalf = rebooted1.slot(2u)->activeHalf;
  const size_t corruptSectorOffset = (2u + 2u * 2u + corruptHalf) * FLASH_SECTOR_BYTES;
  flash.corruptByte(corruptSectorOffset + LIB_RECORD_HEADER_BYTES + 10u);

  CustomAnimationStore rebooted2;
  CHECK(rebooted2.init(&flash));
  CHECK(rebooted2.usedSlots() == 3u);
  CHECK(rebooted2.corruptSlots() == 1u);
  CHECK((rebooted2.corruptMask() & (1u << 2u)) != 0u);
  CHECK(rebooted2.selectedSlot() == 0u);
  CHECK(rebooted2.autoPlayOnBoot());
  CHECK(rebooted2.selectedLoop());

  VerifyOutcome vOut{};
  CHECK(rebooted2.verifySlot(0u, vOut) == StoreResult::Ok);
  CHECK(vOut.occupied && vOut.recordCrcOk && vOut.tsanParseOk);

  // Load selected slot into CustomAnimationEngine after reboot and verify loop playback!
  CHECK(rebooted2.readPackage(0u, readBack.data(), readBack.size(), readLen) == StoreResult::Ok);
  CustomAnimationEngine engine;
  CHECK(engine.commitAndActivate(readBack.data(), readLen, 0u, false, rebooted2.selectedLoop()) == Result::Ok);
  CHECK(engine.loop());
  // pkgA2 is 150% speed, 6000ms total -> 1 cycle = 4000ms wall time. At 4100ms, timeline wraps cleanly!
  engine.tick(4100u, false);
  CHECK(engine.state() == PlaybackState::Running);
  CHECK(engine.timelineMs(4100u) == 150u);

  // Crash-safe tombstone delete of slot 1
  bool deleted = false;
  uint32_t prevCrc = 0u;
  CHECK(rebooted2.deleteSlot(1u, deleted, prevCrc) == StoreResult::Ok);
  CHECK(deleted);
  CHECK(rebooted2.usedSlots() == 2u);

  CustomAnimationStore rebooted3;
  CHECK(rebooted3.init(&flash));
  CHECK(!rebooted3.slot(1u)->occupied);
  CHECK(rebooted3.usedSlots() == 2u);
}

// Distinctive-package builder used by the library lifecycle test: every
// keyframe paints one exact signature color, so selecting A vs B produces
// visibly different (and exactly assertable) rendered frames.
std::vector<uint8_t> makeDistinctPackage(
    uint8_t presetCode,
    uint8_t idleR, uint8_t idleG, uint8_t idleB,
    uint8_t sigR, uint8_t sigG, uint8_t sigB
) {
  const size_t bodySize = HEADER_BYTES + 3u * KEYFRAME_ENTRY_BYTES;
  std::vector<uint8_t> out(bodySize + TRAILER_CRC_BYTES, 0u);
  memcpy(out.data(), "TSAN", 4u);
  out[4] = SCHEMA_VERSION;
  out[5] = presetCode;
  out[6] = FLAG_SYMMETRICAL | FLAG_RAM_ONLY;
  out[7] = 255u;  // package brightness: full scale, no encodeScaledPixel rescale
  out[8] = 100u;  // speed 100%: timeline == wall clock
  out[9] = 12u;
  out[10] = 12u;
  TwinSignalAnimation::writeU16(out.data() + 11u, 300u);
  out[13] = idleR; out[14] = idleG; out[15] = idleB;
  out[16] = idleR; out[17] = idleG; out[18] = idleB;
  out[19] = 0u;   // no volleys
  out[20] = 3u;   // 3 contiguous SOLID_IDLE keyframes of 100 ms each
  size_t off = HEADER_BYTES;
  for (uint8_t i = 0u; i < 3u; ++i) {
    TwinSignalAnimation::writeU16(out.data() + off, static_cast<uint16_t>(i * 100u));
    TwinSignalAnimation::writeU16(out.data() + off + 2u, static_cast<uint16_t>((i + 1u) * 100u));
    out[off + 4u] = i;
    out[off + 5u] = EFFECT_SOLID_IDLE;
    out[off + 6u] = sigR; out[off + 7u] = sigG; out[off + 8u] = sigB;
    out[off + 9u] = sigR; out[off + 10u] = sigG; out[off + 11u] = sigB;
    out[off + 12u] = 255u; out[off + 13u] = 255u;
    off += KEYFRAME_ENTRY_BYTES;
  }
  refreshCrc(out);
  return out;
}

void testLibrarySixteenSlotDistinctiveABSelectRebootLifecycle() {
  // Full product shape: 2 control sectors + 2 sectors per slot x 16 slots.
  SimulatedFlashBackend flash(2u + 2u * static_cast<size_t>(MAX_LIB_SLOTS));
  CustomAnimationStore store;
  CHECK(store.init(&flash));
  CHECK(store.totalSlots() == MAX_LIB_SLOTS);
  CHECK(store.usedSlots() == 0u);

  const std::vector<uint8_t> pkgA =
      makeDistinctPackage(PRESET_CENTER_EXPAND, 0u, 40u, 0u, 0u, 200u, 0u);
  const std::vector<uint8_t> pkgB =
      makeDistinctPackage(PRESET_PULSE_WAVE, 40u, 0u, 0u, 0u, 0u, 200u);
  uint8_t idA[LIB_ID_BYTES];
  uint8_t idB[LIB_ID_BYTES];
  makeAnimId(0x10, idA);
  makeAnimId(0x20, idB);
  const uint8_t* nameA = reinterpret_cast<const uint8_t*>("Alpha Green");
  const uint8_t* nameB = reinterpret_cast<const uint8_t*>("Beta Blue");
  const uint8_t nameALen = 11u;
  const uint8_t nameBLen = 9u;

  Package parsedA{};
  CHECK(parsePackage(pkgA.data(), pkgA.size(), parsedA) == Result::Ok);
  bool deleted = false;
  uint32_t prevCrc = 0u;

  // 1. Save A: verified readback, CRC and ID must echo the request.
  SaveOutcome out{};
  CHECK(store.saveAnimation(
            idA, nameA, nameALen, pkgA.data(), static_cast<uint16_t>(pkgA.size()),
            0xFFu, true, 100u, out) == StoreResult::Ok);
  const uint8_t slotA = out.slotIndex;
  CHECK(slotA < MAX_LIB_SLOTS);
  CHECK(out.readbackVerified);
  CHECK(out.skippedIdentical == false);
  CHECK(out.pkgLength == pkgA.size());
  CHECK(out.pkgCrc32 == parsedA.crc32);
  CHECK(memcmp(store.slot(slotA)->animId, idA, LIB_ID_BYTES) == 0);

  // 2. Fill all 16 slots; a 17th distinct save must report StorageFull.
  for (uint8_t i = 0u; i + 2u < MAX_LIB_SLOTS + 2u && i < MAX_LIB_SLOTS - 1u; ++i) {
    uint8_t fillerId[LIB_ID_BYTES];
    makeAnimId(static_cast<uint8_t>(0x40 + i), fillerId);
    std::vector<uint8_t> filler = makeDistinctPackage(
        PRESET_ENERGY_SPIN_UP, 30u, 30u, 0u, 60u, 60u, 60u);
    CHECK(store.saveAnimation(
              fillerId, reinterpret_cast<const uint8_t*>("Filler"), 6u,
              filler.data(), static_cast<uint16_t>(filler.size()),
              0xFFu, false, 110u, out) == StoreResult::Ok);
  }
  CHECK(store.usedSlots() == MAX_LIB_SLOTS);
  uint8_t idX[LIB_ID_BYTES];
  makeAnimId(0xAA, idX);
  CHECK(store.saveAnimation(
            idX, reinterpret_cast<const uint8_t*>("Extra"), 5u,
            pkgB.data(), static_cast<uint16_t>(pkgB.size()),
            0xFFu, false, 120u, out) == StoreResult::StorageFull);

  // Re-saving an existing ID while full upserts its own slot instead of failing.
  CHECK(store.saveAnimation(
            idA, nameA, nameALen, pkgA.data(), static_cast<uint16_t>(pkgA.size()),
            0xFFu, true, 130u, out) == StoreResult::Ok);
  CHECK(out.slotIndex == slotA);
  CHECK(out.skippedIdentical);

  // 3. Select A (loop + boot restore), then reboot: selection, flags and the
  //    exact uploaded bytes must survive.
  CHECK(store.setSelected(slotA, LIB_PLAYBACK_FLAG_LOOP | LIB_PLAYBACK_FLAG_BOOT_RESTORE) ==
        StoreResult::Ok);
  CustomAnimationStore boot1;
  CHECK(boot1.init(&flash));
  CHECK(boot1.usedSlots() == MAX_LIB_SLOTS);
  CHECK(boot1.selectedSlot() == slotA);
  CHECK(boot1.autoPlayOnBoot());
  CHECK(boot1.selectedLoop());

  std::vector<uint8_t> back(MAX_PACKAGE_BYTES, 0u);
  uint16_t backLen = 0u;
  CHECK(boot1.readPackage(slotA, back.data(), back.size(), backLen) == StoreResult::Ok);
  CHECK(backLen == pkgA.size());
  CHECK(memcmp(back.data(), pkgA.data(), pkgA.size()) == 0);

  // 4. The playback engine must activate the recovered record and render A's
  //    exact signature color at t=50 ms (not the default, not B).
  CustomAnimationEngine engine;
  CHECK(engine.commitAndActivate(back.data(), backLen, 0u, false, boot1.selectedLoop()) ==
        Result::Ok);
  CHECK(engine.crc32() == parsedA.crc32);
  engine.tick(50u, false);
  Adafruit_NeoPixel left(12u, 4, NEO_GRB + NEO_KHZ800);
  Adafruit_NeoPixel right(12u, 5, NEO_GRB + NEO_KHZ800);
  CHECK(engine.render(50u, left, right, 255u));
  for (uint16_t i = 0u; i < 12u; ++i) {
    CHECK(left.getPixelColor(i) == Adafruit_NeoPixel::Color(0u, 200u, 0u));
    CHECK(right.getPixelColor(i) == Adafruit_NeoPixel::Color(0u, 200u, 0u));
  }

  // 5. Free one filler slot, then save B (distinct ID, visibly different
  //    frames) after the reboot; the store stays at 16/16 used.
  const uint8_t freedSlot = static_cast<uint8_t>((slotA + 1u) % MAX_LIB_SLOTS);
  CHECK(freedSlot != slotA);
  CHECK(boot1.deleteSlot(freedSlot, deleted, prevCrc) == StoreResult::Ok);
  CHECK(deleted);
  CHECK(boot1.usedSlots() == MAX_LIB_SLOTS - 1u);
  CHECK(boot1.saveAnimation(
            idB, nameB, nameBLen, pkgB.data(), static_cast<uint16_t>(pkgB.size()),
            0xFFu, true, 200u, out) == StoreResult::Ok);
  const uint8_t slotB = out.slotIndex;
  CHECK(slotB != slotA);
  CHECK(out.readbackVerified);
  CHECK(boot1.usedSlots() == MAX_LIB_SLOTS);

  // 6. Select B: engine must switch to B's exact frames; selection tracks B.
  Package parsedB{};
  CHECK(parsePackage(pkgB.data(), pkgB.size(), parsedB) == Result::Ok);
  CHECK(boot1.setSelected(slotB, LIB_PLAYBACK_FLAG_LOOP) == StoreResult::Ok);
  CHECK(boot1.readPackage(slotB, back.data(), back.size(), backLen) == StoreResult::Ok);
  CHECK(backLen == pkgB.size());
  CHECK(memcmp(back.data(), pkgB.data(), pkgB.size()) == 0);
  CHECK(engine.commitAndActivate(back.data(), backLen, 0u, false, true) == Result::Ok);
  CHECK(engine.crc32() == parsedB.crc32);
  engine.tick(50u, false);
  CHECK(engine.render(50u, left, right, 255u));
  for (uint16_t i = 0u; i < 12u; ++i) {
    CHECK(left.getPixelColor(i) == Adafruit_NeoPixel::Color(0u, 0u, 200u));
    CHECK(right.getPixelColor(i) == Adafruit_NeoPixel::Color(0u, 0u, 200u));
  }

  // 7. Switch back to A: A must render again (A -> B -> A round trip).
  CHECK(boot1.setSelected(slotA, LIB_PLAYBACK_FLAG_LOOP) == StoreResult::Ok);
  CHECK(boot1.readPackage(slotA, back.data(), back.size(), backLen) == StoreResult::Ok);
  CHECK(engine.commitAndActivate(back.data(), backLen, 0u, false, true) == Result::Ok);
  CHECK(engine.crc32() == parsedA.crc32);
  engine.tick(50u, false);
  CHECK(engine.render(50u, left, right, 255u));
  for (uint16_t i = 0u; i < 12u; ++i) {
    CHECK(left.getPixelColor(i) == Adafruit_NeoPixel::Color(0u, 200u, 0u));
  }

  // 8. Boot-flag semantics: the last activation carried no BOOT_RESTORE flag,
  //    so a reboot must retain the selection but NOT auto-play it.
  CustomAnimationStore boot2;
  CHECK(boot2.init(&flash));
  CHECK(boot2.selectedSlot() == slotA);
  CHECK(boot2.selectedLoop());
  CHECK(!boot2.autoPlayOnBoot());

  // 9. Deleting the selected slot clears the selection (no dangling reference).
  CHECK(boot2.deleteSlot(slotA, deleted, prevCrc) == StoreResult::Ok);
  CHECK(deleted);
  CHECK(boot2.selectedSlot() == 0xFFu);
  // A brand-new ID reuses the freed slot (lowest-first free-slot search).
  CHECK(boot2.saveAnimation(
            idX, reinterpret_cast<const uint8_t*>("Extra"), 5u,
            pkgB.data(), static_cast<uint16_t>(pkgB.size()),
            0xFFu, true, 300u, out) == StoreResult::Ok);
  CHECK(out.slotIndex == slotA);
}

// Shared golden TSAN vector: the exact 67 bytes also asserted by the Android suite
// (TwinSignalControllerLibraryProtocolTest#goldenTsanPackageParsesWithMatchingCrcAndFields).
// Both sides must agree byte-for-byte on serialization, layout and CRC32.
void testSharedGoldenTsanVector() {
  static const char* kGoldenHex =
      "5453414E010303FF640C0C2C010028000028000003"
      "00006400000000C80000C800FFFF"
      "6400C800010000C80000C800FFFF"
      "C8002C01020000C80000C800FFFF"
      "B3403C33";
  auto nibble = [](char c) -> uint8_t {
    if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
    if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
    if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
    return 0u;
  };
  std::vector<uint8_t> golden;
  for (size_t i = 0u; kGoldenHex[i] != '\0' && kGoldenHex[i + 1u] != '\0'; i += 2u) {
    golden.push_back(
        static_cast<uint8_t>((nibble(kGoldenHex[i]) << 4) | nibble(kGoldenHex[i + 1u])));
  }
  CHECK(golden.size() == 67u);

  // The distinctive-package builder must reproduce the exact golden bytes:
  // CENTER_EXPAND preset, idle/cooldown color (0,40,0), signature color (0,200,0).
  const std::vector<uint8_t> built =
      makeDistinctPackage(PRESET_CENTER_EXPAND, 0u, 40u, 0u, 0u, 200u, 0u);
  CHECK(built.size() == golden.size());
  CHECK(std::memcmp(built.data(), golden.data(), golden.size()) == 0);

  Package parsed{};
  CHECK(parsePackage(golden.data(), golden.size(), parsed) == Result::Ok);
  CHECK(parsed.presetCode == PRESET_CENTER_EXPAND);
  CHECK(parsed.brightness == 255u);
  CHECK(parsed.speedPct == 100u);
  CHECK(parsed.leftPixelCount == 12u);
  CHECK(parsed.rightPixelCount == 12u);
  CHECK(!parsed.leftReverseSweep);
  CHECK(!parsed.rightReverseSweep);
  CHECK(parsed.totalDurationMs == 300u);
  CHECK(parsed.volleyCount == 0u);
  CHECK(parsed.keyframeCount == 3u);
  CHECK(parsed.crc32 == 0x333C40B3u);
  CHECK(parsed.idleColor.r == 0u && parsed.idleColor.g == 40u && parsed.idleColor.b == 0u);
  CHECK(parsed.cooldownTarget.r == 0u && parsed.cooldownTarget.g == 40u &&
        parsed.cooldownTarget.b == 0u);
  CHECK(parsed.keyframes[0].startMs == 0u && parsed.keyframes[0].endMs == 100u);
  CHECK(parsed.keyframes[1].startMs == 100u && parsed.keyframes[1].endMs == 200u);
  CHECK(parsed.keyframes[2].startMs == 200u && parsed.keyframes[2].endMs == 300u);
  for (uint8_t i = 0u; i < 3u; ++i) {
    CHECK(parsed.keyframes[i].phaseIndex == i);
    CHECK(parsed.keyframes[i].effectMode == EFFECT_SOLID_IDLE);
    CHECK(parsed.keyframes[i].startColor.r == 0u);
    CHECK(parsed.keyframes[i].startColor.g == 200u);
    CHECK(parsed.keyframes[i].startColor.b == 0u);
    CHECK(parsed.keyframes[i].endColor.r == 0u);
    CHECK(parsed.keyframes[i].endColor.g == 200u);
    CHECK(parsed.keyframes[i].endColor.b == 0u);
    CHECK(parsed.keyframes[i].intensityStart == 255u);
    CHECK(parsed.keyframes[i].intensityEnd == 255u);
  }

  // One flipped body byte must be rejected by CRC verification.
  auto corrupted = golden;
  corrupted[30u] = static_cast<uint8_t>(corrupted[30u] ^ 0x01u);
  CHECK(parsePackage(corrupted.data(), corrupted.size(), parsed) == Result::ChecksumMismatch);
}

} // namespace

int main() {
  testPackageValidationAndLimits();
  testUploadProtocolAtomicCommitCancelAndRecovery();
  testEnergySpinUpRenderingParity();
  testAsymmetricalStripsReverseSweepAndSpeed();
  testV36ProtocolAndAuthPolicy();
  testPersistentFlashStoreLifecycleAndCrashRecovery();
  testLibrarySixteenSlotDistinctiveABSelectRebootLifecycle();
  testSharedGoldenTsanVector();
  if (failures != 0) {
    std::printf("Custom animation suite: %d/%d checks failed\n", failures, checks);
    return 1;
  }
  std::printf("Custom animation suite: %d checks passed\n", checks);
  return 0;
}
