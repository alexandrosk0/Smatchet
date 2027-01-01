#ifndef SMATCHET_PLATFORM_WIN32_TEXT_H
#define SMATCHET_PLATFORM_WIN32_TEXT_H

// Text at the Windows boundary: every std::string in Core is UTF-8, every Windows call takes UTF-16. This is the one
// place that converts between the two. Empty on other platforms. No <windows.h> here, so any header may include it.

#if defined(_WIN32)

#include <cstddef>
#include <string>

namespace smatchet {
namespace win32 {

/// For a path or a name: exact, or "" when `utf8` is not valid UTF-8 or holds a NUL. A caller that gets "" for a
/// non-empty input must fail; the result never names another file.
std::wstring Utf8ToWide(const std::string& utf8);

/// For a path or a name: exact, or "" when `wide` holds half of a surrogate pair, which UTF-8 cannot carry.
std::string WideToUtf8(const std::wstring& wide);

/// For text that is not a path (a log line, a command-line argument, a certificate subject): U+FFFD stands in for what
/// cannot be converted. "" only for an empty input or one over 2 GiB.
std::wstring Utf8ToWideLossy(const std::string& utf8);
std::string WideToUtf8Lossy(const std::wstring& wide);

/// The value of an environment variable in UTF-8; "" when it is not set or cannot be converted exactly.
std::string EnvironmentUtf8(const char* name);

/// The text of a Windows call `fill(wchar_t* buffer, unsigned long size)` that fills the buffer and returns the length,
/// or the size it needs; "" when it fails (returns 0). GetModuleFileNameW returns `size` itself when it cut the path
/// short, which counts as too small as well.
template <typename Fill> std::wstring ReadString(Fill fill) {
    std::wstring value(260, L'\0'); // MAX_PATH, enough for nearly every call
    for (;;) {
        const std::size_t got = fill(&value[0], static_cast<unsigned long>(value.size()));
        if (got < value.size()) {
            value.resize(got);
            return value;
        }
        value.resize(got > value.size() ? got : value.size() * 2);
    }
}

} // namespace win32
} // namespace smatchet

#endif // _WIN32

#endif // SMATCHET_PLATFORM_WIN32_TEXT_H
