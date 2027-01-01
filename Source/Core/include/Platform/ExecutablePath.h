#ifndef SMATCHET_PLATFORM_EXECUTABLE_PATH_H
#define SMATCHET_PLATFORM_EXECUTABLE_PATH_H

#include <string>

namespace smatchet {
namespace platform {

/// The full path of the running program: UTF-8 on Windows, the bytes of the file system elsewhere. "" when it is not
/// known. Never cut short, however long the path is.
std::string ExecutablePath();

#if defined(_WIN32)
/// The same as Windows keeps it, for a Windows call. "" when it is not known.
std::wstring ExecutablePathWide();
#endif

} // namespace platform
} // namespace smatchet

#endif // SMATCHET_PLATFORM_EXECUTABLE_PATH_H
