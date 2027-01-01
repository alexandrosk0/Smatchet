#pragma once

// Overwriting a secret before its memory is given back. A std::string that is cleared, or that moves to a larger
// block, leaves its old text in memory. This covers the string itself, not copies made elsewhere.

#include <cstddef>
#include <string>

namespace smatchet {

/// Overwrites all the memory `s` owns, then empties it. The writes are volatile, so the compiler cannot drop them.
inline void SecureClear(std::string& s) noexcept {
    s.resize(s.capacity()); // never allocates, and makes every byte of the block part of the string
    if (!s.empty()) {
        volatile char* const bytes = &s[0];
        for (std::size_t i = 0; i < s.size(); ++i) {
            bytes[i] = '\0';
        }
    }
    s.clear();
}

/// `to = from` that leaves nothing of the old text behind. The two must not be the same string.
inline void SecureAssign(std::string& to, const std::string& from) {
    SecureClear(to);
    to = from;
}

} // namespace smatchet
