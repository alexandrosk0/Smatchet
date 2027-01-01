// The background task pool of the real (headless) AppController: when a finished worker is waited for, and what the
// caller of a launch that starts nothing is told. Shutdown is in AppControllerShutdown.posix.test.cpp.

#include <doctest/doctest.h>

#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/NoThreadCanStart.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "FieldEditAuditSource.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "PaneSyncKickPolicy.h"
#include "Sync/HeldRowSend.h"
#include "Sync/QueueCreateOfflineAsync.h"
#include "TicketSyncService.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr std::chrono::seconds kPatience(20);

bool WaitUntil(const std::function<bool()>& done, std::chrono::seconds patience = kPatience) {
    const auto deadline = std::chrono::steady_clock::now() + patience;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// A capture whose destructor says that it has begun, then waits for the gate: a cache handle closing its file.
struct SlowToDestroy {
    SlowToDestroy(std::shared_ptr<std::atomic<bool>> begun, std::shared_future<void> gate)
        : Begun(std::move(begun)), Gate(std::move(gate)) {}
    ~SlowToDestroy() {
        Begun->store(true);
        (void)Gate.wait_for(kPatience);
    }
    SlowToDestroy(const SlowToDestroy&) = delete;
    SlowToDestroy& operator=(const SlowToDestroy&) = delete;

    std::shared_ptr<std::atomic<bool>> Begun;
    std::shared_future<void> Gate;
};

} // namespace

TEST_CASE("a launch does not wait for the captures of a task that has returned") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::promise<void> open;
    const auto begun = std::make_shared<std::atomic<bool>>(false);
    AppController app;
    {
        auto held = std::make_shared<SlowToDestroy>(begun, open.get_future().share());
        app.LaunchBackgroundTask([held = std::move(held)]() { (void)held; });
    }
    REQUIRE(WaitUntil([&]() { return begun->load(); })); // the task has returned and its captures are going

    const auto secondRan = std::make_shared<std::atomic<bool>>(false);
    std::future<void> second = std::async(std::launch::async, [&app, secondRan]() {
        app.LaunchBackgroundTask([secondRan]() { secondRan->store(true); });
    });
    const bool returned = second.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    open.set_value();
    second.get();
    CHECK(returned);
    CHECK(WaitUntil([&]() { return secondRan->load(); }));
}

// What a worker still does after its task is marked done: its thread_local objects go as the thread ends. A launch that
// waits for that worker must not hold up another thread's launch.
TEST_CASE("a launch that waits for an ending worker does not block a launch from another thread") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::promise<void> open;
    const std::shared_future<void> gate = open.get_future().share();
    const auto ending = std::make_shared<std::atomic<bool>>(false);
    AppController app;
    app.LaunchBackgroundTask([ending, gate]() {
        thread_local std::unique_ptr<SlowToDestroy> atThreadEnd;
        atThreadEnd = std::make_unique<SlowToDestroy>(ending, gate);
    });
    REQUIRE(WaitUntil([&]() { return ending->load(); }));

    const auto launchOne = [&app](const std::shared_ptr<std::atomic<bool>>& ran) {
        return std::async(std::launch::async,
                          [&app, ran]() { app.LaunchBackgroundTask([ran]() { ran->store(true); }); });
    };
    const auto firstRan = std::make_shared<std::atomic<bool>>(false);
    const auto secondRan = std::make_shared<std::atomic<bool>>(false);
    std::future<void> first = launchOne(firstRan);
    const bool started = WaitUntil([&]() { return firstRan->load(); }, std::chrono::seconds(5));
    const bool firstWaits = first.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout;
    std::future<void> second = launchOne(secondRan);
    const bool returned = second.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    open.set_value();
    first.get();
    second.get();
    CHECK(started);
    CHECK(firstWaits); // it is the one that joins, so the check below means something
    CHECK(returned);
    CHECK(WaitUntil([&]() { return secondRan->load(); }));
}

TEST_CASE("a background task keeps its launcher's audit source, and one that throws costs only itself") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto source = std::make_shared<std::promise<std::string>>();
    std::future<std::string> seen = source->get_future();
    const auto thrown = std::make_shared<std::atomic<int>>(0);
    app.LaunchBackgroundTask([thrown]() {
        ++*thrown;
        throw std::runtime_error("expected by the test");
    });
    app.LaunchBackgroundTask([thrown]() {
        ++*thrown;
        throw 1;
    });
    REQUIRE(WaitUntil([&thrown]() { return thrown->load() == 2; })); // one that shutdown overtakes is skipped
    {
        const FieldEditAuditSource::ScopedOverride client("test_client");
        app.LaunchBackgroundTask([source]() { source->set_value(FieldEditAuditSource::Current()); });
    }
    REQUIRE(seen.wait_for(kPatience) == std::future_status::ready);
    CHECK(seen.get() == "test_client");
}

TEST_CASE("~AppController returns only once the captures of a running task are destroyed, on the worker") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const auto running = std::make_shared<std::atomic<bool>>(false);
    std::thread::id destroyedOn;
    {
        AppController app;
        // Destroyed slowly: a join that did not wait for it would leave `destroyedOn` unset.
        std::shared_ptr<int> capture(new int(1), [&destroyedOn](int* p) {
            const std::unique_ptr<int> owned(p);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            destroyedOn = std::this_thread::get_id();
        });
        app.LaunchBackgroundTask([&app, running, capture = std::move(capture)]() {
            (void)capture;
            running->store(true);
            (void)WaitUntil([&app]() { return app.IsShuttingDown(); });
        });
        REQUIRE(WaitUntil([&running]() { return running->load(); }));
    } // ~AppController
    CHECK(destroyedOn != std::thread::id());
    CHECK(destroyedOn != std::this_thread::get_id());
}

#if defined(__GLIBC__)
TEST_CASE("LaunchBackgroundTask runs its task on another thread, and throws when no thread can start") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto ran = std::make_shared<std::atomic<int>>(0);
    const std::weak_ptr<std::atomic<int>> held = ran;
    const auto away = std::make_shared<std::atomic<bool>>(false);
    {
        const smatchet_tests::NoThreadCanStart none;
        CHECK_THROWS_AS(app.LaunchBackgroundTask([ran]() { ran->fetch_add(1); }), std::system_error);
    }
    CHECK(held.use_count() == 1); // the failed task is gone
    CHECK_NOTHROW(app.LaunchBackgroundTask(std::function<void()>()));
    const std::thread::id here = std::this_thread::get_id();
    app.LaunchBackgroundTask([ran, away, here]() {
        away->store(std::this_thread::get_id() != here);
        ran->fetch_add(10);
    });
    REQUIRE(WaitUntil([&]() { return ran->load() != 0; }));
    CHECK(ran->load() == 10);
    CHECK(away->load());
}

TEST_CASE("a launch that no thread can serve is reported, and its captures are gone") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto ran = std::make_shared<std::atomic<int>>(0);
    LaunchResult whileDying = LaunchResult::Started;
    {
        const smatchet_tests::NoThreadCanStart none;
        // Its deleter launches as the failed task's capture goes: the pool must not hold its lock then.
        std::shared_ptr<int> last(new int(1), [&app, &whileDying](int* p) {
            const std::unique_ptr<int> owned(p);
            whileDying = app.TryLaunchBackgroundTask([]() {});
        });
        CHECK(app.TryLaunchBackgroundTask([last = std::move(last), ran]() { ran->store(1); }) == LaunchResult::Failed);
        CHECK(whileDying == LaunchResult::Failed);
    }
    CHECK(app.TryLaunchBackgroundTask(std::function<void()>()) == LaunchResult::Refused);
    CHECK(app.TryLaunchBackgroundTask([ran]() { ran->fetch_add(10); }) == LaunchResult::Started);
    REQUIRE(WaitUntil([&]() { return ran->load() != 0; }));
    CHECK(ran->load() == 10);
}

TEST_CASE("work asked for on the UI thread survives that no thread can start") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    TrackerConfig cfg;
    cfg.TrackerType = "GitHub";

    SUBCASE("a pane's first sync is tried again later, not on every frame and not never") {
        GridLiveContext* const pane = app.EnsurePaneContextLive("pane-2", "GitHub");
        REQUIRE(pane != nullptr);
        {
            const smatchet_tests::NoThreadCanStart none;
            CHECK_NOTHROW(app.EnsurePaneLiveSyncStarted("pane-2", cfg, "v1"));
        }
        CHECK_FALSE(pane->initialSyncKicked);
        CHECK(pane->syncRetryAfter > std::chrono::steady_clock::now());
        CHECK(pane->lastSyncFailure == smatchet::PaneSyncFailure::MayPass); // a search meanwhile is the retry
        pane->syncRetryAfter = std::chrono::steady_clock::time_point();
        app.EnsurePaneLiveSyncStarted("pane-2", cfg, "v1");
        CHECK(pane->initialSyncKicked);
    }
    SUBCASE("a create is answered as never started, and hands back the lease of its files") {
        GridContextDepsAdapter adapter(app);
        adapter.SetBackend(std::make_unique<smatchet_tests::FakeTrackerClient>());
        IssueDraft draft;
        draft.ProjectKey = "P";
        StagedAttachment file;
        file.StagedId = std::string(32, 'a');
        draft.StagedAttachments.push_back(file);
        const auto isLeased = [&adapter, &file]() {
            std::set<std::string> leased;
            adapter.StagedLeases().AddLeased(leased);
            return leased.count(file.StagedId) != 0;
        };
        for (const bool toQueue : {false, true}) { // sent now, or saved to the offline queue
            CAPTURE(toQueue);
            std::future<IssueCreateResult> create;
            {
                const smatchet_tests::NoThreadCanStart none;
                CHECK_NOTHROW(create = toQueue ? smatchet::QueueCreateOfflineAsync(app, draft, "Jira@a.example")
                                               : app.CreateOrQueueIssueAsync(draft));
            }
            REQUIRE(create.valid());
            REQUIRE(create.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
            const IssueCreateResult result = create.get();
            CHECK_FALSE(result.Ok);
            CHECK(result.NotStarted);
            CHECK(isLeased());
        }
        CHECK_FALSE(isLeased());
    }
    SUBCASE("a sync whose own worker cannot start ends, and the next one runs") {
        const TrackerConfig saved = ConfigManager::Load();
        const ViewsStore views;
        GridLiveContext* const pane = app.EnsurePaneContextLive("pane-2", saved.TrackerType);
        REQUIRE(pane != nullptr);
        app.SetFocusedPane("pane-2");
        app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
        REQUIRE(pane->ticketSync_);
        const auto syncEnds = [&]() {
            return WaitUntil([&]() {
                app.TickStreamingApply();
                return !pane->ticketSync_->HasPendingWork();
            });
        };
        {
            const smatchet_tests::NoThreadCanStart none;
            CHECK_NOTHROW(app.SyncWithBackend(&saved, &views));
        }
        CHECK(syncEnds());
        CHECK(pane->lastSyncFailure == smatchet::PaneSyncFailure::MayPass);
        app.SyncWithBackend(&saved, &views);
        CHECK(syncEnds());
        CHECK(pane->lastSyncFailure == smatchet::PaneSyncFailure::None);
    }
    SUBCASE("a held row that was to be sent is answered") {
        std::vector<smatchet::sync::HeldRowSendResult> answers;
        const smatchet_tests::NoThreadCanStart none;
        CHECK_NOTHROW(app.SendHeldRow(smatchet::sync::HeldRowSend(),
                                      [&](smatchet::sync::HeldRowSendResult r) { answers.push_back(r); }));
        REQUIRE(answers.size() == 1u);
        CHECK(answers.front() == smatchet::sync::HeldRowSendResult::Failed);
    }
    SUBCASE("a refresh of the field catalog is skipped") {
        const smatchet_tests::NoThreadCanStart none;
        CHECK_NOTHROW(app.StartFieldCatalogRefresh(app, cfg, "P"));
    }
}
#endif
