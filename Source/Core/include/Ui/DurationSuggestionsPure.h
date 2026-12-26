#pragma once

/// Which suggestions a duration field's list shows, and how the arrow keys move in it. No ImGui here
/// (Ui/DurationFieldInput.h draws the list).

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace durationlist {

inline char LowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

/// The text without blanks and in lower case, so "1H 30" finds "1h 30m".
inline std::string Folded(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c != ' ' && c != '\t') {
            out += LowerAscii(c);
        }
    }
    return out;
}

/// True when `suggestion` fits what is typed: it starts with it, or it is the same length of time in another spelling
/// (`canonical` is the typed text's canonical form, empty when it does not read: "90m" finds "1h 30m").
inline bool Matches(const std::string& suggestion, const std::string& typed, const std::string& canonical) {
    const std::string folded = Folded(suggestion);
    const std::string prefix = Folded(typed);
    return folded.compare(0, prefix.size(), prefix) == 0 || (!canonical.empty() && folded == Folded(canonical));
}

/// The rows to show, each text once. `filter` false (nothing typed since the list opened) shows all of them. A list
/// whose only row is what the field already says would offer nothing, so it is empty.
inline std::vector<std::string> VisibleRows(const std::vector<std::string>& all, const std::string& typed,
                                            const std::string& canonical, bool filter) {
    std::vector<std::string> rows;
    for (const std::string& item : all) {
        const bool fits = !item.empty() && (!filter || Matches(item, typed, canonical));
        if (fits && std::find(rows.begin(), rows.end(), item) == rows.end()) {
            rows.push_back(item);
        }
    }
    if (filter && rows.size() == 1 && Folded(rows.front()) == Folded(typed)) {
        rows.clear();
    }
    return rows;
}

/// The highlighted row after an arrow key. -1 is the field itself: Down from it enters the list, Up from the first row
/// goes back to it. Stops at the last row.
inline int MoveHighlight(int highlight, int count, int step) {
    return (std::max)(-1, (std::min)(count - 1, highlight + step));
}

} // namespace durationlist
} // namespace smatchet
