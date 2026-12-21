// Autonomous animation decoder, playback, transfer, and access-policy tests.
// SPDX-License-Identifier: Apache-2.0

#include "../../src/twinsignal_animation.h"
#include "../../src/twinsignal_ble_protocol.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace TwinSignalAnimation;

namespace {

int failures = 0;
int checks = 0;

#define CHECK(condition) do { \
  ++checks; \
  if (!(condition)) { \
    ++failures; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
  } \
} while (0)

using EncodedInstruction = std::array<uint8_t, INSTRUCTION_BYTES>;

EncodedInstruction instruction(uint8_t opcode, uint8_t channels = 0u,
                               uint8_t red = 0u, uint8_t green = 0u, uint8_t blue = 0u,
                               uint8_t value = 0u, uint16_t duration = 0u,
                               uint16_t argument = 0u) {
  EncodedInstruction out{};
  out[0] = opcode;
  out[1] = channels;
  out[2] = red;
  out[3] = green;
  out[4] = blue;
  out[5] = value;
  writeU16(out.data() + 6u, duration);
  writeU16(out.data() + 8u, argument);
  return out;
}

std::vector<uint8_t> package(uint32_t sequenceId, uint8_t mode,
                             uint8_t channels, const std::vector<EncodedInstruction>& instructions) {
  const size_t length = HEADER_BYTES + instructions.size() * INSTRUCTION_BYTES + 4u;
  std::vector<uint8_t> bytes(length, 0u);
  memcpy(bytes.data(), "TSAN", 4u);
  bytes[4] = PACKAGE_VERSION;
  bytes[5] = HEADER_BYTES;
  writeU16(bytes.data() + 6u, static_cast<uint16_t>(length));
  writeU32(bytes.data() + 8u, sequenceId);
  bytes[12] = static_cast<uint8_t>(instructions.size());
  bytes[13] = mode;
  writeU16(bytes.data() + 14u, 0u);
  bytes[16] = channels;
  bytes[17] = 255u;
  for (size_t i = 0; i < instructions.size(); ++i) {
    memcpy(bytes.data() + HEADER_BYTES + i * INSTRUCTION_BYTES,
           instructions[i].data(), INSTRUCTION_BYTES);
  }
  writeU32(bytes.data() + length - 4u, crc32(bytes.data(), length - 4u));
  return bytes;
}

std::vector<uint8_t> basicPackage(uint32_t id, uint8_t mode, uint16_t holdMs) {
  return package(id, mode, CHANNEL_LEFT, {
      instruction(OP_SET_COLOR, CHANNEL_LEFT, 255u, 0u, 0u),
      instruction(OP_HOLD, CHANNEL_LEFT, 0u, 0u, 0u, 0u, holdMs),
      instruction(OP_END)
  });
}

void refreshCrc(std::vector<uint8_t>& bytes) {
  writeU32(bytes.data() + bytes.size() - 4u, crc32(bytes.data(), bytes.size() - 4u));
}

void testPackageValidationAndAtomicReplace() {
  SequenceEngine engine;
  const std::vector<uint8_t> valid = basicPackage(12u, MODE_ONCE, 20u);
  CHECK(engine.replace(valid.data(), valid.size()) == Result::Ok);
  CHECK(engine.sequenceId() == 12u);

  std::vector<uint8_t> invalid = valid;
  invalid[4] = 2u;
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::UnsupportedVersion);
  CHECK(engine.sequenceId() == 12u);

  invalid = valid;
  invalid.back() ^= 0x80u;
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::ChecksumMismatch);
  CHECK(engine.sequenceId() == 12u);

  invalid = valid;
  invalid[HEADER_BYTES] = 0xFEu;
  refreshCrc(invalid);
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::InvalidPackage);
  CHECK(engine.sequenceId() == 12u);

  invalid = valid;
  writeU16(invalid.data() + 6u, static_cast<uint16_t>(invalid.size() - 1u));
  refreshCrc(invalid);
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::InvalidPackage);
  CHECK(engine.sequenceId() == 12u);

  invalid = basicPackage(13u, MODE_ONCE, 0u);
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::InvalidPackage);
  CHECK(engine.sequenceId() == 12u);

  invalid = valid;
  invalid[HEADER_BYTES + 1u] = CHANNEL_RIGHT;
  refreshCrc(invalid);
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::InvalidPackage);
  CHECK(engine.sequenceId() == 12u);

  invalid = valid;
  writeU16(invalid.data() + 14u, 0x8000u);
  refreshCrc(invalid);
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::UnsupportedCapability);
  CHECK(engine.sequenceId() == 12u);

  invalid = valid;
  invalid[HEADER_BYTES + 10u] = 1u;
  refreshCrc(invalid);
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::InvalidPackage);
  CHECK(engine.sequenceId() == 12u);

  std::vector<EncodedInstruction> overlong;
  for (uint8_t i = 0u; i < 11u; ++i) {
    overlong.push_back(instruction(OP_HOLD, CHANNEL_LEFT, 0u, 0u, 0u, 0u, 60000u));
  }
  overlong.push_back(instruction(OP_END));
  invalid = package(14u, MODE_ONCE, CHANNEL_LEFT, overlong);
  CHECK(engine.replace(invalid.data(), invalid.size()) == Result::InvalidPackage);
  CHECK(engine.sequenceId() == 12u);
}

void testOnceLoopStopReplaceAndRollover() {
  SequenceEngine engine;
  const std::vector<uint8_t> once = basicPackage(21u, MODE_ONCE, 20u);
  CHECK(engine.replace(once.data(), once.size()) == Result::Ok);
  CHECK(engine.start(21u, 100u) == Result::Ok);
  engine.tick(100u, false);
  Frame frame{};
  CHECK(engine.frame(frame, 110u));
  CHECK(frame.left.color == 0xFF0000u);
  CHECK(engine.state() == PlaybackState::Running);
  engine.tick(119u, false);
  CHECK(engine.state() == PlaybackState::Running);
  engine.tick(120u, false);
  CHECK(engine.state() == PlaybackState::Completed);

  const std::vector<uint8_t> looping = basicPackage(22u, MODE_LOOP, 10u);
  CHECK(engine.replace(looping.data(), looping.size()) == Result::Ok);
  CHECK(engine.start(22u, 1000u) == Result::Ok);
  engine.tick(1000u, false);
  engine.tick(1010u, false);
  CHECK(engine.state() == PlaybackState::Running);
  engine.stop(1015u);
  CHECK(engine.state() == PlaybackState::Stopped);
  CHECK(engine.elapsedMs(1100u) == 5u);

  const std::vector<uint8_t> replacement = basicPackage(23u, MODE_ONCE, 20u);
  CHECK(engine.start(22u, 2000u) == Result::Ok);
  CHECK(engine.replace(replacement.data(), replacement.size()) == Result::Ok);
  CHECK(engine.state() == PlaybackState::Stopped);
  CHECK(engine.sequenceId() == 23u);

  CHECK(engine.start(23u, 0xFFFFFFF5u) == Result::Ok);
  engine.tick(0xFFFFFFF5u, false);
  engine.tick(0xFFFFFFFAu, false);
  CHECK(engine.state() == PlaybackState::Running);
  engine.tick(0u, false);
  CHECK(engine.state() == PlaybackState::Running);
  engine.tick(9u, false);
  CHECK(engine.state() == PlaybackState::Completed);
}

void testRepeatAndSafetyPause() {
  SequenceEngine engine;
  const std::vector<uint8_t> repeated = package(30u, MODE_ONCE, CHANNEL_LEFT, {
      instruction(OP_SET_COLOR, CHANNEL_LEFT, 0u, 255u, 0u),
      instruction(OP_HOLD, CHANNEL_LEFT, 0u, 0u, 0u, 0u, 5u),
      instruction(OP_REPEAT, 0u, 0u, 0u, 0u, 0u, 0u, 2u),
      instruction(OP_END)
  });
  CHECK(engine.replace(repeated.data(), repeated.size()) == Result::Ok);
  CHECK(engine.start(30u, 100u) == Result::Ok);
  engine.tick(100u, false);
  engine.tick(105u, false);
  engine.tick(110u, false);
  engine.tick(115u, false);
  CHECK(engine.state() == PlaybackState::Completed);

  const std::vector<uint8_t> pausable = basicPackage(31u, MODE_ONCE, 20u);
  CHECK(engine.replace(pausable.data(), pausable.size()) == Result::Ok);
  CHECK(engine.start(31u, 1000u) == Result::Ok);
  engine.tick(1000u, false);
  engine.tick(1005u, true);
  engine.tick(5000u, true);
  CHECK(engine.elapsedMs(5000u) == 5u);
  engine.tick(5000u, false);
  CHECK(engine.elapsedMs(5000u) == 5u);
  engine.tick(5014u, false);
  CHECK(engine.state() == PlaybackState::Running);
  engine.tick(5015u, false);
  CHECK(engine.state() == PlaybackState::Completed);
}

void testInstructionTimingDriftAndLoopCatchup() {
  SequenceEngine engine;
  const std::vector<uint8_t> sequence = package(32u, MODE_ONCE, CHANNEL_LEFT, {
      instruction(OP_HOLD, CHANNEL_LEFT, 0u, 0u, 0u, 0u, 10u),
      instruction(OP_HOLD, CHANNEL_LEFT, 0u, 0u, 0u, 0u, 10u),
      instruction(OP_END)
  });
  CHECK(engine.replace(sequence.data(), sequence.size()) == Result::Ok);
  CHECK(engine.start(32u, 0u) == Result::Ok);
  engine.tick(0u, false);
  engine.tick(12u, false);
  CHECK(engine.instructionIndex() == 1u);
  engine.tick(20u, false);
  CHECK(engine.state() == PlaybackState::Completed);

  const std::vector<uint8_t> looping = basicPackage(33u, MODE_LOOP, 10u);
  CHECK(engine.replace(looping.data(), looping.size()) == Result::Ok);
  CHECK(engine.start(33u, 100u) == Result::Ok);
  engine.tick(100u, false);
  engine.tick(100000u, false);
  CHECK(engine.state() == PlaybackState::Running);
  CHECK(engine.elapsedMs(100000u) == 0u);

  const std::vector<uint8_t> loopSweep = package(34u, MODE_LOOP, CHANNEL_LEFT, {
      instruction(OP_SWEEP, CHANNEL_LEFT, 255u, 0u, 0u, 0u, 10u),
      instruction(OP_END)
  });
  CHECK(engine.replace(loopSweep.data(), loopSweep.size()) == Result::Ok);
  CHECK(engine.start(34u, 200u) == Result::Ok);
  engine.tick(200u, false);
  engine.tick(210u, false);
  engine.tick(211u, false);
  Frame frame{};
  CHECK(engine.frame(frame, 211u));
  CHECK(frame.left.progress16 == 6553u);   // 1 ms of 10 ms in the 16-bit progress domain
}

void testSafetyPauseAcrossRollover() {
  SequenceEngine engine;
  const std::vector<uint8_t> once = basicPackage(36u, MODE_ONCE, 20u);
  CHECK(engine.replace(once.data(), once.size()) == Result::Ok);
  CHECK(engine.start(36u, 0xFFFFFFF8u) == Result::Ok);
  engine.tick(0xFFFFFFF8u, false);
  engine.tick(0xFFFFFFFCu, true);
  engine.tick(0x00000010u, false);
  CHECK(engine.elapsedMs(0x00000010u) == 4u);
  engine.tick(0x0000001Fu, false);
  CHECK(engine.state() == PlaybackState::Running);
  engine.tick(0x00000020u, false);
  CHECK(engine.state() == PlaybackState::Completed);
}

void testPulseOutputPersistsThroughFollowingInstructions() {
  SequenceEngine engine;
  const std::vector<uint8_t> sequence = package(37u, MODE_ONCE, CHANNEL_LEFT, {
      instruction(OP_PULSE, CHANNEL_LEFT, 255u, 32u, 0u, 40u, 10u, 1u),
      instruction(OP_SET_BRIGHTNESS, CHANNEL_LEFT, 0u, 0u, 0u, 128u),
      instruction(OP_HOLD, CHANNEL_LEFT, 0u, 0u, 0u, 0u, 5u),
      instruction(OP_END)
  });
  CHECK(engine.replace(sequence.data(), sequence.size()) == Result::Ok);
  CHECK(engine.start(37u, 0u) == Result::Ok);
  engine.tick(0u, false);
  engine.tick(10u, false);
  Frame frame{};
  CHECK(engine.frame(frame, 10u));
  CHECK(frame.left.pulseLevel == 40u);
  CHECK(frame.left.brightness == 128u);
}

void testInstructionSetAndFrameProgress() {
  SequenceEngine engine;
  const std::vector<uint8_t> sequence = package(35u, MODE_ONCE, CHANNEL_BOTH, {
      instruction(OP_SET_COLOR, CHANNEL_BOTH, 255u, 96u, 0u),
      instruction(OP_SET_BRIGHTNESS, CHANNEL_BOTH, 0u, 0u, 0u, 128u),
      instruction(OP_CHANNEL, CHANNEL_LEFT, 0u, 0u, 0u, 0u),
      instruction(OP_CHANNEL, CHANNEL_LEFT, 0u, 0u, 0u, 1u),
      instruction(OP_SWEEP, CHANNEL_LEFT, 255u, 96u, 0u, 0u, 10u, 1u),
      instruction(OP_FILL, CHANNEL_RIGHT, 255u, 96u, 0u, 0u, 10u),
      instruction(OP_REVERSE, CHANNEL_LEFT, 255u, 96u, 0u, 0u, 10u),
      instruction(OP_PULSE, CHANNEL_BOTH, 10u, 20u, 30u, 40u, 20u, 2u),
      instruction(OP_FADE, CHANNEL_RIGHT, 20u, 40u, 60u, 0u, 20u),
      instruction(OP_HOLD, CHANNEL_BOTH, 0u, 0u, 0u, 0u, 5u),
      instruction(OP_WAIT, CHANNEL_BOTH, 0u, 0u, 0u, 0u, 5u),
      instruction(OP_RESET, CHANNEL_BOTH),
      instruction(OP_HOLD, CHANNEL_BOTH, 0u, 0u, 0u, 0u, 5u),
      instruction(OP_END)
  });
  CHECK(engine.replace(sequence.data(), sequence.size()) == Result::Ok);
  CHECK(engine.start(35u, 0u) == Result::Ok);
  engine.tick(0u, false);

  Frame frame{};
  CHECK(engine.frame(frame, 5u));
  CHECK(frame.left.brightness == 128u && frame.left.enabled);
  CHECK(frame.left.renderMode == static_cast<uint8_t>(RenderMode::Sweep));
  CHECK(frame.left.reverse && frame.left.progress16 == 32767u);  // 50 % of 65535

  engine.tick(10u, false);
  CHECK(engine.frame(frame, 10u));
  CHECK(frame.right.renderMode == static_cast<uint8_t>(RenderMode::Fill));
  engine.tick(20u, false);
  CHECK(engine.frame(frame, 20u));
  CHECK(frame.left.renderMode == static_cast<uint8_t>(RenderMode::ReverseFill));
  engine.tick(30u, false);
  CHECK(engine.frame(frame, 30u));
  CHECK(frame.left.renderMode == static_cast<uint8_t>(RenderMode::Pulse));
  CHECK(frame.left.pulseLevel == 40u);
  CHECK(engine.frame(frame, 35u));
  CHECK(frame.left.pulseLevel > 40u);
  engine.tick(50u, false);
  CHECK(engine.frame(frame, 60u));
  CHECK(frame.right.renderMode == static_cast<uint8_t>(RenderMode::Fade));
  CHECK(frame.right.progress16 == 32767u);  // 50 % of 65535
  engine.tick(70u, false);
  engine.tick(75u, false);
  engine.tick(80u, false);
  CHECK(engine.frame(frame, 80u));
  CHECK(frame.left.color == 0u && frame.right.color == 0u);
  engine.tick(85u, false);
  CHECK(engine.state() == PlaybackState::Completed);
}

void testChunkTransferAndDisconnect() {
  SequenceEngine engine;
  const std::vector<uint8_t> previous = basicPackage(40u, MODE_ONCE, 10u);
  CHECK(engine.replace(previous.data(), previous.size()) == Result::Ok);
  const std::vector<uint8_t> incoming = basicPackage(41u, MODE_LOOP, 12u);

  UploadTransfer transfer;
  constexpr uint16_t chunkBytes = 13u;
  const uint16_t count = static_cast<uint16_t>(
      (incoming.size() + chunkBytes - 1u) / chunkBytes);
  CHECK(transfer.begin(0xAABBCCDDu, static_cast<uint16_t>(incoming.size()), chunkBytes, 0u) == Result::Ok);
  CHECK(transfer.chunk(0xAABBCCDDu, 1u,
      incoming.data() + chunkBytes, chunkBytes, 1u) == Result::Ok);
  CHECK(transfer.chunk(0xAABBCCDDu, 1u,
      incoming.data() + chunkBytes, chunkBytes, 2u) == Result::Ok);
  std::array<uint8_t, chunkBytes> conflict{};
  CHECK(transfer.chunk(0xAABBCCDDu, 1u, conflict.data(), conflict.size(), 3u) == Result::InvalidChunk);
  CHECK(transfer.finalize(0xAABBCCDDu, engine) == Result::IncompleteTransfer);
  CHECK(engine.sequenceId() == 40u);
  for (uint16_t i = 0u; i < count; ++i) {
    if (i == 1u) continue;
    const size_t offset = static_cast<size_t>(i) * chunkBytes;
    const size_t len = incoming.size() - offset < chunkBytes
                         ? incoming.size() - offset
                         : chunkBytes;
    CHECK(transfer.chunk(0xAABBCCDDu, i, incoming.data() + offset, len, 4u + i) == Result::Ok);
  }
  CHECK(transfer.firstMissingChunk() == count);
  CHECK(transfer.finalize(0xAABBCCDDu, engine) == Result::Ok);
  CHECK(engine.sequenceId() == 41u);
  CHECK(!transfer.active());

  CHECK(transfer.begin(77u, static_cast<uint16_t>(incoming.size()), chunkBytes, 100u) == Result::Ok);
  CHECK(transfer.chunk(77u, 0u, incoming.data(), chunkBytes, 101u) == Result::Ok);
  transfer.disconnect();
  CHECK(!transfer.active());
  CHECK(transfer.finalize(77u, engine) == Result::InvalidState);
  CHECK(engine.sequenceId() == 41u);

  CHECK(transfer.begin(78u, static_cast<uint16_t>(incoming.size()), chunkBytes, 0xFFFFFFF0u) == Result::Ok);
  CHECK(!transfer.expire(0x00000020u));
  CHECK(transfer.expire(0x00007528u));
  CHECK(!transfer.active());
}

void testLimitsAndAuthorization() {
  std::vector<EncodedInstruction> maxInstructions;
  maxInstructions.push_back(instruction(OP_HOLD, CHANNEL_LEFT, 0u, 0u, 0u, 0u, 1u));
  for (uint8_t i = 0u; i < 62u; ++i) {
    maxInstructions.push_back(instruction(OP_SET_COLOR, CHANNEL_LEFT, i, 0u, 0u));
  }
  maxInstructions.push_back(instruction(OP_END));
  SequenceEngine engine;
  std::vector<uint8_t> maximum = package(50u, MODE_ONCE, CHANNEL_LEFT, maxInstructions);
  CHECK(maxInstructions.size() == MAX_INSTRUCTIONS);
  CHECK(maximum.size() <= MAX_PACKAGE_BYTES);
  CHECK(engine.replace(maximum.data(), maximum.size()) == Result::Ok);

  UploadTransfer transfer;
  CHECK(transfer.begin(1u, static_cast<uint16_t>(MAX_PACKAGE_BYTES + 1u), 1u, 0u) ==
        Result::InvalidChunk);
  CHECK(transfer.begin(2u, static_cast<uint16_t>(maximum.size()), MAX_CHUNK_BYTES, 0u) == Result::Ok);

  for (uint8_t opcode = TS_OP_ANIMATION_BEGIN; opcode <= TS_OP_ANIMATION_STOP; ++opcode) {
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_NORMAL, false, false, opcode));
    CHECK(!twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, false, opcode));
    CHECK(twinsignalAuthorizeCommand(TS_AUTH_MODE_PROTECTED, true, true, opcode));
  }
  CHECK(!twinsignalAuthorizeCommand(
      TS_AUTH_MODE_NORMAL, false, false, TS_OP_ANIMATION_STATUS));
  CHECK(twinsignalAuthorizeCommand(
      TS_AUTH_MODE_PROTECTED, true, false, TS_OP_ANIMATION_STATUS));

  for (uint8_t brake = 0u; brake < 2u; ++brake) {
    for (uint8_t left = 0u; left < 2u; ++left) {
      for (uint8_t right = 0u; right < 2u; ++right) {
        CHECK(canRenderDecorative(brake != 0u, left != 0u, right != 0u, false, false) ==
              (brake == 0u && left == 0u && right == 0u));
      }
    }
  }
  CHECK(!canRenderDecorative(false, false, false, true, false));
  CHECK(!canRenderDecorative(false, false, false, false, true));
  CHECK(canRenderDecorative(false, false, false, false, false));
}

} // namespace

// Phase 1 change 5: the interpreter reports progress in a 16-bit domain instead
// of 0..1000 permille, so a long instruction keeps moving every render frame.
// The wire package format is unchanged (durations are still milliseconds).
void testSixteenBitProgressResolution() {
  SequenceEngine engine;
  const std::vector<uint8_t> slowFill = package(38u, MODE_ONCE, CHANNEL_LEFT, {
      instruction(OP_FILL, CHANNEL_LEFT, 255u, 0u, 0u, 0u, 60000u),
      instruction(OP_END)
  });
  CHECK(engine.replace(slowFill.data(), slowFill.size()) == Result::Ok);
  CHECK(engine.start(38u, 0u) == Result::Ok);
  engine.tick(0u, false);

  engine.tick(16u, false);
  Frame f16{};
  CHECK(engine.frame(f16, 16u));
  CHECK(f16.left.progress16 == 17u);   // 16 * 65535 / 60000

  engine.tick(32u, false);
  Frame f32{};
  CHECK(engine.frame(f32, 32u));
  CHECK(f32.left.progress16 == 34u);
  // Under the old permille domain both frames reported progress 0, i.e. a
  // 60 s fade held one value for 60 ms. The 16-bit domain advances every frame.
  CHECK(f32.left.progress16 != f16.left.progress16);
  CHECK(f32.left.progress16 - f16.left.progress16 == 17u);

  engine.tick(1000u, false);
  Frame f1000{};
  CHECK(engine.frame(f1000, 1000u));
  CHECK(f1000.left.progress16 == 1092u);  // 1000 * 65535 / 60000
  CHECK(f1000.left.progress16 <= PROGRESS_FULL);

  engine.tick(59999u, false);
  Frame fEnd{};
  CHECK(engine.frame(fEnd, 59999u));
  CHECK(fEnd.left.progress16 == 65533u);          // 59999 * 65535 / 60000, one ms short
  engine.tick(60000u, false);
  CHECK(engine.state() == PlaybackState::Completed);  // deadline completes the sequence
}

int main() {
  testPackageValidationAndAtomicReplace();
  testOnceLoopStopReplaceAndRollover();
  testRepeatAndSafetyPause();
  testInstructionTimingDriftAndLoopCatchup();
  testSafetyPauseAcrossRollover();
  testPulseOutputPersistsThroughFollowingInstructions();
  testInstructionSetAndFrameProgress();
  testSixteenBitProgressResolution();
  testChunkTransferAndDisconnect();
  testLimitsAndAuthorization();
  if (failures != 0) {
    std::printf("Animation suite: %d/%d checks failed\n", failures, checks);
    return 1;
  }
  std::printf("Animation suite: %d checks passed\n", checks);
  return 0;
}
