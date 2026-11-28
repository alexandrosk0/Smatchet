// The retention sweep as the controller runs it (cache-hardening RP-5): once per frame the sweep is checked, it runs
// on a worker only against a file this process owns, it purges a namespace unused for 90 days and keeps the ones the
// queues hold, and it leaves a memory-only session cache and a borrowed older file alone. Real headless AppController
// over a file database; the policy and the purge are covered in CacheRetentionPolicyPure / LocalCacheRetention.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "LocalCacheManager.h"
#include "Persistence/CacheRetentionPolicyPure.h"
#include "TimeNowPure.h"

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

namespace {

struct TempDb {
    std::string Path;
    TempDb() { Path = ConfigManager::GetUserDataDirectory() + "cache_retention_test.sqlite"; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

CachedTicket Row(const std::string& id) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = "s";
    return t;
}

template <typename Pred> bool WaitUntil(Pred done, int ms = 20000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

/// A cache holding an old unused namespace, a queue-held old one and a recently seen one.
struct Rig {
    smatchet_tests::OfflineQueueTestEnvGuard Env;
    TempDb Db;
    AppController App;
    GridContextDepsAdapter Adapter{App};
    std::shared_ptr<LocalCacheManager> Cache;
    std::int64_t Old = 0;

    Rig() {
        REQUIRE(App.OpenLocalCacheFileForTest(Db.Path));
        Cache = std::dynamic_pointer_cast<LocalCacheManager>(Adapter.CacheShared());
        REQUIRE(Cache);
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        Old = now - smatchet::persistence::kCacheNamespaceMaxAgeSec - 3600;
        for (const char* key : {"Unused@x", "Held@x", "Recent@x"}) {
            Cache->SaveTickets(key, {Row("A-1"), Row("A-2")});
        }
        Cache->EnqueuePendingCreate("Held@x", "{\"summary\":\"queued\"}");
        Cache->StampCacheNamespacesSeen({"Unused@x", "Held@x"}, Old);
        Cache->StampCacheNamespacesSeen({"Recent@x"}, now - 3600);
    }
    int Tickets(const std::string& key) const { return static_cast<int>(Cache->GetAllTicketIds(key).size()); }
    bool SweepRecorded() const {
        std::string v;
        return Cache->TryGetCacheMetaValue("retention_sweep_last_at", v);
    }
};

smatchet::persistence::LocalCacheStatus Status(smatchet::persistence::LocalCacheState state, bool legacy) {
    smatchet::persistence::LocalCacheStatus s;
    s.State = state;
    s.UsingLegacyPath = legacy;
    return s;
}

} // namespace

TEST_CASE("cache retention: a due sweep removes the namespace unused for 90 days and keeps the rest") {
    Rig rig;
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    REQUIRE(WaitUntil([&]() { return rig.SweepRecorded(); }));
    CHECK(rig.Tickets("Unused@x") == 0);
    CHECK(rig.Tickets("Held@x") == 2);   // an offline write is still queued for it
    CHECK(rig.Tickets("Recent@x") == 2); // seen recently
    CHECK(rig.Cache->LoadPendingCreates().size() == 1u);
}

TEST_CASE("cache retention: the sweep runs at most once a day") {
    Rig rig;
    rig.Cache->SetCacheMetaValue("retention_sweep_last_at", std::to_string(TimeNowPure::NowUnixSeconds() - 3600));
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(rig.Tickets("Unused@x") == 2); // the last run was an hour ago: nothing is due
}

TEST_CASE("cache retention: a memory-only session cache and a borrowed older file are never swept") {
    Rig rig;
    rig.App.SetLocalCacheStatusForTest(Status(smatchet::persistence::LocalCacheState::SessionOnly, false));
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    rig.App.SetLocalCacheStatusForTest(Status(smatchet::persistence::LocalCacheState::Ready, true));
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK_FALSE(rig.SweepRecorded());
    CHECK(rig.Tickets("Unused@x") == 2);

    // The same cache is swept once it is an ordinary open file again.
    rig.App.SetLocalCacheStatusForTest(Status(smatchet::persistence::LocalCacheState::Ready, false));
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    REQUIRE(WaitUntil([&]() { return rig.SweepRecorded(); }));
    CHECK(rig.Tickets("Unused@x") == 0);
}
