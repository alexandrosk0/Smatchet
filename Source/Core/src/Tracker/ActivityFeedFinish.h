#pragma once

#include "ITrackerActivity.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace activityfeed {

/// True when an ISO-8601 time falls on a day of the window. An empty bound is open; a time too short to hold a day is
/// kept.
inline bool TimestampInWindow(const std::string& timestamp, const std::string& dayFrom, const std::string& dayTo) {
    if (timestamp.size() < 10) {
        return true;
    }
    return (dayFrom.empty() || timestamp.compare(0, 10, dayFrom) >= 0) &&
           (dayTo.empty() || timestamp.compare(0, 10, dayTo) <= 0);
}

/// The end of a FetchUserActivity walk: the entries, newest first. A cancelled walk is Cancelled, never a success:
/// its last request may have had no answer, and nobody waits for a part of the feed.
inline Result<std::vector<TrackerActivityEntry>, TrackerError> Finish(std::vector<TrackerActivityEntry> entries,
                                                                      bool cancelled) {
    using FeedResult = Result<std::vector<TrackerActivityEntry>, TrackerError>;
    if (cancelled) {
        return FeedResult::Err(TrackerErrorCancelled());
    }
    std::stable_sort(entries.begin(), entries.end(), [](const TrackerActivityEntry& a, const TrackerActivityEntry& b) {
        return a.Timestamp > b.Timestamp;
    });
    return FeedResult::Ok(std::move(entries));
}

} // namespace activityfeed
} // namespace smatchet
