// TwinSignal BLE GATT server, callbacks, preview lifecycle, and command dispatcher
// SPDX-License-Identifier: Apache-2.0

#if defined(ARDUINO_ARCH_ESP32)

#include "twinsignal_ble_internal.h"
#include "twinsignal_custom_animation.h"
#include "twinsignal_custom_anim_store.h"
#include <esp_system.h>
#include <stdio.h>
#include <string.h>

namespace TwinSignalBle {
namespace detail {

std::atomic<bool> s_connected{false};
std::atomic<uint16_t> s_connHandle{BLE_HS_CONN_HANDLE_NONE};
std::atomic<bool> s_authSub{false};
NimBLECharacteristic* s_authStatusChar = nullptr;

namespace {

NimBLEServer* s_server = nullptr;
NimBLECharacteristic* s_liveChar = nullptr;
NimBLECharacteristic* s_diagChar = nullptr;
NimBLECharacteristic* s_cmdChar = nullptr;
NimBLECharacteristic* s_resChar = nullptr;
NimBLECharacteristic* s_snapChar = nullptr;
NimBLECharacteristic* s_capsChar = nullptr;
NimBLECharacteristic* s_identChar = nullptr;
NimBLECharacteristic* s_authChallengeChar = nullptr;
NimBLECharacteristic* s_authProofChar = nullptr;
NimBLECharacteristic* s_authDevicesChar = nullptr;
NimBLECharacteristic* s_lightingExtChar = nullptr;
NimBLECharacteristic* s_previewStateChar = nullptr;
NimBLECharacteristic* s_animationCapsChar = nullptr;
NimBLECharacteristic* s_animationStateChar = nullptr;

std::atomic<bool> s_liveSub{false};
std::atomic<bool> s_diagSub{false};
std::atomic<bool> s_resSub{false};
std::atomic<bool> s_previewSub{false};
std::atomic<bool> s_animationStateSub{false};

// Emits a characteristic notification only when the link is up, the central
// has subscribed to that characteristic, and a connection handle is known.
// Call sites keep their own setValue ordering; this guards only the notify.
void notifySubscribed(NimBLECharacteristic* characteristic,
                      const std::atomic<bool>& subscribed,
                      const void* data,
                      size_t length) {
  if (characteristic == nullptr ||
      !s_connected.load(std::memory_order_acquire) ||
      !subscribed.load(std::memory_order_acquire)) {
    return;
  }
  const uint16_t conn = s_connHandle.load(std::memory_order_acquire);
  if (conn == BLE_HS_CONN_HANDLE_NONE) return;
  characteristic->notify(reinterpret_cast<const uint8_t*>(data), length, conn);
}

std::atomic<bool> s_previewDisconnectPending{false};
std::atomic<bool> s_previewConnectionResetPending{false};
std::atomic<bool> s_animationDisconnectPending{false};
std::atomic<bool> s_telemetryRefreshPending{true};

TwinSignalPreviewSession s_previewSession;
bool s_previewBrakeInputEnabled = false;
TwinSignalAnimation::SequenceEngine s_animationEngine;
TwinSignalAnimation::UploadTransfer s_animationTransfer;
TwinSignalCustomAnimation::CustomAnimationEngine s_customAnimEngine;
TwinSignalCustomAnimation::CustomUploadTransfer s_customAnimTransfer;
TwinSignalCustomAnimation::EspPartitionFlashBackend s_customAnimFlash;
TwinSignalCustomAnimation::CustomAnimationStore s_customAnimStore;
uint8_t s_customAnimLibPayload[8]{};
bool s_hasCustomAnimLibPayload = false;
uint8_t s_customAnimLibScratch[TwinSignalCustomAnimation::MAX_PACKAGE_BYTES]{};
uint8_t s_animationLastError = 0u;
uint32_t s_lastAnimationStatusMs = 0u;

portMUX_TYPE s_queueMux = portMUX_INITIALIZER_UNLOCKED;
QueuedCmd s_cmdQueue[CMD_QUEUE_CAP]{};
size_t s_qHead = 0;
size_t s_qTail = 0;
size_t s_qCount = 0;
std::atomic<bool> s_queueFullPending{false};
uint16_t s_queueFullConn = BLE_HS_CONN_HANDLE_NONE;
uint8_t s_queueFullOpcode = 0;
uint32_t s_queueFullCounter = 0;

uint16_t s_liveSeq = 0;
uint16_t s_diagSeq = 0;
uint32_t s_lastLiveMs = 0;
uint32_t s_lastDiagMs = 0;
uint32_t s_lastAdvCheckMs = 0;

uint8_t animationResultStatus(TwinSignalAnimation::Result result) {
  using TwinSignalAnimation::Result;
  switch (result) {
    case Result::Ok: return TS_STATUS_OK;
    case Result::ChecksumMismatch: return TS_STATUS_CHECKSUM;
    case Result::IncompleteTransfer: return TS_STATUS_INCOMPLETE;
    case Result::TransferTimeout: return TS_STATUS_TIMEOUT;
    case Result::Busy: return TS_STATUS_BUSY;
    case Result::InvalidState: return TS_STATUS_INVALID_STATE;
    case Result::TransferMismatch: return TS_STATUS_INVALID_PARAM;
    case Result::InvalidChunk:
    case Result::InvalidPackage:
      return TS_STATUS_INVALID_PARAM;
    case Result::UnsupportedCapability:
      return TS_STATUS_UNSUPPORTED;
    case Result::UnsupportedVersion:
      return TS_STATUS_VERSION_MISMATCH;
  }
  return TS_STATUS_INVALID_PARAM;
}

void publishAnimationCapabilities() {
  if (!s_animationCapsChar) return;
  TwinSignalAnimationCapabilitiesPacket caps{};
  caps.version = 1u;
  caps.engineVersion = TwinSignalAnimation::ENGINE_VERSION;
  caps.packageVersion = TwinSignalAnimation::PACKAGE_VERSION;
  caps.headerBytes = TwinSignalAnimation::HEADER_BYTES;
  caps.maxPackageBytes = static_cast<uint16_t>(TwinSignalAnimation::MAX_PACKAGE_BYTES);
  caps.maxInstructions = TwinSignalAnimation::MAX_INSTRUCTIONS;
  caps.maxChunkBytes = TwinSignalAnimation::MAX_CHUNK_BYTES;
  caps.maxExecutionMs = TwinSignalAnimation::MAX_EXECUTION_MS;
  caps.supportedOpcodeMask = 0x1FFFu;
  caps.supportedPlaybackModes = 0x03u;
  caps.supportedChannels = TwinSignalAnimation::CHANNEL_BOTH;
  caps.minPixelsPerStrip = static_cast<uint8_t>(TWINSIGNAL_MIN_PIXELS);
  caps.maxPixelsPerStrip = static_cast<uint8_t>(TWINSIGNAL_MAX_PIXELS);
  caps.minAnimationBrightness = 0u;
  caps.maxAnimationBrightness = 255u;
  s_animationCapsChar->setValue(reinterpret_cast<const uint8_t*>(&caps), sizeof(caps));
}

void publishAnimationStatus(uint32_t nowMs, bool forceNotify = false) {
  if (!s_animationStateChar) return;
  TwinSignalAnimationStatusPacket status{};
  status.version = 1u;
  status.state = static_cast<uint8_t>(s_animationEngine.state());
  status.playbackMode = s_animationEngine.mode();
  status.transferActive = s_animationTransfer.active() ? 1u : 0u;
  status.sequenceId = s_animationEngine.sequenceId();
  status.instructionIndex = s_animationEngine.instructionIndex();
  status.instructionCount = s_animationEngine.instructionCount();
  status.elapsedMs = s_animationEngine.elapsedMs(nowMs);
  status.transferId = s_animationTransfer.active() ? s_animationTransfer.transferId() : 0u;
  status.lastError = s_animationLastError;
  TwinSignalAnimationStatusPacket comparable = status;
  comparable.elapsedMs = 0u;
  static TwinSignalAnimationStatusPacket lastStatus{};
  const bool stateChanged = memcmp(&comparable, &lastStatus, sizeof(comparable)) != 0;
  s_animationStateChar->setValue(reinterpret_cast<const uint8_t*>(&status), sizeof(status));
  const bool notify = forceNotify || stateChanged ||
                      static_cast<uint32_t>(nowMs - s_lastAnimationStatusMs) >= 1000u;
  if (notify) {
    notifySubscribed(s_animationStateChar, s_animationStateSub, &status, sizeof(status));
  }
  if (notify) s_lastAnimationStatusMs = nowMs;
  lastStatus = comparable;
}

void writeRgb3(uint8_t dst[3], const TwinSignalRgb& c) {
  dst[0] = c.r;
  dst[1] = c.g;
  dst[2] = c.b;
}

uint8_t previewAckPayload(uint32_t nowMs, uint8_t* out) {
  const TwinSignalPreviewStatePacket state = twinsignalPreviewStatePacket(
      s_previewSession, nowMs, s_previewBrakeInputEnabled);
  out[0] = state.version;
  out[1] = state.state;
  out[2] = state.scenario;
  out[3] = state.endReason;
  out[4] = static_cast<uint8_t>(state.sequence & 0xFFu);
  out[5] = static_cast<uint8_t>((state.sequence >> 8) & 0xFFu);
  out[6] = state.safetyFlags;
  out[7] = 0;
  return 8;
}

void publishPreviewState(uint32_t nowMs, bool notify) {
  if (!s_previewStateChar) return;
  const TwinSignalPreviewStatePacket state = twinsignalPreviewStatePacket(
      s_previewSession, nowMs, s_previewBrakeInputEnabled);
  s_previewStateChar->setValue(reinterpret_cast<const uint8_t*>(&state), sizeof(state));
  if (notify) {
    notifySubscribed(s_previewStateChar, s_previewSub, &state, sizeof(state));
  }
}

void sendResult(
    uint8_t opcode,
    uint32_t counter,
    uint8_t status,
    uint32_t rev,
    const uint8_t* payload = nullptr,
    uint8_t payloadLength = 0
) {
  TwinSignalConfigResultPacketV2 res{};
  res.version = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
  res.respondedOpcode = opcode;
  res.counter = counter;
  res.status = status;
  res.activeRevision = rev;
  res.payloadLength = payloadLength > sizeof(res.payload) ? sizeof(res.payload) : payloadLength;
  if (payload != nullptr && res.payloadLength > 0) {
    memcpy(res.payload, payload, res.payloadLength);
  }
  if (s_resChar) {
    s_resChar->setValue(reinterpret_cast<const uint8_t*>(&res), sizeof(res));
    notifySubscribed(s_resChar, s_resSub, &res, sizeof(res));
  }
}

void sendCommandResult(uint8_t opcode, uint32_t counter, uint8_t status, uint32_t rev, uint32_t nowMs) {
  if (opcode == TS_OP_HARDWARE_PREVIEW) {
    uint8_t payload[8] = {0};
    const uint8_t payloadLength = previewAckPayload(nowMs, payload);
    sendResult(opcode, counter, status, rev, payload, payloadLength);
  } else if ((opcode == TS_OP_ANIMATION_BEGIN || opcode == TS_OP_ANIMATION_CHUNK) &&
             status != TS_STATUS_UNAUTHORIZED) {
    uint8_t payload[8] = {0};
    s_animationTransfer.acknowledgement(payload);
    sendResult(opcode, counter, status, rev, payload, sizeof(payload));
  } else if (opcode >= TS_OP_ANIMATION_BEGIN && opcode <= TS_OP_ANIMATION_STATUS) {
    uint8_t payload[8] = {0};
    payload[0] = static_cast<uint8_t>(s_animationEngine.state());
    payload[1] = s_animationEngine.mode();
    payload[2] = s_animationTransfer.active() ? 1u : 0u;
    payload[3] = s_animationEngine.instructionIndex();
    TwinSignalAnimation::writeU32(payload + 4u, s_animationEngine.sequenceId());
    sendResult(opcode, counter, status, rev, payload, sizeof(payload));
  } else if ((opcode == TS_OP_CUSTOM_ANIM_BEGIN || opcode == TS_OP_CUSTOM_ANIM_DATA) &&
             status != TS_STATUS_UNAUTHORIZED) {
    uint8_t payload[8] = {0};
    s_customAnimTransfer.acknowledgement(payload);
    sendResult(opcode, counter, status, rev, payload, sizeof(payload));
  } else if (opcode >= TS_OP_CUSTOM_ANIM_BEGIN && opcode <= TS_OP_CUSTOM_ANIM_CANCEL) {
    uint8_t payload[8] = {0};
    payload[0] = static_cast<uint8_t>(s_customAnimEngine.state());
    payload[1] = s_customAnimEngine.presetCode();
    payload[2] = s_customAnimTransfer.active() ? 1u : 0u;
    payload[3] = s_customAnimEngine.currentPhaseIndex(nowMs);
    TwinSignalAnimation::writeU32(payload + 4u, s_customAnimEngine.crc32());
    sendResult(opcode, counter, status, rev, payload, sizeof(payload));
  } else if (opcode >= TS_OP_CUSTOM_ANIM_LIB_CAPACITY && opcode <= TS_OP_CUSTOM_ANIM_LIB_RENAME) {
    if (status != TS_STATUS_UNAUTHORIZED && s_hasCustomAnimLibPayload) {
      sendResult(opcode, counter, status, rev, s_customAnimLibPayload, sizeof(s_customAnimLibPayload));
    } else {
      sendResult(opcode, counter, status, rev);
    }
    s_hasCustomAnimLibPayload = false;
  } else {
    sendResult(opcode, counter, status, rev);
  }
}

void resetCommandQueue() {
  portENTER_CRITICAL(&s_queueMux);
  s_qHead = 0;
  s_qTail = 0;
  s_qCount = 0;
  s_queueFullPending.store(false, std::memory_order_release);
  s_queueFullConn = BLE_HS_CONN_HANDLE_NONE;
  s_queueFullOpcode = 0;
  s_queueFullCounter = 0;
  portEXIT_CRITICAL(&s_queueMux);
}

// --- Typed config/preview command handlers ----------------------------------
uint8_t handleCmdSetBrightness(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  TwinSignalSetBrightnessPayload req{};
  memcpy(&req, payload, sizeof(req));
  if (req.brightness < TWINSIGNAL_MIN_BRIGHTNESS) return TS_STATUS_INVALID_PARAM;
  ctx.cfg.brightness = req.brightness;
  ctx.changed = true;
  return TS_STATUS_OK;
}

uint8_t handleCmdSetStripConfig(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  TwinSignalSetStripConfigPayload req{};
  memcpy(&req, payload, sizeof(req));
  TwinSignalRuntimeConfig next = ctx.cfg;
  const bool rev = (req.reverseSweep != 0u);
  if (req.side == 0u) {
    next.leftPixelCount = req.pixelCount;
    next.leftReverseSweep = rev;
  } else if (req.side == 1u) {
    next.rightPixelCount = req.pixelCount;
    next.rightReverseSweep = rev;
  } else {
    return TS_STATUS_INVALID_PARAM;
  }
  if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
  ctx.cfg = next;
  ctx.changed = true;
  return TS_STATUS_OK;
}

uint8_t handleCmdSetIndicatorTime(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  TwinSignalSetIndicatorTimePayload req{};
  memcpy(&req, payload, sizeof(req));
  TwinSignalRuntimeConfig next = ctx.cfg;
  next.indicatorPeriodMs = req.indicatorPeriodMs;
  next.indicatorOnMs = req.indicatorOnMs;
  next.sweepDurationMs = req.sweepDurationMs;
  next.indicatorFadeMs = req.indicatorFadeMs;
  if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
  ctx.cfg = next;
  ctx.changed = true;
  return TS_STATUS_OK;
}

uint8_t handleCmdSetBrakeStrobe(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  TwinSignalSetBrakeStrobePayload req{};
  memcpy(&req, payload, sizeof(req));
  TwinSignalRuntimeConfig next = ctx.cfg;
  next.brakeStrobeMs = req.brakeStrobeMs;
  next.brakeStrobeStepMs = req.brakeStrobeStepMs;
  if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
  ctx.cfg = next;
  ctx.changed = true;
  return TS_STATUS_OK;
}

uint8_t handleCmdSetStartupOptions(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  TwinSignalSetStartupOptionsPayload req{};
  memcpy(&req, payload, sizeof(req));
  if (req.runStartupAnimation > 1u || req.skipStartupOnBrake > 1u) {
    return TS_STATUS_INVALID_PARAM;
  }
  ctx.cfg.runStartupAnimation = (req.runStartupAnimation != 0u);
  ctx.cfg.skipStartupOnBrake = (req.skipStartupOnBrake != 0u);
  ctx.changed = true;
  return TS_STATUS_OK;
}

uint8_t handleCmdSetRgbConfig(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  TwinSignalSetRgbPayload req{};
  memcpy(&req, payload, sizeof(req));
  TwinSignalRuntimeConfig next = ctx.cfg;
  next.tailColor = req.tailColor;
  next.brakeColor = req.brakeColor;
  next.leftIndicatorColor = req.leftIndicatorColor;
  next.rightIndicatorColor = req.rightIndicatorColor;
  next.passColor = req.passColor;
  next.startupColor = req.startupColor;
  if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
  ctx.cfg = next;
  ctx.changed = true;
  return TS_STATUS_OK;
}

uint8_t handleCmdSetAnimationConfig(const uint8_t* payload, uint16_t, CommandContext& ctx) {
  TwinSignalSetAnimPayload req{};
  memcpy(&req, payload, sizeof(req));
  TwinSignalRuntimeConfig next = ctx.cfg;
  next.animationSpeedPct = req.animationSpeedPct;
  next.indicatorEffect = req.indicatorEffect;
  next.brakeEffect = req.brakeEffect;
  next.startupEffect = req.startupEffect;
  next.passEffect = req.passEffect;
  if (!validateTwinSignalConfig(next)) return TS_STATUS_INVALID_PARAM;
  ctx.cfg = next;
  ctx.changed = true;
  return TS_STATUS_OK;
}

uint8_t handleCmdHardwarePreview(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  if (plen == 0u) return TS_STATUS_INVALID_PARAM;
  if (payload[0] != TWINSIGNAL_PREVIEW_PROTOCOL_VERSION) return TS_STATUS_VERSION_MISMATCH;
  if (plen != TWINSIGNAL_PREVIEW_COMMAND_BYTES) return TS_STATUS_INVALID_PARAM;

  TwinSignalPreviewCommand previewCommand{};
  if (!twinsignalDecodePreviewCommand(payload, plen, ctx.cfg, previewCommand)) {
    return TS_STATUS_INVALID_PARAM;
  }
  bool previewConfigChanged = false;
  bool previewStateChanged = false;
  const uint8_t status = twinsignalApplyPreviewCommand(
      s_previewSession,
      previewCommand,
      ctx.nowMs,
      ctx.receivedAtMs,
      ctx.brakeActive,
      ctx.leftActive,
      ctx.rightActive,
      previewConfigChanged,
      previewStateChanged
  );
  if (previewConfigChanged && ctx.onConfigApplied) {
    ctx.onConfigApplied(twinsignalEffectiveRuntimeConfig(s_previewSession, ctx.cfg));
  }
  publishPreviewState(ctx.nowMs, previewStateChanged || status != TS_STATUS_OK);
  return status;
}

bool isAnimationCommand(uint8_t opcode) {
  return opcode >= TS_OP_ANIMATION_BEGIN && opcode <= TS_OP_ANIMATION_STATUS;
}

uint8_t handleAnimationCommand(
    uint8_t opcode,
    const uint8_t* payload,
    uint16_t plen,
    CommandContext& ctx
) {
  if (opcode != TS_OP_ANIMATION_STATUS && !ctx.isOwnerSession) {
    return TS_STATUS_UNAUTHORIZED;
  }

  TwinSignalAnimation::Result result = TwinSignalAnimation::Result::Ok;
  switch (opcode) {
    case TS_OP_ANIMATION_BEGIN:
      if (plen != 8u) return TS_STATUS_INVALID_PARAM;
      result = s_animationTransfer.begin(
          readU32(payload), readU16(payload + 4u), readU16(payload + 6u), ctx.nowMs);
      break;
    case TS_OP_ANIMATION_CHUNK:
      if (plen < 7u) return TS_STATUS_INVALID_PARAM;
      result = s_animationTransfer.chunk(
          readU32(payload), readU16(payload + 4u), payload + 6u, plen - 6u, ctx.nowMs);
      break;
    case TS_OP_ANIMATION_COMMIT:
      if (plen != 4u) return TS_STATUS_INVALID_PARAM;
      result = s_animationTransfer.finalize(readU32(payload), s_animationEngine);
      break;
    case TS_OP_ANIMATION_START:
      if (plen != 4u) return TS_STATUS_INVALID_PARAM;
      result = s_animationEngine.start(readU32(payload), ctx.nowMs);
      if (result == TwinSignalAnimation::Result::Ok) {
        s_customAnimEngine.stop(ctx.nowMs);
      }
      break;
    case TS_OP_ANIMATION_STOP:
      if (plen != 0u) return TS_STATUS_INVALID_PARAM;
      s_animationEngine.stop(ctx.nowMs);
      result = TwinSignalAnimation::Result::Ok;
      break;
    case TS_OP_ANIMATION_STATUS:
      if (plen != 0u) return TS_STATUS_INVALID_PARAM;
      return TS_STATUS_OK;
    default:
      return TS_STATUS_UNSUPPORTED;
  }

  const uint8_t status = animationResultStatus(result);
  s_animationLastError = (status == TS_STATUS_OK) ? 0u : status;
  publishAnimationStatus(ctx.nowMs, true);
  return status;
}

uint8_t storeResultStatus(TwinSignalCustomAnimation::StoreResult result) {
  using TwinSignalCustomAnimation::StoreResult;
  switch (result) {
    case StoreResult::Ok: return TS_STATUS_OK;
    case StoreResult::InvalidParam:
    case StoreResult::InvalidPackage:
    case StoreResult::DuplicateId:
      return TS_STATUS_INVALID_PARAM;
    case StoreResult::ChecksumMismatch:
      return TS_STATUS_CHECKSUM;
    case StoreResult::NotFound:
      return TS_STATUS_INVALID_STATE;
    case StoreResult::Unavailable:
    case StoreResult::StorageFull:
    case StoreResult::CorruptRecord:
    case StoreResult::StorageError:
      return TS_STATUS_STORAGE_ERROR;
  }
  return TS_STATUS_STORAGE_ERROR;
}

bool isCustomAnimationCommand(uint8_t opcode) {
  return opcode >= TS_OP_CUSTOM_ANIM_BEGIN && opcode <= TS_OP_CUSTOM_ANIM_LIB_RENAME;
}

// Per-opcode handlers for the custom animation library commands. Each keeps
// its original validation order, status codes, and payload layout; the
// dispatcher below only clears the reply buffer and routes.
uint8_t libCmdCapacity(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  (void)payload;
  (void)ctx;
  using namespace TwinSignalCustomAnimation;
  if (plen != 0u) return TS_STATUS_INVALID_PARAM;
  const uint8_t pbFlags =
      (s_customAnimEngine.state() == PlaybackState::Running ? LIB_PLAYBACK_FLAG_PLAYING : 0u) |
      (s_customAnimEngine.loop() ? LIB_PLAYBACK_FLAG_LOOP : 0u) |
      (s_customAnimStore.autoPlayOnBoot() ? LIB_PLAYBACK_FLAG_BOOT_RESTORE : 0u) |
      (s_customAnimEngine.state() == PlaybackState::Completed ? LIB_PLAYBACK_FLAG_COMPLETED : 0u);
  s_customAnimLibPayload[0] = 1u;
  s_customAnimLibPayload[1] = s_customAnimStore.isReady() ? 1u : 0u;
  s_customAnimLibPayload[2] = s_customAnimStore.totalSlots();
  s_customAnimLibPayload[3] = s_customAnimStore.usedSlots();
  s_customAnimLibPayload[4] = s_customAnimStore.selectedSlot();
  s_customAnimLibPayload[5] = pbFlags;
  s_customAnimLibPayload[6] = static_cast<uint8_t>(MAX_PACKAGE_BYTES / 16u);
  s_customAnimLibPayload[7] = s_customAnimStore.corruptSlots();
  s_hasCustomAnimLibPayload = true;
  return TS_STATUS_OK;
}

uint8_t libCmdList(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  (void)ctx;
  using namespace TwinSignalCustomAnimation;
  if (plen != sizeof(TwinSignalCustomAnimLibListPayload)) return TS_STATUS_INVALID_PARAM;
  if (!s_customAnimStore.isReady()) return TS_STATUS_STORAGE_ERROR;
  if (payload[0] != 0u) return TS_STATUS_INVALID_PARAM;
  s_customAnimLibPayload[0] = s_customAnimStore.totalSlots();
  s_customAnimLibPayload[1] = s_customAnimStore.usedSlots();
  s_customAnimLibPayload[2] = s_customAnimStore.selectedSlot();
  s_customAnimLibPayload[3] = s_customAnimStore.corruptSlots();
  TwinSignalAnimation::writeU16(s_customAnimLibPayload + 4u, s_customAnimStore.occupiedMask());
  TwinSignalAnimation::writeU16(s_customAnimLibPayload + 6u, s_customAnimStore.corruptMask());
  s_hasCustomAnimLibPayload = true;
  return TS_STATUS_OK;
}

uint8_t libCmdMeta(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  (void)ctx;
  using namespace TwinSignalCustomAnimation;
  if (plen != sizeof(TwinSignalCustomAnimLibMetaPayload)) return TS_STATUS_INVALID_PARAM;
  if (!s_customAnimStore.isReady()) return TS_STATUS_STORAGE_ERROR;
  const uint8_t slotIdx = payload[0];
  const uint8_t chunkIdx = payload[1];
  const SlotMetadata* meta = s_customAnimStore.slot(slotIdx);
  if (meta == nullptr || chunkIdx > 6u) return TS_STATUS_INVALID_PARAM;
  if (chunkIdx == 0u) {
    const uint8_t flags =
        (meta->occupied ? 0x01u : 0x00u) |
        (meta->loop ? 0x02u : 0x00u) |
        (s_customAnimStore.selectedSlot() == slotIdx ? 0x04u : 0x00u) |
        (meta->corrupt ? 0x08u : 0x00u) |
        static_cast<uint8_t>((meta->schemaVersion & 0x0Fu) << 4u);
    s_customAnimLibPayload[0] = slotIdx;
    s_customAnimLibPayload[1] = flags;
    TwinSignalAnimation::writeU16(s_customAnimLibPayload + 2u, meta->pkgLength);
    TwinSignalAnimation::writeU32(s_customAnimLibPayload + 4u, meta->pkgCrc32);
  } else if (chunkIdx == 1u) {
    memcpy(s_customAnimLibPayload, meta->animId, 8u);
  } else if (chunkIdx == 2u) {
    memcpy(s_customAnimLibPayload, meta->animId + 8u, 8u);
  } else if (chunkIdx == 3u) {
    memcpy(s_customAnimLibPayload, meta->name, 8u);
  } else if (chunkIdx == 4u) {
    memcpy(s_customAnimLibPayload, meta->name + 8u, 8u);
  } else if (chunkIdx == 5u) {
    memcpy(s_customAnimLibPayload, meta->name + 16u, 8u);
  } else {
    s_customAnimLibPayload[0] = meta->nameLen;
    s_customAnimLibPayload[1] = meta->presetCode;
    TwinSignalAnimation::writeU16(s_customAnimLibPayload + 2u, meta->totalDurationMs);
    TwinSignalAnimation::writeU32(s_customAnimLibPayload + 4u, meta->updatedEpochSec);
  }
  s_hasCustomAnimLibPayload = true;
  return TS_STATUS_OK;
}

uint8_t libCmdSave(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  using namespace TwinSignalCustomAnimation;
  if (plen != sizeof(TwinSignalCustomAnimLibSavePayload)) return TS_STATUS_INVALID_PARAM;
  if (!s_customAnimStore.isReady()) return TS_STATUS_STORAGE_ERROR;
  TwinSignalCustomAnimLibSavePayload req{};
  memcpy(&req, payload, sizeof(req));
  if (req.nameLen == 0u || req.nameLen > LIB_NAME_MAX_BYTES) {
    return TS_STATUS_INVALID_PARAM;
  }

  const uint8_t* srcBytes = nullptr;
  uint16_t srcLen = 0u;
  if (req.transferId != 0u) {
    if (!s_customAnimTransfer.active()) return TS_STATUS_INVALID_STATE;
    if (req.transferId != s_customAnimTransfer.transferId()) return TS_STATUS_INVALID_PARAM;
    if (!s_customAnimTransfer.isCompleteFor(req.transferId)) return TS_STATUS_INCOMPLETE;
    srcBytes = s_customAnimTransfer.stagedBytes();
    srcLen = s_customAnimTransfer.stagedLength();
  } else {
    srcBytes = s_customAnimEngine.activeRawBytes();
    srcLen = static_cast<uint16_t>(s_customAnimEngine.activeRawLength());
    if (srcBytes == nullptr || srcLen < MIN_PACKAGE_BYTES) {
      return TS_STATUS_INVALID_STATE;
    }
  }

  Package checkPkg{};
  const Result parseRes = parsePackage(srcBytes, srcLen, checkPkg);
  if (parseRes != Result::Ok) {
    if (req.transferId != 0u) s_customAnimTransfer.finish();
    return animationResultStatus(parseRes);
  }
  if (req.expectedCrc32 != 0u && checkPkg.crc32 != req.expectedCrc32) {
    if (req.transferId != 0u) s_customAnimTransfer.finish();
    return TS_STATUS_CHECKSUM;
  }

  const bool activateAfterSave = (req.flags & 0x01u) != 0u;
  const bool loop = (req.flags & 0x02u) != 0u;
  const bool autoPlayOnBoot = (req.flags & 0x04u) != 0u;

  SaveOutcome outcome{};
  const StoreResult saveRes = s_customAnimStore.saveAnimation(
      req.animId,
      req.name,
      req.nameLen,
      srcBytes,
      srcLen,
      req.slotHint,
      loop,
      req.updatedEpochSec,
      outcome);
  if (saveRes != StoreResult::Ok) {
    if (saveRes == StoreResult::ChecksumMismatch || saveRes == StoreResult::InvalidPackage) {
      if (req.transferId != 0u) s_customAnimTransfer.finish();
    }
    return storeResultStatus(saveRes);
  }

  bool activated = false;
  if (activateAfterSave) {
    const bool suppress = !TwinSignalAnimation::canRenderDecorative(
        ctx.brakeActive,
        ctx.leftActive,
        ctx.rightActive,
        false,
        s_previewSession.state != TS_PREVIEW_INACTIVE);
    if (s_customAnimEngine.commitAndActivate(srcBytes, srcLen, ctx.nowMs, suppress, loop) ==
        Result::Ok) {
      s_animationEngine.stop(ctx.nowMs);
      activated = true;
    }
  }
  // The control block must always describe the animation that is actually
  // playing: track every activation (with or without boot persistence),
  // otherwise LIB_CAPACITY reports a stale selectedSlot, the phone library
  // disagrees with the controller, and a later reboot restores an older
  // animation instead of the one the user last activated.
  if (activated || autoPlayOnBoot) {
    const uint8_t pbFlags = static_cast<uint8_t>(
        (loop ? LIB_PLAYBACK_FLAG_LOOP : 0u) |
        (autoPlayOnBoot ? LIB_PLAYBACK_FLAG_BOOT_RESTORE : 0u));
    if (s_customAnimStore.setSelected(outcome.slotIndex, pbFlags) != StoreResult::Ok) {
      if (req.transferId != 0u) s_customAnimTransfer.finish();
      return TS_STATUS_STORAGE_ERROR;
    }
  }
  if (req.transferId != 0u) {
    s_customAnimTransfer.finish();
  }

  Serial.printf(
      "TSLIB save slot=%u len=%u crc=0x%08X verified=%u identical=%u activated=%u sel=%u\r\n",
      static_cast<unsigned>(outcome.slotIndex),
      static_cast<unsigned>(outcome.pkgLength),
      static_cast<unsigned>(outcome.pkgCrc32),
      outcome.readbackVerified ? 1u : 0u,
      outcome.skippedIdentical ? 1u : 0u,
      activated ? 1u : 0u,
      static_cast<unsigned>(s_customAnimStore.selectedSlot()));

  s_customAnimLibPayload[0] = outcome.slotIndex;
  s_customAnimLibPayload[1] = static_cast<uint8_t>(
      0x01u |
      (outcome.readbackVerified ? 0x02u : 0x00u) |
      (activated ? 0x04u : 0x00u) |
      (outcome.skippedIdentical ? 0x08u : 0x00u));
  TwinSignalAnimation::writeU16(s_customAnimLibPayload + 2u, outcome.pkgLength);
  TwinSignalAnimation::writeU32(s_customAnimLibPayload + 4u, outcome.pkgCrc32);
  s_hasCustomAnimLibPayload = true;
  return TS_STATUS_OK;
}

uint8_t libCmdVerify(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  (void)ctx;
  using namespace TwinSignalCustomAnimation;
  if (plen != sizeof(TwinSignalCustomAnimLibSlotPayload)) return TS_STATUS_INVALID_PARAM;
  if (!s_customAnimStore.isReady()) return TS_STATUS_STORAGE_ERROR;
  const uint8_t slotIdx = payload[0];
  if (slotIdx >= s_customAnimStore.totalSlots()) return TS_STATUS_INVALID_PARAM;
  VerifyOutcome v{};
  const StoreResult res = s_customAnimStore.verifySlot(slotIdx, v);
  const bool matchesRam = v.tsanParseOk && s_customAnimEngine.loaded() &&
                          s_customAnimEngine.crc32() == v.pkgCrc32;
  s_customAnimLibPayload[0] = slotIdx;
  s_customAnimLibPayload[1] = static_cast<uint8_t>(
      (v.occupied ? 0x01u : 0x00u) |
      (v.recordCrcOk ? 0x02u : 0x00u) |
      (v.tsanParseOk ? 0x04u : 0x00u) |
      (matchesRam ? 0x08u : 0x00u));
  TwinSignalAnimation::writeU16(s_customAnimLibPayload + 2u, v.pkgLength);
  TwinSignalAnimation::writeU32(s_customAnimLibPayload + 4u, v.pkgCrc32);
  s_hasCustomAnimLibPayload = true;
  return storeResultStatus(res);
}

uint8_t libCmdSelect(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  using namespace TwinSignalCustomAnimation;
  if (plen != sizeof(TwinSignalCustomAnimLibSelectPayload)) return TS_STATUS_INVALID_PARAM;
  if (!s_customAnimStore.isReady()) return TS_STATUS_STORAGE_ERROR;
  TwinSignalCustomAnimLibSelectPayload req{};
  memcpy(&req, payload, sizeof(req));
  const bool persist = (req.playbackFlags & LIB_PLAYBACK_FLAG_BOOT_RESTORE) != 0u;
  if (req.action == TS_CUSTOM_ANIM_ACTION_STOP) {
    s_customAnimEngine.stop(ctx.nowMs);
    if (req.slotIndex == 0xFFu || persist) {
      s_customAnimStore.setSelected(0xFFu, 0u);
    }
  } else if (req.action == TS_CUSTOM_ANIM_ACTION_PLAY_ONCE ||
             req.action == TS_CUSTOM_ANIM_ACTION_PLAY_LOOP) {
    uint16_t pkgLen = 0u;
    const StoreResult readRes = s_customAnimStore.readPackage(
        req.slotIndex, s_customAnimLibScratch, sizeof(s_customAnimLibScratch), pkgLen);
    if (readRes != StoreResult::Ok) return storeResultStatus(readRes);
    const bool loop = (req.action == TS_CUSTOM_ANIM_ACTION_PLAY_LOOP);
    const bool suppress = !TwinSignalAnimation::canRenderDecorative(
        ctx.brakeActive,
        ctx.leftActive,
        ctx.rightActive,
        false,
        s_previewSession.state != TS_PREVIEW_INACTIVE);
    const Result actRes = s_customAnimEngine.commitAndActivate(
        s_customAnimLibScratch, pkgLen, ctx.nowMs, suppress, loop);
    if (actRes != Result::Ok) return animationResultStatus(actRes);
    s_animationEngine.stop(ctx.nowMs);
    // Track the activated animation as the store selection even when the
    // caller did not request boot persistence (see the SAVE handler note).
    {
      const uint8_t pb = static_cast<uint8_t>(
          (loop ? LIB_PLAYBACK_FLAG_LOOP : 0u) |
          (persist ? LIB_PLAYBACK_FLAG_BOOT_RESTORE : 0u));
      if (s_customAnimStore.setSelected(req.slotIndex, pb) != StoreResult::Ok) {
        return TS_STATUS_STORAGE_ERROR;
      }
    }
    Serial.printf(
        "TSLIB select slot=%u action=%u loop=%u boot=%u state=%u crc=0x%08X\r\n",
        static_cast<unsigned>(req.slotIndex),
        static_cast<unsigned>(req.action),
        loop ? 1u : 0u,
        persist ? 1u : 0u,
        static_cast<unsigned>(s_customAnimEngine.state()),
        static_cast<unsigned>(s_customAnimEngine.crc32()));
  } else if (req.action == TS_CUSTOM_ANIM_ACTION_SELECT_PERSIST_ONLY) {
    if (req.slotIndex != 0xFFu) {
      VerifyOutcome v{};
      const StoreResult vr = s_customAnimStore.verifySlot(req.slotIndex, v);
      if (vr != StoreResult::Ok || !v.occupied || !v.tsanParseOk) {
        return (vr == StoreResult::Ok) ? TS_STATUS_INVALID_STATE : storeResultStatus(vr);
      }
    }
    const StoreResult selRes = s_customAnimStore.setSelected(req.slotIndex, req.playbackFlags);
    if (selRes != StoreResult::Ok) return storeResultStatus(selRes);
  } else {
    return TS_STATUS_INVALID_PARAM;
  }

  s_customAnimLibPayload[0] = static_cast<uint8_t>(s_customAnimEngine.state());
  s_customAnimLibPayload[1] = s_customAnimEngine.presetCode();
  s_customAnimLibPayload[2] = s_customAnimStore.selectedSlot();
  s_customAnimLibPayload[3] = static_cast<uint8_t>(
      (s_customAnimEngine.loop() ? LIB_PLAYBACK_FLAG_LOOP : 0u) |
      (s_customAnimStore.autoPlayOnBoot() ? LIB_PLAYBACK_FLAG_BOOT_RESTORE : 0u) |
      (s_customAnimTransfer.active() ? 0x04u : 0x00u));
  TwinSignalAnimation::writeU32(s_customAnimLibPayload + 4u, s_customAnimEngine.crc32());
  s_hasCustomAnimLibPayload = true;
  return TS_STATUS_OK;
}

uint8_t libCmdDelete(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  using namespace TwinSignalCustomAnimation;
  if (plen != sizeof(TwinSignalCustomAnimLibSlotPayload)) return TS_STATUS_INVALID_PARAM;
  if (!s_customAnimStore.isReady()) return TS_STATUS_STORAGE_ERROR;
  const uint8_t slotIdx = payload[0];
  bool deleted = false;
  uint32_t prevCrc = 0u;
  const StoreResult delRes = s_customAnimStore.deleteSlot(slotIdx, deleted, prevCrc);
  if (delRes != StoreResult::Ok) return storeResultStatus(delRes);
  if (deleted && prevCrc != 0u && s_customAnimEngine.loaded() &&
      s_customAnimEngine.crc32() == prevCrc) {
    s_customAnimEngine.stop(ctx.nowMs);
  }
  s_customAnimLibPayload[0] = slotIdx;
  s_customAnimLibPayload[1] = deleted ? 1u : 0u;
  s_customAnimLibPayload[2] = s_customAnimStore.usedSlots();
  s_customAnimLibPayload[3] = s_customAnimStore.selectedSlot();
  TwinSignalAnimation::writeU32(s_customAnimLibPayload + 4u, prevCrc);
  s_hasCustomAnimLibPayload = true;
  return TS_STATUS_OK;
}

uint8_t libCmdRename(const uint8_t* payload, uint16_t plen, CommandContext& ctx) {
  (void)ctx;
  using namespace TwinSignalCustomAnimation;
  if (plen != sizeof(TwinSignalCustomAnimLibRenamePayload)) return TS_STATUS_INVALID_PARAM;
  if (!s_customAnimStore.isReady()) return TS_STATUS_STORAGE_ERROR;
  TwinSignalCustomAnimLibRenamePayload req{};
  memcpy(&req, payload, sizeof(req));
  const StoreResult renRes = s_customAnimStore.renameSlot(
      req.slotIndex, req.name, req.nameLen, req.updatedEpochSec);
  if (renRes != StoreResult::Ok) return storeResultStatus(renRes);
  const SlotMetadata* meta = s_customAnimStore.slot(req.slotIndex);
  s_customAnimLibPayload[0] = req.slotIndex;
  s_customAnimLibPayload[1] = meta ? meta->nameLen : 0u;
  TwinSignalAnimation::writeU16(s_customAnimLibPayload + 2u, meta ? meta->pkgLength : 0u);
  TwinSignalAnimation::writeU32(s_customAnimLibPayload + 4u, meta ? meta->pkgCrc32 : 0u);
  s_hasCustomAnimLibPayload = true;
  return TS_STATUS_OK;
}

uint8_t handleCustomAnimationLibCommand(
    uint8_t opcode,
    const uint8_t* payload,
    uint16_t plen,
    CommandContext& ctx
) {
  memset(s_customAnimLibPayload, 0, sizeof(s_customAnimLibPayload));
  s_hasCustomAnimLibPayload = false;

  switch (opcode) {
    case TS_OP_CUSTOM_ANIM_LIB_CAPACITY: return libCmdCapacity(payload, plen, ctx);
    case TS_OP_CUSTOM_ANIM_LIB_LIST: return libCmdList(payload, plen, ctx);
    case TS_OP_CUSTOM_ANIM_LIB_META: return libCmdMeta(payload, plen, ctx);
    case TS_OP_CUSTOM_ANIM_LIB_SAVE: return libCmdSave(payload, plen, ctx);
    case TS_OP_CUSTOM_ANIM_LIB_VERIFY: return libCmdVerify(payload, plen, ctx);
    case TS_OP_CUSTOM_ANIM_LIB_SELECT: return libCmdSelect(payload, plen, ctx);
    case TS_OP_CUSTOM_ANIM_LIB_DELETE: return libCmdDelete(payload, plen, ctx);
    case TS_OP_CUSTOM_ANIM_LIB_RENAME: return libCmdRename(payload, plen, ctx);
    default: return TS_STATUS_UNSUPPORTED;
  }
}

uint8_t handleCustomAnimationCommand(
    uint8_t opcode,
    const uint8_t* payload,
    uint16_t plen,
    CommandContext& ctx
) {
  if (!ctx.isOwnerSession) {
    return TS_STATUS_UNAUTHORIZED;
  }
  if (opcode >= TS_OP_CUSTOM_ANIM_LIB_CAPACITY && opcode <= TS_OP_CUSTOM_ANIM_LIB_RENAME) {
    const uint8_t status = handleCustomAnimationLibCommand(opcode, payload, plen, ctx);
    s_animationLastError = (status == TS_STATUS_OK) ? 0u : status;
    return status;
  }

  TwinSignalAnimation::Result result = TwinSignalAnimation::Result::Ok;
  switch (opcode) {
    case TS_OP_CUSTOM_ANIM_BEGIN:
      if (plen != sizeof(TwinSignalCustomAnimBeginPayload)) return TS_STATUS_INVALID_PARAM;
      result = s_customAnimTransfer.begin(
          readU16(payload), readU16(payload + 2u), readU16(payload + 4u), ctx.nowMs);
      break;
    case TS_OP_CUSTOM_ANIM_DATA:
      if (plen <= sizeof(TwinSignalCustomAnimDataHeader)) return TS_STATUS_INVALID_PARAM;
      result = s_customAnimTransfer.data(
          readU16(payload),
          readU16(payload + 2u),
          payload + sizeof(TwinSignalCustomAnimDataHeader),
          plen - sizeof(TwinSignalCustomAnimDataHeader),
          ctx.nowMs);
      break;
    case TS_OP_CUSTOM_ANIM_COMMIT: {
      if (plen != sizeof(TwinSignalCustomAnimCommitPayload)) return TS_STATUS_INVALID_PARAM;
      const bool suppress = !TwinSignalAnimation::canRenderDecorative(
          ctx.brakeActive,
          ctx.leftActive,
          ctx.rightActive,
          false,
          s_previewSession.state != TS_PREVIEW_INACTIVE);
      result = s_customAnimTransfer.commit(
          readU16(payload), s_customAnimEngine, ctx.nowMs, suppress);
      if (result == TwinSignalAnimation::Result::Ok) {
        s_animationEngine.stop(ctx.nowMs);
      }
      break;
    }
    case TS_OP_CUSTOM_ANIM_CANCEL:
      if (plen != 0u) return TS_STATUS_INVALID_PARAM;
      s_customAnimTransfer.cancel();
      result = TwinSignalAnimation::Result::Ok;
      break;
    default:
      return TS_STATUS_UNSUPPORTED;
  }

  const uint8_t status = animationResultStatus(result);
  s_animationLastError = (status == TS_STATUS_OK) ? 0u : status;
  return status;
}

uint8_t handleCmdSaveConfig(const uint8_t*, uint16_t, CommandContext& ctx) {
  if (!saveConfigToNvs(ctx.cfg)) return TS_STATUS_STORAGE_ERROR;
  s_nvsLoaded.store(true, std::memory_order_release);
  return TS_STATUS_OK;
}

uint8_t handleCmdRestoreDefaults(const uint8_t*, uint16_t, CommandContext& ctx) {
  // Preserve the monotonic revision: the command loop increments it after
  // changed=true, so a restore must not reset it via the fresh config.
  const uint32_t keepRevision = ctx.cfg.configRevision;
  ctx.cfg = makeRestoreDefaultsConfig();
  ctx.cfg.configRevision = keepRevision;
  ctx.changed = true;
  if (!saveConfigToNvs(ctx.cfg)) return TS_STATUS_STORAGE_ERROR;
  s_nvsLoaded.store(true, std::memory_order_release);
  return TS_STATUS_OK;
}

using CommandHandlerFn = uint8_t (*)(const uint8_t* payload, uint16_t plen, CommandContext& ctx);

struct CommandDispatchEntry {
  uint8_t opcode;
  uint16_t minPayloadLen;
  uint16_t maxPayloadLen;
  bool requiresOwner;
  CommandHandlerFn handler;
};

constexpr CommandDispatchEntry kCommandTable[] = {
  {TS_OP_SET_BRIGHTNESS,       sizeof(TwinSignalSetBrightnessPayload),     sizeof(TwinSignalSetBrightnessPayload),     false, handleCmdSetBrightness},
  {TS_OP_SET_STRIP_CONFIG,     sizeof(TwinSignalSetStripConfigPayload),    sizeof(TwinSignalSetStripConfigPayload),    false, handleCmdSetStripConfig},
  {TS_OP_SET_INDICATOR_TIME,   sizeof(TwinSignalSetIndicatorTimePayload),  sizeof(TwinSignalSetIndicatorTimePayload),  false, handleCmdSetIndicatorTime},
  {TS_OP_SET_BRAKE_STROBE,     sizeof(TwinSignalSetBrakeStrobePayload),    sizeof(TwinSignalSetBrakeStrobePayload),    false, handleCmdSetBrakeStrobe},
  {TS_OP_SET_STARTUP_OPTIONS,  sizeof(TwinSignalSetStartupOptionsPayload), sizeof(TwinSignalSetStartupOptionsPayload), false, handleCmdSetStartupOptions},
  {TS_OP_SET_RGB_CONFIG,       sizeof(TwinSignalSetRgbPayload),            sizeof(TwinSignalSetRgbPayload),            false, handleCmdSetRgbConfig},
  {TS_OP_SET_ANIMATION_CONFIG, sizeof(TwinSignalSetAnimPayload),           sizeof(TwinSignalSetAnimPayload),           false, handleCmdSetAnimationConfig},
  {TS_OP_SAVE_CONFIG,          0u,                                         0u,                                         false, handleCmdSaveConfig},
  {TS_OP_RESTORE_DEFAULTS,     0u,                                         0u,                                         false, handleCmdRestoreDefaults},
  {TS_OP_SET_ENROLLMENT_WIN,   sizeof(TwinSignalSetModePayload),           sizeof(TwinSignalSetModePayload),           true,  handleCmdSetEnrollmentWindow},
  {TS_OP_REVOKE_DEVICE,        TWINSIGNAL_AUTH_CLIENT_ID_BYTES,            TWINSIGNAL_AUTH_CLIENT_ID_BYTES,            true,  handleCmdRevokeDevice},
  {TS_OP_REVOKE_OTHER_DEVICES, 0u,                                         TWINSIGNAL_AUTH_CLIENT_ID_BYTES,            true,  handleCmdRevokeOtherDevices},
  {TS_OP_RENAME_DEVICE,        sizeof(TwinSignalRenameDevicePayload),      sizeof(TwinSignalRenameDevicePayload),      true,  handleCmdRenameDevice},
  {TS_OP_SET_AUTH_MODE,        sizeof(TwinSignalSetModePayload),           sizeof(TwinSignalSetModePayload),           true,  handleCmdSetAuthMode},
  {TS_OP_HARDWARE_PREVIEW,     0u,                                         TWINSIGNAL_PREVIEW_COMMAND_BYTES,           false, handleCmdHardwarePreview},
  {TS_OP_RESTART_DEVICE,       0u,                                         0u,                                         false, handleCmdRestartDevice},
  {TS_OP_OTA_BEGIN,            sizeof(TwinSignalOtaBeginPayload),          sizeof(TwinSignalOtaBeginPayload),          true,  handleCmdOtaBegin},
  {TS_OP_OTA_DATA,             static_cast<uint16_t>(sizeof(TwinSignalOtaDataHeader) + 1u), TWINSIGNAL_CMD_V3_MAX_PAYLOAD, true, handleCmdOtaData},
  {TS_OP_OTA_END,              0u,                                         0u,                                         true,  handleCmdOtaEnd},
  {TS_OP_OTA_ABORT,            0u,                                         0u,                                         false, handleCmdOtaAbort},
  {TS_OP_OTA_CONFIRM,          0u,                                         0u,                                         true,  handleCmdOtaConfirm}
};

const CommandDispatchEntry* findCommandEntry(uint8_t opcode) {
  for (const auto& entry : kCommandTable) {
    if (entry.opcode == opcode) return &entry;
  }
  return nullptr;
}

uint8_t dispatchCommand(
    uint8_t opcode,
    const uint8_t* payload,
    uint16_t plen,
    CommandContext& ctx
) {
  if (isAnimationCommand(opcode)) {
    return handleAnimationCommand(opcode, payload, plen, ctx);
  }
  if (isCustomAnimationCommand(opcode)) {
    return handleCustomAnimationCommand(opcode, payload, plen, ctx);
  }
  const CommandDispatchEntry* entry = findCommandEntry(opcode);
  if (entry == nullptr) return TS_STATUS_UNSUPPORTED;
  if (entry->requiresOwner && !ctx.isOwnerSession) return TS_STATUS_UNAUTHORIZED;
  if (plen < entry->minPayloadLen || plen > entry->maxPayloadLen) {
    if (opcode == TS_OP_HARDWARE_PREVIEW && plen > 0u &&
        payload[0] != TWINSIGNAL_PREVIEW_PROTOCOL_VERSION) {
      return TS_STATUS_VERSION_MISMATCH;
    }
    return TS_STATUS_INVALID_PARAM;
  }
  return entry->handler(payload, plen, ctx);
}

// --- NimBLE callbacks -------------------------------------------------------
class ServerCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    const uint16_t connHandle = connInfo.getConnHandle();
    if (s_connected.load(std::memory_order_acquire)) {
      // M2: single active connection only; drop extra peer without disturbing active link.
      if (pServer != nullptr && connHandle != s_connHandle.load(std::memory_order_acquire)) {
        pServer->disconnect(connHandle);
      }
      return;
    }

    onBleConnectAuth(connHandle);
    s_liveSub.store(false, std::memory_order_release);
    s_diagSub.store(false, std::memory_order_release);
    s_resSub.store(false, std::memory_order_release);
    s_authSub.store(false, std::memory_order_release);
    s_previewSub.store(false, std::memory_order_release);
    s_animationStateSub.store(false, std::memory_order_release);
    resetCommandQueue();
    s_animationDisconnectPending.store(true, std::memory_order_release);
    s_connHandle.store(connHandle, std::memory_order_release);
    s_connected.store(true, std::memory_order_release);
    s_previewConnectionResetPending.store(true, std::memory_order_release);
    s_telemetryRefreshPending.store(true, std::memory_order_release);
    pServer->updateConnParams(connHandle, 16, 32, 0, 400);
  }

  void onDisconnect(NimBLEServer*, NimBLEConnInfo& connInfo, int) override {
    if (!s_connected.load(std::memory_order_acquire) ||
        connInfo.getConnHandle() != s_connHandle.load(std::memory_order_acquire)) {
      return;
    }

    onBleDisconnectAuth();
    s_connected.store(false, std::memory_order_release);
    s_connHandle.store(BLE_HS_CONN_HANDLE_NONE, std::memory_order_release);
    s_previewDisconnectPending.store(true, std::memory_order_release);
    s_liveSub.store(false, std::memory_order_release);
    s_diagSub.store(false, std::memory_order_release);
    s_resSub.store(false, std::memory_order_release);
    s_authSub.store(false, std::memory_order_release);
    s_previewSub.store(false, std::memory_order_release);
    s_animationStateSub.store(false, std::memory_order_release);
    s_animationDisconnectPending.store(true, std::memory_order_release);
    resetCommandQueue();
    // C2: never invoke esp_ota_abort() from NimBLE host task; defer to poll().
    requestOtaAbortFromDisconnect();
  }
};

class SubCb : public NimBLECharacteristicCallbacks {
public:
  explicit SubCb(std::atomic<bool>& flag) : flag_(flag) {}
  void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& connInfo, uint16_t subValue) override {
    if (!s_connected.load(std::memory_order_acquire) ||
        connInfo.getConnHandle() != s_connHandle.load(std::memory_order_acquire)) {
      return;
    }
    flag_.store((subValue & 0x01) != 0, std::memory_order_release);
  }
private:
  std::atomic<bool>& flag_;
};

class CmdCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    const uint16_t conn = connInfo.getConnHandle();
    if (!s_connected.load(std::memory_order_acquire) ||
        conn != s_connHandle.load(std::memory_order_acquire)) {
      return;
    }

    const NimBLEAttValue& val = pChar->getValue();
    if (val.size() < 2u || val.size() > BLE_CMD_MAX_BYTES) return;
    const uint8_t* bytes = val.data();

    TwinSignalCmdHeaderV3 hdr{};
    if (val.size() >= sizeof(hdr)) {
      memcpy(&hdr, bytes, sizeof(hdr));
    } else {
      hdr.version = bytes[0];
      hdr.opcode = bytes[1];
      hdr.counter = (val.size() >= 6u) ? readU32(bytes + 2) : 0u;
    }

    uint8_t rejectionStatus = TS_STATUS_OK;
    if (hdr.version != TWINSIGNAL_BLE_PROTOCOL_MAJOR) {
      rejectionStatus = TS_STATUS_VERSION_MISMATCH;
    } else if (val.size() < TWINSIGNAL_CMD_V3_HEADER_BYTES + TWINSIGNAL_AUTH_CMD_MAC_BYTES) {
      // L1: valid protocol v3 byte with truncated frame reports INVALID_PARAM.
      rejectionStatus = TS_STATUS_INVALID_PARAM;
    } else {
      const size_t expectedSize = static_cast<size_t>(TWINSIGNAL_CMD_V3_HEADER_BYTES) +
                                  hdr.payloadLength + TWINSIGNAL_AUTH_CMD_MAC_BYTES;
      if (hdr.payloadLength > TWINSIGNAL_CMD_V3_MAX_PAYLOAD || expectedSize != val.size()) {
        rejectionStatus = TS_STATUS_INVALID_PARAM;
      } else {
        bool queueFull = false;
        portENTER_CRITICAL(&s_queueMux);
        queueFull = (s_qCount >= CMD_QUEUE_CAP);
        if (queueFull) {
          s_queueFullConn = conn;
          s_queueFullOpcode = hdr.opcode;
          s_queueFullCounter = hdr.counter;
          s_queueFullPending.store(true, std::memory_order_release);
        }
        portEXIT_CRITICAL(&s_queueMux);
        if (queueFull) return;

        authorizeIncomingCommand(
            conn,
            hdr.counter,
            hdr,
            bytes,
            TWINSIGNAL_CMD_V3_HEADER_BYTES + hdr.payloadLength,
            bytes + TWINSIGNAL_CMD_V3_HEADER_BYTES + hdr.payloadLength,
            rejectionStatus
        );
      }
    }

    portENTER_CRITICAL(&s_queueMux);
    if (s_qCount < CMD_QUEUE_CAP) {
      QueuedCmd& slot = s_cmdQueue[s_qTail];
      slot.len = static_cast<uint8_t>(val.size());
      memcpy(slot.data, bytes, slot.len);
      slot.connHandle = conn;
      slot.counter = hdr.counter;
      slot.receivedAtMs = millis();
      slot.rejectionStatus = rejectionStatus;
      s_qTail = (s_qTail + 1) % CMD_QUEUE_CAP;
      ++s_qCount;
    } else {
      s_queueFullConn = conn;
      s_queueFullOpcode = hdr.opcode;
      s_queueFullCounter = hdr.counter;
      s_queueFullPending.store(true, std::memory_order_release);
    }
    portEXIT_CRITICAL(&s_queueMux);
  }
};

class AuthChallengeCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    handleAuthChallengeRead(pChar, connInfo.getConnHandle(), millis());
  }
};

class AuthProofCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    handleAuthProofWrite(pChar, connInfo.getConnHandle(), millis());
  }
};

class AuthDevicesCb : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    handleAuthDevicesRead(pChar, connInfo.getConnHandle());
  }
};

ServerCb s_serverCb;
SubCb s_liveCb(s_liveSub);
SubCb s_diagCb(s_diagSub);
SubCb s_resCb(s_resSub);
SubCb s_authCb(s_authSub);
SubCb s_previewStateCb(s_previewSub);
SubCb s_animationStateCb(s_animationStateSub);
CmdCb s_cmdCb;
AuthChallengeCb s_authChallengeCb;
AuthProofCb s_authProofCb;
AuthDevicesCb s_authDevicesCb;

} // namespace

void publishSnapshotAndCaps(const TwinSignalRuntimeConfig& cfg) {
  if (s_snapChar) {
    TwinSignalConfigSnapshotPacket snap{};
    snap.version = 1;
    snap.brightness = cfg.brightness;
    snap.leftPixelCount = cfg.leftPixelCount;
    snap.rightPixelCount = cfg.rightPixelCount;
    snap.flags = (cfg.leftReverseSweep ? 0x01 : 0x00) |
                 (cfg.rightReverseSweep ? 0x02 : 0x00) |
                 (cfg.runStartupAnimation ? 0x04 : 0x00) |
                 (cfg.skipStartupOnBrake ? 0x08 : 0x00);
    snap.indicatorPeriodMs = cfg.indicatorPeriodMs;
    snap.indicatorOnMs = cfg.indicatorOnMs;
    snap.sweepDurationMs = cfg.sweepDurationMs;
    snap.indicatorFadeMs = cfg.indicatorFadeMs;
    snap.brakeStrobeMs = cfg.brakeStrobeMs;
    snap.brakeStrobeStepMs = cfg.brakeStrobeStepMs;
    snap.configRevision = cfg.configRevision;
    s_snapChar->setValue(reinterpret_cast<const uint8_t*>(&snap), sizeof(snap));
  }
  if (s_lightingExtChar) {
    TwinSignalLightingExtPacket ext{};
    ext.version = 1;
    ext.animationSpeedPct = cfg.animationSpeedPct;
    ext.indicatorEffect = cfg.indicatorEffect;
    ext.brakeEffect = cfg.brakeEffect;
    ext.startupEffect = cfg.startupEffect;
    ext.passEffect = cfg.passEffect;
    writeRgb3(ext.tailRgb, cfg.tailColor);
    writeRgb3(ext.brakeRgb, cfg.brakeColor);
    writeRgb3(ext.leftIndicatorRgb, cfg.leftIndicatorColor);
    writeRgb3(ext.rightIndicatorRgb, cfg.rightIndicatorColor);
    writeRgb3(ext.passRgb, cfg.passColor);
    writeRgb3(ext.startupRgb, cfg.startupColor);
    ext.configRevision = cfg.configRevision;
    s_lightingExtChar->setValue(reinterpret_cast<const uint8_t*>(&ext), sizeof(ext));
  }
  if (s_capsChar) {
    bool claimed = false;
    uint8_t authMode = TS_AUTH_MODE_NORMAL;
    bool enrollOpen = false;
    bool lockedOut = false;
    bool recSet = false;
    uint8_t pairedCount = 0;
    querySecurityCapabilitiesSnapshot(
        millis(), claimed, authMode, enrollOpen, lockedOut, recSet, pairedCount
    );

    TwinSignalCapabilitiesPacket caps{};
    caps.version = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    caps.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
    caps.featureMask = TS_FEATURE_MASK_V3_7;
    caps.configRevision = cfg.configRevision;
    caps.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
    caps.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
    caps.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
    caps.otaActiveSlot = activeOtaSlot();
    caps.otaFlags = computeOtaFlags();
    caps.maxPixelsPerStrip = TWINSIGNAL_MAX_PIXELS;
    caps.securityFlags = ((authMode == TS_AUTH_MODE_PROTECTED) ? TS_SECURITY_AUTH_REQUIRED : 0) |
                         TS_SECURITY_OTA_OWNER_ONLY |
                         TS_SECURITY_OPTIONAL_AUTH |
                         (claimed ? TS_SECURITY_OWNER_CLAIMED : 0) |
                         (enrollOpen ? TS_SECURITY_ENROLLMENT_OPEN : 0) |
                         (lockedOut ? TS_SECURITY_LOCKED_OUT : 0) |
                         (pairedCount > 0 ? TS_SECURITY_HAS_PAIRED_DEVICES : 0) |
                         (recSet ? TS_SECURITY_RECOVERY_SET : 0);
    caps.pairedDeviceCount = pairedCount;
    caps.maxPairedDevices = TWINSIGNAL_MAX_AUTHORIZED_DEVICES;
    s_capsChar->setValue(reinterpret_cast<const uint8_t*>(&caps), sizeof(caps));
  }
}

// ---------------------------------------------------------------------------
// BLE bring-up phases, called in order by begin().
// ---------------------------------------------------------------------------

// Phase 1: reset per-session preview state and restore the persisted
// configuration and auth session from NVS.
void beginRestorePersistedState(
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied,
    bool brakeInputEnabled
) {
  s_previewSession = TwinSignalPreviewSession{};
  s_previewBrakeInputEnabled = brakeInputEnabled;
  s_previewDisconnectPending.store(false, std::memory_order_release);
  s_previewConnectionResetPending.store(false, std::memory_order_release);

  const bool loaded = loadConfigFromNvs(cfg);
  s_nvsLoaded.store(loaded, std::memory_order_release);
  if (loaded && onConfigApplied) {
    onConfigApplied(cfg);
  }

  initAuthState(millis());
}

// Phase 2: mount the custom animation library and boot-restore the selected
// animation when its boot-playback flag is set.
void beginAnimationLibrary() {
  if (!(s_customAnimFlash.init() && s_customAnimStore.init(&s_customAnimFlash))) {
    Serial.println("TSLIB store unavailable (SPIFFS partition missing or too small)");
    return;
  }
  Serial.printf(
      "TSLIB store ready slots=%u used=%u corrupt=%u sel=%u boot=%u\r\n",
      static_cast<unsigned>(s_customAnimStore.totalSlots()),
      static_cast<unsigned>(s_customAnimStore.usedSlots()),
      static_cast<unsigned>(s_customAnimStore.corruptSlots()),
      static_cast<unsigned>(s_customAnimStore.selectedSlot()),
      s_customAnimStore.autoPlayOnBoot() ? 1u : 0u);
  const uint8_t sel = s_customAnimStore.selectedSlot();
  if (sel >= s_customAnimStore.totalSlots() || !s_customAnimStore.autoPlayOnBoot()) return;
  uint16_t pkgLen = 0u;
  if (s_customAnimStore.readPackage(
          sel, s_customAnimLibScratch, sizeof(s_customAnimLibScratch), pkgLen) ==
      TwinSignalCustomAnimation::StoreResult::Ok) {
    s_customAnimEngine.commitAndActivate(
        s_customAnimLibScratch,
        pkgLen,
        millis(),
        true,
        s_customAnimStore.selectedLoop());
    Serial.printf(
        "TSLIB boot-restore slot=%u len=%u state=%u crc=0x%08X\r\n",
        static_cast<unsigned>(sel),
        static_cast<unsigned>(pkgLen),
        static_cast<unsigned>(s_customAnimEngine.state()),
        static_cast<unsigned>(s_customAnimEngine.crc32()));
  } else {
    Serial.println("TSLIB boot-restore read failed; selected slot unreadable");
  }
}

// Phase 3: initialize the NimBLE stack and create the GATT server, service,
// and characteristics. Returns nullptr when the stack or service setup fails.
NimBLEService* beginGattService() {
  if (!NimBLEDevice::init(TWINSIGNAL_BLE_DEVICE_NAME)) return nullptr;
  NimBLEDevice::setMTU(512);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEDevice::setSecurityAuth(false, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  s_server = NimBLEDevice::createServer();
  s_server->setCallbacks(&s_serverCb);
  s_server->advertiseOnDisconnect(false);

  NimBLEService* svc = s_server->createService(TWINSIGNAL_BLE_SERVICE_UUID);
  if (!svc) return nullptr;

  s_liveChar = svc->createCharacteristic(TWINSIGNAL_CHAR_LIVE_STATE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_liveChar) s_liveChar->setCallbacks(&s_liveCb);

  s_diagChar = svc->createCharacteristic(TWINSIGNAL_CHAR_DIAGNOSTICS_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_diagChar) s_diagChar->setCallbacks(&s_diagCb);

  s_cmdChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_CMD_UUID, NIMBLE_PROPERTY::WRITE);
  if (s_cmdChar) s_cmdChar->setCallbacks(&s_cmdCb);

  s_resChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_RESULT_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  if (s_resChar) s_resChar->setCallbacks(&s_resCb);

  s_snapChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CONFIG_SNAPSHOT_UUID, NIMBLE_PROPERTY::READ);
  s_capsChar = svc->createCharacteristic(TWINSIGNAL_CHAR_CAPABILITIES_UUID, NIMBLE_PROPERTY::READ);
  s_identChar = svc->createCharacteristic(TWINSIGNAL_CHAR_DEVICE_IDENTITY_UUID, NIMBLE_PROPERTY::READ);
  s_authChallengeChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_CHALLENGE_UUID, NIMBLE_PROPERTY::READ);
  s_authProofChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_PROOF_UUID, NIMBLE_PROPERTY::WRITE);
  s_authStatusChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_STATUS_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  s_authDevicesChar = svc->createCharacteristic(TWINSIGNAL_CHAR_AUTH_DEVICES_UUID, NIMBLE_PROPERTY::READ);
  s_lightingExtChar = svc->createCharacteristic(TWINSIGNAL_CHAR_LIGHTING_EXT_UUID, NIMBLE_PROPERTY::READ);
  s_previewStateChar = svc->createCharacteristic(
      TWINSIGNAL_CHAR_PREVIEW_STATE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  s_animationCapsChar = svc->createCharacteristic(
      TWINSIGNAL_CHAR_ANIMATION_CAPS_UUID, NIMBLE_PROPERTY::READ);
  s_animationStateChar = svc->createCharacteristic(
      TWINSIGNAL_CHAR_ANIMATION_STATE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);

  if (s_authChallengeChar) s_authChallengeChar->setCallbacks(&s_authChallengeCb);
  if (s_authProofChar) s_authProofChar->setCallbacks(&s_authProofCb);
  if (s_authStatusChar) s_authStatusChar->setCallbacks(&s_authCb);
  if (s_authDevicesChar) s_authDevicesChar->setCallbacks(&s_authDevicesCb);
  if (s_previewStateChar) s_previewStateChar->setCallbacks(&s_previewStateCb);
  if (s_animationStateChar) s_animationStateChar->setCallbacks(&s_animationStateCb);

  if (s_identChar) {
    TwinSignalDeviceIdentityPacket id{};
    id.identitySchemaVersion = 1;
    id.productId = TWINSIGNAL_PRODUCT_ID;
    id.hardwareFamily = TWINSIGNAL_HARDWARE_FAMILY;
    id.protocolMajor = TWINSIGNAL_BLE_PROTOCOL_MAJOR;
    id.protocolMinor = TWINSIGNAL_BLE_PROTOCOL_MINOR;
    id.firmwareMajor = TWINSIGNAL_FW_VERSION_MAJOR;
    id.firmwareMinor = TWINSIGNAL_FW_VERSION_MINOR;
    id.firmwarePatch = TWINSIGNAL_FW_VERSION_PATCH;
    s_identChar->setValue(reinterpret_cast<const uint8_t*>(&id), sizeof(id));
  }

  return svc;
}

// Phase 4: publish the initial characteristic values, start the service, and
// begin advertising.
void beginPublishAndAdvertise(
    NimBLEService* svc,
    TwinSignalRuntimeConfig& cfg,
    bool brakeInputEnabled
) {
  publishSnapshotAndCaps(cfg);
  publishAnimationCapabilities();
  publishAnimationStatus(millis());
  publishPreviewState(millis(), false);
  if (s_liveChar) {
    TwinSignalLiveStatePacket initialLive{};
    initialLive.version = 1;
    initialLive.inputFlags = (s_nvsLoaded.load(std::memory_order_acquire) ? 0x80 : 0x00);
    initialLive.startupPhase = cfg.runStartupAnimation ? 0u : 4u;
    initialLive.activeBrightness = cfg.brightness;
    initialLive.uptimeMs = millis();
    initialLive.leftPixelCount = cfg.leftPixelCount;
    initialLive.rightPixelCount = cfg.rightPixelCount;
    initialLive.indicatorPeriodMs = cfg.indicatorPeriodMs;
    initialLive.indicatorOnMs = cfg.indicatorOnMs;
    initialLive.configRevisionLo = static_cast<uint8_t>(cfg.configRevision & 0xFFu);
    initialLive.diagInputFlags = 0u; // TS_LIVE_DIAG_VALID stays 0 until first loop() telemetry sample.
    s_liveChar->setValue(reinterpret_cast<const uint8_t*>(&initialLive), sizeof(initialLive));
  }
  if (s_diagChar) {
    const TwinSignalDiagnosticsPacket initialDiag = twinsignalEncodeDiagnosticsPacket(
        static_cast<uint8_t>(esp_reset_reason()),
        0u,
        0u,
        0u,
        0u,
        s_nvsSaveCount.load(std::memory_order_acquire),
        s_nvsErrorCount.load(std::memory_order_acquire),
        activeOtaSlot(),
        computeOtaFlags(),
        false,
        brakeInputEnabled
    );
    s_diagChar->setValue(reinterpret_cast<const uint8_t*>(&initialDiag), sizeof(initialDiag));
  }
  svc->start();

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->enableScanResponse(true);
  adv->addServiceUUID(TWINSIGNAL_BLE_SERVICE_UUID);
  adv->setName(TWINSIGNAL_BLE_DEVICE_NAME);
  adv->start();
  s_lastAdvCheckMs = millis();
}

} // namespace detail

void begin(TwinSignalRuntimeConfig& cfg, ConfigApplyFn onConfigApplied, bool brakeInputEnabled) {
  using namespace detail;
  beginRestorePersistedState(cfg, onConfigApplied, brakeInputEnabled);
  beginAnimationLibrary();
  NimBLEService* svc = beginGattService();
  if (svc == nullptr) return;
  beginPublishAndAdvertise(svc, cfg, brakeInputEnabled);
  Serial.println("TSAUTH READY");
}

void maintainPreview(
    uint32_t nowMs,
    bool brakeInputEnabled,
    bool brakeActive,
    bool leftActive,
    bool rightActive,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
) {
  using namespace detail;
  s_previewBrakeInputEnabled = brakeInputEnabled;
  const bool resetForConnection = s_previewConnectionResetPending.exchange(false, std::memory_order_acq_rel);
  const bool disconnectPending = s_previewDisconnectPending.exchange(false, std::memory_order_acq_rel);
  bool ended = false;

  if (resetForConnection && s_previewSession.state != TS_PREVIEW_INACTIVE) {
    ended = twinsignalMaintainPreview(
        s_previewSession, nowMs, false, brakeActive, leftActive, rightActive);
  } else if (twinsignalMaintainPreview(
                 s_previewSession,
                 nowMs,
                 s_connected.load(std::memory_order_acquire) && !disconnectPending,
                 brakeActive,
                 leftActive,
                 rightActive)) {
    ended = true;
  }

  if (resetForConnection) {
    s_previewSession.hasSequence = false;
    s_previewSession.lastSequence = 0;
    s_previewSession.hasEnded = false;
    s_previewSession.endedAtMs = 0;
    if (s_previewSession.state == TS_PREVIEW_INACTIVE) {
      s_previewSession.endReason = TS_PREVIEW_END_NONE;
    }
  }
  if (ended && onConfigApplied) onConfigApplied(cfg);
  if (ended || resetForConnection) {
    publishPreviewState(nowMs, s_connected.load(std::memory_order_acquire));
  }
}

bool previewSnapshot(uint32_t nowMs, PreviewSnapshot& out) {
  using namespace detail;
  if (s_previewSession.state == TS_PREVIEW_INACTIVE) return false;
  out.state = s_previewSession.state;
  out.scenario = s_previewSession.scenario;
  out.endReason = s_previewSession.endReason;
  out.elapsedMs = twinsignalPreviewElapsedMs(s_previewSession, nowMs);
  out.config = s_previewSession.config;
  return true;
}

void animationTick(uint32_t nowMs, bool suppressOutput) {
  using namespace detail;
  const bool disconnected = s_animationDisconnectPending.exchange(false, std::memory_order_acq_rel);
  if (disconnected) {
    s_animationTransfer.disconnect();
    s_customAnimTransfer.disconnect();
    s_animationLastError = 0u;
  }
  const bool expired = s_animationTransfer.expire(nowMs);
  if (expired) s_animationLastError = TS_STATUS_TIMEOUT;
  if (s_customAnimTransfer.expire(nowMs)) s_animationLastError = TS_STATUS_TIMEOUT;
  s_animationEngine.tick(nowMs, suppressOutput);
  s_customAnimEngine.tick(nowMs, suppressOutput);
  publishAnimationStatus(nowMs, disconnected || expired);
}

bool animationFrame(uint32_t nowMs, TwinSignalAnimation::Frame& out) {
  return detail::s_animationEngine.frame(out, nowMs);
}

bool customAnimationRender(
    uint32_t nowMs,
    Adafruit_NeoPixel& leftStrip,
    Adafruit_NeoPixel& rightStrip,
    const TwinSignalRuntimeConfig& cfg
) {
  return detail::s_customAnimEngine.render(nowMs, leftStrip, rightStrip, cfg.brightness);
}

void poll(
    const LiveTelemetry& telemetry,
    TwinSignalRuntimeConfig& cfg,
    ConfigApplyFn onConfigApplied
) {
  using namespace detail;
  const uint32_t nowMs = telemetry.nowMs;
  s_previewBrakeInputEnabled = telemetry.brakeInputEnabled;

  // C2: handle deferred disconnect OTA abort and scheduled reboot BEFORE !s_connected early return.
  pollOtaMaintenance(nowMs);
  refreshAuthTimers(nowMs);
  pollSerialAuth(nowMs);
  processPendingAuth(nowMs, cfg);

  if (s_authConfigChanged.exchange(false, std::memory_order_acq_rel)) {
    publishSnapshotAndCaps(cfg);
  }

  if (!s_connected.load(std::memory_order_acquire)) {
    if (static_cast<uint32_t>(nowMs - s_lastAdvCheckMs) >= 1000u) {
      s_lastAdvCheckMs = nowMs;
      NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
      if (adv && !adv->isAdvertising()) {
        adv->enableScanResponse(true);
        adv->start();
      }
    }
    return;
  }

  // M4: pre-generate next ephemeral ECDH keypair in loop() context when idle.
  pregenerateEphemeralKeyIfNeeded();

  // H6: notify & log dropped command when the write queue saturated.
  if (s_queueFullPending.load(std::memory_order_acquire)) {
    bool queueFull = false;
    uint16_t fullConn = BLE_HS_CONN_HANDLE_NONE;
    uint8_t fullOp = 0;
    uint32_t fullCounter = 0;
    portENTER_CRITICAL(&s_queueMux);
    if (s_queueFullPending.exchange(false, std::memory_order_acq_rel)) {
      queueFull = true;
      fullConn = s_queueFullConn;
      fullOp = s_queueFullOpcode;
      fullCounter = s_queueFullCounter;
    }
    portEXIT_CRITICAL(&s_queueMux);
    if (queueFull && fullConn == s_connHandle.load(std::memory_order_acquire)) {
      Serial.printf("TWINSIGNAL BLE cmd queue full: dropped op=0x%02X counter=%lu\n",
                    static_cast<unsigned>(fullOp),
                    static_cast<unsigned long>(fullCounter));
      sendCommandResult(fullOp, fullCounter, TS_STATUS_BUSY, cfg.configRevision, nowMs);
    }
  }

  for (int i = 0; i < 4; ++i) {
    QueuedCmd item{};
    bool hasCmd = false;
    portENTER_CRITICAL(&s_queueMux);
    if (s_qCount > 0) {
      item = s_cmdQueue[s_qHead];
      s_qHead = (s_qHead + 1) % CMD_QUEUE_CAP;
      --s_qCount;
      hasCmd = true;
    }
    portEXIT_CRITICAL(&s_queueMux);
    if (!hasCmd) break;

    if (item.connHandle != s_connHandle.load(std::memory_order_acquire)) continue;

    TwinSignalCmdHeaderV3 hdr{};
    if (item.len >= sizeof(hdr)) {
      memcpy(&hdr, item.data, sizeof(hdr));
    } else if (item.len >= 2u) {
      hdr.version = item.data[0];
      hdr.opcode = item.data[1];
    }

    if (item.rejectionStatus != TS_STATUS_OK) {
      sendCommandResult(hdr.opcode, item.counter, item.rejectionStatus, cfg.configRevision, nowMs);
      continue;
    }

    if (hdr.version != TWINSIGNAL_BLE_PROTOCOL_MAJOR) {
      sendCommandResult(hdr.opcode, item.counter, TS_STATUS_VERSION_MISMATCH, cfg.configRevision, nowMs);
      continue;
    }
    if (item.len < TWINSIGNAL_CMD_V3_HEADER_BYTES + TWINSIGNAL_AUTH_CMD_MAC_BYTES ||
        hdr.payloadLength > TWINSIGNAL_CMD_V3_MAX_PAYLOAD ||
        static_cast<size_t>(TWINSIGNAL_CMD_V3_HEADER_BYTES) + hdr.payloadLength +
            TWINSIGNAL_AUTH_CMD_MAC_BYTES != item.len) {
      sendCommandResult(hdr.opcode, item.counter, TS_STATUS_INVALID_PARAM, cfg.configRevision, nowMs);
      continue;
    }

    uint8_t activeAuthMode = TS_AUTH_MODE_NORMAL;
    bool sessionAuthorized = false;
    bool isOwnerSession = false;
    querySessionAuthSnapshot(item.connHandle, activeAuthMode, sessionAuthorized, isOwnerSession);

    if (!twinsignalAuthorizeCommand(activeAuthMode, sessionAuthorized, isOwnerSession, hdr.opcode) ||
        (!sessionAuthorized && (hdr.flags & TS_CMD_FLAG_OPEN_NORMAL) == 0u)) {
      sendCommandResult(hdr.opcode, item.counter, TS_STATUS_UNAUTHORIZED, cfg.configRevision, nowMs);
      continue;
    }

    CommandContext ctx{
      nowMs,
      item.receivedAtMs,
      telemetry.brakeActive,
      telemetry.leftActive,
      telemetry.rightActive,
      isOwnerSession,
      cfg,
      onConfigApplied,
      false
    };
    const uint8_t* payload = &item.data[TWINSIGNAL_CMD_V3_HEADER_BYTES];
    const uint8_t status = dispatchCommand(hdr.opcode, payload, hdr.payloadLength, ctx);

    if (ctx.changed) {
      ++cfg.configRevision;
      if (onConfigApplied) onConfigApplied(twinsignalEffectiveRuntimeConfig(s_previewSession, cfg));
      s_authConfigChanged.store(false, std::memory_order_release);
      publishSnapshotAndCaps(cfg);
    } else if (s_authConfigChanged.exchange(false, std::memory_order_acq_rel)) {
      publishSnapshotAndCaps(cfg);
    }
    sendCommandResult(hdr.opcode, item.counter, status, cfg.configRevision, nowMs);
  }

  const uint16_t conn = s_connHandle.load(std::memory_order_acquire);
  if (!s_connected.load(std::memory_order_acquire) || conn == BLE_HS_CONN_HANDLE_NONE) return;

  const bool forceTelemetry = s_telemetryRefreshPending.exchange(false, std::memory_order_acq_rel);

  if (forceTelemetry || static_cast<uint32_t>(nowMs - s_lastLiveMs) >= 100u) {
    s_lastLiveMs = nowMs;
    const TwinSignalLiveStatePacket pkt = twinsignalEncodeLiveStatePacket(
        nowMs,
        telemetry.brakeInputEnabled,
        telemetry.brakeActive,
        telemetry.brakeRawActive,
        telemetry.brakePinHigh,
        telemetry.brakeActiveLevelHigh,
        telemetry.leftActive,
        telemetry.leftRawActive,
        telemetry.rightActive,
        telemetry.rightRawActive,
        telemetry.indicatorPulse,
        telemetry.startupPhase,
        cfg.brightness,
        ++s_liveSeq,
        cfg.leftPixelCount,
        cfg.rightPixelCount,
        cfg.indicatorPeriodMs,
        cfg.indicatorOnMs,
        cfg.configRevision,
        s_nvsLoaded.load(std::memory_order_acquire),
        s_previewSession.state != TS_PREVIEW_INACTIVE
    );
    if (s_liveChar) {
      s_liveChar->setValue(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
      notifySubscribed(s_liveChar, s_liveSub, &pkt, sizeof(pkt));
    }
  }

  if (forceTelemetry || static_cast<uint32_t>(nowMs - s_lastDiagMs) >= 1000u) {
    s_lastDiagMs = nowMs;
    const TwinSignalDiagnosticsPacket diag = twinsignalEncodeDiagnosticsPacket(
        static_cast<uint8_t>(esp_reset_reason()),
        ++s_diagSeq,
        telemetry.brakeEdges,
        telemetry.leftEdges,
        telemetry.rightEdges,
        s_nvsSaveCount.load(std::memory_order_acquire),
        s_nvsErrorCount.load(std::memory_order_acquire),
        activeOtaSlot(),
        computeOtaFlags(),
        s_previewSession.state != TS_PREVIEW_INACTIVE,
        telemetry.brakeInputEnabled
    );
    if (s_diagChar) {
      s_diagChar->setValue(reinterpret_cast<const uint8_t*>(&diag), sizeof(diag));
      notifySubscribed(s_diagChar, s_diagSub, &diag, sizeof(diag));
    }
  }
}

} // namespace TwinSignalBle

#endif
