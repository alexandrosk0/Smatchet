#include "Platform/ExecutablePath.h"

#if defined(_WIN32)
#include "Platform/Win32Text.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>

#include <cstdint>
#include <cstring>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace smatchet {
namespace platform {

#if defined(_WIN32)

std::wstring ExecutablePathWide() {
    return win32::ReadString(
        [](wchar_t* buffer, unsigned long size) { return GetModuleFileNameW(nullptr, buffer, size); });
}

std::string ExecutablePath() { return win32::WideToUtf8(ExecutablePathWide()); }

#elif defined(__APPLE__)

std::string ExecutablePath() {
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size); // fails by design and reports the size, NUL included
    std::string path(size, '\0');
    if (size == 0 || _NSGetExecutablePath(&path[0], &size) != 0) {
        return std::string();
    }
    path.resize(std::strlen(path.c_str()));
    return path;
}

#elif defined(__linux__)

std::string ExecutablePath() {
    std::string path(256, '\0');
    for (;;) {
        const ssize_t got = readlink("/proc/self/exe", &path[0], path.size());
        if (got <= 0) {
            return std::string();
        }
        if (static_cast<std::size_t>(got) < path.size()) { // a full buffer may be a cut-off path
            path.resize(static_cast<std::size_t>(got));
            return path;
        }
        path.resize(path.size() * 2);
    }
}

#else

std::string ExecutablePath() { return std::string(); }

#endif

} // namespace platform
} // namespace smatchet
