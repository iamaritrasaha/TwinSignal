// Transient hardware preview protocol and lifecycle.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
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
  bool hasEnded = false;
  TwinSignalRuntimeConfig config{};
};

#pragma pack(push, 1)
struct TwinSignalPreviewCommandPacket {
  uint8_t  version;
  uint8_t  action;
  uint8_t  scenario;
  uint16_t sequence;
  uint8_t  brightness;
  uint16_t leftPixelCount;
  uint16_t rightPixelCount;
  uint8_t  flags;
  uint16_t indicatorPeriodMs;
  uint16_t indicatorOnMs;
  uint16_t sweepDurationMs;
  uint16_t indicatorFadeMs;
  uint16_t brakeStrobeMs;
  uint16_t brakeStrobeStepMs;
  uint8_t  animationSpeedPct;
  uint8_t  indicatorEffect;
  uint8_t  brakeEffect;
  uint8_t  startupEffect;
  uint8_t  passEffect;
  TwinSignalRgb tailColor;
  TwinSignalRgb brakeColor;
  TwinSignalRgb leftIndicatorColor;
  TwinSignalRgb rightIndicatorColor;
  TwinSignalRgb passColor;
  TwinSignalRgb startupColor;
};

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

static_assert(sizeof(TwinSignalPreviewCommandPacket) == TWINSIGNAL_PREVIEW_COMMAND_BYTES,
              "Preview command packet must be 46 bytes");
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
  if (bytes == nullptr || length != TWINSIGNAL_PREVIEW_COMMAND_BYTES) return false;
  TwinSignalPreviewCommandPacket pkt{};
  memcpy(&pkt, bytes, sizeof(pkt));
  if (pkt.version != TWINSIGNAL_PREVIEW_PROTOCOL_VERSION ||
      pkt.action > TS_PREVIEW_KEEPALIVE ||
      pkt.scenario >= TWINSIGNAL_PREVIEW_SCENARIO_COUNT ||
      (pkt.flags & 0xF8u) != 0u) {
    return false;
  }

  TwinSignalRuntimeConfig cfg = baseConfig;
  cfg.brightness = pkt.brightness;
  cfg.leftPixelCount = pkt.leftPixelCount;
  cfg.rightPixelCount = pkt.rightPixelCount;
  cfg.leftReverseSweep = (pkt.flags & 0x01u) != 0u;
  cfg.rightReverseSweep = (pkt.flags & 0x02u) != 0u;
  cfg.runStartupAnimation = (pkt.flags & 0x04u) != 0u;
  cfg.indicatorPeriodMs = pkt.indicatorPeriodMs;
  cfg.indicatorOnMs = pkt.indicatorOnMs;
  cfg.sweepDurationMs = pkt.sweepDurationMs;
  cfg.indicatorFadeMs = pkt.indicatorFadeMs;
  cfg.brakeStrobeMs = pkt.brakeStrobeMs;
  cfg.brakeStrobeStepMs = pkt.brakeStrobeStepMs;
  cfg.animationSpeedPct = pkt.animationSpeedPct;
  cfg.indicatorEffect = pkt.indicatorEffect;
  cfg.brakeEffect = pkt.brakeEffect;
  cfg.startupEffect = pkt.startupEffect;
  cfg.passEffect = pkt.passEffect;
  cfg.tailColor = pkt.tailColor;
  cfg.brakeColor = pkt.brakeColor;
  cfg.leftIndicatorColor = pkt.leftIndicatorColor;
  cfg.rightIndicatorColor = pkt.rightIndicatorColor;
  cfg.passColor = pkt.passColor;
  cfg.startupColor = pkt.startupColor;

  if (!validateTwinSignalConfig(cfg)) return false;
  out.action = pkt.action;
  out.scenario = pkt.scenario;
  out.sequence = pkt.sequence;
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
      (session.hasEnded || session.endedAtMs != 0u) &&
      static_cast<uint32_t>(session.endedAtMs - receivedAtMs) < (static_cast<uint32_t>(TWINSIGNAL_PREVIEW_TIMEOUT_MS) * 2u)) {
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
      session.hasEnded = false;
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
        session.hasEnded = true;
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
  session.hasEnded = true;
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
