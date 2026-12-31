#pragma once

// PendingActionQueueService — the offline queue for tracker actions other than issue creates and
// field edits (Quality Pillar 6): comments, worklogs, watching an issue and attachment uploads. One generic queue keyed
// by kind (PendingActionTypes.h) in the pending_actions tables, next to OfflineQueueService's create / field-edit
// queues and driven the same way: a write made while the tracker is unreachable is saved at once and replayed on
// reconnect; online, a failed send that the tracker may still accept is saved too. Replay is exactly-once where the
// tracker lets us check: a comment whose send was interrupted is looked up before it is sent again
// (PendingActionPolicyPure.h).
//
// Threads: SubmitOrQueue runs on the caller's worker. Tick and the timer calls run on the UI thread.
// Replay and every SQLite read or write run on workers launched through IOfflineQueueDeps. The UI
// reads only Snapshot() — one atomic shared_ptr load, never SQLite. Lifetime: AppController owns the
// service and joins its background tasks before destroying it (OfflineQueueService's contract).

#include "PendingActionTypes.h"
#include "Sync/ReplaySchedule.h"
#include "Sync/SourcedSnapshot.h"
#include "Types/ConnectivityTypes.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

class IOfflineQueueDeps;
class ISyncCache;
struct LatchedReplayBackend;
class ITrackerCollaboration;
class ITrackerIssueMutations;
struct CreateLeftoverOutcome;
struct IssueCreateResult;
struct TrackerConfig;
struct TrackerError;

namespace smatchet {
namespace sync {
/// Adds to `out` every staged id a queued or failed create, attachment upload or comment still refers to
/// (pending_creates, pending_actions and both failed tables). Worker only: reads SQLite. False when a table could
/// not be read; the set is then incomplete and must not be used to delete anything.
bool CollectStagedReferences(ISyncCache& cache, std::set<std::string>& out);

/// Adds to `out` every staged id the file list of a kept comment draft names (DraftStore.h). False while the drafts are
/// not known (their file was not read yet, or cannot be read): nothing may then be deleted as unused.
bool CollectStagedReferencesInDrafts(std::set<std::string>& out);

/// Worker only. Delete each copy in `stagedIds` that no queued or failed row names and no live create leases. A draft
/// queued twice names one copy in two rows, so the row that used a copy cannot delete it alone. Call after the caller's
/// own row is gone. When the rows cannot be read nothing is deleted; the startup sweep removes the copies later. Unlike
/// the sweep (AppController::Impl::CollectStagedReferences) it does not check which cache file this is: it only removes
/// ids its caller just used, which are random and named by no other user-data folder.
void RemoveStagedCopiesNoLongerNamed(ISyncCache* cache, IOfflineQueueDeps& deps,
                                     const std::vector<std::string>& stagedIds);
} // namespace sync
} // namespace smatchet

class PendingActionQueueService {
  public:
    explicit PendingActionQueueService(IOfflineQueueDeps& deps);

    PendingActionQueueService(const PendingActionQueueService&) = delete;
    PendingActionQueueService& operator=(const PendingActionQueueService&) = delete;

    using SubmitOutcome = PendingActionSubmitResult;

    /// Worker-safe; blocks on the network when online. Sends to, or queues for, `target` only (latched
    /// where the user acted). Routes by `target.Connectivity` (RouteWrite): the Read-only preference
    /// rejects; offline the action is queued without a request; online it is sent, and a failure the
    /// tracker may still accept is queued (as `ambiguous` when the request may have landed). A rejected
    /// send returns Failed with the tracker's message.
    SubmitOutcome SubmitOrQueue(PendingActionKind kind, const PendingActionTarget& target, const std::string& issueKey,
                                const std::string& payloadJson);

    /// Worker; blocks on the network when online. Submits each file, then the comment. When a file had to be
    /// queued the comment is queued too and waits for it, even while online. A file the tracker refuses stops
    /// the call: the comment is not sent and the result names the file. `outPerFile` (may be null) gets one
    /// entry per file, in order; a Sent or Queued file has been handed off and must not be submitted again.
    SubmitOutcome SubmitOrQueueCommentWithAttachments(const PendingActionTarget& target, const std::string& issueKey,
                                                      const std::string& body,
                                                      const std::vector<PendingAttachmentRef>& files,
                                                      std::vector<AttachmentSubmitOutcome>* outPerFile);

    /// Worker. Queue the files a created issue did not get (`result.AttachmentLeftovers`). A file the tracker refused
    /// is queued and archived at once (`upload_rejected`), so it shows in the failed list instead of disappearing.
    CreateLeftoverOutcome QueueCreateLeftovers(const std::string& backendKey, const std::string& issueKey,
                                               const IssueCreateResult& result);

    /// UI thread, every frame. Loads the snapshot once a cache exists, then — when the snapshot holds
    /// a row this context can replay and the replay timer has passed — launches one replay pass.
    void Tick();

    /// Replay timers, driven like OfflineQueueService's: those of `key` pushed forward while its transport is down,
    /// all reset on reconnect and by an explicit "retry now".
    void PushReplayTimersForward(const std::string& key, std::chrono::steady_clock::time_point pushTo);
    void RestartReplayTimersNow(std::chrono::steady_clock::time_point now);
    /// When the next pass over the queued rows of `key` is due.
    std::chrono::steady_clock::time_point NextReplayAtForTest(const std::string& key) const {
        return schedule_->NextAt(key);
    }

    /// The queue as last read by a worker; never null. Any thread.
    std::shared_ptr<const PendingActionsSnapshot> Snapshot() const;
    /// Reload the snapshot from `cache` and publish it (worker).
    void PublishSnapshot(ISyncCache& cache);

    /// Queue-panel actions. Each runs its SQLite work on a worker, then republishes the snapshot.
    /// Delete queued actions for good, with no Undo (the panel's Discard goes through Sync/QueuedRowDiscards.h).
    void Discard(const std::vector<std::int64_t>& ids);
    void RestoreDead(const std::vector<std::int64_t>& originalIds);
    void DeleteDead(const std::vector<std::int64_t>& deadIds);
    /// A `needs_review` action the user confirmed did not land: back to `pending`, attempts reset. A
    /// row in any other state is left alone.
    void SendAgain(std::int64_t id);
    /// Reload the snapshot (e.g. after the local cache was recreated).
    void RequestSnapshotRefresh();

  private:
    /// The tracker interfaces a pass sends through. Either may be null.
    struct SendInterfaces {
        ITrackerCollaboration* Collab = nullptr;
        ITrackerIssueMutations* Mutations = nullptr;
    };
    struct ReplayTally {
        int Successes = 0;
        int Failures = 0;
        bool TransportDown = false; ///< a send failed on the network: the pass stops there
        bool OffSite = false;       ///< an upload was held because another site or account is active
    };

    /// `account` is the mark of the account the row belongs to (cache_keys::QueuedAccountMark).
    SubmitOutcome Enqueue(const std::string& account, PendingActionKind kind, const std::string& backendKey,
                          const std::string& issueKey, const std::string& payloadJson, const char* state);
    /// Starts a pass that sends the rows queued for `target`, when it has some, may be sent to and one is due.
    void StartReplayPass(const std::shared_ptr<ISyncCache>& cache, const PendingActionsSnapshot& snap,
                         const LatchedReplayBackend& target);
    /// One replay pass over the rows of `backendKey` (worker). Returns the delay before the next pass.
    std::chrono::seconds RunReplayPass(ISyncCache& cache, const SendInterfaces& send, const std::string& backendKey);
    void ReplayOne(ISyncCache& cache, const SendInterfaces& send, const PendingActionRecord& row, ReplayTally& tally);
    /// True when a queued comment must wait because a file it refers to is still being uploaded.
    bool WaitsForAttachments(ISyncCache& cache, const PendingActionRecord& row);
    /// True when the settings name another site or account than the row was queued for: it stays queued, no attempt
    /// spent, and its error says why.
    static bool HoldForOtherAccount(ISyncCache& cache, const TrackerConfig& cfg, const PendingActionRecord& row);
    /// Persist this pass's `sending` claim on the row. False when another pass or process holds or changed it, or the
    /// write failed: the row is then not this pass's to check, write or send.
    bool ClaimRow(ISyncCache& cache, const PendingActionRecord& row, ReplayTally& tally);
    /// After a tracker check, which can outlive the claim's lease: take the claim again. False when the row was
    /// discarded or taken over meanwhile.
    bool RenewClaim(ISyncCache& cache, const PendingActionRecord& row, ReplayTally& tally);
    /// Give up the claim on a row that still may have been sent: back to `ambiguous`, no attempt spent.
    static bool ReleaseUnresolved(ISyncCache& cache, const PendingActionRecord& row);
    /// A tracker that cannot be reached, or a cancelled request, ends the pass.
    static void NoteIfUnreachable(const TrackerError& error, ReplayTally& tally);
    /// An interrupted comment: true when it already reached the tracker and the row was retired, when
    /// the check itself failed and was recorded, or when the claim was lost meanwhile; false when the comment should be
    /// sent now.
    bool ResolveAmbiguousComment(ISyncCache& cache, ITrackerCollaboration& collab, const PendingActionRecord& row,
                                 ReplayTally& tally);
    /// An interrupted upload, the same contract; an upload that cannot be checked is moved to `needs_review`.
    bool ResolveAmbiguousAttachment(ISyncCache& cache, ITrackerIssueMutations& mutations,
                                    const PendingActionRecord& row, ReplayTally& tally);
    /// The tracker already has this action: delete the row and audit it. False when the delete failed.
    bool RetireAlreadyApplied(ISyncCache& cache, const PendingActionRecord& row, ReplayTally& tally);
    /// Park a row for the user.
    void MoveToReview(ISyncCache& cache, const PendingActionRecord& row, const std::string& why, ReplayTally& tally);
    /// Move a just-queued upload the tracker had already refused to the failed list.
    /// False when it could not be moved: the row is then still in the queue.
    bool ArchiveRejectedUpload(std::int64_t id, const TrackerError& refusal);
    /// Delete the staged copy of an upload whose row is gone; nothing for any other kind.
    void RemoveUploadedCopy(PendingActionKind kind, const std::string& payloadJson);
    /// Record a failed send or check: archive when `retryState` is "" (final), else store it with one
    /// more attempt (archiving at the attempt cap).
    void RecordFailure(ISyncCache& cache, const PendingActionRecord& row, const TrackerError& error,
                       const char* retryState, ReplayTally& tally);
    void Archive(ISyncCache& cache, const PendingActionRecord& row, const char* reason, const std::string& detail);
    /// Run a queue-panel action on a worker, then republish.
    void RunCacheActionAsync(const char* what, std::function<void(ISyncCache&)> action);
    /// First load (and reload after RequestSnapshotRefresh) on a worker, with a backoff after failure.
    void LoadSnapshotAsync();

    IOfflineQueueDeps& deps_;

    smatchet::SourcedSnapshot<PendingActionsSnapshot, ISyncCache> snapshot_;

    /// When each tracker's next pass is due, and which passes run. Shared with the passes.
    const std::shared_ptr<smatchet::sync::ReplaySchedule> schedule_ =
        std::make_shared<smatchet::sync::ReplaySchedule>();
};
