#pragma once

/// Text rules of the worklog dialog's recent-value chips. No ImGui here.

#include "StringUtil.h"

#include <cstddef>
#include <string>

namespace smatchet {
namespace worklog {

/// A description as one line on a chip: line breaks and tabs become spaces, and text past `maxBytes` is cut and
/// an ellipsis added.
inline std::string RecentChipText(const std::string& value, std::size_t maxBytes) {
    std::string line;
    for (const char c : value) {
        const char shown = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
        if (shown != ' ' || (!line.empty() && line.back() != ' ')) {
            line += shown;
        }
    }
    return TruncateUtf8WithEllipsis(line, maxBytes);
}

/// The description after a chip is picked: the recent text on its own in an empty box, else on a line of its own under
/// what is typed, so picking never loses text.
inline std::string DescriptionWithRecent(const std::string& typed, const std::string& recent) {
    if (typed.find_first_not_of(" \t\r\n") == std::string::npos) {
        return recent;
    }
    return typed + (typed.back() == '\n' ? "" : "\n") + recent;
}

} // namespace worklog
} // namespace smatchet
