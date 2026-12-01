// TwinSignal BLE application authentication state, protocol v2.
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace TwinSignalSecurity {

static constexpr size_t KEY_BYTES = 32;
static constexpr size_t NONCE_BYTES = 16;
static constexpr size_t DEVICE_ID_BYTES = 6;
static constexpr size_t PROOF_BYTES = 32;
static constexpr uint32_t CHALLENGE_TTL_MS = 30000u;

using ProofVerifier = bool (*)(
    const uint8_t* key,
    size_t keyLen,
    const uint8_t* message,
    size_t messageLen,
    const uint8_t proof[PROOF_BYTES]
);

inline size_t buildProofMessage(
    const uint8_t deviceId[DEVICE_ID_BYTES],
    const uint8_t serverNonce[NONCE_BYTES],
    const uint8_t clientNonce[NONCE_BYTES],
    uint32_t firstCounter,
    uint8_t out[80]
) {
    // The trailing NUL is part of the domain separator and wire specification.
    static constexpr char AUTH_V2_DOMAIN_SEPARATOR[] = "TwinSignal BLE Auth v2";
    size_t offset = 0;
    memcpy(out + offset, AUTH_V2_DOMAIN_SEPARATOR, sizeof(AUTH_V2_DOMAIN_SEPARATOR));
    offset += sizeof(AUTH_V2_DOMAIN_SEPARATOR);
    out[offset++] = 2; // protocol major
    memcpy(out + offset, deviceId, DEVICE_ID_BYTES);
    offset += DEVICE_ID_BYTES;
    memcpy(out + offset, serverNonce, NONCE_BYTES);
    offset += NONCE_BYTES;
    memcpy(out + offset, clientNonce, NONCE_BYTES);
    offset += NONCE_BYTES;
    out[offset++] = static_cast<uint8_t>(firstCounter);
    out[offset++] = static_cast<uint8_t>(firstCounter >> 8);
    out[offset++] = static_cast<uint8_t>(firstCounter >> 16);
    out[offset++] = static_cast<uint8_t>(firstCounter >> 24);
    return offset;
}

class AuthSession {
public:
    bool issueChallenge(uint16_t connHandle, const uint8_t nonce[NONCE_BYTES], uint32_t nowMs) {
        reset();
        if (connHandle == INVALID_CONN) return false;
        uint8_t any = 0;
        for (size_t i = 0; i < NONCE_BYTES; ++i) any |= nonce[i];
        if (any == 0) return false;
        pending_ = true;
        pendingConn_ = connHandle;
        pendingAtMs_ = nowMs;
        memcpy(serverNonce_, nonce, NONCE_BYTES);
        return true;
    }

    bool authenticate(
        uint16_t connHandle,
        const uint8_t deviceId[DEVICE_ID_BYTES],
        const uint8_t clientNonce[NONCE_BYTES],
        uint32_t firstCounter,
        const uint8_t proof[PROOF_BYTES],
        const uint8_t* key,
        size_t keyLen,
        uint32_t nowMs,
        bool linkEncrypted,
        bool linkMitmAuthenticated,
        ProofVerifier verify
    ) {
        if (!pending_ || pendingConn_ != connHandle) return false;
        const bool expired = static_cast<uint32_t>(nowMs - pendingAtMs_) > CHALLENGE_TTL_MS;
        uint8_t serverNonce[NONCE_BYTES];
        memcpy(serverNonce, serverNonce_, sizeof(serverNonce));
        pending_ = false; // Consume before checking the proof: retries need a new nonce.
        memset(serverNonce_, 0, sizeof(serverNonce_));
        if (expired || !linkEncrypted || !linkMitmAuthenticated ||
            key == nullptr || keyLen != KEY_BYTES || verify == nullptr) {
            memset(serverNonce, 0, sizeof(serverNonce));
            return false;
        }

        uint8_t message[80]{};
        const size_t messageLen = buildProofMessage(deviceId, serverNonce, clientNonce, firstCounter, message);
        const bool valid = verify(key, keyLen, message, messageLen, proof);
        memset(serverNonce, 0, sizeof(serverNonce));
        memset(message, 0, sizeof(message));
        if (!valid) return false;

        authorized_ = true;
        authorizedConn_ = connHandle;
        expectedCounter_ = firstCounter;
        return true;
    }

    bool expectsCommand(uint16_t connHandle, uint32_t counter) const {
        return authorized_ && authorizedConn_ == connHandle && expectedCounter_ != UINT32_MAX &&
            counter == expectedCounter_;
    }

    bool consumeCommand(uint16_t connHandle, uint32_t counter) {
        if (!expectsCommand(connHandle, counter)) return false;
        ++expectedCounter_;
        return true;
    }

    bool isAuthorized(uint16_t connHandle) const {
        return authorized_ && authorizedConn_ == connHandle;
    }

    void reset() {
        pending_ = false;
        pendingConn_ = INVALID_CONN;
        pendingAtMs_ = 0;
        memset(serverNonce_, 0, sizeof(serverNonce_));
        authorized_ = false;
        authorizedConn_ = INVALID_CONN;
        expectedCounter_ = 0;
    }

    static constexpr uint16_t INVALID_CONN = 0xFFFFu;

private:
    bool pending_ = false;
    uint16_t pendingConn_ = INVALID_CONN;
    uint32_t pendingAtMs_ = 0;
    uint8_t serverNonce_[NONCE_BYTES]{};
    bool authorized_ = false;
    uint16_t authorizedConn_ = INVALID_CONN;
    uint32_t expectedCounter_ = 0;
};

} // namespace TwinSignalSecurity
