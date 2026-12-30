#pragma once

#include "ITrackerActivity.h"
#include "StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace ui {

/// What one run of the User Info activity worker brings back, and what the window shows.
struct UserActivityPayload {
    std::vector<TrackerActivityEntry> Entries;
    std::string Error;
    int Gen = 0;
    /// The window closed while the worker ran: the payload says nothing about the user.
    bool Cancelled = false;
};

/// Puts a finished payload on screen; false when it was dropped and `shown` is as before. Dropped: a cancelled
/// payload, and one for an earlier target (its generation is not `generation`). Pillar 6: a failed reload keeps the
/// activity already on screen (same target: a retarget bumps the generation and resets it); the error shows above it.
inline bool AdoptUserActivity(UserActivityPayload& shown, UserActivityPayload next, int generation) {
    if (next.Cancelled || next.Gen != generation) {
        return false;
    }
    if (!next.Error.empty() && next.Entries.empty()) {
        next.Entries = std::move(shown.Entries);
    }
    shown = std::move(next);
    return true;
}

/// The entries from the day `cutoff` (YYYY-MM-DD) on, as indices in `shown`. A time too short to hold a day is kept.
inline void ActivityEntriesSince(const std::vector<TrackerActivityEntry>& entries, const std::string& cutoff,
                                 std::vector<int>& shown) {
    shown.clear();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::string& timestamp = entries[i].Timestamp;
        if (timestamp.size() < 10 || timestamp.compare(0, 10, cutoff) >= 0) {
            shown.push_back(static_cast<int>(i));
        }
    }
}

constexpr std::size_t kMaxActivityRowTextBytes = 512; ///< more than a row has room for; an entry can hold far more

/// True when a row shows `detail` cut short or without its line breaks.
inline bool ActivityRowCutsText(const std::string& detail) {
    return detail.size() > kMaxActivityRowTextBytes || detail.find_first_of("\r\n") != std::string::npos;
}

/// `lead` and `detail` as the one line of an activity row. The rows are drawn through a list clipper, which needs them
/// to have one height.
inline std::string ActivityRowText(const std::string& lead, const std::string& detail) {
    std::string text = lead + TruncateUtf8WithEllipsis(detail, kMaxActivityRowTextBytes);
    std::replace_if(text.begin(), text.end(), [](char c) { return c == '\r' || c == '\n'; }, ' ');
    return text;
}

} // namespace ui
} // namespace smatchet
