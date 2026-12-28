#pragma once

// PendingActionTypes — tracker actions saved while offline other than issue creates and field
// edits (Quality Pillar 6): comments, worklogs, watching an issue and attachment uploads. One generic queue keyed by
// kind (DRY) in the pending_actions / pending_actions_dead tables. Plain data and wire names only
// (no SQLite), rank 0 so the cache seam (ISyncCache), the Sync service and the UI facet can all
// include it — the same placement as the create / field-edit queue rows in CachedTicketTypes.h.

#include "Types/ConnectivityTypes.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class ITrackerBackend;

enum class PendingActionKind : unsigned char { CommentAdd, WorklogAdd, WatchAdd, AttachmentAdd };

/// The `kind` column value for a kind.
inline const char* PendingActionKindWire(PendingActionKind kind) {
    switch (kind) {
    case PendingActionKind::CommentAdd:
        return "comment_add";
    case PendingActionKind::WorklogAdd:
        return "worklog_add";
    case PendingActionKind::WatchAdd:
        return "watch_add";
    case PendingActionKind::AttachmentAdd:
        return "attachment_add";
    }
    return "";
}

/// Inverse of PendingActionKindWire. False for a value this build does not know (a row written by
/// a newer build); the caller keeps or archives such a row, never guesses.
inline bool ParsePendingActionKind(const std::string& wire, PendingActionKind& out) {
    const PendingActionKind known[] = {PendingActionKind::CommentAdd, PendingActionKind::WorklogAdd,
                                       PendingActionKind::WatchAdd, PendingActionKind::AttachmentAdd};
    for (const PendingActionKind kind : known) {
        if (wire == PendingActionKindWire(kind)) {
            out = kind;
            return true;
        }
    }
    return false;
}

/// The `state` column values.
namespace PendingActionState {
/// Not sent yet (queued offline, or the send failed before the tracker could act on it).
constexpr const char* kPending = "pending";
/// A send is in flight, claimed by one process (`claimed_by`, `claimed_at`). A row still in this state whose claim
/// is older than its lease (or was never claimed) was interrupted mid-send and is treated as kAmbiguous: on open when
/// the claim is older than kMaxSendingClaimLeaseSec, and by replay once it is older than the send's own lease. A live
/// claim by another process is left to that process.
constexpr const char* kSending = "sending";
/// The request may have reached the tracker (its response was lost). Replay checks the tracker
/// before sending again where the kind allows it, so the action is not applied twice.
constexpr const char* kAmbiguous = "ambiguous";
/// Ambiguous and not checkable: never resent automatically; the user confirms or discards it.
constexpr const char* kNeedsReview = "needs_review";
} // namespace PendingActionState

/// The longest a `sending` claim is honoured, whatever the configured tracker timeout. The cache open turns any
/// `sending` row claimed longer ago than this into `ambiguous`, since it cannot know another process's timeout.
constexpr std::int64_t kMaxSendingClaimLeaseSec = 1260;

/// One row of pending_actions.
struct PendingActionRecord {
    std::int64_t Id = 0;
    std::string BackendKey; ///< cache namespace of the context that queued it (replay filters on it)
    std::string Kind;       ///< PendingActionKindWire value
    std::string IssueKey;
    std::string PayloadJson; ///< kind-specific JSON (e.g. {"body", "created"} for a comment)
    std::string State;       ///< PendingActionState value
    int Attempts = 0;
    std::string LastError;
    std::int64_t CreatedAtEpochSec = 0;
    /// While `State` is kSending: when the send was claimed (0 = never, e.g. a row from before claims existed).
    std::int64_t ClaimedAtEpochSec = 0;
    /// The claim was made by THIS cache connection's process (the claim token matches). False for a row nobody claimed.
    bool ClaimIsOwn = false;
};

/// One row of pending_actions_dead: an action that will not be retried automatically. `Row` is the
/// queued row as it was when archived — `Row.Id` is its original id, `Row.State` the state a restore
/// resumes from, `Row.LastError` the terminal error.
struct DeadPendingAction {
    std::int64_t DeadId = 0;
    std::int64_t ArchivedAtEpochSec = 0;
    std::string TerminalReason;
    PendingActionRecord Row;
};

/// The queue as last read from the cache by a worker. The UI reads only this (Pillar 2: no SQLite
/// per frame); every write through PendingActionQueueService republishes it.
struct PendingActionsSnapshot {
    std::vector<PendingActionRecord> Pending;
    std::vector<DeadPendingAction> Dead;
};

/// The pane a tracker write is for — a comment, worklog, watch or field edit — latched on the thread where
/// the user acted. The worker that sends or queues the write uses this, never the focused pane: focus may
/// have moved to another backend by then, and the write must not be sent to (or queued for) that one.
struct PendingActionTarget {
    std::shared_ptr<ITrackerBackend> Backend; ///< that pane's backend (sends, and re-reads after a send); may be null
    std::string BackendKey;                   ///< the queue namespace: that pane's cache backend key
    TrackerConnectivityState Connectivity = TrackerConnectivityState::Unknown; ///< last probe when latched
    std::string PaneId; ///< that pane; empty when not latched from a pane (the write then binds to the focused one)
    /// That pane's backend generation when latched. A local update applies only while it still matches, so a
    /// pane that was retired or switched tracker since never receives another tracker's rows (#1081).
    std::uint64_t BackendGeneration = 0;
    /// The account the write was made with (cache_keys::QueuedAccountMark); read when the target is latched. A
    /// write is sent only while the settings still name it, and otherwise queued under it. A target without a mark
    /// takes the one of the moment its send starts.
    std::string QueuedAccount;
};

/// Outcome of submitting a tracker write: an action (PendingActionQueueService::SubmitOrQueue) or a field
/// edit (AppController::SubmitFieldEditOrQueue).
struct PendingActionSubmitResult {
    enum class Kind : unsigned char { Sent, Queued, Failed };
    Kind K = Kind::Failed;
    std::int64_t QueueId = 0;
    /// Queued because a live send just failed on the network (not because the last probe already said
    /// offline): the caller should probe connectivity now.
    bool QueuedAfterNetworkFailure = false;
    /// Queued but never resent on its own: a worklog whose send may have landed (a timeout or 5xx after the
    /// request went out) waits for the user to check the issue and send or discard it (`needs_review`).
    bool NeedsReview = false;
    /// Handed to a background worker and not finished yet (a Lua edit made on the UI thread, #2826). `K` is Sent, for
    /// "accepted"; the real outcome follows in the grid, or as a toast when it fails.
    bool Started = false;
    /// Queued only: the settings name another account now, so it waits for that one and not for the tracker.
    bool HeldForAccount = false;
    /// Queued only: the settings name another tracker site now, so it waits until they name its own again.
    bool HeldForSite = false;
    /// Failed only: a field edit that was sent and may have been applied, or may still be. Neither queued nor resent.
    bool Unconfirmed = false;
    std::string Error;
    /// A field edit that was sent or queued: the value as the ticket shows it now (empty: cleared).
    std::string AppliedDisplay;
    bool HasAppliedDisplay = false;
};

/// A file in the attachment staging store that is submitted together with a comment.
struct PendingAttachmentRef {
    std::string StagedId;
    std::string FileName;
    std::uint64_t SizeBytes = 0;
    std::string Sha256; ///< of the staged copy, recorded when it was staged
};

/// What became of one PendingAttachmentRef. Sent or Queued: the file has been handed off and must not be
/// submitted again. Failed: it was refused, or never tried because an earlier file was.
struct AttachmentSubmitOutcome {
    std::string StagedId;
    PendingActionSubmitResult::Kind K = PendingActionSubmitResult::Kind::Failed;
    std::string Error;
};
