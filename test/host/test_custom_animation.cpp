// v3.6 custom TSAN animation package parser, upload transfer, Energy Spin-Up renderer, and auth tests.
// SPDX-License-Identifier: Apache-2.0

#include "Arduino.h"
#include "Adafruit_NeoPixel.h"
#include "../../src/twinsignal_custom_animation.h"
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
  CHECK(TWINSIGNAL_BLE_PROTOCOL_MINOR == 6u);
  CHECK(TS_FEATURE_CUSTOM_ANIMATION == 0x00010000u);
  CHECK((TS_FEATURE_MASK_V3_5 & TS_FEATURE_CUSTOM_ANIMATION) == 0u);
  CHECK(TS_FEATURE_MASK_V3_6 == 0x0001FFFFu);

  for (uint8_t op = TS_OP_CUSTOM_ANIM_BEGIN; op <= TS_OP_CUSTOM_ANIM_CANCEL; ++op) {
    CHECK(twinsignalOpRequiresOwnerSession(op));
    CHECK(!twinsignalOpAllowedWithoutAuthInNormalMode(op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, false, false, op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, true, false, op));
    CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, true, true, op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, false, false, op));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, false, op));
    CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, true, op));
  }
}

} // namespace

int main() {
  testPackageValidationAndLimits();
  testUploadProtocolAtomicCommitCancelAndRecovery();
  testEnergySpinUpRenderingParity();
  testAsymmetricalStripsReverseSweepAndSpeed();
  testV36ProtocolAndAuthPolicy();
  if (failures != 0) {
    std::printf("Custom animation suite: %d/%d checks failed\n", failures, checks);
    return 1;
  }
  std::printf("Custom animation suite: %d checks passed\n", checks);
  return 0;
}
