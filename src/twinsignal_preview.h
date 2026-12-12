// Transient hardware preview protocol and lifecycle.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "twinsignal_ble_protocol.h"

constexpr uint8_t TWINSIGNAL_PREVIEW_PROTOCOL_VERSION = 1u;
constexpr uint8_t TWINSIGNAL_PREVIEW_SCENARIO_COUNT = 10u;
constexpr uint16_t TWINSIGNAL_PREVIEW_TIMEOUT_MS = 30000u;
constexpr size_t TWINSIGNAL_PREVIEW_COMMAND_BYTES = 46u;

enum TwinSignalPreviewScenario : uint8_t {
  TS_PREVIEW_IDLE = 0,
  TS_PREVIEW_LEFT_INDICATOR = 1,
  TS_PREVIEW_RIGHT_INDICATOR = 2,
  TS_PREVIEW_HAZARD = 3,
  TS_PREVIEW_BRAKE = 4,
  TS_PREVIEW_BRAKE_LEFT = 5,
  TS_PREVIEW_BRAKE_RIGHT = 6,
  TS_PREVIEW_BRAKE_HAZARD = 7,
  TS_PREVIEW_PASS = 8,
  TS_PREVIEW_STARTUP = 9
};

enum TwinSignalPreviewAction : uint8_t {
  TS_PREVIEW_ENTER = 0,
  TS_PREVIEW_SELECT = 1,
  TS_PREVIEW_PLAY = 2,
  TS_PREVIEW_PAUSE = 3,
  TS_PREVIEW_REPLAY = 4,
  TS_PREVIEW_EXIT = 5,
  TS_PREVIEW_UPDATE = 6,
  TS_PREVIEW_KEEPALIVE = 7
};

enum TwinSignalPreviewStateCode : uint8_t {
  TS_PREVIEW_INACTIVE = 0,
  TS_PREVIEW_READY = 1,
  TS_PREVIEW_PLAYING = 2,
  TS_PREVIEW_PAUSED = 3
};

enum TwinSignalPreviewEndReason : uint8_t {
  TS_PREVIEW_END_NONE = 0,
  TS_PREVIEW_END_USER_EXIT = 1,
  TS_PREVIEW_END_DISCONNECT = 2,
  TS_PREVIEW_END_TIMEOUT = 3,
  TS_PREVIEW_END_BRAKE_OVERRIDE = 4,
  TS_PREVIEW_END_LEFT_OVERRIDE = 5,
  TS_PREVIEW_END_RIGHT_OVERRIDE = 6,
  TS_PREVIEW_END_HAZARD_OVERRIDE = 7
};

enum TwinSignalPreviewSafetyFlag : uint8_t {
  TS_PREVIEW_BRAKE_INPUT_ENABLED = 0x01,
  TS_PREVIEW_BRAKE_ROAD_READY = 0x02
};

struct TwinSignalPreviewCommand {
  uint8_t action;
  uint8_t scenario;
  uint16_t sequence;
  TwinSignalRuntimeConfig config;
};

struct TwinSignalPreviewSession {
  uint8_t state = TS_PREVIEW_INACTIVE;
  uint8_t scenario = TS_PREVIEW_IDLE;
  uint8_t endReason = TS_PREVIEW_END_NONE;
  uint16_t lastSequence = 0;
  bool hasSequence = false;
  uint32_t startedAtMs = 0;
  uint32_t pausedElapsedMs = 0;
  uint32_t lastActivityMs = 0;
  uint32_t endedAtMs = 0;
  TwinSignalRuntimeConfig config{};
};

#pragma pack(push, 1)
struct TwinSignalPreviewStatePacket {
  uint8_t version;       // 1
  uint8_t state;         // TwinSignalPreviewStateCode
  uint8_t scenario;      // TwinSignalPreviewScenario
  uint8_t endReason;     // TwinSignalPreviewEndReason
  uint16_t sequence;     // Last accepted per-connection preview sequence
  uint32_t elapsedMs;    // Scenario-relative elapsed time
  uint8_t safetyFlags;   // Brake input configured and road-readiness report
  uint8_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(TwinSignalPreviewStatePacket) == 12, "Preview state packet must be 12 bytes");

enum TwinSignalPreviewSequenceResult : uint8_t {
  TS_PREVIEW_SEQUENCE_NEW,
  TS_PREVIEW_SEQUENCE_DUPLICATE,
  TS_PREVIEW_SEQUENCE_STALE
};

inline bool twinsignalDecodePreviewCommand(
    const uint8_t* bytes,
    size_t length,
    const TwinSignalRuntimeConfig& baseConfig,
    TwinSignalPreviewCommand& out
) {
  if (bytes == nullptr || length != TWINSIGNAL_PREVIEW_COMMAND_BYTES ||
      bytes[0] != TWINSIGNAL_PREVIEW_PROTOCOL_VERSION ||
      bytes[1] > TS_PREVIEW_KEEPALIVE || bytes[2] >= TWINSIGNAL_PREVIEW_SCENARIO_COUNT ||
      (bytes[10] & 0xF8u) != 0u) {
    return false;
  }

  auto readU16 = [](const uint8_t* p) -> uint16_t {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
  };

  TwinSignalRuntimeConfig cfg = baseConfig;
  cfg.brightness = bytes[5];
  cfg.leftPixelCount = readU16(&bytes[6]);
  cfg.rightPixelCount = readU16(&bytes[8]);
  cfg.leftReverseSweep = (bytes[10] & 0x01u) != 0u;
  cfg.rightReverseSweep = (bytes[10] & 0x02u) != 0u;
  cfg.runStartupAnimation = (bytes[10] & 0x04u) != 0u;
  cfg.indicatorPeriodMs = readU16(&bytes[11]);
  cfg.indicatorOnMs = readU16(&bytes[13]);
  cfg.sweepDurationMs = readU16(&bytes[15]);
  cfg.indicatorFadeMs = readU16(&bytes[17]);
  cfg.brakeStrobeMs = readU16(&bytes[19]);
  cfg.brakeStrobeStepMs = readU16(&bytes[21]);
  cfg.animationSpeedPct = bytes[23];
  cfg.indicatorEffect = bytes[24];
  cfg.brakeEffect = bytes[25];
  cfg.startupEffect = bytes[26];
  cfg.passEffect = bytes[27];
  cfg.tailColor = TwinSignalRgb{bytes[28], bytes[29], bytes[30]};
  cfg.brakeColor = TwinSignalRgb{bytes[31], bytes[32], bytes[33]};
  cfg.leftIndicatorColor = TwinSignalRgb{bytes[34], bytes[35], bytes[36]};
  cfg.rightIndicatorColor = TwinSignalRgb{bytes[37], bytes[38], bytes[39]};
  cfg.passColor = TwinSignalRgb{bytes[40], bytes[41], bytes[42]};
  cfg.startupColor = TwinSignalRgb{bytes[43], bytes[44], bytes[45]};

  if (!validateTwinSignalConfig(cfg)) return false;
  out.action = bytes[1];
  out.scenario = bytes[2];
  out.sequence = readU16(&bytes[3]);
  out.config = cfg;
  return true;
}

inline TwinSignalPreviewSequenceResult twinsignalPreviewAcceptSequence(
    TwinSignalPreviewSession& session,
    uint16_t sequence
) {
  if (!session.hasSequence) {
    session.hasSequence = true;
    session.lastSequence = sequence;
    return TS_PREVIEW_SEQUENCE_NEW;
  }
  const uint16_t delta = static_cast<uint16_t>(sequence - session.lastSequence);
  if (delta == 0u) return TS_PREVIEW_SEQUENCE_DUPLICATE;
  if (delta >= 0x8000u) return TS_PREVIEW_SEQUENCE_STALE;
  session.lastSequence = sequence;
  return TS_PREVIEW_SEQUENCE_NEW;
}

inline uint32_t twinsignalPreviewElapsedMs(const TwinSignalPreviewSession& session, uint32_t nowMs) {
  if (session.state == TS_PREVIEW_PLAYING) {
    return session.pausedElapsedMs + (nowMs - session.startedAtMs);
  }
  return session.pausedElapsedMs;
}

inline const TwinSignalRuntimeConfig& twinsignalEffectiveRuntimeConfig(
    const TwinSignalPreviewSession& session,
    const TwinSignalRuntimeConfig& storedConfig
) {
  return session.state == TS_PREVIEW_INACTIVE ? storedConfig : session.config;
}

inline uint8_t twinsignalApplyPreviewCommand(
    TwinSignalPreviewSession& session,
    const TwinSignalPreviewCommand& command,
    uint32_t nowMs,
    uint32_t receivedAtMs,
    bool actualBrake,
    bool actualLeft,
    bool actualRight,
    bool& configChanged,
    bool& stateChanged
) {
  configChanged = false;
  stateChanged = false;
  const TwinSignalPreviewSequenceResult seq = twinsignalPreviewAcceptSequence(session, command.sequence);
  if (seq == TS_PREVIEW_SEQUENCE_DUPLICATE) return TS_STATUS_OK;
  if (seq == TS_PREVIEW_SEQUENCE_STALE) return TS_STATUS_REPLAY;
  if (command.action == TS_PREVIEW_ENTER && session.state == TS_PREVIEW_INACTIVE &&
      session.endedAtMs != 0u && static_cast<int32_t>(receivedAtMs - session.endedAtMs) <= 0) {
    return TS_STATUS_REPLAY;
  }

  if (command.action != TS_PREVIEW_EXIT && command.action != TS_PREVIEW_KEEPALIVE &&
      (actualBrake || actualLeft || actualRight)) {
    return TS_STATUS_INVALID_STATE;
  }

  switch (command.action) {
    case TS_PREVIEW_ENTER:
      if (session.state != TS_PREVIEW_INACTIVE) return TS_STATUS_INVALID_STATE;
      session.config = command.config;
      session.scenario = command.scenario;
      session.endReason = TS_PREVIEW_END_NONE;
      session.state = TS_PREVIEW_READY;
      session.startedAtMs = nowMs;
      session.pausedElapsedMs = 0;
      session.lastActivityMs = nowMs;
      configChanged = true;
      stateChanged = true;
      return TS_STATUS_OK;

    case TS_PREVIEW_SELECT:
      if (session.state == TS_PREVIEW_INACTIVE) return TS_STATUS_INVALID_STATE;
      {
      const uint8_t previousState = session.state;
      session.config = command.config;
      session.scenario = command.scenario;
      session.endReason = TS_PREVIEW_END_NONE;
      session.pausedElapsedMs = 0;
      session.startedAtMs = nowMs;
      session.state = command.scenario == TS_PREVIEW_IDLE || previousState == TS_PREVIEW_READY
          ? TS_PREVIEW_READY
          : (previousState == TS_PREVIEW_PAUSED ? TS_PREVIEW_PAUSED : TS_PREVIEW_PLAYING);
      session.lastActivityMs = nowMs;
      configChanged = true;
      stateChanged = true;
      return TS_STATUS_OK;
      }

    case TS_PREVIEW_PLAY:
      if (session.state == TS_PREVIEW_INACTIVE) return TS_STATUS_INVALID_STATE;
      if (session.scenario == TS_PREVIEW_IDLE) return TS_STATUS_INVALID_STATE;
      if (session.state != TS_PREVIEW_PLAYING) {
        session.startedAtMs = nowMs;
        session.state = TS_PREVIEW_PLAYING;
        stateChanged = true;
      }
      session.lastActivityMs = nowMs;
      return TS_STATUS_OK;

    case TS_PREVIEW_PAUSE:
      if (session.state == TS_PREVIEW_INACTIVE) return TS_STATUS_INVALID_STATE;
      if (session.state == TS_PREVIEW_PLAYING) {
        session.pausedElapsedMs = twinsignalPreviewElapsedMs(session, nowMs);
        session.state = TS_PREVIEW_PAUSED;
        stateChanged = true;
      }
      session.lastActivityMs = nowMs;
      return TS_STATUS_OK;

    case TS_PREVIEW_REPLAY:
      if (session.state == TS_PREVIEW_INACTIVE || session.scenario == TS_PREVIEW_IDLE) return TS_STATUS_INVALID_STATE;
      session.pausedElapsedMs = 0;
      session.startedAtMs = nowMs;
      session.state = TS_PREVIEW_PLAYING;
      session.endReason = TS_PREVIEW_END_NONE;
      session.lastActivityMs = nowMs;
      stateChanged = true;
      return TS_STATUS_OK;

    case TS_PREVIEW_EXIT:
      if (session.state != TS_PREVIEW_INACTIVE) {
        session.state = TS_PREVIEW_INACTIVE;
        session.endReason = TS_PREVIEW_END_USER_EXIT;
        session.pausedElapsedMs = 0;
        session.endedAtMs = nowMs;
        configChanged = true;
        stateChanged = true;
      }
      return TS_STATUS_OK;

    case TS_PREVIEW_UPDATE:
      if (session.state == TS_PREVIEW_INACTIVE) return TS_STATUS_INVALID_STATE;
      session.config = command.config;
      session.lastActivityMs = nowMs;
      configChanged = true;
      stateChanged = true;
      return TS_STATUS_OK;

    case TS_PREVIEW_KEEPALIVE:
      if (session.state == TS_PREVIEW_INACTIVE) return TS_STATUS_INVALID_STATE;
      session.lastActivityMs = nowMs;
      return TS_STATUS_OK;

    default:
      return TS_STATUS_UNSUPPORTED;
  }
}

inline bool twinsignalMaintainPreview(
    TwinSignalPreviewSession& session,
    uint32_t nowMs,
    bool connected,
    bool actualBrake,
    bool actualLeft,
    bool actualRight
) {
  if (session.state == TS_PREVIEW_INACTIVE) return false;
  uint8_t reason = TS_PREVIEW_END_NONE;
  if (!connected) reason = TS_PREVIEW_END_DISCONNECT;
  else if (actualBrake) reason = TS_PREVIEW_END_BRAKE_OVERRIDE;
  else if (actualLeft && actualRight) reason = TS_PREVIEW_END_HAZARD_OVERRIDE;
  else if (actualLeft) reason = TS_PREVIEW_END_LEFT_OVERRIDE;
  else if (actualRight) reason = TS_PREVIEW_END_RIGHT_OVERRIDE;
  else if (static_cast<uint32_t>(nowMs - session.lastActivityMs) >= TWINSIGNAL_PREVIEW_TIMEOUT_MS) {
    reason = TS_PREVIEW_END_TIMEOUT;
  }
  if (reason == TS_PREVIEW_END_NONE) return false;
  session.state = TS_PREVIEW_INACTIVE;
  session.endReason = reason;
  session.pausedElapsedMs = 0;
  session.endedAtMs = nowMs;
  return true;
}

inline TwinSignalPreviewStatePacket twinsignalPreviewStatePacket(
    const TwinSignalPreviewSession& session,
    uint32_t nowMs,
    bool brakeInputEnabled
) {
  TwinSignalPreviewStatePacket packet{};
  packet.version = TWINSIGNAL_PREVIEW_PROTOCOL_VERSION;
  packet.state = session.state;
  packet.scenario = session.scenario;
  packet.endReason = session.endReason;
  packet.sequence = session.lastSequence;
  packet.elapsedMs = twinsignalPreviewElapsedMs(session, nowMs);
  packet.safetyFlags = brakeInputEnabled
      ? static_cast<uint8_t>(TS_PREVIEW_BRAKE_INPUT_ENABLED | TS_PREVIEW_BRAKE_ROAD_READY)
      : 0u;
  return packet;
}
