#pragma once

#include "ITrackerActivity.h"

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

} // namespace ui
} // namespace smatchet
