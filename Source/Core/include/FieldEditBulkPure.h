#pragma once

// What happens to a row after a bulk request (docs/plans/bulk-edit-one-request.md, section 6). Pure.

#include "Tracker/TrackerBulkEditTypes.h"

#include <cstdint>

namespace smatchet {
namespace fieldedit {

enum class BulkRowRoute : std::uint8_t {
    Saved,
    Failed,      ///< The tracker refused this row; sending it again gives the same answer.
    Queue,       ///< Nothing was written and the tracker cannot take it now: save it offline.
    SendAlone,   ///< Nothing was written: send it as a single save, which has its own checks and messages.
    ProbeSignIn, ///< The sign-in was refused: send one such row alone; when it fails too, the others fail with it.
    Unconfirmed, ///< It may have been written.
};

/// True for a refused sign-in: HTTP 401, or no key to send (no status). A 403, or Linear's FORBIDDEN in a 200, can be
/// about one ticket, so it says nothing about the other rows.
inline bool IsSignInRefusal(const TrackerError& error) {
    return error.Kind == TrackerErrorKind::Auth && (error.HttpStatus == 401 || error.HttpStatus == 0);
}

/// Routes by the kind of the error: `RequestNotSent` alone is also set for a sign-in that will never work.
/// `quitting` queues an unknown row, because nobody would see its warning any more; the replay compares the values.
inline BulkRowRoute RouteBulkRow(const TrackerBulkRowResult& row, bool quitting) {
    switch (row.State) {
    case TrackerBulkRowState::Applied:
        return BulkRowRoute::Saved;
    case TrackerBulkRowState::Rejected:
        return BulkRowRoute::Failed;
    case TrackerBulkRowState::Unknown:
        return quitting ? BulkRowRoute::Queue : BulkRowRoute::Unconfirmed;
    case TrackerBulkRowState::NotApplied:
        break;
    }
    if (row.Error.IsRetryable() || row.Error.Kind == TrackerErrorKind::Cancelled) {
        return BulkRowRoute::Queue;
    }
    return IsSignInRefusal(row.Error) ? BulkRowRoute::ProbeSignIn : BulkRowRoute::SendAlone;
}

} // namespace fieldedit
} // namespace smatchet
