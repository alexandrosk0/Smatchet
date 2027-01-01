#ifndef SMATCHET_TESTS_FAKE_TICKET_SYNC_DEPS_H
#define SMATCHET_TESTS_FAKE_TICKET_SYNC_DEPS_H

// FakeTicketSyncDeps — header-only in-memory implementation of `ITicketSyncDeps` for the
// doctest rig. Backs the cache with the in-memory `FakeSyncCache` (ADR-0020 — SQLite-free,
// contract-suite-verified against the real LocalCacheManager) and the tracker backend
// with a `FakeTrackerClient`; the connectivity-banner / ActiveTickets / Lua-bump state lives
// in plain members tests can read directly.
//
// This fixture is the test-side counterpart of `AppControllerDepsAdapter`. Any new method
// added to `ITicketSyncDeps` MUST be implemented here too — the override list mirrors the
// production adapter.

#include "ConfigManager.h"
#include "FakeTrackerClient.h"
#include "ITicketSyncDeps.h"
#include "ITrackerBackendFactory.h"
#include "ITrackerConnectivity.h"
#include "FakeSyncCache.h"
#include "ISyncCache.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace smatchet_tests {

/// Minimal factory adapter so `BackendFactory()->Create("Plane" | "Jira")` returns a new
/// `FakeTrackerClient` instance. Tests that need scripted-per-backend behaviour can replace
/// this with their own factory.
class FakeTrackerBackendFactory : public ITrackerBackendFactory {
  public:
    /// Every `trackerType` a Create call asked for, in order.
    std::vector<std::string> CreatedTypes;

    std::unique_ptr<ITrackerBackend> Create(const std::string& trackerType, const TrackerConfig& /*cfg*/) override {
        CreatedTypes.push_back(trackerType);
        return std::unique_ptr<ITrackerBackend>(new FakeTrackerClient());
    }
};

class FakeTicketSyncDeps : public ITicketSyncDeps {
  public:
    std::unique_ptr<FakeSyncCache> CacheImpl{std::make_unique<FakeSyncCache>()};
    std::unique_ptr<ITrackerBackend> BackendImpl{std::unique_ptr<ITrackerBackend>(new FakeTrackerClient())};
    std::unique_ptr<ITrackerBackendFactory> Factory{
        std::unique_ptr<ITrackerBackendFactory>(new FakeTrackerBackendFactory())};

    std::string LastTrackerTicketSyncWarning;
    bool LastTrackerTicketSyncWarningTransient = false;
    ConnectivityState LastConnectivityState = ConnectivityState::Unknown;
    std::chrono::steady_clock::time_point NextProbeAt{};
    std::chrono::steady_clock::time_point LastPushOutageAt{};
    int PushOutageCalls = 0;
    int DeferredLiveNotifyCalls = 0;
    /// Seconds added to the system clock the sync service reads (NowUnixSeconds): a test moves time forward by
    /// bumping it instead of sleeping.
    std::atomic<std::int64_t> ClockOffsetSec{0};
    std::int64_t NowUnixSeconds() const override { return TimeNowPure::NowUnixSeconds() + ClockOffsetSec.load(); }

    /// Records every NotifySyncStatus call (the UI-free toast hook). Tests assert the
    /// title / level sequence instead of poking the real ImGui toast manager.
    struct RecordedSyncNotification {
        std::string Title;
        std::string Message;
        SyncNotifyLevel Level = SyncNotifyLevel::Info;
        int DurationMs = 0;
    };
    std::vector<RecordedSyncNotification> SyncNotifications;

    mutable std::mutex ActiveTicketsMutexImpl;
    std::vector<CachedTicket> ActiveTicketsImpl;
    std::shared_ptr<const std::vector<CachedTicket>> ActiveTicketsPublishedImpl;
    int ActiveTicketsRevisionImpl = 0;
    /// Publish-under-lock recorder (issue #1081): counts SetActiveTicketsPublished calls and
    /// how many of them happened while ActiveTicketsMutexImpl was held. Probed from a helper
    /// thread via try_lock — a SAME-thread try_lock on a std::mutex the thread already holds
    /// is UB, so the probe must run on its own thread. Tests drive the service single-threaded
    /// at publish time, so "held" means "held by the publishing caller".
    int PublishCalls = 0;
    int PublishCallsUnderLock = 0;

    int PruneEditMetaCalls = 0;
    int WarmIssueTypeEditMetaCalls = 0;
    int NotifyLuaCalls = 0;
    bool PendingLuaWindowBumpImpl = false;
    /// Cache namespace handed to every sync-cache ticket call (multi-grid Slice 1b).
    /// Default matches the Jira FakeTrackerClient so SwapBackendIfTrackerChanged's re-stamp
    /// (NormalizeViewsBackendKey) is a no-op for single-backend tests.
    std::string CacheBackendKeyImpl{"Jira"};
    /// Each SampleTrackerTraffic call reports 5 more requests than the previous one, so a session's
    /// request delta (start sample vs end sample) is a known 5 and the stats record can be asserted.
    mutable int TrafficSampleCalls = 0;
    smatchet::sync::TrackerTrafficSample SampleTrackerTraffic() const override {
        smatchet::sync::TrackerTrafficSample sample;
        sample.Requests = static_cast<std::uint64_t>(++TrafficSampleCalls) * 5u;
        sample.DownloadBytes = sample.Requests * 100u;
        return sample;
    }

    /// Background tasks the service launched (the stale-row delete); each runs inline on the caller so the
    /// single-threaded tests see its effect immediately.
    int BackgroundTasksLaunched = 0;
    /// Ids reported through OnTicketsRemotelyChanged (a resident row whose tracker version moved).
    std::vector<std::string> RemotelyChanged;
    void OnTicketsRemotelyChanged(const std::vector<std::string>& ids) override {
        RemotelyChanged.insert(RemotelyChanged.end(), ids.begin(), ids.end());
    }
    /// What PublishViewListedIds received (the view query's own ids of the last completed session) and how often.
    std::vector<std::string> ViewListed;
    int ViewListedPublishes = 0;
    /// What OnViewListingCompleted received, its config pointer cleared (it is valid only for the call).
    std::vector<ViewListingCompletion> ViewListingCompletions;
    void OnViewListingCompleted(ViewListingCompletion completion) override {
        ViewListingCompletions.push_back(std::move(completion));
        ViewListingCompletions.back().cfg = nullptr;
    }
    void PublishViewListedIds(const std::vector<std::string>& ids) override {
        ViewListed = ids;
        ++ViewListedPublishes;
    }
    /// What PublishOwnedTicketIds received last (the rows the pane owns, in roster order).
    std::vector<std::string> OwnedIds;
    void PublishOwnedTicketIds(const std::vector<std::string>& ids) override { OwnedIds = ids; }
    /// The query of each OnViewAsked call, and what ReadsSoFar gave then.
    struct AskedView {
        std::string Jql;
        int ReadsBefore = 0;
    };
    std::vector<AskedView> AskedViews;
    std::function<int()> ReadsSoFar;
    void OnViewAsked(const TrackerConfig& cfg) override {
        AskedViews.push_back(AskedView{cfg.JqlQuery, ReadsSoFar ? ReadsSoFar() : 0});
    }
    /// What each OnNamedIssuesAnswered call received.
    struct NamedAnswer {
        std::string Jql;
        std::vector<std::string> Absent;
    };
    std::vector<NamedAnswer> NamedAnswers;
    void OnNamedIssuesAnswered(const TrackerConfig& cfg, const std::vector<std::string>& absent) override {
        NamedAnswers.push_back(NamedAnswer{cfg.JqlQuery, absent});
    }
    /// When set, launched tasks are parked in `DeferredTasks` instead of running inline, so a test can hold a
    /// background task "in flight" and run it (RunDeferredTasks) when it chooses.
    bool DeferBackgroundTasks = false;
    std::vector<std::function<void()>> DeferredTasks;
    void RunDeferredTasks() {
        std::vector<std::function<void()>> tasks;
        tasks.swap(DeferredTasks);
        for (auto& t : tasks) {
            try {
                t();
            } catch (...) { // the real LaunchBackgroundTask firewalls every exception
            }
        }
    }
    /// How many times the service posted work to the UI thread (it runs inline, as the interface default does).
    int PostsToMainThread = 0;
    /// When set, posts are parked in `DeferredPosts` instead of running inline, so a test can land them in any
    /// order (RunDeferredPosts), the way posts from separate worker threads can.
    bool DeferPosts = false;
    std::vector<std::function<void()>> DeferredPosts;
    void RunDeferredPosts(bool reverse = false) {
        std::vector<std::function<void()>> posts;
        posts.swap(DeferredPosts);
        if (reverse) {
            std::reverse(posts.begin(), posts.end());
        }
        for (auto& post : posts) {
            post();
        }
    }
    void PostToMainThread(std::function<void()> fn) override {
        ++PostsToMainThread;
        if (DeferPosts) {
            DeferredPosts.push_back(std::move(fn));
            return;
        }
        if (fn) {
            fn();
        }
    }
    /// When set, a launched task is dropped unrun (the real LaunchBackgroundTask does so at shutdown).
    bool SkipBackgroundTasks = false;
    /// When set, the launch itself throws (after the task was handed over).
    bool ThrowOnLaunch = false;
    void LaunchBackgroundTask(std::function<void()> task) override {
        ++BackgroundTasksLaunched;
        if (ThrowOnLaunch) {
            throw std::runtime_error("launch failed");
        }
        if (SkipBackgroundTasks) {
            return;
        }
        if (DeferBackgroundTasks) {
            DeferredTasks.push_back(std::move(task));
            return;
        }
        if (task) {
            task();
        }
    }

    ISyncCache* Cache() override { return CacheImpl.get(); }
    /// DR6: CacheImpl is a unique_ptr owned by the fixture for its whole lifetime, so hand back a
    /// non-owning aliasing shared_ptr (no-op deleter) over the same cache — safe for tests.
    std::shared_ptr<ISyncCache> CacheShared() override {
        return std::shared_ptr<ISyncCache>(std::shared_ptr<void>(), CacheImpl.get());
    }
    ITrackerIssueReader* Backend() override { return BackendImpl ? &BackendImpl->Reader() : nullptr; }
    ITrackerConnectivity* BackendConnectivity() override {
        return BackendImpl ? &BackendImpl->Connectivity() : nullptr;
    }
    void SetBackend(std::unique_ptr<ITrackerBackend> backend, const std::string& cacheKey) override {
        BackendImpl = std::move(backend);
        CacheBackendKeyImpl = cacheKey;
    }
    /// Arrange-only twin: the backend changes, the key stays (the production adapter has the same overload).
    void SetBackend(std::unique_ptr<ITrackerBackend> backend) { BackendImpl = std::move(backend); }
    ITrackerBackendFactory* BackendFactory() override { return Factory.get(); }
    std::string CacheBackendKey() const override { return CacheBackendKeyImpl; }
    void SetCacheBackendKey(const std::string& key) override { CacheBackendKeyImpl = key; }

    void SetLastTrackerTicketSyncWarning(const std::string& message, bool transient) override {
        LastTrackerTicketSyncWarning = message;
        LastTrackerTicketSyncWarningTransient = transient;
    }
    void SetLastTrackerConnectivityState(ConnectivityState state) override { LastConnectivityState = state; }
    void SetNextTrackerConnectivityProbeAt(std::chrono::steady_clock::time_point at) override { NextProbeAt = at; }
    void PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now) override {
        LastPushOutageAt = now;
        ++PushOutageCalls;
    }
    void RequestDeferredLiveTrackerBackendSuccessNotify() override { ++DeferredLiveNotifyCalls; }
    void NotifySyncStatus(const std::string& title, const std::string& message, SyncNotifyLevel level,
                          int durationMs) override {
        SyncNotifications.push_back(RecordedSyncNotification{title, message, level, durationMs});
    }

    std::mutex& ActiveTicketsMutex() override { return ActiveTicketsMutexImpl; }
    std::vector<CachedTicket>& ActiveTickets() override { return ActiveTicketsImpl; }
    void SetActiveTicketsPublished(std::shared_ptr<const std::vector<CachedTicket>> snap) override {
        ++PublishCalls;
        bool heldByCaller = true;
        std::thread probe([this, &heldByCaller]() {
            if (ActiveTicketsMutexImpl.try_lock()) {
                heldByCaller = false;
                ActiveTicketsMutexImpl.unlock();
            }
        });
        probe.join();
        if (heldByCaller) {
            ++PublishCallsUnderLock;
        }
        ActiveTicketsPublishedImpl = std::move(snap);
    }
    void BumpActiveTicketsRevision() override { ++ActiveTicketsRevisionImpl; }
    std::uint64_t ActiveTicketsRevisionNow() const override {
        return static_cast<std::uint64_t>(ActiveTicketsRevisionImpl);
    }

    /// The rows ResaveShownRows was asked for, in call order. Written on the sync worker, under ActiveTicketsMutexImpl.
    std::vector<std::string> ResavedIds;
    /// What a local edit does to the pane: the row shows `row` from now on. Any thread.
    void EditShownRow(const CachedTicket& row) {
        std::lock_guard<std::mutex> lock(ActiveTicketsMutexImpl);
        lastEdit_[row.id] = ++editNumber_;
        for (CachedTicket& shown : ActiveTicketsImpl) {
            if (shown.id == row.id) {
                shown = row;
            }
        }
        ++ActiveTicketsRevisionImpl;
    }
    std::uint64_t MarkLocalEdits() override {
        std::lock_guard<std::mutex> lock(ActiveTicketsMutexImpl);
        return ++editNumber_;
    }
    bool LocallyEditedSince(const std::string& id, std::uint64_t mark) const override {
        const auto it = lastEdit_.find(id);
        return it != lastEdit_.end() && it->second > mark;
    }
    void ResaveShownRows(const std::vector<std::string>& ids) override {
        std::lock_guard<std::mutex> lock(ActiveTicketsMutexImpl);
        ResavedIds.insert(ResavedIds.end(), ids.begin(), ids.end());
    }

    void PruneEditMetaCacheToActiveTickets() override { ++PruneEditMetaCalls; }
    void WarmIssueTypeEditMetaAtStartAsync(TrackerConfig /*cfg*/) override { ++WarmIssueTypeEditMetaCalls; }
    void NotifyLuaTicketDataChanged() override { ++NotifyLuaCalls; }
    bool GetPendingLuaWindowBump() const override { return PendingLuaWindowBumpImpl; }
    void SetPendingLuaWindowBump(bool value) override { PendingLuaWindowBumpImpl = value; }

  private:
    std::uint64_t editNumber_ = 0;                            // guarded by ActiveTicketsMutexImpl
    std::unordered_map<std::string, std::uint64_t> lastEdit_; // same guard
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_FAKE_TICKET_SYNC_DEPS_H
