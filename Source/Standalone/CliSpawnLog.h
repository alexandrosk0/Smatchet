#pragma once

// The log file that keeps the output of a --spawn child: the folder it goes to and the tail that is reported when the
// child dies. Paths are UTF-8 on Windows.

#include "EnvUtil.h"

#include <ghc/filesystem.hpp>

#include <cstddef>
#include <ios>
#include <string>

namespace smatchet {
namespace cli {

inline std::string SpawnLogFolder() {
#if defined(_WIN32)
    for (const char* const name : {"TMP", "TEMP"}) {
        const std::string folder = smatchet::env::ReadVar(name);
        if (!folder.empty()) {
            return folder;
        }
    }
    return "C:\\Windows\\Temp";
#else
    const std::string folder = smatchet::env::ReadVar("TMPDIR");
    return folder.empty() ? "/tmp" : folder;
#endif
}

/// Bounded tail of the child's captured stdout/stderr, sanitized for a JSON envelope:
/// bytes outside printable ASCII (keeping \n and \t) become '?', so a partial UTF-8
/// sequence or binary noise in the crash output can never make the error dump throw.
inline std::string ReadChildLogTailSanitized(const std::string& logPath, size_t maxBytes) {
    ghc::filesystem::ifstream in(ghc::filesystem::path(logPath), std::ios::binary); // `logPath` is UTF-8
    if (!in.is_open())
        return std::string();
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0)
        return std::string();
    const std::streamoff start =
        (static_cast<size_t>(size) > maxBytes) ? size - static_cast<std::streamoff>(maxBytes) : std::streamoff(0);
    in.seekg(start, std::ios::beg);
    std::string tail(static_cast<size_t>(size - start), '\0');
    in.read(&tail[0], static_cast<std::streamsize>(tail.size()));
    tail.resize(static_cast<size_t>(in.gcount()));
    for (std::string::size_type i = 0; i < tail.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(tail[i]);
        if (c == '\r')
            tail[i] = '\n';
        else if (c != '\n' && c != '\t' && (c < 0x20 || c > 0x7E))
            tail[i] = '?';
    }
    return tail;
}

} // namespace cli
} // namespace smatchet
