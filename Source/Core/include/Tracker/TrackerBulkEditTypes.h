#pragma once

// Result types of a bulk field edit: one value written to many issues with one request
// (docs/plans/bulk-edit-one-request.md). Backend-agnostic.

#include "TrackerError.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

enum class TrackerBulkRowState : std::uint8_t {
    Applied,    ///< The tracker confirmed this issue.
    Rejected,   ///< The tracker refused this issue; `Error` says why. Sending it again gives the same answer.
    NotApplied, ///< Provably nothing was written; `Error` says why, and its kind decides what happens next.
    Unknown,    ///< It may have been written, or may still be. The client has already tried to read it back.
};

struct TrackerBulkRowResult {
    std::string IssueId;
    TrackerBulkRowState State = TrackerBulkRowState::Unknown;
    TrackerError Error;
};

/// How many issues one bulk request takes for a field and value. `MaxRows` 0 means that there is no bulk request.
struct TrackerBulkLimits {
    std::size_t MinRows = 0;
    std::size_t MaxRows = 0;
};

/// One result per id, in order, all with the same state and error.
inline std::vector<TrackerBulkRowResult> MakeTrackerBulkRows(const std::vector<std::string>& issueIds,
                                                             TrackerBulkRowState state, const TrackerError& error) {
    std::vector<TrackerBulkRowResult> rows(issueIds.size());
    for (std::size_t i = 0; i < issueIds.size(); ++i) {
        rows[i].IssueId = issueIds[i];
        rows[i].State = state;
        rows[i].Error = error;
    }
    return rows;
}
