#pragma once

// Sha256 — a small, dependency-free, header-only SHA-256 (FIPS 180-4) used for
// content fingerprinting (e.g. the Lua script consent gate keys approvals on the
// sha-256 of the script bytes, and the attachment staging store records the digest
// of each staged copy). Header-only + inline so no translation unit needs
// registering in CMake and any consumer just includes this. NOT a constant-time /
// side-channel-hardened primitive — it is a content digest, not a MAC or password
// hash. The streaming class takes input in pieces, as when a file is copied chunk
// by chunk, and the one-shot hex helper takes a single in-memory buffer.

#include <cstddef>
#include <cstdint>
#include <string>

namespace smatchet {
namespace hashing {

namespace sha256_detail {
inline std::uint32_t Rotr(std::uint32_t value, unsigned bits) { return (value >> bits) | (value << (32u - bits)); }

inline void Compress(std::uint32_t h[8], const unsigned char* block) {
    static const std::uint32_t kRoundConstants[64] = {
        // SMATCHET_DEVIATION(rule=duplication; reason=fixed SHA-256 constants; owner=orchestrator; revisit=2099-01-01)
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        const unsigned char* p = block + i * 4;
        // SMATCHET_DEVIATION(rule=duplication; reason=a big-endian 32-bit load inside the SHA-256 schedule; this header stays dependency-free, so it does not borrow the image-dimension reader; owner=att-core; revisit=never)
        w[i] = (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
    }
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = hh + S1 + ch + kRoundConstants[i] + w[i];
        const std::uint32_t S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = S0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}
} // namespace sha256_detail

/// SHA-256 over input fed in pieces. FinalHex ends the stream; Update after it is ignored.
class Sha256Stream {
  public:
    void Update(const void* data, std::size_t n) {
        if (finished_) {
            return;
        }
        const auto* p = static_cast<const unsigned char*>(data);
        totalBytes_ += n;
        while (n > 0) {
            const std::size_t take = (64u - used_) < n ? (64u - used_) : n;
            for (std::size_t i = 0; i < take; ++i) {
                block_[used_ + i] = p[i];
            }
            used_ += take;
            p += take;
            n -= take;
            if (used_ == 64u) {
                sha256_detail::Compress(h_, block_);
                used_ = 0;
            }
        }
    }

    /// Lowercase hex digest (64 characters).
    std::string FinalHex() {
        if (!finished_) {
            const std::uint64_t bitLength = totalBytes_ * 8u;
            block_[used_++] = 0x80;
            if (used_ > 56u) {
                while (used_ < 64u) {
                    block_[used_++] = 0;
                }
                sha256_detail::Compress(h_, block_);
                used_ = 0;
            }
            while (used_ < 56u) {
                block_[used_++] = 0;
            }
            for (int shift = 56; shift >= 0; shift -= 8) {
                block_[used_++] = static_cast<unsigned char>((bitLength >> shift) & 0xffu);
            }
            sha256_detail::Compress(h_, block_);
            finished_ = true;
        }
        static const char* const kHex = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (int i = 0; i < 8; ++i) {
            for (int shift = 28; shift >= 0; shift -= 4) {
                out.push_back(kHex[(h_[i] >> shift) & 0xfu]);
            }
        }
        return out;
    }

  private:
    std::uint32_t h_[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                           0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    unsigned char block_[64] = {};
    std::size_t used_ = 0;
    std::uint64_t totalBytes_ = 0;
    bool finished_ = false;
};

inline std::string Sha256Hex(const std::string& bytes) {
    Sha256Stream s;
    s.Update(bytes.data(), bytes.size());
    return s.FinalHex();
}

} // namespace hashing
} // namespace smatchet
