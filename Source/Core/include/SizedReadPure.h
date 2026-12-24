#pragma once

// Reads a string whose length is not known up front from an API that fills a caller's buffer, by growing the buffer
// until it fits: GetEnvironmentVariableW and GetModuleFileNameW (FileIo.cpp). Pure and header-only, so the growth rule
// is tested on every platform. C++14.

#include <algorithm>
#include <cstddef>
#include <string>

namespace smatchet {
namespace fileio {

constexpr std::size_t kSizedReadFirstChars = 260;  // MAX_PATH: nearly every path fits at once
constexpr std::size_t kSizedReadMaxChars = 65536u; // twice the longest Windows path or environment value

/// `read(buffer, capacity)` fills at most `capacity` characters and returns: 0 for no value or an error; less than
/// `capacity` for the number of characters written (no terminator counted); `capacity` or more when the value did not
/// fit, either the size it needs or just `capacity` (truncated). Returns the value, empty for none, for an error, or
/// for a value longer than kSizedReadMaxChars. Never returns a truncated value.
template <typename Char, typename Read> std::basic_string<Char> ReadSized(Read read) {
    std::basic_string<Char> buffer;
    std::size_t capacity = kSizedReadFirstChars;
    while (capacity <= kSizedReadMaxChars) {
        buffer.assign(capacity, Char());
        const std::size_t n = read(&buffer[0], capacity);
        if (n < capacity) {
            buffer.resize(n);
            return buffer;
        }
        if (n > kSizedReadMaxChars || capacity == kSizedReadMaxChars) {
            break;
        }
        capacity = std::min(kSizedReadMaxChars, std::max(n + 1, capacity * 2));
    }
    return std::basic_string<Char>();
}

} // namespace fileio
} // namespace smatchet
