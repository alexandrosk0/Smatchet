#pragma once

// Which local file an icon path may name: one inside the Lua scripts folder or the runtime asset folder.
//
// The path comes from a script or from the console. A path outside both folders is refused from its text alone,
// so nothing asks the file system about it: on Windows a lookup of `\\host\share\...` is a network request.
// A path that reads as inside a folder is resolved on disk by the worker that opens it, and the resolved path must
// be inside too. On Windows that follows symbolic links but not junctions (a limit of ghc::filesystem).

#include "StringUtil.h"

#include <ghc/filesystem.hpp>

#include <cstddef>
#include <functional>
#include <string>

namespace smatchet {
namespace icon_path {

/// Longest icon path or URL that is looked at, in bytes. The text comes from a script, and it is normalised and
/// remembered on the UI thread.
constexpr std::size_t kMaxLength = 4096;

/// Resolves links and `..` on disk; empty when that failed. Injected so a test can see which paths reach the disk.
typedef std::function<std::string(const std::string& path)> CanonicalizeFn;

/// True when `path` is `folder` or lies below it, compared without case. Both are full paths in the same
/// spelling; `folder` may end in a separator. An empty folder, or the root of a file system (`/`, `C:\`), contains
/// nothing: an app unpacked there must not open the whole drive.
inline bool IsInFolder(const std::string& path, const std::string& folder) {
    std::size_t length = folder.size();
    while (length > 0 && (folder[length - 1] == '/' || folder[length - 1] == '\\')) {
        --length;
    }
    const bool isDrive = length == 2 && folder[1] == ':';
    if (length == 0 || isDrive || path.size() < length ||
        ToLowerAsciiCopy(path.substr(0, length)) != ToLowerAsciiCopy(folder.substr(0, length))) {
        return false;
    }
    return path.size() == length || path[length] == '/' || path[length] == '\\';
}

/// `path` with `.`, `..` and repeated separators removed, from its text alone.
inline std::string LexicallyNormal(const std::string& path) {
    return ghc::filesystem::path(path).lexically_normal().string();
}

/// Whether a component of `path` is one of the names that Windows opens as a device in any folder, with or without an
/// extension ("art/COM1.png"). Reading a device can block for ever.
inline bool NamesDevice(const std::string& path) {
    std::size_t begin = 0;
    while (begin < path.size()) {
        const std::size_t next = path.find_first_of("/\\", begin);
        const std::string component = path.substr(begin, next == std::string::npos ? next : next - begin);
        std::string stem = ToLowerAsciiCopy(component.substr(0, component.find_first_of(".:")));
        stem.erase(stem.find_last_not_of(' ') + 1);
        for (const char* device : {"con", "prn", "aux", "nul", "conin$", "conout$"}) {
            if (stem == device) {
                return true;
            }
        }
        const std::string port = stem.substr(0, 3);
        const std::string number = stem.size() > 3 ? stem.substr(3) : std::string();
        // Windows also takes the superscript digits 1 to 3 here.
        const bool isPortNumber = (number.size() == 1 && number[0] >= '1' && number[0] <= '9') ||
                                  number == "\xC2\xB9" || number == "\xC2\xB2" || number == "\xC2\xB3";
        if ((port == "com" || port == "lpt") && isPortNumber) {
            return true;
        }
        if (next == std::string::npos) {
            break;
        }
        begin = next + 1;
    }
    return false;
}

/// The file `path` names, judged from its text alone; empty when it is refused. A relative path is taken from
/// `scriptsFolder`, with or without a leading "Scripts/". Never touches the disk, so it may run while a cell is
/// drawn; RealPathInside decides about links before the file is opened.
inline std::string ConfineIconPath(const std::string& path, const std::string& scriptsFolder,
                                   const std::string& assetFolder) {
    if (path.empty() || path.size() > kMaxLength || path.find('\0') != std::string::npos) {
        return std::string();
    }
#if defined(_WIN32)
    if (NamesDevice(path)) {
        return std::string();
    }
#endif
    ghc::filesystem::path full(path);
    if (!full.is_absolute()) {
        if (scriptsFolder.empty()) {
            return std::string();
        }
        std::string relative = path;
        if (IsInFolder(relative, "Scripts")) {
            relative = relative.size() <= 8 ? std::string() : relative.substr(8);
        }
        // Joining replaces the folder when `relative` turns out to be rooted; the check below sees the result.
        full = ghc::filesystem::path(scriptsFolder) / ghc::filesystem::path(relative);
    }
    const std::string wanted = full.lexically_normal().string();
    const bool inside = (!scriptsFolder.empty() && IsInFolder(wanted, LexicallyNormal(scriptsFolder))) ||
                        (!assetFolder.empty() && IsInFolder(wanted, LexicallyNormal(assetFolder)));
    return inside ? wanted : std::string();
}

/// Where `path`, a result of ConfineIconPath, really is once its links are followed; empty when that is outside
/// both folders. The folders may themselves be reached through links. Does file I/O: worker only.
inline std::string RealPathInside(const std::string& path, const std::string& scriptsFolder,
                                  const std::string& assetFolder, const CanonicalizeFn& canonicalize) {
    if (path.empty()) {
        return std::string();
    }
    const std::string real = canonicalize(path);
    const bool inside = (!scriptsFolder.empty() && IsInFolder(real, canonicalize(scriptsFolder))) ||
                        (!assetFolder.empty() && IsInFolder(real, canonicalize(assetFolder)));
    return inside ? real : std::string();
}

} // namespace icon_path
} // namespace smatchet
