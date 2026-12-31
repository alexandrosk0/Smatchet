#pragma once

// How a command line that started its own app instance (--spawn) tells that instance from any other program on
// the port, before it sends anything.
//
// The parent picks a port and a random token and hands both to the child. A port is not an identity: whatever
// listens there first gets the parent's requests. So the parent first asks the listener to prove that it holds
// the token, without sending the token: it sends a fresh random nonce, and the listener answers
// HMAC-SHA256(token, context | nonce | both ends of the connection it was asked on). Only the child can compute
// that, and because the message names the connection (the address and port the question was sent to, and the
// address and port it came from), an answer obtained on one connection does not verify on any other.
//
// Header-only and free of sockets, so both sides and the tests share one definition.

#include "Sha256.h"

#include <cstddef>
#include <string>

namespace smatchet {
namespace spawn {

/// The nonce is this many lowercase hex digits (128 bits).
constexpr std::size_t kSpawnNonceHexChars = 32;

/// The path the child answers on, without authentication. The query is `nonce=<hex>`.
constexpr const char* kSpawnReadyPath = "/mcp/spawn-ready";

namespace proof_detail {
inline int HexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

/// The 32 raw bytes of SHA-256(bytes).
inline std::string Sha256Raw(const std::string& bytes) {
    const std::string hex = hashing::Sha256Hex(bytes);
    std::string raw;
    raw.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        raw.push_back(static_cast<char>((HexValue(hex[i]) << 4) | HexValue(hex[i + 1])));
    }
    return raw;
}
} // namespace proof_detail

/// HMAC-SHA256 (RFC 2104) of `message` under `key`, as 64 lowercase hex digits.
inline std::string HmacSha256Hex(const std::string& key, const std::string& message) {
    constexpr std::size_t kBlock = 64;
    std::string blockKey = key.size() > kBlock ? proof_detail::Sha256Raw(key) : key;
    blockKey.resize(kBlock, '\0');
    std::string inner(kBlock, '\0');
    std::string outer(kBlock, '\0');
    for (std::size_t i = 0; i < kBlock; ++i) {
        inner[i] = static_cast<char>(static_cast<unsigned char>(blockKey[i]) ^ 0x36u);
        outer[i] = static_cast<char>(static_cast<unsigned char>(blockKey[i]) ^ 0x5cu);
    }
    return hashing::Sha256Hex(outer + proof_detail::Sha256Raw(inner + message));
}

/// True for exactly kSpawnNonceHexChars lowercase hex digits.
inline bool IsSpawnNonce(const std::string& nonce) {
    if (nonce.size() != kSpawnNonceHexChars) {
        return false;
    }
    for (const char c : nonce) {
        if (proof_detail::HexValue(c) < 0) {
            return false;
        }
    }
    return true;
}

/// True for an address text that can stand in the proof: short, printable, one line.
inline bool IsSpawnPeerAddress(const std::string& address) {
    if (address.empty() || address.size() > 64) {
        return false;
    }
    for (const char c : address) {
        if (c <= ' ' || c > '~') {
            return false;
        }
    }
    return true;
}

inline bool IsTcpPort(int port) { return port > 0 && port <= 65535; }

/// What the holder of `token` answers to `nonce` on the connection from `peerAddress`:`peerPort` to
/// `listenAddress`:`port`, each as that side sees its own connection. Naming all four makes an answer worthless on
/// any other connection, so it cannot be fetched over one connection and handed on over another. Empty when there
/// is no token or a value is malformed: no proof exists for those.
inline std::string SpawnReadyProof(const std::string& token, const std::string& nonce, const std::string& listenAddress,
                                   int port, const std::string& peerAddress, int peerPort) {
    if (token.empty() || !IsSpawnNonce(nonce) || !IsSpawnPeerAddress(listenAddress) || !IsTcpPort(port) ||
        !IsSpawnPeerAddress(peerAddress) || !IsTcpPort(peerPort)) {
        return std::string();
    }
    return HmacSha256Hex(token, std::string("smatchet-spawn-ready-v1\n") + nonce + "\n" + listenAddress + "\n" +
                                    std::to_string(port) + "\n" + peerAddress + "\n" + std::to_string(peerPort));
}

/// True when `answer` is the proof for these values. The comparison takes the same time wherever the first
/// difference is.
inline bool IsSpawnReadyProof(const std::string& answer, const std::string& token, const std::string& nonce,
                              const std::string& listenAddress, int port, const std::string& peerAddress,
                              int peerPort) {
    const std::string expected = SpawnReadyProof(token, nonce, listenAddress, port, peerAddress, peerPort);
    if (expected.empty() || answer.size() != expected.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        diff = static_cast<unsigned char>(
            diff | (static_cast<unsigned char>(answer[i]) ^ static_cast<unsigned char>(expected[i])));
    }
    return diff == 0;
}

} // namespace spawn
} // namespace smatchet
