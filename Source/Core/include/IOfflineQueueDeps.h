#pragma once

// IOfflineQueueDeps — interface bundle exposing every AppController-side dependency that
// OfflineQueueService reaches into during replay, queue mutation, and audit wiring.
// Background: OfflineQueueService was extracted from AppController via `friend` access during
// the item 12 migration (see OfflineQueueService.h header comment). This interface removes the
// `friend` seam: AppController constructs `GridContextDepsAdapter` (which implements this
// interface) and hands it to `OfflineQueueService`. The service no longer holds an
// `AppController&` reference and therefore no longer needs trusted-friendship access.
// Lifetime contract: the implementer (GridContextDepsAdapter) is owned by AppController and
// outlives the OfflineQueueService it backs. Methods are called from both the UI thread and
// background tasks spawned via `LaunchBackgroundTask`; implementations are responsible for
// any synchronisation their backing state requires.
// Test fixtures implement this interface directly (see tests/support/FakeOfflineQueueDeps.h)
// so unit tests can exercise OfflineQueueService without constructing an AppController.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "IssueDraft.h"                       // for RequiredFieldSet
#include "Persistence/LocalCacheStatusPure.h" // for CacheEnqueueBlock
#include "StagedCopyLeases.h"                 // for StagedLeases
#include "Sync/ReplayReachability.h"          // for ReplayGate
#include "TrackerFieldSchema.h"               // for TrackerField

class ISyncCache;
namespace smatchet {
namespace sync {
class QueuedRowDiscards;
} // namespace sync
} // namespace smatchet
class ITrackerCollaboration;
class ITrackerConnectivity;
class ITrackerIssueReader;
class ITrackerIssueMutations;
struct IssueCreateResult;

/// A staged file ready for one upload: keep `Hold` until the upload has finished.
struct StagedUploadFile {
    std::string AbsPath;
    std::shared_ptr<void> Hold;
};

/// Everything a replay pass needs to know about its tracker, taken in one step (IOfflineQueueDeps::LatchReplayTargets).
/// The role handles keep the owning client alive, with the same lifetime contract as ReaderShared().
struct LatchedReplayBackend {
    std::shared_ptr<ITrackerIssueReader> Reader;          ///< null when there is no backend
    std::shared_ptr<ITrackerIssueMutations> Mutations;    ///< null when there is none or it is unsupported
    std::shared_ptr<ITrackerCollaboration> Collaboration; ///< null when there is none or it is unsupported
    std::shared_ptr<ITrackerConnectivity> Connectivity;   ///< null when there is no backend
    /// The field catalog and issue types of that tracker, for a queued create. Immutable snapshots, from the client's
    /// own pane or, when that one has none yet, both from another pane on the same key. Both null when the pane changed
    /// its tracker during the latch: a create then waits.
    std::shared_ptr<const std::vector<TrackerField>> Fields;
    std::shared_ptr<const std::vector<TrackerIssueTypeCreateMeta>> IssueTypes;
    std::string CacheKey;         ///< the site the client was built for: the only rows a pass may send through it
    std::string PaneId;           ///< the pane the client belongs to
    std::uint64_t Generation = 0; ///< that pane's backend generation at the latch
    bool Focused = true;          ///< the user looks at this tracker now

    /// Whether a queued create can be sent through it now. An unfocused pane may not have loaded its catalog yet; the
    /// create then waits, because without the catalog its fields would be built wrongly. The focused pane's create goes
    /// with an empty list too: a tracker whose catalog cannot be loaded would otherwise never get its creates.
    bool CanCreate() const { return Reader && Mutations && Fields && IssueTypes && (Focused || !Fields->empty()); }
};

/// The field options and the payload builder of the tracker one queued row belongs to
/// (IOfflineQueueDeps::TrackerForQueuedRow).
struct QueuedRowTracker {
    std::shared_ptr<const std::vector<TrackerField>> Fields; ///< null when no open pane shows that tracker
    std::shared_ptr<ITrackerIssueMutations> Mutations;       ///< null like `Fields`, or when edits are unsupported
};

/// What became of the files a created issue did not get.
struct CreateLeftoverOutcome {
    std::size_t Queued = 0;        ///< replay sends them
    std::size_t Rejected = 0;      ///< refused by the tracker: in the failed list
    std::size_t NeedsReview = 0;   ///< refused, but not moved to the failed list: parked until the user acts
    std::vector<std::string> Lost; ///< names of files that could not be kept for a retry
    /// Positions in the result's AttachmentLeftovers of files whose row could not be stored now (a locked database):
    /// the copy is still there, so the caller may queue them again.
    std::vector<std::size_t> Unsaved;
};

class IOfflineQueueDeps {
  public:
    virtual ~IOfflineQueueDeps() = default;

    /// Sync/replay-facing local-cache surface (ADR-0020 — `LocalCacheManager` in production;
    /// `FakeSyncCache` in tests). May be null before `Initialize` has wired the cache,
    /// or after `StartRecreateLocalCacheDatabase` has torn it down. Callers must null-check.
    virtual ISyncCache* Cache() = 0;

    /// DR6 latched cache snapshot — a strong handle over the same cache the raw Cache() points
    /// at, so an off-thread caller (QueueCreateOffline runs on a worker) keeps the cache alive
    /// across its whole operation while the cache recreate swaps it in StartRecreateLocalCacheDatabase.
    /// Mirrors the ADR-0012 Backend atomic-swap / ReaderShared latched-handle pattern. May be
    /// null (no cache yet). Capture the shared_ptr itself and use it for every deref.
    virtual std::shared_ptr<ISyncCache> CacheShared() = 0;

    /// LATCHED narrow read accessor — a strong handle that keeps the owning backend alive
    /// (production: aliasing shared_ptr onto the atomically-latched backend) so replay
    /// workers that captured it survive a live tracker swap or a Slice-3 pane-context
    /// retirement (debt 2026-06-07 — the raw-subobject-across-async use-after-free class).
    /// May be null (no backend yet). Capture the shared_ptr itself into the worker.
    virtual std::shared_ptr<ITrackerIssueReader> ReaderShared() const = 0;

    /// LATCHED narrow mutation accessor — same lifetime contract as ReaderShared(). Null
    /// when there is no backend or the backend's Mutations() is unsupported.
    virtual std::shared_ptr<ITrackerIssueMutations> MutationsShared() const = 0;

    /// LATCHED collaboration accessor (comments, worklogs, watchers) — same lifetime contract as
    /// ReaderShared(). Null when there is no backend or it has no collaboration support. Used by
    /// PendingActionQueueService for live sends and replay.
    virtual std::shared_ptr<ITrackerCollaboration> CollaborationShared() const = 0;

    /// The catalog and the builder of an open pane whose cache key is `backendKey`, both from that one pane. A queued
    /// row is resolved with these and never with the focused pane's, which can show another tracker (#2979). `Fields`
    /// is null when no open pane has that key, and empty while its catalog is not loaded. Any thread.
    virtual QueuedRowTracker TrackerForQueuedRow(const std::string& backendKey) const = 0;

    /// Backend-key namespace for LocalCacheManager ticket reads/writes done by replay
    /// (`IssueCreatePipeline::Run` seeds the cache after a successful create). Returns a copy —
    /// callable from the replay background task. Shared (same override) with `ITicketSyncDeps`.
    /// Queue-row namespacing itself is Slice 1c — this getter only scopes the ticket tables.
    virtual std::string CacheBackendKey() const = 0;

    /// True while the cache-recreate gate is up (`AppController::IsLocalCacheRecreating`): the database is withdrawn
    /// (`Cache()` is null) and a fresh one is being set up. Lets an enqueue that finds no cache say "try again in a
    /// moment" instead of "restart Smatchet". Any thread. Defaults to false.
    virtual bool IsCacheRecreating() const { return false; }

    /// Why a durable offline enqueue is refused right now (`None` = allowed): the cache is opening, being recreated, or
    /// running memory-only for this session. Lets an enqueue say the true reason instead of "restart Smatchet". Any
    /// thread. The default folds in IsCacheRecreating(), so a deps double that only models the recreate gate keeps
    /// working.
    virtual smatchet::persistence::CacheEnqueueBlock EnqueueBlock() const {
        return IsCacheRecreating() ? smatchet::persistence::CacheEnqueueBlock::Recreating
                                   : smatchet::persistence::CacheEnqueueBlock::None;
    }

    /// Backend-generation token (issue #1081): bumped on every live backend swap and on
    /// pane-context retirement (see GridLiveContext::backendGeneration_). A replay pass does not read it here: it
    /// carries the generation of the client it latched (LatchedReplayBackend::Generation), and `ShowCreatedIssues`
    /// compares that one. Callable from worker threads (atomic load).
    virtual std::uint64_t BackendGeneration() const = 0;

    /// Every tracker the queued changes can be sent to now: one entry per cache key that an open pane shows, the
    /// focused pane's first (#3303). Each entry holds the role handles, the key and the generation of ONE client:
    /// separate reads could take one site's key and the next site's client and send the first site's queued writes to
    /// the second (#2871). `CacheKey` is never empty and `Reader` never null. Any thread.
    virtual std::vector<LatchedReplayBackend> LatchReplayTargets() const = 0;

    /// Whether a pass may send to the tracker keyed `backendKey`. A tracker known to be down gets no rows, so a long
    /// outage does not use up their attempts (#2977), and holds up no other tracker (#3303). On
    /// `CheckFirst` the pass must call `CheckTargetAnswers` before it sends. Any thread.
    virtual smatchet::sync::ReplayGate AskReplayGate(const std::string& backendKey) const = 0;
    /// Asks a doubtful tracker whether it answers. False when it does not, or when another pass is asking it: this one
    /// then ends without sending. Worker only: it waits for the network.
    virtual bool CheckTargetAnswers(const LatchedReplayBackend& target) = 0;
    /// A replay to `backendKey` just failed: the tracker is asked before its next pass, so that an outage nobody has
    /// noticed yet costs a row one attempt, not all of them. Any thread.
    virtual void RequestConnectivityProbe(const std::string& backendKey) = 0;

    /// Spawn a background worker. Mirrors `AppController::LaunchBackgroundTask` — the task
    /// must be joined by the host before its captured state is destroyed.
    virtual void LaunchBackgroundTask(std::function<void()> task) = 0;

    /// Reload `ActiveTickets` from the cache. The replay shows its new issues through `ShowCreatedIssues` instead.
    virtual void RefreshLocalData() = 0;

    /// Generation-checked variant (issue #1081): the implementer
    /// re-checks `capturedBackendGeneration` against this deps object's OWN context under
    /// `activeTicketsMutex_` immediately before the wholesale ActiveTickets replace, and drops
    /// the replace on mismatch. Closes the TOCTOU left open by a worker-side
    /// `BackendGeneration()` pre-check alone — the slow full-table cache read sits between
    /// that pre-check and the locked replace, and a swap landing mid-read would otherwise
    /// wholesale-replace the NEW backend's ActiveTickets with OLD-key rows. The pre-check
    /// stays useful as a cheap skip of the cache read; this overload is the authoritative gate.
    virtual void RefreshLocalData(std::uint64_t capturedBackendGeneration) = 0;

    /// Show the issues a replay pass created in the pane it ran for: `issueKeys` join the ids that pane owns, and the
    /// pane is read again from the cache. Without the first step the read leaves them out, because it is limited to the
    /// ids of the pane's last sync (#2982). Then starts a background read of them from the tracker, for the fields the
    /// draft does not have (#3511); not while offline, and a failed read leaves the saved rows as they are. With no
    /// keys the pane is only read again, as after sent field edits. Does nothing when the pane was closed or switched
    /// tracker since `latched`.
    virtual void ShowCreatedIssues(const LatchedReplayBackend& latched, const std::vector<std::string>& issueKeys) = 0;

    /// The tracker has taken the queued edit of `fieldId` on `issueKey`: the panes on `backendKey` that show that
    /// edit keep the value while the tracker's search may still lack it (LocalRefreshGate::NoteSentField). Worker
    /// thread. Defaulted for the test fakes.
    virtual void NoteFieldEditSent(const std::string& /*backendKey*/, const std::string& /*issueKey*/,
                                   const std::string& /*fieldId*/) {}

    /// The tracker keyed `backendKey` has taken a write, queued or live: it is up, and when the focused pane shows it
    /// the user sees that without waiting for the connectivity probe. Any thread.
    virtual void NoteTrackerAnswered(const std::string& backendKey) = 0;

    /// True once the app has begun to close. A replay pass then stops: StageAttachmentFromPath fails because its copy
    /// is cancelled, and a create sent anyway would lose that file.
    virtual bool IsShuttingDown() const = 0;

    // --- Attachment staging store (worker only; every call does file I/O) -------------------------------

    /// Open the staged copy of `stagedId` for an upload after checking it against the size and SHA-256 recorded
    /// when it was queued (AttachmentStagingStore::OpenVerified). False when it is gone or differs.
    virtual bool OpenStagedAttachment(const std::string& stagedId, std::uint64_t expectedSize,
                                      const std::string& expectedSha256, StagedUploadFile& out) = 0;

    /// Copy a file that is not in the store yet (a path from Lua or bulk import) into it and fill
    /// `file.StagedId`, `FileName`, `SizeBytes` and `Sha256`. False, with `outError`, when it cannot be staged
    /// or the app is closing (IsShuttingDown).
    virtual bool StageAttachmentFromPath(StagedAttachment& file, std::string& outError) = 0;

    /// Delete the staged copy of `stagedId`. Goes through RemoveStagedCopiesNoLongerNamed unless the caller
    /// has just staged the copy itself, so nothing else can name it.
    virtual void RemoveStagedAttachment(const std::string& stagedId) = 0;

    /// The copies live creates are using (one table per app).
    virtual smatchet::staging::StagedCopyLeases& StagedLeases() = 0;

    /// The rows the user discarded whose Undo is still on offer: replay skips them and the queue views leave them out.
    /// Null when there is no such thing (test doubles).
    virtual const smatchet::sync::QueuedRowDiscards* QueuedDiscards() const { return nullptr; }

    /// Called once after every successful `IssueCreatePipeline::Run`, live or replayed: gives each file that was not
    /// uploaded an upload row of its own (PendingActionQueueService::QueueCreateLeftovers). The caller then deletes
    /// the create's row, if it has one, and only after that removes the copies in `result.UploadedStagedIds`.
    virtual CreateLeftoverOutcome QueueCreateLeftovers(const std::string& backendKey, const std::string& issueKey,
                                                       const IssueCreateResult& result) = 0;

    /// A replayed create produced `issueKey` but a field or a file did not reach it; `summary`
    /// says what failed and what happens to it. Shown to the user as a toast. Callable from a worker.
    virtual void NotifyReplayedCreateAttachmentFailures(const std::string& issueKey, const std::string& summary) = 0;
};
