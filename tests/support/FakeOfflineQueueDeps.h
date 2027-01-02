#ifndef SMATCHET_TESTS_FAKE_OFFLINE_QUEUE_DEPS_H
#define SMATCHET_TESTS_FAKE_OFFLINE_QUEUE_DEPS_H

// FakeOfflineQueueDeps — header-only in-memory implementation of `IOfflineQueueDeps` for the
// doctest rig. Backs the cache with the in-memory `FakeSyncCache` (ADR-0020 — SQLite-free,
// contract-suite-verified against the real LocalCacheManager) and the tracker backend
// with a `FakeTrackerClient`; the deferred-notify latch and refresh-data hook are simple
// counters / callbacks. `LaunchBackgroundTask` runs the task synchronously on the caller —
// tests that need async behaviour can override this by swapping `BackgroundTaskRunner`.
//
// This fixture is the test-side counterpart of `AppControllerDepsAdapter`. Any new method
// added to `IOfflineQueueDeps` MUST be implemented here too — the override list mirrors the
// production adapter.

#include "FakeTrackerClient.h"
#include "IOfflineQueueDeps.h"
#include "ITrackerCollaboration.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "FakeSyncCache.h"
#include "ISyncCache.h"
#include "OfflineQueueService.h"
#include "TrackerFieldSchema.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace smatchet_tests {

class FakeOfflineQueueDeps : public IOfflineQueueDeps {
  public:
    /// In-memory sync cache (no SQLite). Owned by the fixture so each test starts with an empty queue.
    std::unique_ptr<FakeSyncCache> CacheImpl{std::make_unique<FakeSyncCache>()};
    /// What CacheShared() counts as the owner, so that a weak_ptr to the cache can be locked, as with the real one.
    std::shared_ptr<int> CacheOwner{std::make_shared<int>(0)};
    /// In-memory tracker backend. Tests script `CreateIssue` / `UpdateIssueFields` responses
    /// before running the service-under-test.
    std::shared_ptr<FakeTrackerClient> BackendImpl{std::make_shared<FakeTrackerClient>()};
    /// Test-controlled field catalog. Default empty — tests that exercise `TickOfflineCreates`
    /// against required-field validation populate this before each tick.
    std::vector<TrackerField> Fields;
    /// The issue types with the fields a new issue of each needs.
    std::vector<TrackerIssueTypeCreateMeta> IssueTypes;
    /// Counts of side-effects so tests can assert "RefreshLocalData ran exactly N times".
    /// RefreshLocalDataCalls counts APPLIED refreshes (unchecked calls + checked calls whose
    /// generation matched at apply time — mirroring production, where the checked overload's
    /// under-lock re-check drops the replace on mismatch).
    int RefreshLocalDataCalls = 0;
    /// Checked-overload bookkeeping (issue #1081): how many checked
    /// refreshes arrived, and how many were dropped by the apply-time generation re-check.
    int CheckedRefreshLocalDataCalls = 0;
    int CheckedRefreshLocalDataDrops = 0;
    /// Invoked at the top of the checked RefreshLocalData, BEFORE its generation re-check —
    /// models a backend swap landing inside the refresh window (after the worker-side
    /// pre-check, during the full-table cache read, before the under-lock swap-in).
    std::function<void()> OnCheckedRefreshLocalData;
    int DeferredLiveNotifyCalls = 0;
    /// How `LaunchBackgroundTask` should run the task. Default: run inline on the caller.
    /// Tests that want to defer (e.g. to inject a fault between steps) override this.
    std::function<void(std::function<void()>)> BackgroundTaskRunner = [](std::function<void()> t) {
        if (t)
            t();
    };

    /// Cache namespace handed to ticket-cache reads/writes during replay (multi-grid Slice 1b).
    std::string CacheBackendKeyImpl{"Jira"};
    /// Capture-then-check token (issue #1081). Tests bump this mid-replay (via a deferred
    /// `BackgroundTaskRunner`) to model a backend swap between work-capture and apply.
    std::uint64_t BackendGenerationImpl = 0;

    ISyncCache* Cache() override { return CacheImpl.get(); }
    /// DR6: CacheImpl is a unique_ptr owned by the fixture for its whole lifetime, so hand back a
    /// non-owning aliasing shared_ptr (no-op deleter) over the same cache — safe for tests.
    std::shared_ptr<ISyncCache> CacheShared() override {
        return std::shared_ptr<ISyncCache>(CacheOwner, CacheImpl.get());
    }
    /// Latched strong role handles (debt 2026-06-07): swap-during-replay tests reset
    /// `BackendImpl` mid-replay — the handle a worker captured must keep the old fake alive.
    std::shared_ptr<ITrackerIssueReader> ReaderShared() const override { return BackendImpl; }
    std::shared_ptr<ITrackerIssueMutations> MutationsShared() const override { return BackendImpl; }
    /// Aliasing handle onto BackendImpl's collaboration role; null unless the fake enables it
    /// (`EnableCollaboration(true)`), like a backend without comment support.
    std::shared_ptr<ITrackerCollaboration> CollaborationShared() const override {
        ITrackerCollaboration* collab = BackendImpl ? BackendImpl->Collaboration() : nullptr;
        return collab ? std::shared_ptr<ITrackerCollaboration>(BackendImpl, collab) : nullptr;
    }
    /// Built from the role accessors above, so a subclass that overrides one of them is honoured here too.
    std::vector<LatchedReplayBackend> LatchReplayTargets() const override {
        std::vector<LatchedReplayBackend> targets;
        LatchedReplayBackend own = LatchOwnBackend();
        if (own.Reader && !own.CacheKey.empty()) { // as the interface promises
            targets.push_back(std::move(own));
        }
        targets.insert(targets.end(), OtherTargets.begin(), OtherTargets.end());
        return targets;
    }
    std::vector<LatchedReplayBackend> OtherTargets; ///< of unfocused panes
    LatchedReplayBackend LatchOwnBackend() const {
        LatchedReplayBackend out;
        out.Reader = ReaderShared();
        out.Mutations = MutationsShared();
        out.Collaboration = CollaborationShared();
        out.Fields = std::make_shared<std::vector<TrackerField>>(Fields);
        out.IssueTypes = std::make_shared<std::vector<TrackerIssueTypeCreateMeta>>(IssueTypes);
        out.CacheKey = CacheBackendKeyImpl;
        out.Generation = BackendGenerationImpl;
        NotifyBackendKeyRead();
        return out;
    }
    /// Panes open on other trackers than CacheBackendKeyImpl, by cache key.
    std::map<std::string, QueuedRowTracker> OtherOpenTrackers;
    QueuedRowTracker TrackerForQueuedRow(const std::string& backendKey) const override {
        const std::uint64_t generation = BackendGenerationImpl;
        if (backendKey == CacheBackendKey()) {
            QueuedRowTracker own;
            // Production skips a pane that switched tracker between the two reads.
            if (generation == BackendGenerationImpl) {
                own.Fields = std::make_shared<std::vector<TrackerField>>(Fields);
                own.Mutations = MutationsShared();
            }
            return own;
        }
        const auto it = OtherOpenTrackers.find(backendKey);
        return it != OtherOpenTrackers.end() ? it->second : QueuedRowTracker();
    }
    std::string CacheBackendKey() const override {
        const std::string key = CacheBackendKeyImpl;
        NotifyBackendKeyRead();
        return key;
    }
    /// Runs right after each read of the cache key, alone or in a latch. A test switches the backend here: what a
    /// tracker switch on the UI thread does to a tick that offline.replay_now runs on an MCP thread (#2871).
    std::function<void()> OnBackendKeyRead;
    void NotifyBackendKeyRead() const {
        if (OnBackendKeyRead) {
            OnBackendKeyRead();
        }
    }
    /// Set by a test to model the cache-recreate gate (the test also resets `CacheImpl`, as the withdraw does).
    bool CacheRecreatingImpl = false;
    bool IsCacheRecreating() const override { return CacheRecreatingImpl; }
    /// Set by a test to model the other reasons an enqueue is refused (opening, session-only); None falls back to the
    /// recreate gate above, like the production default.
    smatchet::persistence::CacheEnqueueBlock EnqueueBlockImpl = smatchet::persistence::CacheEnqueueBlock::None;
    smatchet::persistence::CacheEnqueueBlock EnqueueBlock() const override {
        return EnqueueBlockImpl != smatchet::persistence::CacheEnqueueBlock::None ? EnqueueBlockImpl
                                                                                  : IOfflineQueueDeps::EnqueueBlock();
    }
    /// Set by a test to model an outage that is known, or suspected. The answer to a check is TargetAnswersImpl.
    smatchet::sync::ReplayGate ReplayGateImpl = smatchet::sync::ReplayGate::Send;
    smatchet::sync::ReplayGate AskReplayGate(const std::string&) const override { return ReplayGateImpl; }
    bool TargetAnswersImpl = true;
    int Checks = 0;
    bool CheckTargetAnswers(const LatchedReplayBackend&) override {
        ++Checks;
        return TargetAnswersImpl;
    }
    /// The cache keys RequestConnectivityProbe was called for, in order.
    std::vector<std::string> ProbeRequests;
    void RequestConnectivityProbe(const std::string& backendKey) override { ProbeRequests.push_back(backendKey); }
    std::uint64_t BackendGeneration() const override { return BackendGenerationImpl; }
    void LaunchBackgroundTask(std::function<void()> task) override {
        if (BackgroundTaskRunner) {
            BackgroundTaskRunner(std::move(task));
        }
    }
    void RefreshLocalData() override { ++RefreshLocalDataCalls; }
    void RefreshLocalData(std::uint64_t capturedBackendGeneration) override {
        ++CheckedRefreshLocalDataCalls;
        if (OnCheckedRefreshLocalData) {
            OnCheckedRefreshLocalData();
        }
        // Production semantics: re-check the captured generation at apply time (under
        // activeTicketsMutex_ there) and drop the wholesale replace on mismatch.
        if (capturedBackendGeneration == BackendGenerationImpl) {
            ++RefreshLocalDataCalls;
        } else {
            ++CheckedRefreshLocalDataDrops;
        }
    }
    /// "<backend key>|<issue>|<field>" of every NoteFieldEditSent call, in order.
    std::vector<std::string> SentFieldEdits;
    void NoteFieldEditSent(const std::string& backendKey, const std::string& issueKey,
                           const std::string& fieldId) override {
        SentFieldEdits.push_back(backendKey + "|" + issueKey + "|" + fieldId);
    }

    /// Every key handed to ShowCreatedIssues, in order.
    std::vector<std::string> ShownCreatedIssues;
    void ShowCreatedIssues(const LatchedReplayBackend& latched, const std::vector<std::string>& issueKeys) override {
        ShownCreatedIssues.insert(ShownCreatedIssues.end(), issueKeys.begin(), issueKeys.end());
        RefreshLocalData(latched.Generation);
    }
    /// The cache keys NoteTrackerAnswered was called for, in order.
    std::vector<std::string> AnsweredTrackers;
    void NoteTrackerAnswered(const std::string& backendKey) override {
        AnsweredTrackers.push_back(backendKey);
        ++DeferredLiveNotifyCalls;
    }

    /// An in-memory staging store: staged id -> the copy's path, size and hash.
    struct StagedFile {
        std::string AbsPath;
        std::uint64_t SizeBytes = 0;
        std::string Sha256;
    };
    std::map<std::string, StagedFile> Staged;
    std::vector<std::string> RemovedStagedIds;
    /// The hold handed out by the last OpenStagedAttachment: expired once the caller released it.
    std::weak_ptr<void> LastStagedHold;
    /// Runs inside OpenStagedAttachment, so a test can change the world while the files are made ready.
    std::function<void()> OnOpenStaged;
    /// Runs first inside StageAttachmentFromPath, like OnOpenStaged.
    std::function<void()> OnStage;
    bool ShuttingDownImpl = false;
    bool IsShuttingDown() const override { return ShuttingDownImpl; }
    /// What StageAttachmentFromPath assigns; empty makes it fail.
    std::string NextStagedId;
    struct LeftoverCall {
        std::string BackendKey;
        std::string IssueKey;
        IssueCreateResult Result;
        std::size_t PendingCreatesThen = 0; ///< create rows still stored when the call came
    };
    std::vector<LeftoverCall> LeftoverCalls;
    /// Forwards to the real queue service when a test wants the leftovers queued.
    std::function<CreateLeftoverOutcome(const std::string&, const std::string&, const IssueCreateResult&)> OnLeftovers;
    std::vector<std::pair<std::string, std::string>> AttachmentFailureNotices;

    bool OpenStagedAttachment(const std::string& stagedId, std::uint64_t expectedSize,
                              const std::string& expectedSha256, StagedUploadFile& out) override {
        if (OnOpenStaged) {
            OnOpenStaged();
        }
        const auto it = Staged.find(stagedId);
        if (it == Staged.end() || it->second.SizeBytes != expectedSize || it->second.Sha256 != expectedSha256) {
            return false;
        }
        out.AbsPath = it->second.AbsPath;
        out.Hold = std::make_shared<int>(0);
        LastStagedHold = out.Hold;
        return true;
    }
    bool StageAttachmentFromPath(StagedAttachment& file, std::string& outError) override {
        if (OnStage) {
            OnStage();
        }
        if (NextStagedId.empty()) {
            outError = "The file could not be opened.";
            return false;
        }
        file.StagedId = NextStagedId;
        file.FileName = file.FileName.empty() ? "file.txt" : file.FileName;
        file.Sha256 = std::string(64, '0');
        file.AbsPath = "/staged/" + file.FileName; // the copy, as the real store reports it
        Staged[NextStagedId] = StagedFile{file.AbsPath, file.SizeBytes, file.Sha256};
        return true;
    }
    void RemoveStagedAttachment(const std::string& stagedId) override {
        RemovedStagedIds.push_back(stagedId);
        Staged.erase(stagedId);
    }
    smatchet::staging::StagedCopyLeases LeasesImpl;
    smatchet::staging::StagedCopyLeases& StagedLeases() override { return LeasesImpl; }
    CreateLeftoverOutcome QueueCreateLeftovers(const std::string& backendKey, const std::string& issueKey,
                                               const IssueCreateResult& result) override {
        LeftoverCall call;
        call.BackendKey = backendKey;
        call.IssueKey = issueKey;
        call.Result = result;
        call.PendingCreatesThen = CacheImpl->LoadPendingCreates().size();
        LeftoverCalls.push_back(call);
        return OnLeftovers ? OnLeftovers(backendKey, issueKey, result) : CreateLeftoverOutcome();
    }
    void NotifyReplayedCreateAttachmentFailures(const std::string& issueKey, const std::string& summary) override {
        AttachmentFailureNotices.emplace_back(issueKey, summary);
    }
};

/// A queue service for one test. On the heap and not on the stack: ThreadSanitizer forgets a std::mutex only when its
/// heap block is freed. On the stack, the next test's mutexes stand at the same addresses, and it joins the lock orders
/// of both services into a deadlock that does not exist.
inline std::unique_ptr<OfflineQueueService> NewQueueService(IOfflineQueueDeps& deps) {
    return std::make_unique<OfflineQueueService>(deps);
}

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_FAKE_OFFLINE_QUEUE_DEPS_H
