#pragma once

// SyncSessionStats — what one streaming-sync session cost (docs/plans/active/delta-sync.md
// § Phases (phase 1)). Filled by TicketSyncService at session end, logged once, and exposed read-only
// through the `sync.stats` command so a reload's request count, bytes and fallback reason can be
// checked without reading logs. Plain data: header-only, no OS or SQLite headers (C++14, builds in
// the standalone and DX12 targets).

#include <cstddef>
#include <cstdint>
#include <string>

namespace smatchet {
namespace sync {

/// Tracker HTTP traffic counters at one instant (monotonic since process start). A session's cost
/// is the difference of two samples; other panes' requests overlapping the session are included,
/// so the figure is an upper bound when several panes sync at once.
struct TrackerTrafficSample {
    std::uint64_t Requests = 0;
    std::uint64_t UploadBytes = 0;
    std::uint64_t DownloadBytes = 0;
};

struct SyncSessionStats {
    /// True once a session has finished (or failed) at least once; false for a default record.
    bool Valid = false;
    std::uint64_t RequestId = 0;
    /// "full" or "delta" - the strategy the session ran to completion (a delta that fell back
    /// reports "full" with `FallbackReason` set).
    std::string Mode;
    /// Keys the roster listed (delta only; 0 for a full fetch).
    std::size_t RosterSize = 0;
    /// Ticket bodies downloaded this session (everything the tracker sent as full rows).
    std::size_t BodiesFetched = 0;
    /// Rows served from the cache because they had not changed (delta only).
    std::size_t Unchanged = 0;
    std::uint64_t Requests = 0;
    std::uint64_t UploadBytes = 0;
    std::uint64_t DownloadBytes = 0;
    long long DurationMs = 0;
    /// Why the delta path was abandoned for a full fetch; empty when it was not.
    std::string FallbackReason;
    /// The session ended authoritative for its view (`FullSyncCompleted`).
    bool Completed = false;
    /// Non-empty when the session ended with a fetch error.
    std::string Error;
    /// The error is a transport-style one (the tracker was unreachable), not the tracker's answer to the query.
    bool ErrorTransient = false;
    /// The worker left neither a result nor an error of its own, and `Error` holds the fixed
    /// "cancelled or superseded" text. A worker exception keeps its own error and is not cancelled.
    bool Cancelled = false;
    /// The view the session fetched ("" when it had none) and the query it sent, as the session started them.
    std::string ViewId;
    std::string Query;
};

/// Completes the record of a session whose worker never reached its result seam (an exception or an early
/// return): the mode is "full", and with no error of the worker's own the session counts as cancelled.
inline void NoteSessionEndedWithoutResult(SyncSessionStats& stats) {
    stats.Mode = "full";
    if (stats.Error.empty()) {
        stats.Error = "cancelled or superseded before a result";
        stats.Cancelled = true;
    }
}

} // namespace sync
} // namespace smatchet
