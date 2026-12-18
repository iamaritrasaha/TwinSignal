// Single verified CRC-32 (reflected, polynomial 0xEDB88320) shared by the
// animation package decoder, the flash library records, and the TSOT OTA image
// check. Previously duplicated in twinsignal_animation.h and
// twinsignal_ble_ota.cpp.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace TwinSignalCrc {

// Streaming update: folds len bytes into crc. Start a new stream from
// 0xFFFFFFFFu and finalize with the bitwise NOT (see crc32 below).
inline uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc;
}

// One-shot CRC-32 of a buffer.
inline uint32_t crc32(const uint8_t* bytes, size_t length) {
  return crc32Update(0xFFFFFFFFu, bytes, length) ^ 0xFFFFFFFFu;
}

}  // namespace TwinSignalCrc
