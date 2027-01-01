#ifndef SMATCHET_INTERFACES_IAPP_TICKET_MUTATIONS_H
#define SMATCHET_INTERFACES_IAPP_TICKET_MUTATIONS_H

// Narrow facet for single-ticket mutations (set field(s) / comment / worklog / transition /
// create) — AppController fan-in Phase 5. Field edits, comments and worklogs are sent now or queued
// offline and replayed on reconnect, so they report Sent / Queued / Failed. AppController implements
// it; the ticket.* mutation command TU depends on this instead of the full AppController.h.
//
// Rank-0 leaf. The rank-3 Tracker payload types (TrackerField, IssueDraft, IssueCreateResult)
// are forward-declared — pointer/const-ref params and a by-value std::future<IssueCreateResult>
// return don't require completeness at the declaration point; the ticket.* TU includes the full
// types. smatchet::ui::CancelToken and CachedTicket are themselves rank-0 (CancelToken.h /
// CachedTicketTypes.h), so they are included directly.
//
// GetActiveTicketsSnapshot is also declared on IAppTicketData; ticket.set_field's dry-run diff
// reads it, so it is mirrored here to keep this TU on a single facet. A single AppController
// override is the final overrider for both interfaces — no diamond, the two facets are unrelated.

#include "CachedTicketTypes.h"  // CachedTicket (rank-0) — snapshot element
#include "CancelToken.h"        // smatchet::ui::CancelToken (rank-0) — defaulted by-value on CreateIssueAsync
#include "PendingActionTypes.h" // PendingActionTarget / PendingActionSubmitResult (rank-0) — every write

#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace smatchet {
namespace cmd {
class SerialWorkLane; // Commands/SerialWorkLane.h
}
} // namespace smatchet
struct TrackerField;      // rank-3 Tracker/TrackerFieldSchema.h
struct IssueDraft;        // rank-3 Tracker/IssueDraft.h
struct IssueCreateResult; // rank-3 Tracker/IssueCreatePipeline.h

/// One row of a field-edit job that never ran: the ticket, and the values its edit writes.
struct UnrunFieldEditRow {
    std::string IssueId;
    std::vector<std::string> Values;
};

/// A background field-edit job (a palette or Lua-action ticket.set_field_bulk) whose task the app's quit destroyed
/// before its body ran, so none of its rows was sent or queued (#2700). Its rows go to the offline queue, in order,
/// once every background worker is joined, and replay on the next start (Quality Pillar 6).
struct UnrunFieldEditJob {
    PendingActionTarget Target;
    std::shared_ptr<const TrackerField> Field; ///< never null
    std::vector<UnrunFieldEditRow> Rows;
    /// Optional: builds the rows again when their turn comes, on the shutdown's worker, from what the jobs queued
    /// before this one left. `Rows` is used when it is empty or throws.
    std::function<std::vector<UnrunFieldEditRow>()> Replan;
    /// Who started the edits, for the audit trail; a string constant of FieldEditAuditSource. StashUnrunFieldEdits
    /// sets it.
    const char* AuditSource = nullptr;
};

/// A comment, worklog or create whose background task the app's quit destroyed before its body ran, so nothing was
/// sent or queued. The shutdown calls `QueueOffline` on a worker once every background worker is joined.
struct UnrunWrite {
    std::string What; ///< for the log: the command and the ticket or project, never the text the user typed
    /// Saves the write to the offline queue with no network request; false when the queue refused it. It must
    /// capture values only, plus the facet the write goes through.
    std::function<bool()> QueueOffline;
    /// Who started the write, as in UnrunFieldEditJob. StashUnrunWrite sets it.
    const char* AuditSource = nullptr;
};

class IAppTicketMutations {
  public:
    virtual ~IAppTicketMutations() = default;

    /// The catalog field with this id, or null. The handle keeps the field readable while it is held, even
    /// after the catalog is replaced. Also declared on IAppFields.
    virtual std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string& fieldId) const = 0;
    /// The focused pane's tracker, latched where the user acted; field edits, comments and worklogs go to it
    /// even if focus moves before the worker submits. Also declared on IAppPendingActions.
    virtual PendingActionTarget LatchPendingActionTarget() const = 0;
    /// The named pane's tracker, for an action taken in a pane that may not hold focus (a grid cell). A pane
    /// with no live context gives a target with no backend, so a write fails instead of landing elsewhere.
    /// UI thread.
    virtual PendingActionTarget LatchPendingActionTargetForPane(const std::string& paneId) const = 0;
    /// The last tracker probe, and whether the app is quitting. A worker that writes many rows refreshes
    /// `PendingActionTarget::Connectivity` from the first before each write (a target latched once goes stale when the
    /// tracker drops mid-run) and, once the second is true, queues its remaining rows with QueueFieldEditWithoutSending
    /// instead of sending them. The second turns true when the host starts closing, before it stops the plugins and
    /// joins their workers (an MCP call), so no quit waits on their round-trips (#2698). Same functions as
    /// AppController's own.
    virtual TrackerConnectivityState GetLastTrackerConnectivityState() const = 0;
    virtual bool IsShuttingDown() const = 0;
    /// Set `field` on `issueId` in `target`'s pane: saved now, or queued and replayed on reconnect when the
    /// tracker is unreachable (Quality Pillar 6). Blocks on the network while online — call it from a worker.
    virtual PendingActionSubmitResult SubmitFieldEditOrQueue(const PendingActionTarget& target,
                                                             const std::string& issueId, const TrackerField& field,
                                                             const std::vector<std::string>& values) = 0;
    /// Same edit, queued offline without a network request whatever the last probe says, so it replays on the next
    /// reconnect or start (the quit path: a bulk job that sees IsShuttingDown queues its unsent rows, #2697). Queued,
    /// or Failed with Error set for a field the queue cannot hold or in read-only mode; never Sent. Worker-safe.
    virtual PendingActionSubmitResult QueueFieldEditWithoutSending(const PendingActionTarget& target,
                                                                   const std::string& issueId,
                                                                   const TrackerField& field,
                                                                   const std::vector<std::string>& values) = 0;
    /// SubmitFieldEditOrQueue for a write that takes an earlier one back (ticket.revert_bulk): `base` is the value
    /// that earlier write left, used as the conflict base instead of what the ticket shows now, and the edit is
    /// queued behind a still-queued edit of the same cell. `queueOnly` sends nothing (the quit path). Default: an
    /// ordinary write (an implementer with no queue needs no override).
    virtual PendingActionSubmitResult SubmitFieldEditWithBase(const PendingActionTarget& target,
                                                              const std::string& issueId, const TrackerField& field,
                                                              const std::vector<std::string>& values,
                                                              const std::string& base, bool queueOnly) {
        (void)base;
        return queueOnly ? QueueFieldEditWithoutSending(target, issueId, field, values)
                         : SubmitFieldEditOrQueue(target, issueId, field, values);
    }
    /// SubmitFieldEditOrQueue for many issues that get the same values, in one request where the tracker has one. Calls
    /// `onRow` once per index of `issueIds`, on this thread, in any order. Reads the connectivity again as it goes and
    /// queues the rest once the app is quitting. Default: one write per issue.
    virtual void SubmitFieldEditBatch(const PendingActionTarget& target, const TrackerField& field,
                                      const std::vector<std::string>& values, const std::vector<std::string>& issueIds,
                                      const std::function<void(std::size_t, PendingActionSubmitResult&&)>& onRow) {
        for (std::size_t i = 0; i < issueIds.size(); ++i) {
            // Read now: the tracker may have dropped mid-run, and a stale "online" would make every remaining row wait
            // out the HTTP retry window before it queues.
            PendingActionTarget rowTarget = target;
            rowTarget.Connectivity = GetLastTrackerConnectivityState();
            // Quitting joins this worker: what was not sent yet is queued with no network request (#2697).
            onRow(i, IsShuttingDown() ? QueueFieldEditWithoutSending(rowTarget, issueIds[i], field, values)
                                      : SubmitFieldEditOrQueue(rowTarget, issueIds[i], field, values));
        }
    }
    /// How many issues one request of SubmitFieldEditBatch takes for this field and value on `target`'s tracker; 0 = it
    /// writes them one by one. Memory only.
    virtual std::size_t FieldEditBulkChunkSize(const PendingActionTarget& target, const TrackerField& field,
                                               const std::vector<std::string>& values) const {
        (void)target;
        (void)field;
        (void)values;
        return 0;
    }
    /// Keep `job`'s rows for the shutdown, which queues them offline with no network request after every background
    /// worker is joined. For a job whose task a quit destroyed unrun: call it from the release of the task's
    /// LaunchClaim (LaunchClaim.h). Any thread; takes one leaf lock, sends nothing, launches nothing. A job handed
    /// over after the shutdown queued its rows is logged as lost.
    virtual void StashUnrunFieldEdits(UnrunFieldEditJob job) = 0;
    /// The same for a write that is not a field edit. Queued in the order handed over.
    virtual void StashUnrunWrite(UnrunWrite write) = 0;

    /// The lane every scripted single-ticket write shares (`ticket.*` commands and the Lua `Ticket` methods), so they
    /// reach the tracker in the order the script made them. Null: the caller uses a lane of its own.
    virtual std::shared_ptr<smatchet::cmd::SerialWorkLane> TicketWriteLane() { return nullptr; }
    /// Comment on `issueKey` for `target`: sent now, or saved and replayed on reconnect when the tracker is
    /// unreachable (Quality Pillar 6). Blocks on the network while online — call it from a worker. Also
    /// declared on IAppPendingActions; AppController's one override serves both.
    virtual PendingActionSubmitResult SubmitOrQueueComment(const PendingActionTarget& target,
                                                           const std::string& issueKey, const std::string& body) = 0;
    /// Worklog on `issueId`, sent now or queued the same way.
    virtual PendingActionSubmitResult
    SubmitOrQueueWorklog(const PendingActionTarget& target, const std::string& issueId, const std::string& timeSpent,
                         const std::string& timeRemaining, const std::string& adjustEstimate,
                         const std::string& workDescription, const std::string& startedDate) = 0;
    virtual std::int64_t QueueCreateOffline(const IssueDraft& draft) = 0;
    /// Same, and says why in `outError` when it returns 0 and the reason is one the user can act on (the local
    /// cache is being recreated: "retry in a moment"). Empty `outError` on failure means no specific reason.
    /// Default: no reason (an implementer without a reason to give needs no override).
    virtual std::int64_t QueueCreateOffline(const IssueDraft& draft, std::string& outError) {
        outError.clear();
        return QueueCreateOffline(draft);
    }
    /// Same, stamped with `backendKey`: the cache namespace the caller latched where the user acted
    /// (`LatchPendingActionTarget().BackendKey`). Replay matches that key exactly, so a create queued from a worker
    /// must not read the focused pane's namespace when the worker runs: focus may have moved to a pane on another
    /// tracker by then. An empty key falls back to the focused pane's namespace at insert time. Default: ignores the
    /// key (an implementer with a single namespace needs no override); AppController overrides it.
    virtual std::int64_t QueueCreateOffline(const IssueDraft& draft, const std::string& backendKey,
                                            std::string& outError) {
        (void)backendKey;
        return QueueCreateOffline(draft, outError);
    }
    /// Why the offline queue would refuse a create right now (read-only mode, no queue or cache yet, the cache
    /// being opened or recreated), or empty when it would take one. Cheap in-memory reads only, safe on the UI
    /// thread: a caller about to queue on a worker asks first, so a refusal known now is returned now rather than
    /// after the worker runs. Not a promise: the insert can still refuse. Default: no known refusal.
    virtual std::string OfflineCreateRefusal() const { return std::string(); }
    // CancelToken default mirrored on the AppController override too: concrete-typed callers
    // (AppController_LuaBindings, SmatchetNewIssueDraftUi) use the 1-arg form via static binding.
    virtual std::future<IssueCreateResult>
    CreateIssueAsync(const IssueDraft& draft, smatchet::ui::CancelToken cancel = smatchet::ui::CancelToken()) = 0;
    /// CreateIssueAsync, except that a create the tracker could not be reached for is saved to the offline queue on
    /// the same worker (Quality Pillar 6), under the backend latched at the call; the result then carries its
    /// QueuedOfflineId. A result with `NotStarted` was never sent: the caller queues it.
    virtual std::future<IssueCreateResult>
    CreateOrQueueIssueAsync(const IssueDraft& draft,
                            smatchet::ui::CancelToken cancel = smatchet::ui::CancelToken()) = 0;

    virtual std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const = 0;
    /// The tickets of the pane `target` was latched from, as they are now, whichever pane holds focus; may be null.
    /// Any thread. Default: the active tickets (an implementer with a single pane needs no override).
    virtual std::shared_ptr<const std::vector<CachedTicket>>
    TicketsSnapshotForTarget(const PendingActionTarget& target) const {
        (void)target;
        return GetActiveTicketsSnapshot();
    }
    /// True when that pane still holds the rows of a Linear user the settings no longer name (ADR-0028). A command must
    /// not show them, nor write a value made from them. Any thread. Default: nothing is hidden.
    virtual bool RowsHiddenFromScript(const PendingActionTarget& target) const {
        (void)target;
        return false;
    }
    /// TicketsSnapshotForTarget for what a command or a script shows its caller or plans with: no tickets when those
    /// rows are hidden. Null still means that the pane is gone.
    std::shared_ptr<const std::vector<CachedTicket>> TicketsSnapshotForScript(const PendingActionTarget& target) const {
        const std::shared_ptr<const std::vector<CachedTicket>> rows = TicketsSnapshotForTarget(target);
        return !rows || !RowsHiddenFromScript(target) ? rows : std::make_shared<const std::vector<CachedTicket>>();
    }
    /// Puts into `ticket`, a copy from that snapshot, the edits already saved or queued whose grid update waits for the
    /// next frame. A write that merges with the current value calls it, or it would undo the edit before it.
    virtual void AddUnappliedFieldEdits(const PendingActionTarget& target, CachedTicket& ticket) const {
        (void)target;
        (void)ticket;
    }
};

#endif // SMATCHET_INTERFACES_IAPP_TICKET_MUTATIONS_H
