// The retention sweep as the controller runs it (cache-hardening RP-5): once per frame the sweep is checked, it runs
// on a worker only against a file this process owns, it purges a namespace unused for 90 days and keeps the ones the
// queues hold, and it leaves a memory-only session cache and a borrowed older file alone. Real headless AppController
// over a file database; the policy and the purge are covered in CacheRetentionPolicyPure / LocalCacheRetention.

#include <doctest/doctest.h>

#include "../support/LocalCacheManagerTestAccess.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "../../Source/Core/src/Config/ConfigManager_Internal.h" // the config cache flag (#2603)
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "LocalCacheManager.h"
#include "Persistence/CacheRetentionPolicyPure.h"
#include "TimeNowPure.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <ghc/filesystem.hpp>
#include <sqlite3.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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

bool ConfigCacheWarm() {
    std::lock_guard<std::mutex> lock(smatchet::config_detail::GetCacheMutexRef());
    return smatchet::config_detail::GetHasCachedConfigRef();
}

TEST_CASE("cache retention: the check never loads the configuration on the UI thread (#2603)") {
    // A config save leaves the configuration cache cold, so a load on the frame would read the disk and the secret
    // store. The worker reads it, and only once the sweep is due.
    Rig rig;
    rig.Cache->SetCacheMetaValue("retention_sweep_last_at", std::to_string(TimeNowPure::NowUnixSeconds() - 3600));
    std::this_thread::sleep_for(std::chrono::milliseconds(200)); // the rig's own startup work settles first
    ConfigManager::InvalidateCache();
    REQUIRE_FALSE(ConfigCacheWarm());
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    CHECK_FALSE(ConfigCacheWarm()); // the check started the worker without a load on this thread
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK_FALSE(ConfigCacheWarm()); // not due: the worker returned before it needed the configuration
    CHECK(rig.Tickets("Unused@x") == 2);

    // Due: the worker loads the configuration itself, and the sweep still keeps what it reaches.
    rig.Cache->SetCacheMetaValue("retention_sweep_last_at", "0");
    ConfigManager::InvalidateCache();
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    REQUIRE(WaitUntil([&]() { return rig.Tickets("Unused@x") == 0; }));
    CHECK(rig.Tickets("Held@x") == 2);
    CHECK(rig.Tickets("Recent@x") == 2);
}

TEST_CASE("new issue row: the required fields it draws never load the configuration (#2988)") {
    Rig rig;
    TrackerIssueTypeCreateMeta story;
    story.ProjectKey = "PROJ";
    story.IssueTypeId = "10001";
    story.IssueTypeName = "Story";
    story.RequiredFieldIds = {"summary", "customfield_1"};
    GridLiveContext* const pane = rig.App.EnsurePaneContextLive("p", "Jira");
    REQUIRE(pane != nullptr);
    rig.App.SetFocusedPane("p");
    {
        std::lock_guard<std::mutex> lock(pane->fieldCatalog.availableFieldsMutex_);
        pane->fieldCatalog.AvailableIssueTypeMeta =
            std::make_shared<std::vector<TrackerIssueTypeCreateMeta>>(1u, story);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200)); // the rig's own startup work settles first
    ConfigManager::InvalidateCache();
    const RequiredFieldSet drawn = rig.App.GetCreateMetaFieldSet("PROJ", "10001", "Story");
    CHECK_FALSE(ConfigCacheWarm());
    CHECK(drawn.FieldIds.count("customfield_1") == 1u);
    CHECK(rig.App.GetRequiredFieldSet("PROJ", "10001", "Story").FieldIds == drawn.FieldIds);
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

TEST_CASE("cache retention: a cache that has reported damage is not swept") {
    Rig rig;
    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*rig.Cache, SQLITE_CORRUPT));
    REQUIRE(rig.App.GetLocalCacheStatus().RepairSuggested);
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK_FALSE(rig.SweepRecorded());    // no sweep started, so nothing was recorded
    CHECK(rig.Tickets("Unused@x") == 2); // and nothing was purged or moved on the damaged file
}

TEST_CASE(
    "cache retention: a key the configuration, a saved pane or a live pane still reaches survives and is re-stamped") {
    Rig rig;
    const std::int64_t now = TimeNowPure::NowUnixSeconds();
    // Reached by the configuration: the active tracker's own key.
    const std::string configured = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    // Reached only by a saved pane (its tracker kind resolves to this site key through the config) ...
    PersistentPanesFile panes;
    GridPaneDescriptor pane;
    pane.Id = "pane-b";
    pane.BackendKey = "Plane@pane.example/ws"; // a site key is kept as it is
    panes.Panes.push_back(pane);
    ConfigManager::SavePanesToDisk(panes);
    // ... and by a live pane context.
    rig.Adapter.SetCacheBackendKey("LiveOnly@x");
    for (const std::string& key : {configured, std::string("Plane@pane.example/ws"), std::string("LiveOnly@x")}) {
        rig.Cache->SaveTickets(key, {Row("A-1")});
        rig.Cache->StampCacheNamespacesSeen({key}, rig.Old);
    }
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    REQUIRE(WaitUntil([&]() { return rig.SweepRecorded(); }));
    CHECK(rig.Tickets("Unused@x") == 0); // the unreferenced one still goes
    for (const std::string& key : {configured, std::string("Plane@pane.example/ws"), std::string("LiveOnly@x")}) {
        CAPTURE(key);
        CHECK(rig.Tickets(key) == 1);
        bool restamped = false;
        for (const auto& stat : rig.Cache->LoadCacheNamespaceStats()) {
            if (stat.BackendKey == key) {
                restamped = stat.Seen && stat.LastSeenAtSec >= now;
            }
        }
        CHECK(restamped);
    }
}

TEST_CASE("cache retention: no sweep while the saved panes or the settings cannot be read (#2898)") {
    Rig rig;
    std::string path = ConfigManager::GetConfigPath();
    SUBCASE("settings") {}
    SUBCASE("panes") {
        path = ConfigManager::GetPanesPath();
        std::ofstream(path, std::ios::binary) << "{}";
    }
    const auto savedSize = ghc::filesystem::file_size(path);
    ghc::filesystem::resize_file(path, 64u * 1024u * 1024u + 1u); // over the read cap: unreadable everywhere
    ConfigManager::InvalidateCache();
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK_FALSE(rig.SweepRecorded());
    CHECK(rig.Tickets("Unused@x") == 2); // it may be a pane's: nothing is purged

    ghc::filesystem::resize_file(path, savedSize); // readable again: the same check now sweeps
    ConfigManager::InvalidateCache();
    REQUIRE(WaitUntil([&]() {
        rig.App.MakeCacheRetentionCheckDueForTest(); // again each time: the skipped sweep may still be finishing
        rig.App.TickAllContexts();
        return rig.SweepRecorded();
    }));
    CHECK(rig.Tickets("Unused@x") == 0);
}

TEST_CASE("cache retention: free pages left by an earlier sweep are handed back by the next one") {
    Rig rig;
    // A big namespace is purged by a first sweep that leaves the free pages (as one whose vacuum was cut short does).
    std::vector<CachedTicket> bulky;
    for (int i = 0; i < 300; ++i) {
        CachedTicket t = Row("B-" + std::to_string(i));
        t.fieldValues["summary"] = std::string(6000, 'x');
        bulky.push_back(t);
    }
    rig.Cache->SaveTickets("Unused@x", bulky);
    rig.Cache->PurgeCacheNamespace("Unused@x", 100, []() { return false; }, [](const std::string&) { return false; });
    const auto freePages = [&]() { return LocalCacheManagerTestAccess::QueryInt(*rig.Cache, "PRAGMA freelist_count"); };
    REQUIRE(freePages() > 0);
    // The next sweep finds nothing to purge (the namespace is gone) and still returns the pages.
    rig.App.MakeCacheRetentionCheckDueForTest();
    rig.App.TickAllContexts();
    REQUIRE(WaitUntil([&]() { return rig.SweepRecorded(); }));
    CHECK(freePages() == 0);
}
