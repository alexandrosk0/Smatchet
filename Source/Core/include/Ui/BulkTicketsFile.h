#pragma once

// The files of bulk import and export, by the path the user picked or typed. The path is UTF-8, so the file streams are
// ghc's: std::ofstream would read it in the Windows code page and save the export under a garbled name.

#include "FileIo.h"

#include <ghc/filesystem.hpp>

#include <sstream>
#include <string>

namespace smatchet {
namespace ui {

inline ghc::filesystem::path BulkFilePath(const std::string& path) {
    return ghc::filesystem::path(smatchet::fileio::PathToUtf8(path));
}

/// False when the file cannot be opened; `outText` is then left as it is.
inline bool ReadBulkFile(const std::string& path, std::string& outText) {
    const ghc::filesystem::ifstream file(BulkFilePath(path), std::ios::binary);
    if (!file) {
        return false;
    }
    std::ostringstream text;
    text << file.rdbuf();
    outText = text.str();
    return true;
}

/// False when the file cannot be opened or not all of `text` reached it (a full disk).
inline bool WriteBulkFile(const std::string& path, const std::string& text) {
    ghc::filesystem::ofstream file(BulkFilePath(path), std::ios::binary);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
    return !file.fail();
}

} // namespace ui
} // namespace smatchet
