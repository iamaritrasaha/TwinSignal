// Crash-safe A/B flash storage for TwinSignal v3.7 custom TSAN animation library.
// Uses the reserved SPIFFS data partition (never NVS or OTA slots) with per-slot
// alternating sectors, monotonic sequence numbers, CRC32 verification, and
// readback validation. Header-only with injectable FlashBackend for host tests.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "twinsignal_custom_animation.h"

#if defined(ARDUINO_ARCH_ESP32)
#include <esp_partition.h>
#endif

namespace TwinSignalCustomAnimation {

inline constexpr size_t FLASH_SECTOR_BYTES = 4096u;
inline constexpr uint8_t MAX_LIB_SLOTS = 16u;
inline constexpr uint8_t LIB_NAME_MAX_BYTES = 24u;
inline constexpr uint8_t LIB_ID_BYTES = 16u;
inline constexpr uint8_t LIB_RECORD_VERSION = 1u;
inline constexpr uint8_t LIB_CTRL_VERSION = 1u;
inline constexpr size_t LIB_CTRL_BYTES = 32u;
inline constexpr size_t LIB_RECORD_HEADER_BYTES = 68u;
inline constexpr size_t LIB_RECORD_MAX_BYTES =
    LIB_RECORD_HEADER_BYTES + MAX_PACKAGE_BYTES + TRAILER_CRC_BYTES;  // 2120 B <= 4096 B

inline constexpr uint8_t LIB_SLOT_FLAG_OCCUPIED = 0x01u;
inline constexpr uint8_t LIB_SLOT_FLAG_LOOP = 0x02u;

inline constexpr uint8_t LIB_PLAYBACK_FLAG_PLAYING = 0x01u;
inline constexpr uint8_t LIB_PLAYBACK_FLAG_LOOP = 0x02u;
inline constexpr uint8_t LIB_PLAYBACK_FLAG_BOOT_RESTORE = 0x04u;
inline constexpr uint8_t LIB_PLAYBACK_FLAG_COMPLETED = 0x08u;

enum class StoreResult : uint8_t {
  Ok = 0,
  Unavailable,
  InvalidParam,
  InvalidPackage,
  ChecksumMismatch,
  DuplicateId,
  StorageFull,
  NotFound,
  CorruptRecord,
  StorageError
};

class FlashBackend {
 public:
  virtual ~FlashBackend() = default;
  virtual bool isReady() const = 0;
  virtual size_t sectorSize() const = 0;
  virtual size_t sectorCount() const = 0;
  virtual bool read(size_t offset, uint8_t* dst, size_t len) = 0;
  virtual bool eraseSector(size_t sectorIndex) = 0;
  virtual bool write(size_t offset, const uint8_t* src, size_t len) = 0;
};

#if defined(ARDUINO_ARCH_ESP32)
class EspPartitionFlashBackend final : public FlashBackend {
 public:
  bool init() {
    partition_ = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
    if (partition_ == nullptr || partition_->size < FLASH_SECTOR_BYTES * 4u) {
      partition_ = nullptr;
      return false;
    }
    return true;
  }

  bool isReady() const override { return partition_ != nullptr; }
  size_t sectorSize() const override { return FLASH_SECTOR_BYTES; }
  size_t sectorCount() const override {
    return partition_ ? (partition_->size / FLASH_SECTOR_BYTES) : 0u;
  }

  bool read(size_t offset, uint8_t* dst, size_t len) override {
    if (!partition_ || dst == nullptr) return false;
    if (offset + len > partition_->size) return false;
    return esp_partition_read(partition_, offset, dst, len) == ESP_OK;
  }

  bool eraseSector(size_t sectorIndex) override {
    if (!partition_ || sectorIndex >= sectorCount()) return false;
    return esp_partition_erase_range(
               partition_, sectorIndex * FLASH_SECTOR_BYTES, FLASH_SECTOR_BYTES) == ESP_OK;
  }

  bool write(size_t offset, const uint8_t* src, size_t len) override {
    if (!partition_ || src == nullptr) return false;
    if (offset + len > partition_->size) return false;
    return esp_partition_write(partition_, offset, src, len) == ESP_OK;
  }

 private:
  const esp_partition_t* partition_ = nullptr;
};
#endif

struct SlotMetadata {
  bool occupied = false;
  bool corrupt = false;
  bool loop = false;
  bool hasActiveHalf = false;
  uint8_t activeHalf = 0u;
  uint8_t schemaVersion = 0u;
  uint8_t presetCode = 0u;
  uint8_t nameLen = 0u;
  uint32_t seq = 0u;
  uint16_t pkgLength = 0u;
  uint16_t totalDurationMs = 0u;
  uint32_t pkgCrc32 = 0u;
  uint32_t updatedEpochSec = 0u;
  uint8_t animId[LIB_ID_BYTES]{};
  uint8_t name[LIB_NAME_MAX_BYTES]{};
};

struct SaveOutcome {
  uint8_t slotIndex = 0xFFu;
  uint16_t pkgLength = 0u;
  uint32_t pkgCrc32 = 0u;
  bool skippedIdentical = false;
  bool readbackVerified = false;
};

struct VerifyOutcome {
  bool occupied = false;
  bool recordCrcOk = false;
  bool tsanParseOk = false;
  uint16_t pkgLength = 0u;
  uint32_t pkgCrc32 = 0u;
};

class CustomAnimationStore {
 public:
  bool init(FlashBackend* backend) {
    backend_ = backend;
    initialized_ = false;
    slotCount_ = 0u;
    selectedSlot_ = 0xFFu;
    playbackFlags_ = 0u;
    controlSeq_ = 0u;
    activeControlHalf_ = 0u;
    hasActiveControlHalf_ = false;
    memset(selectedAnimId_, 0, sizeof(selectedAnimId_));
    for (uint8_t i = 0u; i < MAX_LIB_SLOTS; ++i) {
      slots_[i] = SlotMetadata{};
    }

    if (backend_ == nullptr || !backend_->isReady() ||
        backend_->sectorSize() != FLASH_SECTOR_BYTES ||
        backend_->sectorCount() < 4u) {
      return false;
    }

    const size_t availPairs = (backend_->sectorCount() - 2u) / 2u;
    slotCount_ = static_cast<uint8_t>(
        availPairs > MAX_LIB_SLOTS ? MAX_LIB_SLOTS : availPairs);

    scanControlBlock();
    for (uint8_t s = 0u; s < slotCount_; ++s) {
      scanSlot(s);
    }

    if (selectedSlot_ < slotCount_) {
      const SlotMetadata& sel = slots_[selectedSlot_];
      if (!sel.occupied || sel.corrupt ||
          memcmp(sel.animId, selectedAnimId_, LIB_ID_BYTES) != 0) {
        selectedSlot_ = 0xFFu;
        playbackFlags_ = 0u;
        memset(selectedAnimId_, 0, sizeof(selectedAnimId_));
      }
    } else {
      selectedSlot_ = 0xFFu;
    }

    initialized_ = true;
    return true;
  }

  bool isReady() const { return initialized_; }
  uint8_t totalSlots() const { return slotCount_; }

  uint8_t usedSlots() const {
    uint8_t count = 0u;
    for (uint8_t s = 0u; s < slotCount_; ++s) {
      if (slots_[s].occupied && !slots_[s].corrupt) ++count;
    }
    return count;
  }

  uint8_t corruptSlots() const {
    uint8_t count = 0u;
    for (uint8_t s = 0u; s < slotCount_; ++s) {
      if (slots_[s].corrupt) ++count;
    }
    return count;
  }

  uint16_t occupiedMask() const {
    uint16_t mask = 0u;
    for (uint8_t s = 0u; s < slotCount_; ++s) {
      if (slots_[s].occupied && !slots_[s].corrupt) {
        mask = static_cast<uint16_t>(mask | (1u << s));
      }
    }
    return mask;
  }

  uint16_t corruptMask() const {
    uint16_t mask = 0u;
    for (uint8_t s = 0u; s < slotCount_; ++s) {
      if (slots_[s].corrupt) {
        mask = static_cast<uint16_t>(mask | (1u << s));
      }
    }
    return mask;
  }

  uint8_t selectedSlot() const { return selectedSlot_; }
  uint8_t playbackFlags() const { return playbackFlags_; }
  bool autoPlayOnBoot() const { return (playbackFlags_ & LIB_PLAYBACK_FLAG_BOOT_RESTORE) != 0u; }
  bool selectedLoop() const { return (playbackFlags_ & LIB_PLAYBACK_FLAG_LOOP) != 0u; }

  const SlotMetadata* slot(uint8_t slotIndex) const {
    if (!initialized_ || slotIndex >= slotCount_) return nullptr;
    return &slots_[slotIndex];
  }

  uint8_t findSlotById(const uint8_t animId[LIB_ID_BYTES]) const {
    if (!initialized_ || animId == nullptr || isAllZero(animId, LIB_ID_BYTES)) return 0xFFu;
    for (uint8_t s = 0u; s < slotCount_; ++s) {
      if (slots_[s].occupied && !slots_[s].corrupt &&
          memcmp(slots_[s].animId, animId, LIB_ID_BYTES) == 0) {
        return s;
      }
    }
    return 0xFFu;
  }

  StoreResult saveAnimation(
      const uint8_t animId[LIB_ID_BYTES],
      const uint8_t* name,
      uint8_t nameLen,
      const uint8_t* tsanBytes,
      uint16_t tsanLength,
      uint8_t slotHint,
      bool loop,
      uint32_t updatedEpochSec,
      SaveOutcome& out
  ) {
    out = SaveOutcome{};
    if (!initialized_) return StoreResult::Unavailable;
    if (animId == nullptr || isAllZero(animId, LIB_ID_BYTES) ||
        name == nullptr || nameLen == 0u || nameLen > LIB_NAME_MAX_BYTES ||
        tsanBytes == nullptr || tsanLength < MIN_PACKAGE_BYTES || tsanLength > MAX_PACKAGE_BYTES) {
      return StoreResult::InvalidParam;
    }

    Package parsed{};
    const Result parseRes = parsePackage(tsanBytes, tsanLength, parsed);
    if (parseRes == Result::ChecksumMismatch) return StoreResult::ChecksumMismatch;
    if (parseRes != Result::Ok) return StoreResult::InvalidPackage;

    const uint8_t existingById = findSlotById(animId);
    uint8_t targetSlot = 0xFFu;
    if (slotHint != 0xFFu) {
      if (slotHint >= slotCount_) return StoreResult::InvalidParam;
      if (existingById != 0xFFu && existingById != slotHint) return StoreResult::DuplicateId;
      targetSlot = slotHint;
    } else if (existingById != 0xFFu) {
      targetSlot = existingById;
    } else {
      for (uint8_t s = 0u; s < slotCount_; ++s) {
        if (!slots_[s].occupied && !slots_[s].corrupt) {
          targetSlot = s;
          break;
        }
      }
      if (targetSlot == 0xFFu) {
        for (uint8_t s = 0u; s < slotCount_; ++s) {
          if (!slots_[s].occupied) {
            targetSlot = s;
            break;
          }
        }
      }
      if (targetSlot == 0xFFu) return StoreResult::StorageFull;
    }

    SlotMetadata& cur = slots_[targetSlot];
    if (cur.occupied && !cur.corrupt &&
        memcmp(cur.animId, animId, LIB_ID_BYTES) == 0 &&
        cur.nameLen == nameLen &&
        memcmp(cur.name, name, nameLen) == 0 &&
        cur.loop == loop &&
        cur.pkgLength == tsanLength &&
        cur.pkgCrc32 == parsed.crc32) {
      uint16_t readLen = 0u;
      if (readPackage(targetSlot, scratchTsan_, sizeof(scratchTsan_), readLen) == StoreResult::Ok &&
          readLen == tsanLength &&
          memcmp(scratchTsan_, tsanBytes, tsanLength) == 0) {
        out.slotIndex = targetSlot;
        out.pkgLength = tsanLength;
        out.pkgCrc32 = parsed.crc32;
        out.skippedIdentical = true;
        out.readbackVerified = true;
        return StoreResult::Ok;
      }
    }

    const uint8_t targetHalf = cur.hasActiveHalf ? static_cast<uint8_t>(cur.activeHalf ^ 1u) : 0u;
    const uint32_t nextSeq = cur.seq + 1u;
    const size_t sectorIdx = slotSector(targetSlot, targetHalf);
    const size_t recordSize = LIB_RECORD_HEADER_BYTES + tsanLength + TRAILER_CRC_BYTES;

    memset(scratchRecord_, 0xFF, recordSize);
    encodeRecordHeader(
        scratchRecord_,
        targetSlot,
        static_cast<uint8_t>(LIB_SLOT_FLAG_OCCUPIED | (loop ? LIB_SLOT_FLAG_LOOP : 0u)),
        nameLen,
        nextSeq,
        animId,
        name,
        SCHEMA_VERSION,
        parsed.presetCode,
        tsanLength,
        parsed.crc32,
        parsed.totalDurationMs,
        updatedEpochSec);
    memcpy(scratchRecord_ + LIB_RECORD_HEADER_BYTES, tsanBytes, tsanLength);
    const uint32_t recCrc = TwinSignalAnimation::crc32(
        scratchRecord_, LIB_RECORD_HEADER_BYTES + tsanLength);
    TwinSignalAnimation::writeU32(
        scratchRecord_ + LIB_RECORD_HEADER_BYTES + tsanLength, recCrc);

    if (!writeAndVerify(sectorIdx, scratchRecord_, scratchVerify_, recordSize)) {
      return StoreResult::StorageError;
    }

    SlotMetadata verifiedMeta{};
    uint16_t readLen = 0u;
    if (!decodeAndValidateRecord(
            scratchVerify_, recordSize, targetSlot, verifiedMeta, scratchTsan_, readLen)) {
      return StoreResult::StorageError;
    }
    if (readLen != tsanLength || memcmp(scratchTsan_, tsanBytes, tsanLength) != 0) {
      return StoreResult::StorageError;
    }

    verifiedMeta.hasActiveHalf = true;
    verifiedMeta.activeHalf = targetHalf;
    cur = verifiedMeta;

    out.slotIndex = targetSlot;
    out.pkgLength = tsanLength;
    out.pkgCrc32 = parsed.crc32;
    out.skippedIdentical = false;
    out.readbackVerified = true;
    return StoreResult::Ok;
  }

  StoreResult renameSlot(
      uint8_t slotIndex,
      const uint8_t* name,
      uint8_t nameLen,
      uint32_t updatedEpochSec
  ) {
    if (!initialized_) return StoreResult::Unavailable;
    if (slotIndex >= slotCount_ || name == nullptr || nameLen == 0u || nameLen > LIB_NAME_MAX_BYTES) {
      return StoreResult::InvalidParam;
    }
    const SlotMetadata& cur = slots_[slotIndex];
    if (!cur.occupied || cur.corrupt) return StoreResult::NotFound;
    if (cur.nameLen == nameLen && memcmp(cur.name, name, nameLen) == 0) {
      return StoreResult::Ok;
    }

    uint16_t tsanLen = 0u;
    const StoreResult readRes = readPackage(slotIndex, scratchRename_, sizeof(scratchRename_), tsanLen);
    if (readRes != StoreResult::Ok) return readRes;

    SaveOutcome out{};
    return saveAnimation(
        cur.animId,
        name,
        nameLen,
        scratchRename_,
        tsanLen,
        slotIndex,
        cur.loop,
        updatedEpochSec,
        out);
  }

  StoreResult deleteSlot(uint8_t slotIndex, bool& outDeleted, uint32_t& outPrevCrc32) {
    outDeleted = false;
    outPrevCrc32 = 0u;
    if (!initialized_) return StoreResult::Unavailable;
    if (slotIndex >= slotCount_) return StoreResult::InvalidParam;

    SlotMetadata& cur = slots_[slotIndex];
    outPrevCrc32 = cur.pkgCrc32;
    if (!cur.occupied && !cur.corrupt) {
      return StoreResult::Ok;
    }

    const uint8_t targetHalf = cur.hasActiveHalf ? static_cast<uint8_t>(cur.activeHalf ^ 1u) : 0u;
    const uint32_t nextSeq = cur.seq + 1u;
    const size_t sectorIdx = slotSector(slotIndex, targetHalf);
    const size_t tombSize = LIB_RECORD_HEADER_BYTES + TRAILER_CRC_BYTES;

    uint8_t zerosId[LIB_ID_BYTES]{};
    uint8_t zerosName[LIB_NAME_MAX_BYTES]{};
    memset(scratchRecord_, 0, tombSize);
    encodeRecordHeader(
        scratchRecord_,
        slotIndex,
        0u,
        0u,
        nextSeq,
        zerosId,
        zerosName,
        LIB_RECORD_VERSION,
        0u,
        0u,
        0u,
        0u,
        0u);
    const uint32_t recCrc = TwinSignalAnimation::crc32(scratchRecord_, LIB_RECORD_HEADER_BYTES);
    TwinSignalAnimation::writeU32(scratchRecord_ + LIB_RECORD_HEADER_BYTES, recCrc);

    if (!writeAndVerify(sectorIdx, scratchRecord_, scratchVerify_, tombSize)) {
      return StoreResult::StorageError;
    }

    if (cur.hasActiveHalf) {
      backend_->eraseSector(slotSector(slotIndex, cur.activeHalf));
    }

    cur = SlotMetadata{};
    cur.seq = nextSeq;
    cur.hasActiveHalf = true;
    cur.activeHalf = targetHalf;
    outDeleted = true;

    if (selectedSlot_ == slotIndex) {
      setSelected(0xFFu, 0u);
    }
    return StoreResult::Ok;
  }

  StoreResult verifySlot(uint8_t slotIndex, VerifyOutcome& out) {
    out = VerifyOutcome{};
    if (!initialized_) return StoreResult::Unavailable;
    if (slotIndex >= slotCount_) return StoreResult::InvalidParam;

    SlotMetadata& cur = slots_[slotIndex];
    if (!cur.occupied && !cur.corrupt) return StoreResult::Ok;
    if (!cur.hasActiveHalf) {
      cur.corrupt = true;
      cur.occupied = false;
      return StoreResult::CorruptRecord;
    }

    const size_t sectorOff = slotSector(slotIndex, cur.activeHalf) * FLASH_SECTOR_BYTES;
    if (!backend_->read(sectorOff, scratchVerify_, LIB_RECORD_MAX_BYTES)) {
      return StoreResult::StorageError;
    }

    // The shared record decoder performs the same header, bounds, record-CRC,
    // and embedded-package checks as the historical inline path; the stage
    // code only preserves its per-stage error mapping.
    SlotMetadata decoded{};
    uint16_t decodedLen = 0u;
    RecordStage stage = RecordStage::Ok;
    if (decodeAndValidateRecord(
            scratchVerify_, LIB_RECORD_MAX_BYTES, slotIndex, decoded, nullptr, decodedLen, &stage) &&
        decoded.occupied) {
      out.occupied = true;
      out.recordCrcOk = true;
      out.pkgLength = decoded.pkgLength;
      out.pkgCrc32 = decoded.pkgCrc32;
      out.tsanParseOk = true;
      return StoreResult::Ok;
    }

    cur.corrupt = true;
    cur.occupied = false;
    switch (stage) {
      case RecordStage::CrcMismatch:
      case RecordStage::PackageCrcMismatch:
        return StoreResult::ChecksumMismatch;
      case RecordStage::PackageInvalid:
        return StoreResult::InvalidPackage;
      default:
        return StoreResult::CorruptRecord;
    }
  }

  StoreResult readPackage(
      uint8_t slotIndex,
      uint8_t* dst,
      size_t dstCap,
      uint16_t& outLen
  ) {
    outLen = 0u;
    if (!initialized_) return StoreResult::Unavailable;
    if (slotIndex >= slotCount_ || dst == nullptr) return StoreResult::InvalidParam;

    SlotMetadata& cur = slots_[slotIndex];
    if (!cur.occupied || cur.corrupt || !cur.hasActiveHalf) {
      return cur.corrupt ? StoreResult::CorruptRecord : StoreResult::NotFound;
    }
    if (cur.pkgLength < MIN_PACKAGE_BYTES || cur.pkgLength > MAX_PACKAGE_BYTES ||
        dstCap < cur.pkgLength) {
      return StoreResult::InvalidParam;
    }

    const size_t recSize = LIB_RECORD_HEADER_BYTES + cur.pkgLength + TRAILER_CRC_BYTES;
    const size_t sectorOff = slotSector(slotIndex, cur.activeHalf) * FLASH_SECTOR_BYTES;
    if (!backend_->read(sectorOff, scratchVerify_, recSize)) {
      return StoreResult::StorageError;
    }

    SlotMetadata verified{};
    uint16_t len = 0u;
    if (!decodeAndValidateRecord(scratchVerify_, recSize, slotIndex, verified, dst, len)) {
      cur.corrupt = true;
      cur.occupied = false;
      return StoreResult::CorruptRecord;
    }
    outLen = len;
    return StoreResult::Ok;
  }

  StoreResult setSelected(uint8_t slotIndex, uint8_t playbackFlags) {
    if (!initialized_) return StoreResult::Unavailable;
    uint8_t nextId[LIB_ID_BYTES]{};
    if (slotIndex != 0xFFu) {
      if (slotIndex >= slotCount_) return StoreResult::InvalidParam;
      if (!slots_[slotIndex].occupied || slots_[slotIndex].corrupt) return StoreResult::NotFound;
      memcpy(nextId, slots_[slotIndex].animId, LIB_ID_BYTES);
    } else {
      playbackFlags = 0u;
    }

    if (hasActiveControlHalf_ &&
        selectedSlot_ == slotIndex &&
        playbackFlags_ == playbackFlags &&
        memcmp(selectedAnimId_, nextId, LIB_ID_BYTES) == 0) {
      return StoreResult::Ok;
    }

    const uint8_t targetHalf = hasActiveControlHalf_
                                   ? static_cast<uint8_t>(activeControlHalf_ ^ 1u)
                                   : 0u;
    const uint32_t nextSeq = controlSeq_ + 1u;
    uint8_t buf[LIB_CTRL_BYTES]{};
    memcpy(buf, "TSAI", 4u);
    buf[4] = LIB_CTRL_VERSION;
    buf[5] = slotIndex;
    buf[6] = playbackFlags;
    buf[7] = 0u;
    TwinSignalAnimation::writeU32(buf + 8u, nextSeq);
    memcpy(buf + 12u, nextId, LIB_ID_BYTES);
    const uint32_t crc = TwinSignalAnimation::crc32(buf, LIB_CTRL_BYTES - 4u);
    TwinSignalAnimation::writeU32(buf + LIB_CTRL_BYTES - 4u, crc);

    uint8_t readBack[LIB_CTRL_BYTES]{};
    if (!writeAndVerify(targetHalf, buf, readBack, sizeof(buf))) {
      return StoreResult::StorageError;
    }

    activeControlHalf_ = targetHalf;
    hasActiveControlHalf_ = true;
    controlSeq_ = nextSeq;
    selectedSlot_ = slotIndex;
    playbackFlags_ = playbackFlags;
    memcpy(selectedAnimId_, nextId, LIB_ID_BYTES);
    return StoreResult::Ok;
  }

 private:
  FlashBackend* backend_ = nullptr;
  bool initialized_ = false;
  uint8_t slotCount_ = 0u;
  SlotMetadata slots_[MAX_LIB_SLOTS]{};

  uint8_t selectedSlot_ = 0xFFu;
  uint8_t playbackFlags_ = 0u;
  uint32_t controlSeq_ = 0u;
  uint8_t activeControlHalf_ = 0u;
  bool hasActiveControlHalf_ = false;
  uint8_t selectedAnimId_[LIB_ID_BYTES]{};

  uint8_t scratchRecord_[LIB_RECORD_MAX_BYTES]{};
  uint8_t scratchVerify_[LIB_RECORD_MAX_BYTES]{};
  uint8_t scratchTsan_[MAX_PACKAGE_BYTES]{};
  uint8_t scratchRename_[MAX_PACKAGE_BYTES]{};

  // Erases the sector, writes the payload, reads it back, and compares byte
  // for byte before the caller commits any in-RAM metadata. On failure the
  // half may hold a partial record; A/B selection treats the uncommitted half
  // as stale, so crash safety is unchanged.
  bool writeAndVerify(size_t sectorIdx, const uint8_t* src, uint8_t* readback, size_t len) {
    const size_t offset = sectorIdx * FLASH_SECTOR_BYTES;
    return backend_->eraseSector(sectorIdx) &&
           backend_->write(offset, src, len) &&
           backend_->read(offset, readback, len) &&
           memcmp(readback, src, len) == 0;
  }

  static size_t slotSector(uint8_t slotIndex, uint8_t half) {
    return 2u + static_cast<size_t>(slotIndex) * 2u + (half & 1u);
  }

  static bool isAllZero(const uint8_t* p, size_t len) {
    for (size_t i = 0u; i < len; ++i) {
      if (p[i] != 0u) return false;
    }
    return true;
  }

  static bool isAllErased(const uint8_t* p, size_t len) {
    for (size_t i = 0u; i < len; ++i) {
      if (p[i] != 0xFFu) return false;
    }
    return true;
  }

  static void encodeRecordHeader(
      uint8_t dst[LIB_RECORD_HEADER_BYTES],
      uint8_t slotIndex,
      uint8_t flags,
      uint8_t nameLen,
      uint32_t seq,
      const uint8_t animId[LIB_ID_BYTES],
      const uint8_t* name,
      uint8_t pkgSchemaVersion,
      uint8_t presetCode,
      uint16_t pkgLength,
      uint32_t pkgCrc32,
      uint16_t totalDurationMs,
      uint32_t updatedEpochSec
  ) {
    memset(dst, 0, LIB_RECORD_HEADER_BYTES);
    memcpy(dst, "TSAR", 4u);
    dst[4] = LIB_RECORD_VERSION;
    dst[5] = slotIndex;
    dst[6] = flags;
    dst[7] = nameLen;
    TwinSignalAnimation::writeU32(dst + 8u, seq);
    memcpy(dst + 12u, animId, LIB_ID_BYTES);
    if (name != nullptr && nameLen > 0u) {
      memcpy(dst + 28u, name, nameLen);
    }
    dst[52] = pkgSchemaVersion;
    dst[53] = presetCode;
    TwinSignalAnimation::writeU16(dst + 54u, pkgLength);
    TwinSignalAnimation::writeU32(dst + 56u, pkgCrc32);
    TwinSignalAnimation::writeU16(dst + 60u, totalDurationMs);
    TwinSignalAnimation::writeU16(dst + 62u, 0u);
    TwinSignalAnimation::writeU32(dst + 64u, updatedEpochSec);
  }

  // Failure stages of decodeAndValidateRecord, in check order. verifySlot uses
  // them to keep its historical per-stage StoreResult mapping; all other
  // callers only look at the boolean result.
  enum class RecordStage : uint8_t {
    Ok = 0,
    BadHeader,           // magic, version, or slot mismatch
    BadSeq,              // zero sequence number
    TombstoneInvalid,    // unoccupied record failed tombstone validation
    BadBounds,           // name, schema, package length, or id validation
    CrcMismatch,         // record CRC mismatch
    PackageCrcMismatch,  // embedded TSAN package CRC mismatch
    PackageInvalid       // embedded TSAN parse failure or header CRC-field mismatch
  };

  static bool decodeAndValidateRecord(
      const uint8_t* rec,
      size_t bufLen,
      uint8_t expectedSlot,
      SlotMetadata& outMeta,
      uint8_t* outTsan,
      uint16_t& outTsanLen,
      RecordStage* stage = nullptr
  ) {
    outTsanLen = 0u;
    if (stage != nullptr) *stage = RecordStage::BadHeader;
    if (rec == nullptr || bufLen < LIB_RECORD_HEADER_BYTES + TRAILER_CRC_BYTES) return false;
    if (memcmp(rec, "TSAR", 4u) != 0 || rec[4] != LIB_RECORD_VERSION || rec[5] != expectedSlot) {
      return false;
    }
    const uint8_t flags = rec[6];
    const uint8_t nameLen = rec[7];
    const uint32_t seq = TwinSignalAnimation::readU32(rec + 8u);
    const uint8_t pkgSchema = rec[52];
    const uint8_t presetCode = rec[53];
    const uint16_t pkgLen = TwinSignalAnimation::readU16(rec + 54u);
    const uint32_t pkgCrc = TwinSignalAnimation::readU32(rec + 56u);
    const uint16_t totalDur = TwinSignalAnimation::readU16(rec + 60u);
    const uint32_t updatedSec = TwinSignalAnimation::readU32(rec + 64u);

    if (stage != nullptr) *stage = RecordStage::BadSeq;
    if (seq == 0u) return false;
    const bool occupied = (flags & LIB_SLOT_FLAG_OCCUPIED) != 0u;
    if (!occupied) {
      if (pkgLen != 0u) return false;
      const size_t tombSize = LIB_RECORD_HEADER_BYTES + TRAILER_CRC_BYTES;
      if (bufLen < tombSize) return false;
      const uint32_t crc = TwinSignalAnimation::crc32(rec, LIB_RECORD_HEADER_BYTES);
      if (stage != nullptr) *stage = RecordStage::TombstoneInvalid;
      if (crc != TwinSignalAnimation::readU32(rec + LIB_RECORD_HEADER_BYTES)) return false;
      outMeta = SlotMetadata{};
      outMeta.occupied = false;
      outMeta.seq = seq;
      return true;
    }

    if (stage != nullptr) *stage = RecordStage::BadBounds;
    if (nameLen == 0u || nameLen > LIB_NAME_MAX_BYTES ||
        pkgSchema != SCHEMA_VERSION ||
        pkgLen < MIN_PACKAGE_BYTES || pkgLen > MAX_PACKAGE_BYTES ||
        isAllZero(rec + 12u, LIB_ID_BYTES)) {
      return false;
    }
    const size_t recSize = LIB_RECORD_HEADER_BYTES + pkgLen + TRAILER_CRC_BYTES;
    if (bufLen < recSize) return false;

    if (stage != nullptr) *stage = RecordStage::CrcMismatch;
    const uint32_t recCrc = TwinSignalAnimation::crc32(rec, LIB_RECORD_HEADER_BYTES + pkgLen);
    if (recCrc != TwinSignalAnimation::readU32(rec + LIB_RECORD_HEADER_BYTES + pkgLen)) {
      return false;
    }

    Package parsed{};
    const Result parseRes = parsePackage(rec + LIB_RECORD_HEADER_BYTES, pkgLen, parsed);
    if (parseRes != Result::Ok || parsed.crc32 != pkgCrc) {
      if (stage != nullptr) {
        *stage = (parseRes == Result::ChecksumMismatch) ? RecordStage::PackageCrcMismatch
                                                        : RecordStage::PackageInvalid;
      }
      return false;
    }

    if (outTsan != nullptr) {
      memcpy(outTsan, rec + LIB_RECORD_HEADER_BYTES, pkgLen);
      outTsanLen = pkgLen;
    }

    outMeta = SlotMetadata{};
    outMeta.occupied = true;
    outMeta.corrupt = false;
    outMeta.loop = (flags & LIB_SLOT_FLAG_LOOP) != 0u;
    outMeta.schemaVersion = pkgSchema;
    outMeta.presetCode = presetCode;
    outMeta.nameLen = nameLen;
    outMeta.seq = seq;
    outMeta.pkgLength = pkgLen;
    outMeta.totalDurationMs = totalDur > 0u ? totalDur : parsed.totalDurationMs;
    outMeta.pkgCrc32 = pkgCrc;
    outMeta.updatedEpochSec = updatedSec;
    memcpy(outMeta.animId, rec + 12u, LIB_ID_BYTES);
    memcpy(outMeta.name, rec + 28u, nameLen);
    if (stage != nullptr) *stage = RecordStage::Ok;
    return true;
  }

  void scanControlBlock() {
    uint32_t bestSeq = 0u;
    for (uint8_t half = 0u; half < 2u; ++half) {
      uint8_t buf[LIB_CTRL_BYTES]{};
      if (!backend_->read(static_cast<size_t>(half) * FLASH_SECTOR_BYTES, buf, sizeof(buf))) {
        continue;
      }
      if (memcmp(buf, "TSAI", 4u) != 0 || buf[4] != LIB_CTRL_VERSION) continue;
      const uint32_t crc = TwinSignalAnimation::crc32(buf, LIB_CTRL_BYTES - 4u);
      if (crc != TwinSignalAnimation::readU32(buf + LIB_CTRL_BYTES - 4u)) continue;
      const uint32_t seq = TwinSignalAnimation::readU32(buf + 8u);
      if (seq > bestSeq) {
        bestSeq = seq;
        controlSeq_ = seq;
        activeControlHalf_ = half;
        hasActiveControlHalf_ = true;
        selectedSlot_ = buf[5];
        playbackFlags_ = buf[6];
        memcpy(selectedAnimId_, buf + 12u, LIB_ID_BYTES);
      }
    }
  }

  void scanSlot(uint8_t slotIndex) {
    bool foundValid = false;
    bool sawNonErased = false;
    SlotMetadata best{};
    uint8_t bestHalf = 0u;

    for (uint8_t half = 0u; half < 2u; ++half) {
      const size_t sectorOff = slotSector(slotIndex, half) * FLASH_SECTOR_BYTES;
      if (!backend_->read(sectorOff, scratchVerify_, LIB_RECORD_MAX_BYTES)) continue;
      if (isAllErased(scratchVerify_, LIB_RECORD_HEADER_BYTES)) continue;
      sawNonErased = true;

      SlotMetadata candidate{};
      uint16_t dummyLen = 0u;
      if (decodeAndValidateRecord(
              scratchVerify_, LIB_RECORD_MAX_BYTES, slotIndex, candidate, nullptr, dummyLen)) {
        if (!foundValid || candidate.seq > best.seq) {
          foundValid = true;
          best = candidate;
          bestHalf = half;
        }
      }
    }

    if (foundValid) {
      best.hasActiveHalf = true;
      best.activeHalf = bestHalf;
      slots_[slotIndex] = best;
    } else if (sawNonErased) {
      slots_[slotIndex] = SlotMetadata{};
      slots_[slotIndex].corrupt = true;
    } else {
      slots_[slotIndex] = SlotMetadata{};
    }
  }
};

} // namespace TwinSignalCustomAnimation
