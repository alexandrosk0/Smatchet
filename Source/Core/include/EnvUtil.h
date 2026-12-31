#pragma once

// EnvUtil — one portable environment-variable read. On Windows the value is read as UTF-16 and returned as UTF-8, so a
// folder with any letter in its name comes back whole (getenv and _dupenv_s give the ANSI code page, with '?' for the
// letters it does not have); POSIX uses getenv. Returns "" when the variable is unset (or its value cannot be read
// exactly), never null. A Windows target that calls it links Platform/Win32Text.cpp.

#include "Platform/Win32Text.h"

#include <cstdlib>
#include <string>

namespace smatchet {
namespace env {

inline std::string ReadVar(const char* name) {
#if defined(_WIN32)
    return smatchet::win32::EnvironmentUtf8(name);
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
#endif
}

} // namespace env
} // namespace smatchet
