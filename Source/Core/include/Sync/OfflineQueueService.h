#pragma once

// OfflineQueueService — owns the offline-create / offline-field-edit replay queues and the
// dead-letter management around them. Extracted from `AppController_IssueCreateOffline.cpp`
// per BACKLOG_CODE_REVIEW.md §1.7 / §7 item 12.
// Phase 1A scope (this PR): class skeleton, owned by AppController as a `unique_ptr` member,
// holds the `legacyPendingStartupBanner_` state and a small first batch of read-only
// accessors. AppController's public surface is preserved via thin delegators.
// Future phases migrate the remaining methods cluster-by-cluster:
//   1B — write methods (`QueueCreateOffline`, `QueueFieldEditOffline`, `Restore*`, `Delete*`).
//   1C — `Tick*` replay loops + their internal helpers.
//   1D — field-edit equivalents (`ResolveFieldEditConflict`, `Tick…FieldEdits`).
// Phase 2 (this PR) replaces the `friend class OfflineQueueService;` access with a small
// `IOfflineQueueDeps` interface bundle (see IOfflineQueueDeps.h). AppController hands a
// concrete `GridContextDepsAdapter` to the service; tests substitute `FakeOfflineQueueDeps`
// so they can exercise the service without constructing an AppController.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

// The summary structs that several methods below return (`DeadLetterRestoreSummary`,
// `DeadLetterDeleteSummary`, …) live in this leaf header (top-level / global namespace).
// Relocated out of AppController.h so this service no longer drags in the orchestrator
// (core-include-dag Phase 3 — severs the Sync -> AppController include back-edge).
#include "Sync/HeldFieldEditRows.h"
#include "Sync/OfflineQueueTypes.h"

#include "CachedTicketTypes.h" // OfflineQueueSnapshot
#include "Sync/PendingCreateHold.h"
#include "Sync/ReplaySchedule.h"
#include "Sync/SourcedSnapshot.h"
#include "StagedCopyLeases.h"

namespace OfflineFieldEditMergeDetail {
/// True when `rich` (after leading whitespace) begins with '{' — i.e. an ADF JSON document
/// rather than HTML/markdown. Pure; unit-tested in OfflineFieldEditMerge.test.cpp.
bool DetectRichKindIsAdf(const std::string& rich);

/// Convert a stored rich value (ADF JSON `doc`, HTML subset, or plain markdown) to markdown.
/// Falls back to returning the input unchanged when it is neither ADF nor HTML. Pure.
std::string RichToMarkdown(const std::string& rich);

/// Convert a queued field-payload value ("mine") to markdown: ADF `doc` objects and HTML/
/// markdown strings are both handled; any other JSON type yields an empty string. Pure.
std::string MineValueToMarkdown(const nlohmann::json& myVal);
} // namespace OfflineFieldEditMergeDetail

class IOfflineQueueDeps;
struct QueuedRowTracker;
class ISyncCache;
class ITrackerIssueReader;
class ITrackerIssueMutations;
struct TrackerError; // by-const-ref only (HandleFieldEditUpdateFailure); full def in TrackerError.h
namespace TextMerge {
struct MergeResult;
}
struct TrackerField;
struct CachedTicket;
struct IssueCreateResult;
struct IssueDraft; // formerly via AppController.h; used only by const-ref here (core-include-dag Phase 3)
struct RequiredFieldSet;
struct LatchedReplayBackend;
struct PendingCreate;
struct DeadPendingCreate;
struct PendingFieldEditRecord;
struct DeadPendingFieldEdit;

/// Lifetime contract: AppController owns the service via `std::unique_ptr` and outlives it.
/// The constructor stores an `IOfflineQueueDeps&` reference (typically backed by
/// `GridContextDepsAdapter`); methods reach AppController-side state (`Cache`, `Backend`,
/// audit trail, mutexes) through that interface. Tests pass a `FakeOfflineQueueDeps` so the
/// service is exercisable in pure-logic doctest builds.
class OfflineQueueService {
  public:
    explicit OfflineQueueService(IOfflineQueueDeps& deps);

    /// The create and field-edit queues as last read by a worker; never null. Any thread. The UI reads this
    /// instead of SQLite (Quality Pillar 2). Every queue change made through this service, and every replay
    /// pass, republishes it; the replay ticks decide from it whether there is anything to replay.
    std::shared_ptr<const OfflineQueueSnapshot> Snapshot() const;
    /// Reread both queues from `cache` and publish them (worker).
    void PublishSnapshot(ISyncCache& cache);

    /// Reread the queues (e.g. after the local cache file was replaced).
    void RequestSnapshotRefresh();

    // --- Phase 1A: trivial read-only accessors -------------------------------------------
    std::size_t GetPendingCreateCount() const;
    std::size_t GetDeadPendingCreateCount() const;
    std::vector<PendingCreate> GetPendingCreates() const;
    std::vector<DeadPendingCreate> GetDeadPendingCreates() const;

    /// One-shot getter: returns and clears the legacy-pending-startup banner string. AppController
    /// sets `legacyPendingStartupBanner_` during `Initialize` when it detects legacy queue rows
    /// from a pre-split schema; the UI reads it once on first frame and shows a toast.
    std::string TakeLegacyPendingStartupBanner();

    // --- Phase 1B: write methods + remaining field-edit read accessors -------------------
    /// Persist an offline create row under `backendKey` (the queue namespace replay filters on; empty means
    /// the focused pane's). Returns the new SQLite row id, or 0 on read-only / failure. While the local cache is
    /// being recreated nothing is written (the file is about to be deleted): it returns 0 and, when `outError` is
    /// given, sets it to the localized "being recreated, retry in a moment" message.
    std::int64_t QueueCreateOffline(const IssueDraft& draft, const std::string& backendKey = std::string(),
                                    std::string* outError = nullptr);

    /// Worker only. A live create through IssueCreatePipeline::Run. Each file with a staged id is uploaded from its
    /// checked copy (OpenStagedAttachment), never from the path stored beside it; a file without one is a path the
    /// user picked for this create and is uploaded as it is. Once the issue exists, the files it did not get are
    /// queued (QueueCreateLeftovers) and the copies it uploaded are deleted unless a queued row still names them.
    /// `draft` is not changed, so a caller that queues it after a network failure queues the staged ids.
    /// `submitted` is the lease the caller took on those files at the submit; this ends it once it has its own,
    /// and a refusal hands it back in the result.
    IssueCreateResult RunLiveCreate(ITrackerIssueMutations& mutations, ISyncCache* cache, const std::string& backendKey,
                                    const IssueDraft& draft, const RequiredFieldSet& required,
                                    const std::vector<TrackerField>& catalog,
                                    smatchet::staging::StagedCopyLeases::Lease submitted = nullptr);

    /// The ids of the staged copies `draft` names.
    static std::vector<std::string> StagedIdsOf(const IssueDraft& draft);

    /// Move selected dead-letter rows back to the active offline queue (attempts reset to 0).
    /// Each row keeps its ORIGINAL `backend_key` (multi-grid Slice 1c) — never the focused
    /// context's key. A new issue is re-queued without stray issuekey/key field values; an
    /// update keeps the key of the issue it is for (#2938). The scrub runs inside
    /// `LocalCacheManager::RestoreDeadPendingCreate`'s transaction, CR-959.
    ::DeadLetterRestoreSummary RestoreDeadPendingCreates(const std::vector<std::int64_t>& originalIds);

    /// Field-edit twin of `RestoreDeadPendingCreates`: move selected dead-letter field-edit
    /// rows back to the active queue (attempts reset to 0), each keeping its ORIGINAL
    /// `backend_key` and both merge bases.
    ::DeadFieldEditRestoreSummary RestoreDeadPendingFieldEdits(const std::vector<std::int64_t>& originalIds);

    /// Permanently remove dead-letter rows by `pending_creates_dead.dead_id`.
    ::DeadLetterDeleteSummary DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds);

    /// Permanently remove active offline-queue rows by `pending_creates.id`. A row that is gone, or whose create is
    /// being sent, counts as failed: `Deleted` is the number of rows removed.
    ::PendingQueueDeleteSummary DeletePendingCreates(const std::vector<std::int64_t>& pendingIds);

    /// Keeps queued create `row` from being replayed while the result lives: put it in the draft the row was
    /// opened as (IssueDraft::ReplacesPending). Null when the row is being sent or was sent, also by another
    /// Smatchet or by one that was cut off. Any thread.
    std::shared_ptr<const smatchet::sync::PendingCreateHold> HoldPendingCreate(const PendingCreate& row);
    /// True while queued create `id` is open as a draft, so no pass sends it. Any thread.
    bool IsPendingCreateHeld(std::int64_t id) const { return createHolds_->IsHeld(id); }

    /// Persist a tracker field payload for later replay when connectivity returns.
    /// `originalRichValue` is the rich (ADF/HTML) base for the 3-way merge; `originalValue` is
    /// the scalar display base for the 2-way `ServerMovedFromBase` compare (ADR-0016). Both
    /// default empty; a row with neither base keeps last-write-wins. `hasOriginalValue` records
    /// whether the scalar base was CAPTURED (presence) independent of its emptiness, so a blank
    /// captured base is still conflict-checked rather than mistaken for a legacy no-base row.
    /// `backendKey` is the queue namespace (replay filters on it): the pane the edit was made in; empty
    /// means the focused pane's. `queuedAccount` is the account the edit was made with
    /// (cache_keys::QueuedAccountMark); empty means the one the settings name now.
    std::int64_t QueueFieldEditOffline(const std::string& issueKey, const std::string& fieldId,
                                       const std::string& fieldsPayloadJson, std::string& outError,
                                       const std::string& originalRichValue,
                                       const std::string& originalValue = std::string(), bool hasOriginalValue = false,
                                       const std::string& backendKey = std::string(),
                                       const std::string& queuedAccount = std::string());

    /// Store an edit that is still in this process's memory, so that a kill of the app does not lose it. The row is
    /// held (Sync/HeldFieldEditRows.h): not sent, shown or counted while this process lives. An edit whose request may
    /// be on its way carries `SentDisplayValue`, and the replay after a kill then drops it when the tracker has it.
    /// The same checks as QueueFieldEditOffline; returns the ticket of the hold, or 0 with `outError`. Writes SQLite: a
    /// worker.
    std::int64_t KeepFieldEditRow(const PendingFieldEditRecord& edit, std::string& outError);

    /// The edit of a kept row is settled in memory: delete the row. One that cannot be deleted now, or while there is
    /// no cache, stays held, and each later call and each load of the view tries again. A row whose cache was replaced
    /// since is only released. Writes SQLite: a worker.
    void SettleFieldEditRow(std::int64_t ticket);

    /// The edit of a kept row went to the queue as row `queuedId`. The kept row is the older one, so a newer edit of
    /// the cell stays behind it, and it knows what was sent: it becomes the queued edit and the new row goes. When the
    /// new row is already being sent or gone, the kept one goes instead. Writes SQLite: a worker.
    void QueueKeptFieldEditRow(std::int64_t ticket, std::int64_t queuedId);

    /// Whether the row belongs to an edit this process still has in memory (KeepFieldEditRow).
    bool IsFieldEditRowHeld(const ISyncCache& cache, std::int64_t id) const {
        return heldFieldEdits_.IsHeld(cache, id);
    }

    /// False only when the queue was read and holds no edit of this cell. An unreadable queue answers true: a write
    /// sent past an edit that waits in it would be overwritten when that edit replays. Reads SQLite: a worker.
    bool MayHaveQueuedFieldEdit(const std::string& backendKey, const std::string& issueKey,
                                const std::string& fieldId) const;

    /// The rows of the live table. A discarded edit with a conflict stays among them while its Undo is on offer (its
    /// dead twin cannot keep the conflict); it is not left out here, so that a grid undo of the same field queues
    /// behind it. The published snapshot, which the panel draws, leaves it out.
    std::vector<PendingFieldEditRecord> GetPendingFieldEdits() const;
    std::vector<DeadPendingFieldEdit> GetDeadPendingFieldEdits() const;

    /// Replace the queued payload with a user-resolved version and clear the conflict flag.
    /// The edit will be retried on the next TickOfflineFieldEdits pass. `kind` (text|scalar|scalar_mine|
    /// unverified, ADR-0016) selects how the resolution is applied: `text` reconverts
    /// `resolvedValue` Markdown→ADF/HTML via `richKind` (`markdown`: unchanged) into the payload key; `scalar` rebuilds
    /// the payload via the production `BuildFieldPayload` builder so a structured field keeps its
    /// `{"id":...}` / array shape (a bare display string dead-letters with HTTP 400 — #854; string
    /// fields come back bare, and without the field's schema only a queued plain text is replaced); `scalar_mine` ("Use
    /// Mine") replays the queued payload byte for byte and ignores `resolvedValue`; `unverified` ("Force Mine") replays
    /// the queued payload unchanged and only clears the conflict state + bases. A queued sprint / estimate edit is
    /// rebuilt in its own shape. Returns true when the edit was re-queued; false when it stays suspended (row gone,
    /// cache error, or a value the field does not take). The options and the builder are those of the row's own
    /// tracker, so a `scalar` resolution needs an open pane on it (#2979); without one the edit stays suspended.
    bool ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedValue, const std::string& richKind,
                                  const std::string& kind = std::string("text"));

    /// The same, but only in `database` (the cache open when the user chose): a cache recreated since numbers its rows
    /// from 1 again, so the id would name another edit, and that one stays as it is.
    bool ResolveFieldEditConflictIn(const std::weak_ptr<const void>& database, const FieldEditResolution& resolution);

    /// Every row of `request`, one after the other, and only in `database`, the cache open when the user chose: a cache
    /// recreated since gives the same ids to other rows. A worker: each row can wait for a locked database.
    OfflineRowActionResult RunRowActionIn(const std::weak_ptr<const void>& database,
                                          const OfflineRowActionRequest& request);

    /// Field-edit twin of `DeletePendingCreates`, with the same refusals.
    ::PendingFieldEditDeleteSummary DeletePendingFieldEdits(const std::vector<std::int64_t>& ids);

    ::DeadFieldEditDeleteSummary DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds);

    // --- Phase 1C: replay loops + replay-timer accessors ---------------------------------
    /// Replay queued offline creates. Called from the UI tick. `createSchedule_` limits the
    /// rate and lets one pass run per lane, so concurrent ticks (or re-entry from worker callbacks) become no-ops.
    void TickOfflineCreates();

    /// Replay queued offline field edits. Same rate limit and guard as `TickOfflineCreates`,
    /// in a schedule of its own.
    void TickOfflineFieldEdits();

    /// Push both replay timers (creates + field-edits) of the tracker `key` forward to at least `pushTo`. Called
    /// when a probe or a sync finds that tracker down (`GridContextDepsAdapter::PushReplayTimers`): there's no point
    /// retrying replay against an unreachable server. Existing schedule is preserved via `max(current, pushTo)`.
    void PushReplayTimersForward(const std::string& key, std::chrono::steady_clock::time_point pushTo);

    /// Reset both replay timers of every tracker to `now`, scheduling immediate replay on the next tick.
    /// Called from `AppController::ConsumeTrackerConnectivityRecovery` when transport
    /// reachability is regained.
    void RestartReplayTimersNow(std::chrono::steady_clock::time_point now);

    /// Set by AppController during legacy migration on first launch with a pre-split cache schema.
    /// Reset to empty by `TakeLegacyPendingStartupBanner`. Read/write only on the UI thread.
    std::string legacyPendingStartupBanner_;

    /// remove-global-project-key.md: one-shot startup sweep that fills in
    /// `IssueDraft::ProjectKey` on legacy `pending_creates` rows whose draft was authored
    /// against the now-removed global project. Recovery order per row:
    ///   1. parent key prefix from `draft.ExistingIssueKey` (Jira `PROJ-123` -> `PROJ`)
    ///   2. legacy global captured during config load (Jira or Plane per `trackerType`)
    ///   3. dead-letter with terminal_reason `legacy_missing_project`
    /// Guarded by the `cache_meta` flag `legacy_project_swept_v1`; subsequent calls return 0
    /// without scanning. Logged at INFO with a per-bucket summary.
    void RunLegacyProjectSweep(const std::string& legacyJiraProjectKey, const std::string& legacyPlaneProjectId,
                               const std::string& trackerType);

    /// The same sweep against an explicit cache, for the startup open: it runs on the open worker BEFORE the cache is
    /// published, so it cannot reach the cache through the deps. Touches no service state and posts nothing. Returns
    /// true when it changed a queued row (the caller then refreshes the queue snapshot once the cache is published).
    /// `legacyProjectKey` is the fallback project for a row with no recoverable one (empty: dead-letter it).
    bool RunLegacyProjectSweepOn(ISyncCache& cache, const std::string& trackerType,
                                 const std::string& legacyProjectKey = std::string());

    /// When the next pass over the queued creates of `key` is due.
    std::chrono::steady_clock::time_point NextCreateReplayAtForTest(const std::string& key) const {
        return createSchedule_->NextAt(key);
    }
    /// The same for its queued field edits.
    std::chrono::steady_clock::time_point NextFieldEditReplayAtForTest(const std::string& key) const {
        return fieldEditSchedule_->NextAt(key);
    }

  private:
    using CreateHoldPtr = std::shared_ptr<const smatchet::sync::PendingCreateHold>;
    /// Worker: why a draft that replaces the row of `hold` must not be sent now, or empty. Holds are in memory only, so
    /// another Smatchet can have claimed the row; a queue that cannot be read may hide that.
    std::string WhyReplacedRowBlocksCreate(const CreateHoldPtr& hold, ISyncCache* cache) const;
    /// The draft reached the tracker or the queue under `backendKey` and `account` (IssueDraft::QueuedAccount): deletes
    /// the queued create it was opened from, when that row belongs to the same site and account. A create sent to
    /// another one leaves the row queued for its own.
    /// Worker: reads and writes the cache.
    void DropReplacedCreate(const CreateHoldPtr& hold, ISyncCache* cache, const std::string& backendKey,
                            const std::string& account);
    /// DropReplacedCreate on a worker, for a caller that may be the UI thread. The hold keeps the row from being sent
    /// until it is gone; a task the shutdown skips still deletes it.
    void DropReplacedCreateAsync(const CreateHoldPtr& hold, const std::shared_ptr<ISyncCache>& cache,
                                 const std::string& backendKey, const std::string& account);
    /// DropReplacedCreate without the new queue view. True when it deleted the row.
    bool DeleteReplacedRow(const CreateHoldPtr& hold, ISyncCache* cache, const std::string& backendKey,
                           const std::string& account);
    /// The draft's create may have reached the tracker (its response was lost): moves the row it was opened from to
    /// the failed list, so that closing the draft does not send the issue a second time.
    void ArchiveReplacedCreate(const IssueDraft& draft, ISyncCache* cache, const std::string& backendKey,
                               const std::string& error);
    /// Whether `hold` is on a row of `cache` queued for `backendKey` and `account` (either one empty: any), or was
    /// until it was discarded with its Undo still on offer.
    static bool HoldsRowOf(const CreateHoldPtr& hold, ISyncCache* cache, const std::string& backendKey,
                           const std::string& account);
    /// The queued creates open as drafts. Shared with the holds, which may outlive this service.
    const std::shared_ptr<smatchet::sync::PendingCreateHolds> createHolds_ =
        std::make_shared<smatchet::sync::PendingCreateHolds>();

    // --- TickOfflineFieldEdits replay helpers ---------------------------------------------
    // TickOfflineFieldEdits dispatches a background task whose body is a thin loop over these
    // per-row helpers. The helpers run off the UI thread (inside the launched task) and operate
    // on stack-local state passed by reference — no extra heap allocation or container copy is
    // introduced versus the original inline loop.

    /// Running counters for one replay pass. Stack-allocated in the background task; threaded
    /// through the per-row helpers by reference.
    struct FieldEditReplayTally {
        int Successes = 0;
        int Failures = 0;
        int Archived = 0;
        int CacheOpFailures = 0;
        bool RanUpdate = false;
        bool Held = false; ///< a row waits for another setting (site, account, project)
    };

    /// Run a cache mutation under a uniform try/catch, counting failures into `tally`. Returns
    /// true on success. Forwarding-by-value of the callable is avoided: it is taken by const ref.
    bool RunFieldEditCacheMutation(const char* action, std::int64_t id, const std::function<void()>& fn,
                                   FieldEditReplayTally& tally);

    /// Outcome of the pre-replay conflict gate (ADR-0016). `Proceed` = no divergence (or no base
    /// captured) → replay the queued payload as usual. `Suspend` = a conflict (rich merge, scalar
    /// divergence, or unverifiable re-fetch) was recorded and the row must be skipped this pass.
    /// `RetryTransient` = a transient re-fetch failure for a based row that has not yet hit the
    /// attempt cap → bump attempts and try again next tick (never a silent replay).
    /// `Held` = the settings named another site by the end of the re-fetch → skip, nothing recorded.
    /// `AlreadyApplied` = the row was being sent when the app was killed, and the tracker has its value → drop the row
    /// without a request.
    enum class FieldEditConflictOutcome { Proceed, Suspend, RetryTransient, Held, AlreadyApplied };

    /// Pre-replay conflict gate. Dispatches rich (3-way text merge) vs scalar (2-way display
    /// compare) based on which base the row captured, performing the single server re-fetch and
    /// applying the decision-(c) fetch-failure routing uniformly for both kinds.
    FieldEditConflictOutcome EvaluateFieldEditConflict(const PendingFieldEditRecord& row, nlohmann::json& fieldsPayload,
                                                       ISyncCache* cache, ITrackerIssueReader* reader,
                                                       FieldEditReplayTally& tally);

    /// The bodies of the public methods of the same name, on the cache the caller latched.
    ::DeadLetterRestoreSummary RestoreDeadPendingCreates_(const std::shared_ptr<ISyncCache>& cache,
                                                          const std::vector<std::int64_t>& originalIds);
    ::DeadFieldEditRestoreSummary RestoreDeadPendingFieldEdits_(const std::shared_ptr<ISyncCache>& cache,
                                                                const std::vector<std::int64_t>& originalIds);
    ::DeadLetterDeleteSummary DeleteDeadPendingCreates_(const std::shared_ptr<ISyncCache>& cache,
                                                        const std::vector<std::int64_t>& deadIds);
    ::DeadFieldEditDeleteSummary DeleteDeadPendingFieldEdits_(const std::shared_ptr<ISyncCache>& cache,
                                                              const std::vector<std::int64_t>& deadIds);
    ::PendingQueueDeleteSummary DeletePendingCreates_(const std::shared_ptr<ISyncCache>& cache,
                                                      const std::vector<std::int64_t>& pendingIds);
    bool ResolveFieldEditConflict_(const std::shared_ptr<ISyncCache>& cache, const FieldEditResolution& resolution);
    ::PendingFieldEditDeleteSummary DeletePendingFieldEdits_(const std::shared_ptr<ISyncCache>& cache,
                                                             const std::vector<std::int64_t>& ids);

    /// ResolveFieldEditConflict's `scalar` rebuild: `resolvedValue` in the field's own payload shape, into
    /// `payload`: a multi-value field gets one item per value and an option name its id. False (payload untouched)
    /// when the text cannot be mapped to the field's values or the field's builder rejects them — the edit stays
    /// suspended rather than replaying a shape the tracker would reject. `tracker` is the row's own tracker.
    bool RebuildScalarResolutionPayload(const PendingFieldEditRecord& row, const QueuedRowTracker& tracker,
                                        nlohmann::json& payload, const std::string& payloadKey,
                                        const std::string& resolvedValue) const;

    /// Record a `kind:"unverified"` conflict (server value couldn't be read) and suspend the row.
    /// Context: `{kind:"unverified", mine, fieldId}`. Always returns Suspend.
    FieldEditConflictOutcome RecordUnverifiedFieldEditConflict(const PendingFieldEditRecord& row,
                                                               const nlohmann::json& fieldsPayload, ISyncCache* cache,
                                                               FieldEditReplayTally& tally);

    /// True when `fresh` already shows the value `row` queued, in a field whose text is its value (plain text, number,
    /// date: TrackerFieldPayloadPure::TryReadQueuedPlainValue). False when that cannot be told, so the user is asked.
    bool ServerHoldsQueuedValue(const PendingFieldEditRecord& row, const nlohmann::json& fieldsPayload,
                                const CachedTicket& fresh) const;

    /// True when `row` may have been sent before the app was killed and `fresh` shows what that send would have left.
    /// Weaker than ServerHoldsQueuedValue, as two options can share a name: only such a row is judged by it (ADR-0016).
    bool SentValueArrived(const PendingFieldEditRecord& row, const nlohmann::json& fieldsPayload,
                          const CachedTicket& fresh) const;

    /// Scalar conflict gate: compare the captured display base against the re-fetched display value via
    /// `ServerMovedFromCapturedBase`. On divergence, unless the tracker already holds the queued value
    /// (`ServerHoldsQueuedValue`), records a `kind:"scalar"` conflict and returns Suspend; otherwise Proceed. The
    /// context's `mine` is the queued value in readable form; when it has none, `mineKnown` is false and there is no
    /// `mine`. Its `base` is `shownBase`: the captured base in the form the tracker shows it.
    FieldEditConflictOutcome ResolveFieldEditScalarConflict(const PendingFieldEditRecord& row,
                                                            const std::string& shownBase,
                                                            const nlohmann::json& fieldsPayload,
                                                            const CachedTicket& fresh, ISyncCache* cache,
                                                            FieldEditReplayTally& tally);

    /// 3-way merge gate: merge the captured rich base against the re-fetched server document.
    /// Mutates `fieldsPayload` in place on a clean merge. Returns Suspend when a conflict was
    /// recorded, AlreadyApplied for a row that was being sent and whose text the server has, Proceed otherwise.
    FieldEditConflictOutcome ResolveFieldEditThreeWayMerge(const PendingFieldEditRecord& row,
                                                           nlohmann::json& fieldsPayload, const CachedTicket& fresh,
                                                           ISyncCache* cache, FieldEditReplayTally& tally);

    /// Apply a computed 3-way merge result: on a clean merge, rewrite `fieldsPayload[payloadKey]`
    /// to the merged ADF/HTML; on conflict, record the conflict context to the cache and return
    /// true so the caller suspends replay of this row.
    bool ApplyOrRecordMergeResult(const PendingFieldEditRecord& row, nlohmann::json& fieldsPayload,
                                  const std::string& payloadKey, bool isAdf, const TextMerge::MergeResult& merged,
                                  const std::string& baseMd, const std::string& mineMd, const std::string& theirsMd,
                                  ISyncCache* cache, FieldEditReplayTally& tally);

    /// True when the settings name another site or Linear account than the edit was queued for: it stays queued.
    bool HoldFieldEditForOtherSite(const PendingFieldEditRecord& row, ISyncCache& cache, FieldEditReplayTally& tally);

    /// The edit cannot be sent now: no attempt is spent, and its error becomes `why`.
    void LeaveFieldEditQueued(const PendingFieldEditRecord& row, ISyncCache& cache, const std::string& why,
                              FieldEditReplayTally& tally);

    /// Replay a single queued field edit: attempt-cap gate, payload parse, 3-way merge, the
    /// tracker mutation, and the success / transport-retry / rejection / archive bookkeeping.
    void ReplayOneFieldEdit(const PendingFieldEditRecord& row, ISyncCache* cache, ITrackerIssueReader* reader,
                            ITrackerIssueMutations* mutations, IOfflineQueueDeps& depsRef, FieldEditReplayTally& tally);

    /// Read the row again right before its request goes out and mark it as being sent, both under the send gate, so a
    /// delete either comes first (false: nothing is sent) or is refused. False too when the user discarded the row, it
    /// changed, or it cannot be read (#2996).
    bool BeginFieldEditSend(const PendingFieldEditRecord& row, ISyncCache& cache, FieldEditReplayTally& tally);

    /// The tracker has the edit's value: delete its row and announce it. Shared by a send that succeeded and a row that
    /// was already applied.
    void FinishReplayedFieldEdit(const PendingFieldEditRecord& row, ISyncCache& cache, bool alreadyApplied,
                                 IOfflineQueueDeps& depsRef, FieldEditReplayTally& tally);

    /// Delete the rows of settled edits that are still in `cache`.
    void DeleteSettledFieldEditRows(ISyncCache& cache);
    /// False when the queue could not be read, which is logged.
    bool LoadFieldEditsToReplay(ISyncCache& cache, const std::string& backendKey,
                                std::vector<PendingFieldEditRecord>& outRows) const;
    /// The body of QueueFieldEditOffline (returns the row's id) and KeepFieldEditRow (returns the hold's ticket).
    std::int64_t AddFieldEditRow(const PendingFieldEditRecord& asked, bool held, std::string& outError);

    /// Handle a failed `UpdateIssueFields` for a replayed field edit: one that waits for its setup stays as it is, one
    /// that can be repeated (`TrackerError::CanRepeatQueuedWrite`) bumps the attempt count (archiving at the cap), and
    /// any other archives as `replay_rejected`.
    void HandleFieldEditUpdateFailure(const PendingFieldEditRecord& row, ISyncCache* cache,
                                      const TrackerError& updateErr, FieldEditReplayTally& tally);

    // --- TickOfflineCreates replay helpers ------------------------------------------------
    // TickOfflineCreates dispatches a background task whose body is a thin loop over a per-row
    // helper. The helper runs off the UI thread (inside the launched task) and operates on
    // stack-local state passed by reference — no extra heap allocation or container copy is
    // introduced versus the original inline loop. Mirrors the TickOfflineFieldEdits shape.

    /// Running counters for one create-replay pass. Stack-allocated in the background task;
    /// threaded through the per-row helper by reference.
    struct CreateReplayTally {
        int Successes = 0;
        int Failures = 0;
        int Archived = 0;
        int CacheOpFailures = 0;
        bool RanCreate = false;
        bool LeftToOtherRun = false;          ///< a row waits for another run's claim to end: look again soon
        std::vector<std::string> CreatedKeys; ///< issues this pass created, to show in the pane it ran for
        bool Held = false; ///< a row waits: for another setting (site, account), or for a running bulk edit
    };

    /// Run a cache mutation under a uniform try/catch, counting failures into `tally`. Returns
    /// true on success. The callable is taken by const ref (no forwarding-by-value copy).
    bool RunCreateCacheMutation(const char* action, std::int64_t id, const std::function<void()>& fn,
                                CreateReplayTally& tally);
    /// True when the settings name another site or account than the create was queued for: it stays queued, no attempt
    /// spent, and its error says why. `claimed`: this pass holds the row's claim, which is given back.
    bool HoldCreate(const PendingCreate& pc, const IssueDraft& draft, ISyncCache& cache, const std::string& backendKey,
                    bool claimed, CreateReplayTally& tally);
    /// Keep a create queued without spending an attempt; `why` is its error. `claimed` as in HoldCreate.
    void LeaveCreateQueued(const PendingCreate& pc, ISyncCache& cache, const std::string& why, bool claimed,
                           CreateReplayTally& tally);
    /// Give back the claim of a create that was not sent: no attempt spent, `why` is its error.
    void ReleaseUnsentClaim(const PendingCreate& pc, ISyncCache& cache, const std::string& why,
                            CreateReplayTally& tally);
    /// True when the user discarded the create this pass has claimed: it is not sent, and its claim is given back.
    bool DropDiscardedCreate(const PendingCreate& pc, ISyncCache& cache, IOfflineQueueDeps& depsRef,
                             CreateReplayTally& tally);

    /// How long to wait after a pass that found rows (`hadRows`) or left one to its open draft (`leftToDraft`).
    static std::chrono::seconds NextCreatePassDelay(const CreateReplayTally& tally, bool hadRows, bool leftToDraft);

    /// Start a pass that sends the rows queued for `target`, when it has some, may be sent to and one is due.
    void StartFieldEditPass(const LatchedReplayBackend& target);
    void StartCreatePass(const LatchedReplayBackend& target);

    /// Replay a single queued offline create: attempt-cap gate, payload parse, the create
    /// pipeline run, and the success / retry / archive bookkeeping. Runs off the UI thread.
    /// `backendKey` is the cache namespace CAPTURED at work-capture time (issue #1081) — the
    /// key the rows were queued + filtered against, never a write-time deps re-read.
    void ReplayOneCreate(const PendingCreate& pc, ISyncCache* cache, const LatchedReplayBackend& target,
                         IOfflineQueueDeps& depsRef, CreateReplayTally& tally);
    /// The issue exists without some of its fields (its status, a sprint): each one that can be sent
    /// again, or was held back, is queued as a field edit. A refused one goes to the failed list of `failedList`, or
    /// stays with the caller when that is null (a live create, whose window says so). Counts both in `result` and marks
    /// what has a row now (FieldStepFailure::Kept), so a second call stores only the rest. `account` is the create's
    /// (IssueDraft::QueuedAccount); throws nothing, as the issue exists.
    void KeepFieldFailures(const std::string& backendKey, const std::string& account, ISyncCache* failedList,
                           IssueCreateResult& result);
    /// ReplayOneCreate, unless a draft holds the row: then false, and the row stays queued.
    bool ReplayCreateUnlessHeld(const PendingCreate& pc, ISyncCache* cache, const LatchedReplayBackend& target,
                                CreateReplayTally& tally);
    /// The issue exists: queue the files it did not get, delete its row, then drop the uploaded copies.
    void FinishReplayedCreate(const PendingCreate& pc, ISyncCache& cache, const std::string& backendKey,
                              const IssueCreateResult& result, IOfflineQueueDeps& depsRef, CreateReplayTally& tally);
    /// Settle the row of a create that is on the tracker: deleted, unless a file in `unsaved` (positions in
    /// `result.AttachmentLeftovers`) still needs it as the only record that names its copy, or a failed field has no
    /// row of its own yet.
    bool SettleSentCreate(const PendingCreate& pc, ISyncCache& cache, const IssueCreateResult& result,
                          const std::vector<std::size_t>& unsaved, IOfflineQueueDeps& depsRef,
                          CreateReplayTally& tally);
    /// Delete the row of a create that is on the tracker, then the copies it uploaded. False, with the row and the
    /// outcome kept for the next pass, when the row could not be deleted.
    bool DeleteSentCreate(const PendingCreate& pc, ISyncCache& cache, const IssueCreateResult& result,
                          IOfflineQueueDeps& depsRef, CreateReplayTally& tally);
    /// Deal with a row that is already claimed: it was sent once and is never sent again from here (#2892). An outcome
    /// still held in memory is stored again; another process's live claim is left alone; any other claim is a send that
    /// was cut off, so the create may exist and the row goes to the failed list. (A row that updates an issue is
    /// released instead: it only sets the same values again.) False when the row is not claimed.
    bool SettleClaimedCreate(const PendingCreate& pc, ISyncCache& cache, const std::string& backendKey,
                             IOfflineQueueDeps& depsRef, CreateReplayTally& tally);
    /// A replayed create that failed: spends an attempt, or moves the row to the failed list when the create may have
    /// landed or the attempts are used up.
    void RecordFailedCreate(const PendingCreate& pc, ISyncCache& cache, const IssueCreateResult& result,
                            CreateReplayTally& tally);

    // --- RunLegacyProjectSweep per-row helper ---------------------------------------------
    /// Running counters for one legacy-project sweep pass.
    struct LegacyProjectSweepTally {
        int Recovered = 0;
        int DeadLettered = 0;
        int Untouched = 0;
        int Failed = 0; ///< a write failed: the row is as it was, and the next start tries again
    };

    /// Sweep a single pending-create row: recover its project key (parent prefix or legacy
    /// fallback), or dead-letter it. Counts the outcome into `tally`.
    void SweepOneLegacyPendingCreate(ISyncCache& cache, const PendingCreate& pc, const std::string& legacyForBackend,
                                     LegacyProjectSweepTally& tally);

    /// Republish from the current cache on a worker. `force` skips the backoff that paces a failing first load.
    void RefreshSnapshotAsync(bool force);
    /// Start the first load when no view has been published yet. True once a view is available.
    bool EnsureSnapshotLoaded();

    IOfflineQueueDeps& deps_;
    /// Before snapshot_, whose loader reads it.
    smatchet::sync::HeldFieldEditRows heldFieldEdits_;
    smatchet::SourcedSnapshot<OfflineQueueSnapshot, ISyncCache> snapshot_;

    /// When each tracker's next pass of a queue is due, and which passes run. Shared with the passes.
    const std::shared_ptr<smatchet::sync::ReplaySchedule> createSchedule_ =
        std::make_shared<smatchet::sync::ReplaySchedule>();
    const std::shared_ptr<smatchet::sync::ReplaySchedule> fieldEditSchedule_ =
        std::make_shared<smatchet::sync::ReplaySchedule>();

    /// The outcome of a sent create, kept until its row is updated; null when none is.
    std::shared_ptr<const IssueCreateResult> UnsavedCreateResult(std::int64_t id) const;
    void KeepCreateResult(std::int64_t id, std::shared_ptr<const IssueCreateResult> result);
    void DropCreateResult(std::int64_t id);
    /// Guards the two members below; never held across a request or a database call.
    mutable std::mutex createSendMutex_;
    std::unordered_map<std::int64_t, std::shared_ptr<const IssueCreateResult>> unsavedCreateResults_;
    /// The queued creates whose request is out. A row's claim in the database protects it from a delete for one lease
    /// only, and a create that uploads files can take longer.
    std::set<std::int64_t> sendingCreateIds_;

    /// The field edits whose request is out. The mutex is held across the re-read before a send and across a delete,
    /// never across a request.
    std::mutex fieldEditSendMutex_;
    std::set<std::int64_t> sendingFieldEditIds_;
};
