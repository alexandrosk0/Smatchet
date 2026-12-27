#include "SecureRandom.h"

#include <cstdio>
#include <cstdlib> // arc4random_buf
#include <cstring>
#include <random>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h> // BCryptGenRandom
#pragma comment(lib, "bcrypt")
#elif defined(__linux__) && !defined(__ANDROID__)
#include <cerrno>
#include <sys/random.h> // getrandom
#endif

namespace smatchet {
namespace {

/// Fills `buf` from BCryptGenRandom (Windows), arc4random_buf (macOS, BSD, Android) or getrandom (Linux). False only
/// when the platform call failed or no branch applies; the caller then uses std::random_device, which the C++
/// standard does not promise to be unpredictable.
bool FillFromOs(unsigned char* buf, std::size_t n) {
#if defined(_WIN32)
    const NTSTATUS status = BCryptGenRandom(nullptr, buf, static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return BCRYPT_SUCCESS(status);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || defined(__ANDROID__)
    arc4random_buf(buf, n);
    return true;
#elif defined(__linux__)
    std::size_t off = 0;
    while (off < n) {
        const ssize_t got = getrandom(buf + off, n - off, 0);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        off += static_cast<std::size_t>(got);
    }
    return true;
#else
    (void)buf;
    (void)n;
    return false;
#endif
}

} // namespace

std::string SecureRandomHex(std::size_t byteCount) {
    std::vector<unsigned char> bytes(byteCount, 0);
    if (!FillFromOs(bytes.data(), byteCount)) {
        std::random_device rd;
        for (std::size_t i = 0; i < byteCount; i += sizeof(unsigned int)) {
            const unsigned int v = rd();
            const std::size_t left = byteCount - i;
            std::memcpy(&bytes[i], &v, left < sizeof(v) ? left : sizeof(v));
        }
    }
    std::string out;
    out.reserve(byteCount * 2);
    char buf[3];
    for (const unsigned char byte : bytes) {
        std::snprintf(buf, sizeof(buf), "%02x", static_cast<unsigned int>(byte));
        out += buf;
    }
    return out;
}

} // namespace smatchet
