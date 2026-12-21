// Fixed-memory autonomous animation package decoder and sequence interpreter.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "twinsignal_crc.h"

namespace TwinSignalAnimation {

inline constexpr uint8_t ENGINE_VERSION = 2u;
inline constexpr uint8_t PACKAGE_VERSION = 1u;
inline constexpr uint8_t HEADER_BYTES = 20u;
inline constexpr uint8_t INSTRUCTION_BYTES = 12u;
inline constexpr size_t MAX_PACKAGE_BYTES = 1024u;
inline constexpr uint8_t MAX_INSTRUCTIONS = 64u;
inline constexpr uint32_t MAX_EXECUTION_MS = 600000u;
inline constexpr uint16_t MAX_INSTRUCTION_MS = 60000u;
inline constexpr uint8_t CHANNEL_LEFT = 0x01u;
inline constexpr uint8_t CHANNEL_RIGHT = 0x02u;
inline constexpr uint8_t CHANNEL_BOTH = CHANNEL_LEFT | CHANNEL_RIGHT;
inline constexpr uint8_t MODE_ONCE = 0u;
inline constexpr uint8_t MODE_LOOP = 1u;
inline constexpr uint8_t MAX_CHUNK_BYTES = 213u;
inline constexpr uint16_t REQUIRED_CAPABILITIES = 0x000Fu;

// Phase 1: full-scale authoring progress. The interpreter reports progress in
// this 16-bit domain instead of the former 0..1000 permille, so a long fade is
// no longer quantised to duration/1000 ms and a sweep head can sit between two
// pixels. Nothing on the wire changes: instruction durations still come from the
// package as milliseconds.
inline constexpr uint16_t PROGRESS_FULL = 0xFFFFu;

enum Opcode : uint8_t {
  OP_SET_COLOR = 1u,
  OP_SET_BRIGHTNESS = 2u,
  OP_CHANNEL = 3u,
  OP_SWEEP = 4u,
  OP_FILL = 5u,
  OP_REVERSE = 6u,
  OP_PULSE = 7u,
  OP_FADE = 8u,
  OP_HOLD = 9u,
  OP_WAIT = 10u,
  OP_RESET = 11u,
  OP_REPEAT = 12u,
  OP_END = 13u
};

enum class Result : uint8_t {
  Ok = 0,
  InvalidPackage,
  ChecksumMismatch,
  UnsupportedVersion,
  UnsupportedCapability,
  InvalidState,
  IncompleteTransfer,
  TransferMismatch,
  TransferTimeout,
  Busy,
  InvalidChunk
};

enum class PlaybackState : uint8_t {
  Empty = 0,
  Stopped,
  Running,
  Completed
};

enum class RenderMode : uint8_t {
  Solid = 0,
  Sweep,
  Fill,
  ReverseFill,
  Pulse,
  Fade
};

struct ChannelFrame {
  uint32_t color = 0;
  uint32_t fromColor = 0;
  // Phase 1: 16-bit authoring progress (0..PROGRESS_FULL) replaces the former
  // 0..1000 permille field. This is internal interpreter resolution only - the
  // wire package format, opcodes and field layout are unchanged.
  uint16_t progress16 = 0;
  uint8_t brightness = 255u;
  uint8_t pulseFloor = 0u;
  uint8_t pulseLevel = 255u;
  uint8_t renderMode = static_cast<uint8_t>(RenderMode::Solid);
  bool enabled = true;
  bool configured = false;
  bool reverse = false;
};

struct Frame {
  ChannelFrame left;
  ChannelFrame right;
  uint32_t sequenceId = 0;
  uint8_t channelMask = 0;
  uint8_t instructionIndex = 0;
};

// CRC-32 comes from the shared, single implementation in twinsignal_crc.h.
using TwinSignalCrc::crc32;

inline uint16_t readU16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) |
         static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8u);
}

inline uint32_t readU32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8u) |
         (static_cast<uint32_t>(p[2]) << 16u) |
         (static_cast<uint32_t>(p[3]) << 24u);
}

inline void writeU16(uint8_t* p, uint16_t value) {
  p[0] = static_cast<uint8_t>(value & 0xFFu);
  p[1] = static_cast<uint8_t>(value >> 8u);
}

inline void writeU32(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>(value & 0xFFu);
  p[1] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
  p[2] = static_cast<uint8_t>((value >> 16u) & 0xFFu);
  p[3] = static_cast<uint8_t>((value >> 24u) & 0xFFu);
}

inline bool canRenderDecorative(bool brake, bool left, bool right, bool startup, bool preview) {
  return !brake && !left && !right && !startup && !preview;
}

class SequenceEngine {
 public:
  SequenceEngine() = default;

  Result replace(const uint8_t* package, size_t length) {
    if (package == nullptr || length < HEADER_BYTES + INSTRUCTION_BYTES + 4u ||
        length > MAX_PACKAGE_BYTES) {
      return Result::InvalidPackage;
    }
    if (memcmp(package, "TSAN", 4u) != 0) return Result::InvalidPackage;
    if (package[4] != PACKAGE_VERSION || package[5] != HEADER_BYTES) {
      return Result::UnsupportedVersion;
    }
    if (readU16(package + 6u) != length) return Result::InvalidPackage;

    const uint32_t expectedCrc = readU32(package + length - 4u);
    if (crc32(package, length - 4u) != expectedCrc) return Result::ChecksumMismatch;

    const uint32_t sequenceId = readU32(package + 8u);
    const uint8_t instructionCount = package[12];
    const uint8_t mode = package[13];
    const uint16_t requiredCaps = readU16(package + 14u);
    const uint8_t channelMask = package[16];
    const uint8_t defaultBrightness = package[17];
    if (package[18] != 0u || package[19] != 0u ||
        instructionCount == 0u || instructionCount > MAX_INSTRUCTIONS ||
        (mode != MODE_ONCE && mode != MODE_LOOP) ||
        channelMask == 0u || (channelMask & static_cast<uint8_t>(~CHANNEL_BOTH)) != 0u) {
      return Result::InvalidPackage;
    }
    if ((requiredCaps & static_cast<uint16_t>(~REQUIRED_CAPABILITIES)) != 0u) {
      return Result::UnsupportedCapability;
    }
    const size_t expectedLength = HEADER_BYTES +
                                  static_cast<size_t>(instructionCount) * INSTRUCTION_BYTES + 4u;
    if (expectedLength != length) return Result::InvalidPackage;

    Sequence candidate{};
    candidate.sequenceId = sequenceId;
    candidate.instructionCount = instructionCount;
    candidate.mode = mode;
    candidate.channelMask = channelMask;
    candidate.defaultBrightness = defaultBrightness;

    uint32_t totalDuration = 0u;
    bool hasTimedInstruction = false;
    for (uint8_t i = 0; i < instructionCount; ++i) {
      const uint8_t* raw = package + HEADER_BYTES + static_cast<size_t>(i) * INSTRUCTION_BYTES;
      Instruction& ins = candidate.instructions[i];
      ins.opcode = raw[0];
      ins.channels = raw[1];
      ins.red = raw[2];
      ins.green = raw[3];
      ins.blue = raw[4];
      ins.value = raw[5];
      ins.durationMs = readU16(raw + 6u);
      ins.argument = readU16(raw + 8u);
      if (raw[10] != 0u || raw[11] != 0u) return Result::InvalidPackage;
      if (ins.opcode < OP_SET_COLOR || ins.opcode > OP_END) return Result::InvalidPackage;

      if (ins.opcode == OP_END) {
        if (i != instructionCount - 1u || ins.channels != 0u || ins.red != 0u ||
            ins.green != 0u || ins.blue != 0u || ins.value != 0u ||
            ins.durationMs != 0u || ins.argument != 0u) {
          return Result::InvalidPackage;
        }
        continue;
      }

      if (ins.opcode == OP_REPEAT) {
        if (ins.channels != 0u || ins.red != 0u || ins.green != 0u || ins.blue != 0u ||
            ins.value != 0u || ins.durationMs != 0u || ins.argument == 0u ||
            ins.argument > 32u || i == 0u || !isTimed(candidate.instructions[i - 1u].opcode)) {
          return Result::InvalidPackage;
        }
        const uint32_t extra = static_cast<uint32_t>(
            candidate.instructions[i - 1u].durationMs) * ins.argument;
        if (extra > MAX_EXECUTION_MS || totalDuration > MAX_EXECUTION_MS - extra) {
          return Result::InvalidPackage;
        }
        totalDuration += extra;
        continue;
      }

      if (ins.channels == 0u || (ins.channels & static_cast<uint8_t>(~channelMask)) != 0u) {
        return Result::InvalidPackage;
      }

      switch (ins.opcode) {
        case OP_SET_COLOR:
          if (ins.durationMs != 0u || ins.value != 0u || ins.argument != 0u) return Result::InvalidPackage;
          break;
        case OP_SET_BRIGHTNESS:
          if (!isZeroColor(ins) || ins.durationMs != 0u || ins.argument != 0u) return Result::InvalidPackage;
          break;
        case OP_CHANNEL:
          if (!isZeroColor(ins) || ins.durationMs != 0u || ins.value > 1u || ins.argument != 0u) {
            return Result::InvalidPackage;
          }
          break;
        case OP_SWEEP:
        case OP_FILL:
          if (ins.durationMs == 0u || ins.durationMs > MAX_INSTRUCTION_MS ||
              ins.value != 0u || ins.argument > 1u) return Result::InvalidPackage;
          break;
        case OP_REVERSE:
          if (ins.durationMs == 0u || ins.durationMs > MAX_INSTRUCTION_MS ||
              ins.value != 0u || ins.argument != 0u) return Result::InvalidPackage;
          break;
        case OP_PULSE:
          if (ins.durationMs == 0u || ins.durationMs > MAX_INSTRUCTION_MS ||
              ins.argument == 0u || ins.argument > 16u) return Result::InvalidPackage;
          break;
        case OP_FADE:
          if (ins.durationMs == 0u || ins.durationMs > MAX_INSTRUCTION_MS ||
              ins.value != 0u || ins.argument != 0u) return Result::InvalidPackage;
          break;
        case OP_HOLD:
        case OP_WAIT:
          if (!isZeroColor(ins) || ins.value != 0u || ins.argument != 0u ||
              ins.durationMs == 0u || ins.durationMs > MAX_INSTRUCTION_MS) {
            return Result::InvalidPackage;
          }
          break;
        case OP_RESET:
          if (!isZeroColor(ins) || ins.value != 0u || ins.durationMs != 0u || ins.argument != 0u) {
            return Result::InvalidPackage;
          }
          break;
        default:
          return Result::InvalidPackage;
      }
      if (isTimed(ins.opcode)) {
        hasTimedInstruction = true;
        if (totalDuration > MAX_EXECUTION_MS - ins.durationMs) return Result::InvalidPackage;
        totalDuration += ins.durationMs;
      }
    }

    if (candidate.instructions[instructionCount - 1u].opcode != OP_END ||
        !hasTimedInstruction || totalDuration == 0u) {
      return Result::InvalidPackage;
    }
    candidate.durationMs = totalDuration;

    const uint8_t next = static_cast<uint8_t>(activeIndex_ ^ 1u);
    sequences_[next] = candidate;
    activeIndex_ = next;
    loaded_ = true;
    state_ = PlaybackState::Stopped;
    lastElapsedMs_ = 0u;
    lastResult_ = Result::Ok;
    return Result::Ok;
  }

  Result start(uint32_t sequenceId, uint32_t nowMs) {
    if (!loaded_) return Result::InvalidState;
    const Sequence& sequence = sequences_[activeIndex_];
    if (sequenceId != sequence.sequenceId) return Result::TransferMismatch;
    resetPlayback(nowMs);
    if (suppressed_) suppressedSinceMs_ = nowMs;
    state_ = PlaybackState::Running;
    lastResult_ = Result::Ok;
    return Result::Ok;
  }

  void stop(uint32_t nowMs) {
    if (state_ == PlaybackState::Running) lastElapsedMs_ = elapsedMs(nowMs);
    if (loaded_) state_ = PlaybackState::Stopped;
    suppressed_ = false;
    lastResult_ = Result::Ok;
  }

  void tick(uint32_t nowMs, bool suppressOutput) {
    setSuppressed(nowMs, suppressOutput);
    if (state_ != PlaybackState::Running || suppressed_) return;

    const Sequence& sequence = sequences_[activeIndex_];
    for (uint8_t work = 0u; work < MAX_INSTRUCTIONS; ++work) {
      if (programCounter_ >= sequence.instructionCount) {
        finishSequence(nowMs);
        return;
      }
      const Instruction& ins = sequence.instructions[programCounter_];
      if (ins.opcode == OP_END) {
        if (sequence.mode == MODE_LOOP) {
          uint32_t nextCycleStartMs = nextInstructionStartMs_;
          const uint32_t lateMs = nowMs - nextCycleStartMs;
          if (lateMs >= sequence.durationMs) {
            nextCycleStartMs += (lateMs / sequence.durationMs) * sequence.durationMs;
          }
          resetPlayback(nextCycleStartMs);
          state_ = PlaybackState::Running;
        } else {
          lastElapsedMs_ = nowMs - playbackStartMs_;
          state_ = PlaybackState::Completed;
        }
        return;
      }
      if (ins.opcode == OP_REPEAT) {
        if (repeatPc_ != programCounter_) {
          repeatPc_ = programCounter_;
          repeatRemaining_ = static_cast<uint8_t>(ins.argument);
        }
        if (repeatRemaining_ > 0u) {
          --repeatRemaining_;
          --programCounter_;
          timedInstructionStarted_ = false;
        } else {
          repeatPc_ = INVALID_PC;
          ++programCounter_;
        }
        continue;
      }

      if (!isTimed(ins.opcode)) {
        applyImmediate(ins);
        ++programCounter_;
        continue;
      }

      if (!timedInstructionStarted_) {
        beginTimedInstruction(ins, nowMs);
        timedInstructionStarted_ = true;
        instructionStartedMs_ = nextInstructionStartMs_;
        return;
      }

      const uint32_t elapsed = nowMs - instructionStartedMs_;
      if (elapsed < ins.durationMs) {
        updateTimedInstruction(ins, elapsed);
        return;
      }
      updateTimedInstruction(ins, ins.durationMs);
      nextInstructionStartMs_ = instructionStartedMs_ + ins.durationMs;
      ++programCounter_;
      timedInstructionStarted_ = false;
    }
  }

  bool frame(Frame& out, uint32_t nowMs) const {
    if (state_ != PlaybackState::Running) return false;
    out.left = scene_[0];
    out.right = scene_[1];
    out.channelMask = sequences_[activeIndex_].channelMask;
    out.sequenceId = sequences_[activeIndex_].sequenceId;
    out.instructionIndex = programCounter_;
    const Sequence& sequence = sequences_[activeIndex_];
    if (timedInstructionStarted_ && programCounter_ < sequence.instructionCount) {
      const Instruction& ins = sequence.instructions[programCounter_];
      if (ins.durationMs != 0u) {
        const uint32_t elapsed = nowMs - instructionStartedMs_;
        const uint32_t bounded = elapsed < ins.durationMs ? elapsed : ins.durationMs;
        const uint16_t progress = progressFor(bounded, ins.durationMs);
        for (uint8_t side = 0u; side < 2u; ++side) {
          if ((ins.channels & (1u << side)) != 0u) sceneFrame(side, ins, progress, out);
        }
      }
    }
    return true;
  }

  PlaybackState state() const { return state_; }
  uint8_t mode() const { return loaded_ ? sequences_[activeIndex_].mode : MODE_ONCE; }
  uint32_t sequenceId() const { return loaded_ ? sequences_[activeIndex_].sequenceId : 0u; }
  uint8_t instructionIndex() const { return programCounter_; }
  uint8_t instructionCount() const { return loaded_ ? sequences_[activeIndex_].instructionCount : 0u; }
  uint32_t elapsedMs(uint32_t nowMs) const {
    if (state_ != PlaybackState::Running) return lastElapsedMs_;
    return (suppressed_ ? suppressedSinceMs_ : nowMs) - playbackStartMs_;
  }
  Result lastResult() const { return lastResult_; }
  bool loaded() const { return loaded_; }

 private:
  struct Instruction {
    uint8_t opcode = 0;
    uint8_t channels = 0;
    uint8_t red = 0;
    uint8_t green = 0;
    uint8_t blue = 0;
    uint8_t value = 0;
    uint16_t durationMs = 0;
    uint16_t argument = 0;
  };

  struct Sequence {
    uint32_t sequenceId = 0;
    uint32_t durationMs = 0u;
    uint8_t instructionCount = 0;
    uint8_t mode = MODE_ONCE;
    uint8_t channelMask = 0;
    uint8_t defaultBrightness = 255u;
    Instruction instructions[MAX_INSTRUCTIONS]{};
  };

  static constexpr uint8_t INVALID_PC = 0xFFu;
  Sequence sequences_[2]{};
  ChannelFrame scene_[2]{};
  uint8_t activeIndex_ = 0u;
  uint8_t programCounter_ = 0u;
  uint8_t repeatPc_ = INVALID_PC;
  uint8_t repeatRemaining_ = 0u;
  bool loaded_ = false;
  bool timedInstructionStarted_ = false;
  bool suppressed_ = false;
  uint32_t instructionStartedMs_ = 0u;
  uint32_t nextInstructionStartMs_ = 0u;
  uint32_t playbackStartMs_ = 0u;
  uint32_t suppressedSinceMs_ = 0u;
  uint32_t lastElapsedMs_ = 0u;
  PlaybackState state_ = PlaybackState::Empty;
  Result lastResult_ = Result::Ok;

  static bool isZeroColor(const Instruction& ins) {
    return ins.red == 0u && ins.green == 0u && ins.blue == 0u;
  }

  // 16-bit progress with an overflow-safe product: elapsed is bounded by
  // MAX_INSTRUCTION_MS (60000 ms), and 60000 * 65535 = 3.93e9 < 4.29e9, so the
  // multiply stays inside uint32.
  static uint16_t progressFor(uint32_t elapsedMs, uint16_t durationMs) {
    if (durationMs == 0u) return PROGRESS_FULL;
    const uint32_t bounded = elapsedMs < durationMs ? elapsedMs : durationMs;
    const uint32_t scaled =
        (bounded * static_cast<uint32_t>(PROGRESS_FULL)) / static_cast<uint32_t>(durationMs);
    return static_cast<uint16_t>(scaled > PROGRESS_FULL ? PROGRESS_FULL : scaled);
  }

  static bool isTimed(uint8_t opcode) {
    return opcode == OP_SWEEP || opcode == OP_FILL || opcode == OP_REVERSE ||
           opcode == OP_PULSE || opcode == OP_FADE || opcode == OP_HOLD || opcode == OP_WAIT;
  }

  static uint32_t color(const Instruction& ins) {
    return (static_cast<uint32_t>(ins.red) << 16u) |
           (static_cast<uint32_t>(ins.green) << 8u) |
           static_cast<uint32_t>(ins.blue);
  }

  static uint8_t pulseLevelAt(const Instruction& ins, uint16_t progress) {
    // 16-bit pulse phase: `argument` cycles over the instruction, wrapping on a
    // power-of-two boundary so the mask is exact. The triangle is full scale in
    // the 16-bit domain and the level is rounded, keeping the floor and ceiling
    // (ins.value .. 255) exactly reachable.
    const uint32_t phase = (static_cast<uint32_t>(progress) * ins.argument) & 0xFFFFu;
    const uint32_t triangle = phase < 32768u
                                ? phase * 2u
                                : (65536u - phase) * 2u;
    const uint32_t span = static_cast<uint32_t>(255u - ins.value);
    return static_cast<uint8_t>(
        ins.value + ((span * triangle + 32767u) / 65535u));
  }

  void resetPlayback(uint32_t nowMs) {
    const Sequence& sequence = sequences_[activeIndex_];
    for (uint8_t side = 0u; side < 2u; ++side) {
      scene_[side] = ChannelFrame{};
      scene_[side].configured = (sequence.channelMask & (1u << side)) != 0u;
      scene_[side].brightness = sequence.defaultBrightness;
    }
    programCounter_ = 0u;
    repeatPc_ = INVALID_PC;
    repeatRemaining_ = 0u;
    timedInstructionStarted_ = false;
    playbackStartMs_ = nowMs;
    nextInstructionStartMs_ = nowMs;
    lastElapsedMs_ = 0u;
  }

  void setSuppressed(uint32_t nowMs, bool suppress) {
    if (suppress && !suppressed_) {
      suppressed_ = true;
      suppressedSinceMs_ = nowMs;
    } else if (!suppress && suppressed_) {
      const uint32_t pausedFor = nowMs - suppressedSinceMs_;
      playbackStartMs_ += pausedFor;
      nextInstructionStartMs_ += pausedFor;
      if (timedInstructionStarted_) instructionStartedMs_ += pausedFor;
      suppressed_ = false;
    }
  }

  void applyImmediate(const Instruction& ins) {
    if (ins.opcode == OP_RESET) {
      for (uint8_t side = 0u; side < 2u; ++side) {
        if ((ins.channels & (1u << side)) == 0u) continue;
        const bool configured = scene_[side].configured;
        scene_[side] = ChannelFrame{};
        scene_[side].configured = configured;
        scene_[side].brightness = sequences_[activeIndex_].defaultBrightness;
      }
      return;
    }
    for (uint8_t side = 0u; side < 2u; ++side) {
      if ((ins.channels & (1u << side)) == 0u) continue;
      ChannelFrame& channel = scene_[side];
      if (ins.opcode == OP_SET_COLOR) {
        channel.color = color(ins);
        channel.renderMode = static_cast<uint8_t>(RenderMode::Solid);
      } else if (ins.opcode == OP_SET_BRIGHTNESS) {
        channel.brightness = ins.value;
      } else if (ins.opcode == OP_CHANNEL) {
        channel.enabled = (ins.value != 0u);
      }
    }
  }

  void beginTimedInstruction(const Instruction& ins, uint32_t) {
    for (uint8_t side = 0u; side < 2u; ++side) {
      if ((ins.channels & (1u << side)) == 0u) continue;
      ChannelFrame& channel = scene_[side];
      switch (ins.opcode) {
        case OP_SWEEP:
          channel.color = color(ins);
          channel.renderMode = static_cast<uint8_t>(RenderMode::Sweep);
          channel.progress16 = 0u;
          channel.reverse = ins.argument != 0u;
          channel.enabled = true;
          break;
        case OP_FILL:
          channel.color = color(ins);
          channel.renderMode = static_cast<uint8_t>(RenderMode::Fill);
          channel.progress16 = 0u;
          channel.reverse = ins.argument != 0u;
          channel.enabled = true;
          break;
        case OP_REVERSE:
          channel.color = color(ins);
          channel.renderMode = static_cast<uint8_t>(RenderMode::ReverseFill);
          channel.progress16 = 0u;
          channel.reverse = true;
          channel.enabled = true;
          break;
        case OP_PULSE:
          channel.color = color(ins);
          channel.renderMode = static_cast<uint8_t>(RenderMode::Pulse);
          channel.pulseFloor = ins.value;
          channel.pulseLevel = 255u;
          channel.progress16 = 0u;
          channel.enabled = true;
          break;
        case OP_FADE:
          channel.fromColor = channel.color;
          channel.color = color(ins);
          channel.renderMode = static_cast<uint8_t>(RenderMode::Fade);
          channel.progress16 = 0u;
          channel.enabled = true;
          break;
        default:
          break;
      }
    }
  }

  void updateTimedInstruction(const Instruction& ins, uint32_t elapsed) {
    const uint16_t progress = progressFor(elapsed, ins.durationMs);
    for (uint8_t side = 0u; side < 2u; ++side) {
      if ((ins.channels & (1u << side)) == 0u) continue;
      if (ins.opcode == OP_SWEEP || ins.opcode == OP_FILL || ins.opcode == OP_REVERSE ||
          ins.opcode == OP_PULSE || ins.opcode == OP_FADE) {
        scene_[side].progress16 = progress;
      }
      if (ins.opcode == OP_PULSE) scene_[side].pulseLevel = pulseLevelAt(ins, progress);
    }
  }

  void sceneFrame(uint8_t side, const Instruction& ins, uint16_t progress, Frame& out) const {
    ChannelFrame& channel = side == 0u ? out.left : out.right;
    if (ins.opcode == OP_PULSE) {
      channel.pulseFloor = ins.value;
      channel.pulseLevel = pulseLevelAt(ins, progress);
      channel.progress16 = progress;
    } else if (ins.opcode == OP_FADE || ins.opcode == OP_SWEEP ||
               ins.opcode == OP_FILL || ins.opcode == OP_REVERSE) {
      channel.progress16 = progress;
    }
  }

  void finishSequence(uint32_t nowMs) {
    if (sequences_[activeIndex_].mode == MODE_LOOP) {
      resetPlayback(nowMs);
      return;
    }
    lastElapsedMs_ = nowMs - playbackStartMs_;
    state_ = PlaybackState::Completed;
  }
};

class UploadTransfer {
 public:
  Result begin(uint32_t transferId, uint16_t totalLength, uint16_t chunkBytes, uint32_t nowMs) {
    if (transferId == 0u || totalLength < HEADER_BYTES + INSTRUCTION_BYTES + 4u ||
        totalLength > MAX_PACKAGE_BYTES || chunkBytes == 0u || chunkBytes > MAX_CHUNK_BYTES) {
      return Result::InvalidChunk;
    }
    reset();
    transferId_ = transferId;
    totalLength_ = totalLength;
    chunkBytes_ = chunkBytes;
    chunkCount_ = static_cast<uint16_t>(
        (static_cast<uint32_t>(totalLength) + chunkBytes - 1u) / chunkBytes);
    if (chunkCount_ > MAX_PACKAGE_BYTES) {
      reset();
      return Result::InvalidChunk;
    }
    active_ = true;
    lastActivityMs_ = nowMs;
    return Result::Ok;
  }

  Result chunk(uint32_t transferId, uint16_t index, const uint8_t* bytes, size_t length, uint32_t nowMs) {
    if (!active_) return Result::InvalidState;
    if (transferId != transferId_) return Result::TransferMismatch;
    if (index >= chunkCount_ || bytes == nullptr) return Result::InvalidChunk;
    const size_t offset = static_cast<size_t>(index) * chunkBytes_;
    const size_t expected = (totalLength_ - offset < chunkBytes_)
                              ? totalLength_ - offset
                              : chunkBytes_;
    if (length != expected) return Result::InvalidChunk;
    const uint8_t mask = static_cast<uint8_t>(1u << (index & 7u));
    uint8_t& received = received_[(index >> 3u)];
    if ((received & mask) != 0u) {
      if (memcmp(package_ + offset, bytes, length) != 0) return Result::InvalidChunk;
    } else {
      memcpy(package_ + offset, bytes, length);
      received = static_cast<uint8_t>(received | mask);
      ++receivedCount_;
    }
    lastActivityMs_ = nowMs;
    return Result::Ok;
  }

  Result finalize(uint32_t transferId, SequenceEngine& engine) {
    if (!active_) return Result::InvalidState;
    if (transferId != transferId_) return Result::TransferMismatch;
    if (receivedCount_ != chunkCount_) return Result::IncompleteTransfer;
    const Result result = engine.replace(package_, totalLength_);
    reset();
    return result;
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
  uint32_t transferId() const { return transferId_; }
  uint16_t chunkCount() const { return chunkCount_; }
  uint16_t firstMissingChunk() const {
    for (uint16_t i = 0u; i < chunkCount_; ++i) {
      if ((received_[i >> 3u] & static_cast<uint8_t>(1u << (i & 7u))) == 0u) return i;
    }
    return chunkCount_;
  }
  void acknowledgement(uint8_t out[8]) const {
    writeU32(out, transferId_);
    writeU16(out + 4u, firstMissingChunk());
    writeU16(out + 6u, chunkCount_);
  }

  static constexpr uint32_t TIMEOUT_MS = 30000u;

 private:
  uint8_t package_[MAX_PACKAGE_BYTES]{};
  uint8_t received_[(MAX_PACKAGE_BYTES + 7u) / 8u]{};
  uint32_t transferId_ = 0u;
  uint32_t lastActivityMs_ = 0u;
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

} // namespace TwinSignalAnimation
