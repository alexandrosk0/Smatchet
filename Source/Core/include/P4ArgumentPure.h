#ifndef SMATCHET_P4_ARGUMENT_PURE_H
#define SMATCHET_P4_ARGUMENT_PURE_H

// Checks on values that become arguments of p4 / p4vc. A file path or changelist can come from a callstack pasted
// into a ticket, so it is not trusted. Pure: no I/O.

#include <string>

namespace smatchet {
namespace p4arg {

/// True when `value` can stand where p4 expects a path, a changelist or a user: not empty, not read as an option
/// (a leading '-'), and free of control characters.
inline bool IsSafeP4Argument(const std::string& value) {
    if (value.empty() || value.front() == '-') {
        return false;
    }
    for (const char c : value) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F) {
            return false;
        }
    }
    return true;
}

/// The folder of a file on a local drive ("C:\src\a.cpp" -> "C:\src"), or "" for anything else. Windows reads both
/// "\\host\share\a.cpp" and the depot path "//depot/a.cpp" as a network path; as a working directory it would make
/// this machine log on to a host that the path names.
inline std::string LocalDriveFolder(const std::string& file) {
    const bool letter = !file.empty() && ((file[0] >= 'A' && file[0] <= 'Z') || (file[0] >= 'a' && file[0] <= 'z'));
    if (!letter || file.size() < 3 || file[1] != ':' || (file[2] != '\\' && file[2] != '/')) {
        return std::string();
    }
    const std::string::size_type slash = file.find_last_of("\\/");
    return file.substr(0, slash == 2 ? 3 : slash); // "C:\a.cpp" -> "C:\", since "C:" is the drive's current folder
}

} // namespace p4arg
} // namespace smatchet

#endif // SMATCHET_P4_ARGUMENT_PURE_H
