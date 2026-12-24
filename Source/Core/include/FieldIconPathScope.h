#ifndef SMATCHET_FIELD_ICON_PATH_SCOPE_H
#define SMATCHET_FIELD_ICON_PATH_SCOPE_H

// Is an icon path inside one of the folders icons may come from? Answered from the text alone, before anything looks at
// the disk: on Windows, only checking whether a path exists can contact another computer.

#include <ghc/filesystem.hpp>

#include <string>

namespace smatchet {
namespace field_icon {

/// True when `value` is `folder` or lies in it. ASCII case is ignored, as on Windows.
inline bool HasFolderPrefix(const std::string& value, const std::string& folder) {
    if (folder.empty() || value.size() < folder.size()) {
        return false;
    }
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    for (std::size_t i = 0; i < folder.size(); ++i) {
        if (lower(value[i]) != lower(folder[i])) {
            return false;
        }
    }
    return value.size() == folder.size() || value[folder.size()] == '/' || value[folder.size()] == '\\';
}

/// True when `path`, with `.` and `..` worked out, is `root` or lies in it. Never touches the disk, so a link inside
/// `root` can still lead elsewhere: check the real path as well before opening it.
inline bool IsLexicallyInside(const ghc::filesystem::path& path, const std::string& root) {
    std::string folder = ghc::filesystem::path(root).lexically_normal().string();
    while (folder.size() > 1 && (folder.back() == '/' || folder.back() == '\\')) {
        folder.pop_back();
    }
    return HasFolderPrefix(path.lexically_normal().string(), folder);
}

} // namespace field_icon
} // namespace smatchet

#endif // SMATCHET_FIELD_ICON_PATH_SCOPE_H
