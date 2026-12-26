#pragma once

// Which system font files give the UI Chinese, Japanese and Korean glyphs, and in which order
// (docs/audits/INPUT_UX_AUDIT.md #11). Pure: no file access, no ImGui.

#include <string>
#include <vector>

namespace smatchet {
namespace ui {

/// Font files (names in the system font folder) to merge behind the body font, best first. Many characters exist in all
/// three fonts, drawn a little differently, and the first font that has one wins: `language` (an ISO 639-1 code, the
/// user's own language) puts its font in front. Any other language gets the Chinese font first, which covers the most
/// characters.
inline std::vector<std::string> CjkFontFiles(const std::string& language) {
    const std::string chinese = "msyh.ttc";     // Microsoft YaHei
    const std::string japanese = "YuGothM.ttc"; // Yu Gothic Medium
    const std::string korean = "malgun.ttf";    // Malgun Gothic
    if (language == "ja") {
        return {japanese, chinese, korean};
    }
    if (language == "ko") {
        return {korean, chinese, japanese};
    }
    return {chinese, japanese, korean};
}

} // namespace ui
} // namespace smatchet
