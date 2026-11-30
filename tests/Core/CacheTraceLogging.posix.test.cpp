// The cache-hardening Trace log (docs/plans/active/cache-hardening-followups.md W5): with the level at Trace the
// startup open and the RP-4 pane-owned restore write their `cache.open:` / `cache.paneowned:` lines, at Trace level;
// at the default Info level none of them is written. Captured through the Logger's own in-memory ring
// (GetEntriesSnapshot), the seam the in-app log viewer reads. Real headless AppController over temp-dir files.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "Sync/PaneOwnedIdsPayloadPure.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

namespace {

/// Sets the process-wide level for one test and puts the previous one back, with an empty ring either side.
struct ScopedLogLevel {
    LogLevel Saved;
    explicit ScopedLogLevel(LogLevel level) : Saved(Logger::Instance().GetMinLevel()) {
        Logger::Instance().Clear();
        Logger::Instance().SetMinLevel(level);
    }
    ~ScopedLogLevel() {
        Logger::Instance().SetMinLevel(Saved);
        Logger::Instance().Clear();
    }
    ScopedLogLevel(const ScopedLogLevel&) = delete;
    ScopedLogLevel& operator=(const ScopedLogLevel&) = delete;
};

/// The captured entries whose message contains `needle`.
std::vector<LogEntry> EntriesContaining(const std::string& needle) {
    std::vector<LogEntry> out;
    for (const LogEntry& e : Logger::Instance().GetEntriesSnapshot()) {
        if (e.message.find(needle) != std::string::npos) {
            out.push_back(e);
        }
    }
    return out;
}

bool AllAtTrace(const std::vector<LogEntry>& entries) {
    for (const LogEntry& e : entries) {
        if (e.level != LogLevel::Trace) {
            return false;
        }
    }
    return true;
}

struct TempDb {
    std::string Path;
    explicit TempDb(const char* name) { Path = ConfigManager::GetUserDataDirectory() + name; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

constexpr const char* kKey = "Jira@trace.example#1";

void RunStartupOpen(const std::string& path) {
    AppController app;
    app.StartStartupCacheOpenForTest(path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
}

void RunPaneOwnedRestore(const std::string& path) {
    {
        LocalCacheManager seed(path);
        std::string payload;
        REQUIRE(smatchet::paneowned::EncodePaneOwnedIds({"T-1", "T-2"}, payload));
        REQUIRE(seed.UpsertLookup(kKey, smatchet::paneowned::kPaneOwnedIdsKind, "pane-trace", payload));
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(path));
    app.RestorePaneOwnedIdsForTest();
}

} // namespace

TEST_CASE("cache trace: the startup open logs its plan, outcome and publish at Trace") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("trace_startup_open.sqlite");
    const ScopedLogLevel level(LogLevel::Trace);
    RunStartupOpen(db.Path);

    const std::vector<LogEntry> launch = EntriesContaining("cache.open: launching the startup open");
    const std::vector<LogEntry> opened = EntriesContaining("cache.open: startup open opened in");
    const std::vector<LogEntry> published = EntriesContaining("cache.open: published (state=Ready");
    CHECK(launch.size() == 1u);
    CHECK(opened.size() == 1u);
    CHECK(published.size() == 1u);
    CHECK(AllAtTrace(launch));
    CHECK(AllAtTrace(opened));
    CHECK(AllAtTrace(published));
}

TEST_CASE("cache trace: a file that will not open logs the session-only outcome at Trace") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const ScopedLogLevel level(LogLevel::Trace);
    RunStartupOpen(ConfigManager::GetUserDataDirectory() + "no_such_dir_for_trace/cache.sqlite");

    const std::vector<LogEntry> outcome = EntriesContaining("cache.open: startup open session-only in");
    CHECK(outcome.size() == 1u);
    CHECK(AllAtTrace(outcome));
    CHECK(EntriesContaining("cache.open: published (state=SessionOnly").size() == 1u);
}

TEST_CASE("cache trace: the RP-4 pane-owned restore logs each saved set at Trace") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("trace_pane_owned.sqlite");
    const ScopedLogLevel level(LogLevel::Trace);
    RunPaneOwnedRestore(db.Path);

    const std::vector<LogEntry> read = EntriesContaining("cache.paneowned: restore read 1 saved row(s)");
    // The backend key in the line goes through RedactLogLine like any other text, so only the pane id and the count
    // are matched here.
    const std::vector<LogEntry> pane = EntriesContaining("cache.paneowned: restore pane 'pane-trace' key '");
    REQUIRE(pane.size() == 1u);
    CHECK(pane[0].message.find("': 2 id(s), seeded") != std::string::npos);
    CHECK(read.size() == 1u);
    CHECK(AllAtTrace(read));
    CHECK(AllAtTrace(pane));
}

TEST_CASE("cache trace: the cache path plan logs its inputs and outcome at Trace") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const ScopedLogLevel level(LogLevel::Trace);
    {
        AppController app;
        app.SetLegacyCacheImportEnabled(false);
        app.PlanLocalCacheLocationForTest(ConfigManager::GetUserDataDirectory() + "trace_plan.sqlite");
    }
    // Paths go through RedactLogLine, so only the fixed parts of the line are matched.
    const std::vector<LogEntry> plan = EntriesContaining("cache.open: path plan: configured='");
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].message.find("(absolute)") != std::string::npos);
    CHECK(plan[0].message.find("legacy_import=off") != std::string::npos);
    CHECK(AllAtTrace(plan));

    Logger::Instance().Clear();
    {
        AppController app;
        app.PlanLocalCacheLocationForTest(":memory:");
        CHECK(app.GetLocalCacheDbPath() == ":memory:");
    }
    const std::vector<LogEntry> given = EntriesContaining("is used as given (memory or URI), no import candidates");
    CHECK(given.size() == 1u);
    CHECK(AllAtTrace(given));
}

TEST_CASE("cache trace: at Info level the cache path plan writes no Trace line") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const ScopedLogLevel level(LogLevel::Info);
    {
        AppController app;
        app.SetLegacyCacheImportEnabled(false);
        app.PlanLocalCacheLocationForTest(ConfigManager::GetUserDataDirectory() + "trace_plan_info.sqlite");
        app.PlanLocalCacheLocationForTest(":memory:");
    }
    CHECK(EntriesContaining("cache.open: path plan:").empty());
}

TEST_CASE("cache trace: at Info level the same paths write no Trace line") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb openDb("trace_info_open.sqlite");
    TempDb ownedDb("trace_info_pane_owned.sqlite");
    const ScopedLogLevel level(LogLevel::Info);
    RunStartupOpen(openDb.Path);
    RunPaneOwnedRestore(ownedDb.Path);

    CHECK(EntriesContaining("cache.open:").empty());
    CHECK(EntriesContaining("cache.paneowned:").empty());
    CHECK(EntriesContaining("cache.db:").empty());
    for (const LogEntry& e : Logger::Instance().GetEntriesSnapshot()) {
        CHECK(e.level != LogLevel::Trace);
    }
}
