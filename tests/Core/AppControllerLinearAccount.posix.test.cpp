// A Linear pane's first sync with a key nobody identified yet, through the real AppController: its panes ask once
// between them, the answer reaches the settings, and a pane keeps the cached rows it shows while Linear cannot be
// asked. Linked into SmatchetCommandsTests: only that binary has the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "ISyncCache.h"
#include "ITrackerBackendFactory.h"
#include "LinearAccount.h"
#include "LocalCacheManager.h"

#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// What every client of one test shares: how often Linear was asked, and the answer, held until it is let go.
struct Question {
    std::atomic<int> Asked{0};
    std::promise<TrackerReachabilityProbeResult> Reply;
    std::shared_future<TrackerReachabilityProbeResult> Answer{Reply.get_future().share()};
};

class AskedLinear : public smatchet_tests::FakeTrackerClient {
  public:
    explicit AskedLinear(std::shared_ptr<Question> question)
        : FakeTrackerClient("Linear"), question_(std::move(question)) {}

    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& /*cfg*/) override {
        ++question_->Asked;
        if (question_->Answer.wait_for(std::chrono::seconds(20)) != std::future_status::ready) {
            return TrackerReachabilityProbeResult(); // a failed test must not hang on it
        }
        return question_->Answer.get();
    }

  private:
    std::shared_ptr<Question> question_;
};

class AskedLinearFactory : public ITrackerBackendFactory {
  public:
    explicit AskedLinearFactory(std::shared_ptr<Question> question) : question_(std::move(question)) {}
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        std::unique_ptr<AskedLinear> client = std::make_unique<AskedLinear>(question_);
        TrackerFieldCatalogResult catalog;
        catalog.Fields.resize(1);
        catalog.Fields[0].Id = "summary";
        client->SetFieldCatalogResult(catalog);
        return client;
    }

  private:
    std::shared_ptr<Question> question_;
};

TrackerConfig SavedLinearSettings() {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key";
    ConfigManager::Save(cfg);
    return ConfigManager::Load();
}

/// Runs frames until `done`, for at most 20 s.
bool FramesUntil(AppController& app, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= end) {
            return false;
        }
        app.mainThreadDispatcher.Drain();
        app.TickAllContexts();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

std::size_t RowCount(GridLiveContext& ctx) {
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    return ctx.ActiveTickets.size();
}

/// Starts `app` on an in-memory cache that holds one row of the configured Linear team.
void StartWithOneCachedRow(AppController& app, const TrackerConfig& cfg, const std::shared_ptr<Question>& question) {
    app.SetBackendFactory(std::make_unique<AskedLinearFactory>(question));
    app.SetLegacyCacheImportEnabled(false);
    app.Initialize(":memory:", "Linear");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CachedTicket row;
    row.id = "ENG-1";
    row.fieldValues["summary"] = "cached";
    GridContextDepsAdapter deps(app);
    deps.CacheShared()->SaveTicket(smatchet::cache_keys::TrackerCacheBackendKey(cfg), row);
}

} // namespace

TEST_CASE("Linear account: a new pane keeps its cached rows when Linear cannot be asked whose key it is") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    GridLiveContext* const pane = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(pane != nullptr);
    app.EnsurePaneLiveSyncStarted("second", cfg, "");

    // The saved row is on screen while the question is still open.
    CHECK(FramesUntil(app, [&]() { return question->Asked.load() > 0 && RowCount(*pane) == 1u; }));
    CHECK(std::atomic_load(&pane->Backend) == nullptr);

    TrackerReachabilityProbeResult offline;
    offline.Kind = TrackerReachabilityProbeKind::TransportDown;
    question->Reply.set_value(offline);
    // The pane gets its client after the question; that must not take the row away.
    REQUIRE(FramesUntil(app, [&]() { return std::atomic_load(&pane->Backend) != nullptr; }));
    CHECK(RowCount(*pane) == 1u);
    CHECK(ConfigManager::Load().LinearAccounts.empty());
}

TEST_CASE("Linear account: two panes ask once between them, and the answer is in the settings") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    GridLiveContext* const first = app.EnsurePaneContextLive("first", "Linear");
    GridLiveContext* const second = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    app.EnsurePaneLiveSyncStarted("first", cfg, "");
    app.EnsurePaneLiveSyncStarted("second", cfg, "");
    CHECK(FramesUntil(app, [&]() { return question->Asked.load() > 0; }));

    TrackerReachabilityProbeResult named;
    named.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
    named.Account.WorkspaceId = "org-1";
    named.Account.UserId = "user-1";
    question->Reply.set_value(named);
    REQUIRE(FramesUntil(app, [&]() {
        return std::atomic_load(&first->Backend) != nullptr && std::atomic_load(&second->Backend) != nullptr;
    }));

    CHECK(question->Asked.load() == 1);
    const TrackerConfig saved = ConfigManager::Load();
    REQUIRE(saved.LinearAccounts.size() == 1u);
    CHECK(saved.LinearAccounts.front().KeyHash == smatchet::linear_account::KeyHashOf("key"));
    CHECK(saved.LinearAccounts.front().IsIdentified());
}

TEST_CASE("Linear account: rows of the first team go when the pane's first client is for another site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    GridLiveContext* const pane = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(pane != nullptr);
    app.EnsurePaneLiveSyncStarted("second", cfg, "");
    REQUIRE(FramesUntil(app, [&]() { return question->Asked.load() > 0 && RowCount(*pane) == 1u; }));

    TrackerConfig other = cfg;
    other.LinearTeamKey = "OPS";
    app.SyncPaneWithBackend("second", &other, nullptr);
    TrackerReachabilityProbeResult offline;
    offline.Kind = TrackerReachabilityProbeKind::TransportDown;
    question->Reply.set_value(offline);
    REQUIRE(FramesUntil(app, [&]() { return std::atomic_load(&pane->Backend) != nullptr; }));
    CHECK(RowCount(*pane) == 0u);
    CHECK(pane->CacheBackendKeyCopy() == smatchet::cache_keys::TrackerCacheBackendKey(other));
}

TEST_CASE("Linear workspace (#3421): panes sync again once the workspace of the API key is known or changed") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const auto known = [](const std::string& apiKey, const std::string& workspace) {
        return smatchet_tests::KnownLinearAccount(apiKey, workspace, "user-1");
    };
    TrackerConfig cfg = SavedLinearSettings();
    AppController app;
    const auto shown = [&app](const std::string& paneId, const std::string& key) {
        GridLiveContext* const ctx = app.EnsurePaneContextLive(paneId, "Linear");
        REQUIRE(ctx != nullptr);
        ctx->SetCacheBackendKey(key);
        ctx->lastKickSiteKey = key;
        ctx->initialSyncKicked = true;
        std::lock_guard<std::mutex> lock(ctx->activeTicketsMutex_);
        ctx->ActiveTickets.resize(1);
        return ctx;
    };
    GridLiveContext* const older = shown("older", smatchet::cache_keys::UnprovenLinearCacheKey(cfg));
    cfg.LinearAccounts = {known("key", "org-1"), known("second key", "org-1"), known("elsewhere", "org-9")};
    GridLiveContext* const current = shown("current", smatchet::cache_keys::TrackerCacheBackendKey(cfg));

    CHECK(app.ResyncPanesOffActiveSite(cfg, /*skipFocused=*/true) == 1u);
    CHECK_FALSE(older->initialSyncKicked);
    CHECK(RowCount(*older) == 1u); // the sync decides which rows stay
    CHECK(current->initialSyncKicked);

    cfg.LinearApiKey = "second key"; // the same workspace
    older->initialSyncKicked = true;
    older->SetCacheBackendKey(current->CacheBackendKeyCopy());
    older->lastKickSiteKey = current->CacheBackendKeyCopy();
    CHECK(app.ResyncPanesOffActiveSite(cfg, /*skipFocused=*/true) == 0u);

    cfg.LinearApiKey = "elsewhere";
    CHECK(app.ResyncPanesOffActiveSite(cfg, /*skipFocused=*/true) == 2u);
}

TEST_CASE("Linear workspace (#3421): a pane whose workspace became known syncs again and keeps its catalog") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = SavedLinearSettings();
    AppController app;
    const std::string keys[] = {
        smatchet::cache_keys::UnprovenLinearCacheKey(cfg),
        smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, smatchet::linear_account::KeyHashOf("key"))};
    cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")};
    for (const std::string& key : keys) {
        CAPTURE(key);
        GridLiveContext* const pane = app.EnsurePaneContextLive("pane " + key, "Linear");
        REQUIRE(pane != nullptr);
        pane->SetCacheBackendKey(key);
        pane->lastKickSiteKey = key;
        pane->initialSyncKicked = true;
        pane->fieldCatalog.fieldCatalogEverLoaded_ = true;
        app.ResyncPanesOffActiveSite(cfg, /*skipFocused=*/true);
        CHECK_FALSE(pane->initialSyncKicked); // its client refuses the settings until it syncs
        CHECK(pane->fieldCatalog.fieldCatalogEverLoaded_);
    }
}

TEST_CASE("Linear workspace (#3421): the queue view shows writes under the workspace they moved to") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = SavedLinearSettings();
    const std::string from =
        smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, smatchet::linear_account::KeyHashOf("key"));
    AppController app;
    StartWithOneCachedRow(app, cfg, std::make_shared<Question>());
    GridContextDepsAdapter deps(app);
    REQUIRE(deps.CacheShared()->EnqueuePendingFieldEdit(from, "ENG-1", "title", "{}") > 0);
    cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")};
    deps.AdoptProvenQueuedWrites(cfg);
    const std::vector<PendingFieldEditRecord> shown = app.GetOfflineQueueSnapshot()->PendingEdits;
    REQUIRE(shown.size() == 1u);
    CHECK(shown[0].BackendKey == smatchet::cache_keys::TrackerCacheBackendKey(cfg));
}

TEST_CASE("Linear workspace (#3421): an edit held before its pane moved to the workspace is tried again at once") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig before = SavedLinearSettings();
    const std::string from =
        smatchet::cache_keys::UnidentifiedLinearCacheKey(before, smatchet::linear_account::KeyHashOf("key"));
    AppController app;
    StartWithOneCachedRow(app, before, std::make_shared<Question>());
    GridContextDepsAdapter deps(app);
    deps.SetCacheBackendKey(from);
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    const TrackerConfig cfg = ConfigManager::Load();
    PendingFieldEditRecord edit;
    edit.BackendKey = from;
    edit.IssueKey = "ENG-1";
    edit.FieldId = "title";
    edit.FieldsPayloadJson = R"({"title":"x"})";
    edit.QueuedAccount = smatchet::linear_account::KeyHashOf("key");
    REQUIRE(deps.CacheShared()->AddPendingFieldEdit(edit) > 0);
    std::string held;
    const auto passChanged = [&]() {
        app.TickOfflineFieldEdits();
        const std::vector<PendingFieldEditRecord> rows = deps.CacheShared()->LoadPendingFieldEdits();
        return rows.empty() || rows[0].LastError != held;
    };
    app.RetryOfflineQueuesNow();
    REQUIRE(FramesUntil(app, passChanged));
    const std::vector<PendingFieldEditRecord> waiting = deps.CacheShared()->LoadPendingFieldEdits();
    REQUIRE(waiting.size() == 1u);
    CHECK(waiting[0].Attempts == 0);
    held = waiting[0].LastError;

    deps.SetCacheBackendKey(smatchet::cache_keys::TrackerCacheBackendKey(cfg)); // the pane's sync starts
    deps.AdoptProvenQueuedWrites(cfg);
    CHECK(FramesUntil(app, passChanged)); // not after the minutes a held row waits
}

TEST_CASE("Linear workspace (#3421): a pane opened with a new API key gets its catalog once the key is known") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig live = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    AppController app;
    StartWithOneCachedRow(app, live, question);
    GridLiveContext* const pane = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(pane != nullptr);
    TrackerReachabilityProbeResult named;
    named.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
    named.Account.WorkspaceId = "org-1";
    named.Account.UserId = "user-1";
    question->Reply.set_value(named);
    CHECK(FramesUntil(app, [&]() {
        app.mainThreadDispatcher.Drain();
        // As SmatchetUI does after the drain, in the usual order: the answer and the pane's client in one frame. An
        // earlier look at the list would start the pane's sync again and hide a request that stays parked.
        if (std::atomic_load(&pane->Backend) != nullptr && ConfigManager::AdoptLinearAccounts(live)) {
            app.ResyncPanesOffActiveSite(live, /*skipFocused=*/false);
        }
        app.EnsurePaneLiveSyncStarted("second", live, "");
        return app.GetPaneCatalogFetchStatus("second").OwnCatalogPopulated;
    }));
}

TEST_CASE("Linear workspace (#3421): rows of an older version stay in view until the first sync of a known workspace") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = SavedLinearSettings();
    smatchet::linear_account::LinearAccount known = smatchet_tests::KnownLinearAccount("key", "org-1", "user-1");
    known.WorkspaceUrlName = "acme";
    REQUIRE(ConfigManager::RememberLinearAccount(known));
    cfg = ConfigManager::Load();
    AppController app;
    StartWithOneCachedRow(app, cfg, std::make_shared<Question>());
    GridContextDepsAdapter deps(app);
    for (const char* workspace : {"acme", "nine"}) {
        CachedTicket row;
        row.id = std::string("OLD-") + workspace;
        row.fieldValues["url"] = std::string("https://linear.app/") + workspace + "/issue/" + row.id;
        deps.CacheShared()->SaveTicket(smatchet::cache_keys::UnprovenLinearCacheKey(cfg), row);
    }
    app.RefreshLocalData();
    CHECK(FramesUntil(app, [&]() { // its own row and OLD-acme
        const std::shared_ptr<const std::vector<CachedTicket>> shown = app.GetActiveTicketsSnapshot();
        return shown && shown->size() == 2u;
    }));
}

TEST_CASE("Linear account: a sync with an API key used before makes its account the one used last") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig live = SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second", "org-9", "user-9")));
    live = ConfigManager::Load();
    AppController app;
    StartWithOneCachedRow(app, live, std::make_shared<Question>());
    REQUIRE(app.EnsurePaneContextLive("second", "Linear") != nullptr);
    REQUIRE(app.EnsurePaneContextLive("third", "Linear") != nullptr);
    CHECK(FramesUntil(app, [&]() {
        app.EnsurePaneLiveSyncStarted("second", live, "");
        app.EnsurePaneLiveSyncStarted("third", live, "");
        return ConfigManager::Load().LinearAccounts.back().KeyHash == smatchet::linear_account::KeyHashOf("key");
    }));
    // The live settings take the order over once, and that starts no sync of its own.
    CHECK(ConfigManager::AdoptLinearAccounts(live));
    app.ResyncPanesOffActiveSite(live, /*skipFocused=*/false);
    CHECK(app.IsPaneSyncLive("second"));
    CHECK(app.IsPaneSyncLive("third"));
    CHECK_FALSE(ConfigManager::AdoptLinearAccounts(live));
}

TEST_CASE("Linear workspace (#3421): rows of a cache file that names no site are not taken for the known workspace") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    const TrackerConfig cfg = ConfigManager::Load();
    const std::string dir = ConfigManager::GetUserDataDirectory() + "unstamped_dir/";
    const std::string path = dir + "cache.sqlite";
    const auto writeOlderFile = [&]() {
        ghc::filesystem::create_directories(dir);
        LocalCacheManager older(path);
        REQUIRE(older.EnqueuePendingFieldEdit("", "ENG-1", "title", "{}") > 0);
    };
    AppController app;
    app.SetBackendFactory(std::make_unique<AskedLinearFactory>(std::make_shared<Question>()));
    app.SetLegacyCacheImportEnabled(false);
    SUBCASE("at the start") {
        writeOlderFile();
        app.Initialize(path, "Linear");
        REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    }
    SUBCASE("at a retry") {
        app.Initialize(path, "Linear"); // the folder is missing: a cache for this session only
        REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
        REQUIRE(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly);
        writeOlderFile();
        REQUIRE(app.StartReopenLocalCache().has_value());
        REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    }
    const std::vector<PendingFieldEditRecord> rows = GridContextDepsAdapter(app).CacheShared()->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].BackendKey == smatchet::cache_keys::UnprovenLinearCacheKey(cfg));
}
