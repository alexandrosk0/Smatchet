#pragma once

// FieldEditPipelineService — owns the field-edit pipeline extracted from `AppController` per the
// AppController god-object decomposition plan (Phase 2), mirroring the Phase-1 EditMetaCacheService
// extraction. The service holds an `IFieldEditDeps&` (typically backed by `GridContextDepsAdapter`)
// for the AppController-side state it reaches (focused-pane fallback, per-pane tickets, optimistic
// update + refresh, deferred-notify and offline-queue hooks), and an `EditMetaCacheService&` directly
// (ctor-injected, not via deps) for the editmeta checks.
// Every field edit — grid cell, command / MCP, Lua, Annotate — commits through CommitOrQueue on a
// worker and is applied with ApplyFieldEditResult on the UI thread. Quality Pillar 6 (offline-first):
// CommitOrQueue is the one commit-or-queue seam, so an edit made while the tracker is unreachable
// reaches the offline queue without a network request.
// Pane binding (#2260): each request's Target names the pane the user acted in. The send, the
// editmeta checks, the queue row and the optimistic apply all use that pane's backend and cache key,
// never whichever pane holds focus when the worker runs.
// Concurrency: the service holds no long-lived mutex and no per-edit state between calls.
// Lifetime contract mirrors EditMetaCacheService: AppController owns the service via
// `std::unique_ptr` and outlives it; the `IFieldEditDeps&` (GridContextDepsAdapter) and the
// `EditMetaCacheService&` both outlive this service (declared after it, destroyed after it).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "CachedTicketTypes.h"            // CachedTicket (CaptureTicketSnapshots)
#include "PendingActionTypes.h"           // PendingActionTarget (the pane an edit is bound to)
#include "SmatchetResult.h"               // VoidResult (ApplyFieldEditResult)
#include "Tracker/TrackerBulkEditTypes.h" // TrackerBulkLimits
#include "Tracker/TrackerFieldSchema.h"   // TrackerField (FieldEditCommitRequest holds one by value)
#include "Types/FieldEditTypes.h"         // FieldEditResult

class IFieldEditDeps;
class EditMetaCacheService;
class IssueTransitionsCacheService;
class ITrackerBackend;
class ITrackerIssueMutations;
struct TrackerConfig;

/// The part of a field edit that belongs to one issue, captured where the user acted.
struct FieldEditRowRequest {
    std::string IssueId;
    /// Conflict bases persisted with a queued edit (ADR-0016): rich for ADF/HTML fields, scalar display otherwise.
    std::string OriginalRichValue;
    std::string OriginalValue;
    bool HasOriginalValue = false;
    /// The value the edit replaced, when that is not OriginalValue (PendingFieldEdit::ReplacedValue). For the audit
    /// log only: the conflict check keeps comparing with OriginalValue.
    std::string ReplacedValue;
    bool HasReplacedValue = false;
    std::string OriginalEstimateSnapshot;
    std::string RemainingEstimateSnapshot;
    /// True when the edited row holds the estimate this edit leaves alone, blank or not. Jira sends a row only the
    /// fields its view asks for, so otherwise that estimate is unknown: a live edit reads it first (#3387).
    bool OtherEstimateKnown = false;
    std::string IssueTypeKeySnapshot;
    /// Set for a write that takes an earlier one back (undo, redo, revert). While the cell still has a queued edit
    /// this one is queued behind it: sent directly, the replay of the older edit would overwrite it.
    bool QueueBehindPending = false;
};

/// One field edit to commit (or queue), with everything the worker needs.
struct FieldEditCommitRequest : FieldEditRowRequest {
    TrackerField Field;
    std::vector<std::string> Values;
    /// The pane the user edited, latched where they acted: the edit is sent to its backend, checked against
    /// that backend's editmeta and queued under its cache key even if focus moves first. Its Connectivity (the
    /// last probe when latched) decides queue-first vs network-first. An unbound request (empty PaneId: tests
    /// and tools) binds to the focused pane once, when CommitOrQueue starts.
    PendingActionTarget Target;
    /// `Values` names one person to add: where the assignee is written as a whole list, everyone assigned when the edit
    /// began (OriginalValue) stays. Elsewhere, as on Jira, that person replaces the assignee.
    bool AddsAssignee = false;
};

/// One value for one field on many issues. The rows share the field, so its option list is not copied per row.
struct FieldEditBatchRequest {
    TrackerField Field;
    std::vector<std::string> Values;
    PendingActionTarget Target; ///< as FieldEditCommitRequest::Target; its Connectivity is read again while sending
    std::vector<FieldEditRowRequest> Rows;
    /// Optional: brings the estimate and issue-type snapshots of a row up to date right before that row is sent by
    /// itself. A long job writes its last rows minutes after it was built, and an estimate edit sends them along. The
    /// conflict base stays: `Values` can be computed from it. Any thread.
    std::function<void(FieldEditRowRequest&)> Refresh;
};

/// Makes `req` take an earlier write back: it compares with `written`, what that write left, and keeps the order.
inline void UseWriteAsConflictBase(FieldEditCommitRequest& req, const std::string& written) {
    req.OriginalValue = written;
    req.OriginalRichValue.clear(); // the snapshot's, from before that write: replay would prefer it to `written`
    req.HasOriginalValue = true;
    req.QueueBehindPending = true;
}

enum class FieldEditCommitKind : unsigned char { Failed, SavedOnline, QueuedOffline };

struct FieldEditCommitOutcome {
    FieldEditCommitKind Kind = FieldEditCommitKind::Failed;
    /// Saved or queued: the display values to apply locally. Failed: the network attempt's result.
    FieldEditResult Apply;
    std::int64_t QueueId = 0;
    /// Queued only after a network attempt failed with a retryable error (the tracker just dropped).
    bool QueuedAfterTransportFailure = false;
    /// Failed only: the edit was sent and may have been applied, or may still be. Neither queued nor sent again.
    bool Unconfirmed = false;
    /// Queued only: the settings name another account than the edit was made with, or one that is not known yet, so it
    /// waits whether the tracker is reachable or not.
    bool HeldForAccount = false;
    /// Queued only: the settings name another tracker site now, so it waits until they name its own again.
    bool HeldForSite = false;
    std::string Error;
};

/// The message of an edit whose commit threw.
extern const char* const kFieldEditThrewMessage;

/// The grid edits a quit left unsent (#2448), handed from the UI-thread drain to the controller's teardown, which
/// queues them once every commit worker has been joined (so they land after the commit that was in flight).
struct UnsentFieldEdits {
    /// The commit that was on a worker at quit (one edit, or the rows of one batch), with the flag its worker sets
    /// first thing. Null = none was in flight. A flag still false after the join means the worker never ran it, so
    /// `InFlight` was never sent.
    std::shared_ptr<const std::atomic<bool>> InFlightStarted;
    std::vector<FieldEditCommitRequest> InFlight;
    /// The edits still waiting behind it, oldest first.
    std::vector<FieldEditCommitRequest> Waiting;
    /// Removes the rows a save before suspend wrote for the same edits. Called once all of them are queued; may be
    /// empty.
    std::function<void()> DropKeptRows;
};

/// The queue row of an edit that is still in memory, made by FieldEditPipelineService::PrepareKeptEdit.
struct KeptFieldEdit {
    bool Ok = false;
    /// `SentDisplayValue` is what the tracker shows once the edit has landed.
    PendingFieldEditRecord Row;
    std::string SentRichValue; ///< the same for a rich field; empty for any other
    std::string Error;
};

struct UnsentFieldEditsSummary {
    std::size_t Queued = 0;
    std::size_t NotQueued = 0;
};

class FieldEditPipelineService {
  public:
    FieldEditPipelineService(IFieldEditDeps& deps, EditMetaCacheService& editMeta,
                             IssueTransitionsCacheService& transitions);

    /** Field families whose edits the offline queue can hold (queued first offline, or after a retryable failure). */
    static bool FieldEditSupportsOfflineQueue(const TrackerField& field);

    /// Fill `req`'s estimate and issue-type snapshots from the edited ticket as its pane shows it and, when
    /// `captureBase`, the conflict base (ADR-0016): the rich value of an ADF / HTML field, else the display. A
    /// field that a Jira row does not hold gives no base; `req.Target` must be set for that.
    static void CaptureTicketSnapshots(const CachedTicket& ticket, bool captureBase, FieldEditCommitRequest& req);
    /// Takes the estimates and the issue type of a waiting row of a batch from its ticket again, not its base.
    static void RefreshSnapshots(const CachedTicket& ticket, const std::string& fieldId, FieldEditRowRequest& row);

    /// Worker-safe commit-or-queue seam (Quality Pillar 6). While the tracker is known to be offline
    /// (per `req.Target.Connectivity`) a queueable edit goes straight to the offline queue with no
    /// network request. Otherwise it tries the network and queues after a retryable failure. Queueing
    /// never fetches editmeta. The caller applies a Saved/Queued outcome with ApplyFieldEditResult.
    FieldEditCommitOutcome CommitOrQueue(const FieldEditCommitRequest& req);

    /// How many rows one bulk request takes for this field and value on `target`'s tracker; 0 when they are sent one
    /// by one. Memory only.
    std::size_t BulkChunkSize(const PendingActionTarget& target, const TrackerField& field,
                              const std::vector<std::string>& values) const;

    /// CommitOrQueue for many rows of one field and value, with bulk requests where the tracker has them. Any number
    /// of rows. Calls `onRow` exactly once per index, on this worker, also after an exception; the order is not that
    /// of the rows. Once `shouldStop` returns true (the app is quitting) the rest is queued without being sent.
    void CommitBatchOrQueue(const FieldEditBatchRequest& batch, const std::function<bool()>& shouldStop,
                            const std::function<void(std::size_t, FieldEditCommitOutcome&&)>& onRow);

    /// Worker-safe: persist `req` to the offline queue without sending it, whatever the last probe says (the
    /// shutdown path, #2448: the edit replays on the next start). Refused, as Failed with Error set, for a field the
    /// queue cannot hold or in read-only mode. Same payload, queue row and audit pair as a queued CommitOrQueue.
    FieldEditCommitOutcome QueueWithoutSending(const FieldEditCommitRequest& req);

    /// Worker-safe: the row that keeps `req`, an edit still in memory, in case the app is killed. Nothing is written or
    /// sent. Not Ok, with Error set, for a field the queue cannot hold.
    KeptFieldEdit PrepareKeptEdit(const FieldEditCommitRequest& req);

    /// Apply a saved or queued edit's display values to `target`'s pane: its cache namespace and grid. UI
    /// thread. A no-op when that pane was retired or switched tracker since (its next sync shows the edit);
    /// an unbound target applies to the focused pane.
    VoidResult ApplyFieldEditResult(const PendingActionTarget& target, const std::string& issueId,
                                    const FieldEditResult& result);

  private:
    /// The state of one CommitBatchOrQueue call (FieldEditBulkCommit.cpp).
    class BatchRun;

    TrackerBulkLimits BulkLimits(const PendingActionTarget& target, const TrackerField& field,
                                 const std::vector<std::string>& values) const;

    /// `target`, or the focused pane latched once for an unbound target (empty PaneId); the target's
    /// Connectivity is kept either way.
    PendingActionTarget BindTarget(const PendingActionTarget& target) const;

    /// CommitOrQueue / QueueWithoutSending: bind the target once, then run the body between the audit begin/result.
    FieldEditCommitOutcome RunAudited(const FieldEditCommitRequest& req, bool queueOnly);

    /// Fills in the account of a target that names none: the one the settings name now.
    static void StampAccount(PendingActionTarget& target);
    /// `cfg` names another account than the target's. Its issues can have the same keys, so nothing may be sent.
    static bool AccountChanged(const TrackerConfig& cfg, const PendingActionTarget& target);
    /// AccountChanged, or an edit of `fieldId` would go to another site than the target's.
    static bool TargetChanged(const TrackerConfig& cfg, const PendingActionTarget& target, const std::string& fieldId);

    /// The audit pair of one edit: AuditBegin returns the operation id that AuditEnd takes.
    static std::string AuditBegin(const FieldEditCommitRequest& req, const std::string& backendKey);
    static void AuditEnd(const FieldEditCommitRequest& req, const std::string& auditOp,
                         const FieldEditCommitOutcome& out);

    /// QueueWithoutSending body for an edit already bound to `target`.
    FieldEditCommitOutcome QueueBound(const FieldEditCommitRequest& req, const PendingActionTarget& target);

    /// CommitOrQueue body for an edit already bound to `target` (CommitOrQueue adds the audit pair).
    FieldEditCommitOutcome CommitOrQueueBound(const FieldEditCommitRequest& req, const PendingActionTarget& target);

    /// Network commit on `target`'s backend. The result carries Error + ErrorTransient on failure.
    FieldEditResult SubmitFieldEditNetworkOnly(const FieldEditCommitRequest& req, const PendingActionTarget& target);

    /// Build the payload and optimistic display map of a queued edit without any network request:
    /// no update and no editmeta fetch (the permission check uses whatever editmeta is loaded and is
    /// optimistic otherwise; replay gets the tracker's verdict).
    bool TryPrepareOfflineFieldEdit(const FieldEditCommitRequest& req, const PendingActionTarget& target,
                                    FieldEditResult& outResult, std::string& outFieldsPayloadJson,
                                    std::string& outError);

    /// Build a plain `fields` payload (checked against the editmeta already loaded for `target`'s backend
    /// namespace) + optimistic display map on `target`'s backend. Makes no network request.
    bool TryBuildFieldEditPayloadForNetwork(const FieldEditCommitRequest& req, const PendingActionTarget& target,
                                            nlohmann::json& outFieldsPayload,
                                            std::unordered_map<std::string, std::string>& outDisplayValues,
                                            std::string& outError);

    /// QueuePreparedEdit / PrepareKeptEdit: the queue row of `req` and the values it shows. Makes no network request.
    bool PrepareQueueRow(const FieldEditCommitRequest& req, const PendingActionTarget& target,
                         FieldEditResult& outPrepared, PendingFieldEditRecord& outRow, std::string& outError);

    /// CommitOrQueue helper — prepare the payload (no network) and persist it to the offline queue under
    /// `target`'s cache key through IFieldEditDeps::EnqueueOfflineFieldEdit.
    FieldEditCommitOutcome QueuePreparedEdit(const FieldEditCommitRequest& req, const PendingActionTarget& target,
                                             bool afterTransportFailure);

    /// An edit whose account or server the settings no longer name: queued until they do, or refused with the reason.
    FieldEditCommitOutcome HoldForTarget(const TrackerConfig& cfg, const FieldEditCommitRequest& req,
                                         const PendingActionTarget& target);

    /// SubmitFieldEditNetworkOnly helper — push the built payload, retrying once after a 400 with
    /// a refreshed editmeta + edit-permission re-check. Returns true on a successful update.
    bool ApplyFieldUpdateWithEditMetaRetry(const FieldEditCommitRequest& req, const PendingActionTarget& target,
                                           const nlohmann::json& fieldsPayload, ITrackerIssueMutations& mutations,
                                           FieldEditResult& outResult);

    /// SubmitFieldEditNetworkOnly helper — add the issue to a sprint (agile API) + optimistic display value.
    bool SubmitSprintFieldEditNetworkOnly(const FieldEditCommitRequest& req, const std::vector<std::string>& values,
                                          ITrackerIssueMutations& mutations, FieldEditResult& outResult);

    /// SubmitFieldEditNetworkOnly helper — update one Jira time-tracking estimate, sent with the other one. Reads
    /// that one from `backend` when the edited row does not hold it, and sends nothing when the read fails.
    bool SubmitTimetrackingFieldEditNetworkOnly(const FieldEditCommitRequest& req,
                                                const std::vector<std::string>& values, ITrackerBackend& backend,
                                                ITrackerIssueMutations& mutations, FieldEditResult& outResult);

    IFieldEditDeps& deps_;
    EditMetaCacheService& editMeta_;
    IssueTransitionsCacheService& transitions_;
};

/// Worker: queue the edits a quit left unsent, in order — the in-flight one first when its worker never ran, then
/// `edits.Waiting` — through QueueWithoutSending. A row that cannot be queued is logged and counted, never thrown.
/// Call it only after every commit worker has been joined, so no in-flight commit can still queue behind them.
UnsentFieldEditsSummary QueueUnsentFieldEdits(FieldEditPipelineService& svc, const UnsentFieldEdits& edits);
