#include "Platform/Win32Text.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <limits>

namespace smatchet {
namespace win32 {

namespace {

// Both Windows calls take an int length and refuse 0.
bool ConvertibleLength(std::size_t length) {
    return length > 0 && length <= static_cast<std::size_t>((std::numeric_limits<int>::max)());
}

std::wstring ToWide(const std::string& utf8, DWORD flags) {
    if (!ConvertibleLength(utf8.size())) {
        return std::wstring();
    }
    const int bytes = static_cast<int>(utf8.size());
    const int units = MultiByteToWideChar(CP_UTF8, flags, utf8.data(), bytes, nullptr, 0);
    if (units <= 0) {
        return std::wstring();
    }
    std::wstring wide(static_cast<std::size_t>(units), L'\0');
    if (MultiByteToWideChar(CP_UTF8, flags, utf8.data(), bytes, &wide[0], units) != units) {
        return std::wstring();
    }
    return wide;
}

std::string ToUtf8(const std::wstring& wide, DWORD flags) {
    if (!ConvertibleLength(wide.size())) {
        return std::string();
    }
    const int units = static_cast<int>(wide.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, flags, wide.data(), units, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return std::string();
    }
    std::string utf8(static_cast<std::size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, flags, wide.data(), units, &utf8[0], bytes, nullptr, nullptr) != bytes) {
        return std::string();
    }
    return utf8;
}

} // namespace

std::wstring Utf8ToWide(const std::string& utf8) {
    // A Windows call stops at a NUL, so the rest of the name would be dropped without a word.
    return utf8.find('\0') == std::string::npos ? ToWide(utf8, MB_ERR_INVALID_CHARS) : std::wstring();
}

std::string WideToUtf8(const std::wstring& wide) { return ToUtf8(wide, WC_ERR_INVALID_CHARS); }

std::wstring Utf8ToWideLossy(const std::string& utf8) { return ToWide(utf8, 0); }

std::string WideToUtf8Lossy(const std::wstring& wide) { return ToUtf8(wide, 0); }

std::string EnvironmentUtf8(const char* name) {
    const std::wstring wideName = Utf8ToWide(name != nullptr ? name : "");
    if (wideName.empty()) {
        return std::string();
    }
    return WideToUtf8(ReadString([&wideName](wchar_t* buffer, unsigned long size) {
        return GetEnvironmentVariableW(wideName.c_str(), buffer, size);
    }));
}

} // namespace win32
} // namespace smatchet

#endif // _WIN32
