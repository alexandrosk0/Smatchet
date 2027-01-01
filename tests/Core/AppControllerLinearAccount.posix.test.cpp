// A Linear pane's first sync with a key nobody identified yet, through the real AppController: its panes ask once
// between them, the answer reaches the settings, and a pane keeps the cached rows it shows while Linear cannot be
// asked. Linked into SmatchetCommandsTests: only that binary has the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "TrackerFieldSchema.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "ISyncCache.h"
#include "ITrackerBackendFactory.h"
#include "LeftViewHistoryService.h"
#include "LinearAccount.h"
#include "LocalCacheManager.h"
#include "SmatchetToast.h"
#include "Sync/SyncTypes.h"
#include "Sync/TicketSyncService.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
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
    std::atomic<bool> IssuesFail{false};     ///< a sync gets no issues, as offline; otherwise Linear has none
    std::atomic<bool> StreamsOnePage{false}; ///< a sync brings ENG-1, "fresh", and ends once EndSync is set
    std::atomic<bool> EndSync{false};
    std::atomic<bool> ListsSecondIssue{false}; ///< that page also has ENG-2
    std::atomic<int> Probes{0};                ///< how often the change monitor asked what changed
    std::atomic<bool> AnswerProbe{false};      ///< it is told then that ENG-1 has another summary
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

    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* cfg, const ViewsStore* views) override {
        if (!question_->StreamsOnePage.load()) {
            return FakeTrackerClient::FetchIssuesStreamed(onBatch, shouldCancel, cfg, views);
        }
        std::vector<CachedTicket> page(1);
        page[0].id = "ENG-1";
        page[0].fieldValues["summary"] = "fresh";
        if (question_->ListsSecondIssue.load()) {
            page.resize(2);
            page[1].id = "ENG-2";
        }
        onBatch(std::move(page));
        while (!question_->EndSync.load() && !shouldCancel()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        TrackerIssueFetchSummary summary;
        summary.FetchedCount = 1;
        summary.FullSyncCompleted = question_->EndSync.load();
        return summary;
    }

    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesChangedSince(const TrackerConfig& /*cfg*/, const ViewsStore& /*views*/, std::chrono::seconds /*window*/,
                            const std::vector<std::string>& /*salientFields*/) override {
        ++question_->Probes;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!question_->AnswerProbe.load() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::vector<CachedTicket> changed(1);
        changed[0].id = "ENG-1";
        changed[0].fieldValues["summary"] = "renamed";
        return Result<std::vector<CachedTicket>, TrackerError>::Ok(std::move(changed));
    }
    Result<std::vector<std::string>, TrackerError> FetchIssueKeysForView(const TrackerConfig& /*cfg*/,
                                                                         const ViewsStore& /*views*/) override {
        return Result<std::vector<std::string>, TrackerError>::Ok({"ENG-1", "ENG-2"});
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
        if (question_->IssuesFail.load()) {
            client->SetFetchIssuesResult({}, /*fullSyncCompleted=*/false, "not reachable");
        }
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
    cfg.LinearAccounts = {smatchet_tests::ReadOlderRows(known("key", "org-1")), known("second key", "org-1"),
                          known("elsewhere", "org-9")};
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
    cfg.LinearAccounts = {smatchet_tests::ReadOlderRows(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1"))};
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

TEST_CASE("Linear workspace (#3303): a new client keeps the catalog of the same site and drops that of another one") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig before = SavedLinearSettings();
    AppController app;
    GridLiveContext* const pane = app.EnsurePaneContextLive("linear", "Linear");
    REQUIRE(pane != nullptr);
    pane->SetCacheBackendKey(
        smatchet::cache_keys::UnidentifiedLinearCacheKey(before, smatchet::linear_account::KeyHashOf("key")));
    pane->fieldCatalog.fieldCatalogEverLoaded_ = true;
    GridContextDepsAdapter deps(app, *pane);

    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    const std::string known = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    REQUIRE(known != pane->CacheBackendKeyCopy());
    deps.SetBackend(std::make_unique<smatchet_tests::FakeTrackerClient>("Linear"), known);
    CHECK(pane->fieldCatalog.fieldCatalogEverLoaded_);

    deps.SetBackend(std::make_unique<smatchet_tests::FakeTrackerClient>("Linear"), "Linear@api.linear.app/ops");
    CHECK_FALSE(pane->fieldCatalog.fieldCatalogEverLoaded_);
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
    smatchet::linear_account::LinearAccount known =
        smatchet_tests::ReadOlderRows(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1"));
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

TEST_CASE("Linear account: each user of a workspace sees their own saved rows, offline too, and nothing is deleted") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("renewed", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second", "org-1", "user-2")));
    TrackerConfig live = ConfigManager::Load();
    const std::string firstKey = smatchet::cache_keys::TrackerCacheBackendKey(live);
    const auto question = std::make_shared<Question>(); // an unknown key's question ends without an answer
    TrackerReachabilityProbeResult offline;
    offline.Kind = TrackerReachabilityProbeKind::TransportDown;
    question->Reply.set_value(offline);
    AppController app;
    StartWithOneCachedRow(app, live, question);
    GridLiveContext* const pane = app.EnsurePaneContextLive("second", "Linear");
    REQUIRE(pane != nullptr);

    // What the frame loop does after the API key in the settings changed.
    const auto useKey = [&](const std::string& apiKey) {
        live.LinearApiKey = apiKey;
        ConfigManager::Save(live);
        app.ResyncPanesOffActiveSite(live, /*skipFocused=*/false);
        const std::string siteKey = smatchet::cache_keys::TrackerCacheBackendKey(live);
        return FramesUntil(app, [&]() {
            app.EnsurePaneLiveSyncStarted("second", live, "");
            return pane->CacheBackendKeyCopy() == siteKey && std::atomic_load(&pane->Backend) != nullptr;
        });
    };
    REQUIRE(useKey("key"));
    CHECK(FramesUntil(app, [&]() { return RowCount(*pane) == 1u; }));
    for (const char* other : {"second", "nobody knows"}) {
        CAPTURE(other);
        REQUIRE(useKey(other));
        for (int frame = 0; frame < 20; ++frame) { // nor does a later read of the cache bring them back
            app.mainThreadDispatcher.Drain();
            app.TickAllContexts();
            CHECK(RowCount(*pane) == 0u);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(GridContextDepsAdapter(app).CacheShared()->GetAllTickets(firstKey).size() == 1u);
    }
    for (const char* own : {"renewed", "key"}) {
        CAPTURE(own);
        REQUIRE(useKey(own));
        CHECK(pane->CacheBackendKeyCopy() == firstKey);
        CHECK(FramesUntil(app, [&]() { return RowCount(*pane) == 1u; }));
    }
}

TEST_CASE("Linear account: saving a known user's key brings their saved rows to the focused pane, offline too") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second", "org-1", "user-2")));
    const TrackerConfig first = ConfigManager::Load();
    TrackerConfig live = first;
    live.LinearApiKey = "second";
    ConfigManager::Save(live);
    const auto question = std::make_shared<Question>();
    question->IssuesFail = true;
    AppController app;
    StartWithOneCachedRow(app, first, question);
    GridContextDepsAdapter deps(app);
    REQUIRE(deps.CacheBackendKey() == smatchet::cache_keys::TrackerCacheBackendKey(live));
    CHECK(app.GetActiveTicketsSnapshot()->empty());

    // What the preferences do when they are saved.
    ConfigManager::Save(first);
    app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(first));
    app.SyncWithBackend(&first, nullptr);
    app.ResyncPanesOffActiveSite(first, /*skipFocused=*/true);
    CHECK(FramesUntil(app, [&]() { return app.GetActiveTicketsSnapshot()->size() == 1u; }));
}

TEST_CASE("Linear account: the issues that left a view are listed for the configured user from the start") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    const TrackerConfig cfg = ConfigManager::Load();
    AppController app;
    StartWithOneCachedRow(app, cfg, std::make_shared<Question>());
    REQUIRE(app.LeftViewHistory() != nullptr);
    smatchet::LeftViewCapture capture;
    capture.backendKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    capture.paneId = "main";
    capture.viewId = "view";
    capture.cfg = cfg;
    app.LeftViewHistory()->RecordListing(capture, {"ENG-1", "ENG-2"}, {}, {});
    CHECK(FramesUntil(app, [&]() { // the first listing is stored on a worker
        app.LeftViewHistory()->RecordListing(capture, {"ENG-1"}, {}, {});
        return app.LeftViewHistory()->Rows().size() == 1u;
    }));
}

TEST_CASE("Linear account: once the settings name another user, no reader gets the first user's rows from a pane") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    TrackerConfig cfg = ConfigManager::Load();
    const auto question = std::make_shared<Question>();
    question->IssuesFail = true;
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    app.RefreshLocalData();
    REQUIRE(app.EnsurePaneContextLive("second", "Linear") != nullptr);
    app.EnsurePaneLiveSyncStarted("second", cfg, "");
    const auto rowsRead = [&app]() {
        const std::shared_ptr<const std::vector<CachedTicket>> second = app.GetPaneTicketsSnapshot("second");
        return app.GetActiveTicketsSnapshot()->size() + app.GetActiveTickets().size() + (second ? second->size() : 0u);
    };
    REQUIRE(FramesUntil(app, [&]() { return rowsRead() == 3u; }));
    cfg.LinearApiKey = "nobody knows"; // no sync has started for it yet
    app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(cfg));
    CHECK(rowsRead() == 0u);
    cfg.LinearApiKey = "key";
    app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(cfg));
    CHECK(rowsRead() == 3u);
}

TEST_CASE("Linear account: a slow read of the saved rows does not undo what the first sync brought") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second", "org-1", "user-2")));
    const TrackerConfig first = ConfigManager::Load();
    TrackerConfig live = first;
    live.LinearApiKey = "second";
    ConfigManager::Save(live);
    bool syncEndsFirst = false;
    bool emptied = false;
    SUBCASE("while that sync runs") {}
    SUBCASE("after it ended") { syncEndsFirst = true; }
    SUBCASE("after the pane was recorded as empty") { emptied = true; }

    const auto question = std::make_shared<Question>();
    question->StreamsOnePage = true;
    std::atomic<int> reads{0};
    std::atomic<bool> letLand{false};
    AppController app;
    app.SetPaneRereadHookForTest([&reads, &letLand](const std::string& /*paneId*/) {
        ++reads;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!letLand.load() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    StartWithOneCachedRow(app, first, question);
    GridContextDepsAdapter deps(app);
    CachedTicket closed; // Linear no longer lists it
    closed.id = "ENG-2";
    deps.CacheShared()->SaveTicket(smatchet::cache_keys::TrackerCacheBackendKey(first), closed);

    ConfigManager::Save(first);
    app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(first));
    app.SyncWithBackend(&first, nullptr);
    // The read holds both saved rows by now; the sync's page may land.
    const auto summaryOf = [&app](const std::string& id) {
        const std::shared_ptr<const std::vector<CachedTicket>> rows = app.GetActiveTicketsSnapshot();
        for (const CachedTicket& row : *rows) {
            if (row.id == id) {
                return row.GetFieldValue("summary");
            }
        }
        return std::string("not listed");
    };
    REQUIRE(FramesUntil(app, [&]() { return reads.load() == 1 && summaryOf("ENG-1") == "fresh"; }));
    if (syncEndsFirst) {
        question->EndSync = true;
        REQUIRE(FramesUntil(app, [&]() { return !app.IsSyncPendingOrActive(); }));
        letLand = true;
        CHECK(FramesUntil(app, [&]() { return reads.load() == 2; })); // the first was too old
    } else if (emptied) {
        deps.PublishOwnedTicketIds({}); // what a sync does whose empty answer is accepted
        letLand = true;
        CHECK(FramesUntil(app, [&]() { return reads.load() == 2; }));
        question->EndSync = true;
        REQUIRE(FramesUntil(app, [&]() { return !app.IsSyncPendingOrActive(); }));
    } else {
        letLand = true;
        CHECK(FramesUntil(app, [&]() { return summaryOf("ENG-2") != "not listed"; })); // saved rows show meanwhile
        CHECK(summaryOf("ENG-1") == "fresh");
        question->EndSync = true;
        REQUIRE(FramesUntil(app, [&]() { return !app.IsSyncPendingOrActive(); }));
    }
    for (int frame = 0; frame < 20; ++frame) {
        app.mainThreadDispatcher.Drain();
        app.TickAllContexts();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(summaryOf("ENG-1") == "fresh");
    CHECK(summaryOf("ENG-2") == "not listed");
}

TEST_CASE("Linear account: news of an issue that arrives after a change of user raises no notification") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second", "org-1", "user-2")));
    const TrackerConfig first = ConfigManager::Load();
    TrackerConfig second = first;
    second.LinearApiKey = "second";
    const auto question = std::make_shared<Question>();
    question->StreamsOnePage = true;
    question->EndSync = true;
    question->ListsSecondIssue = true;
    TrackerReachabilityProbeResult online;
    online.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
    question->Reply.set_value(online);
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.DismissAllLive();
    toasts.ClearHistory();
    const auto told = [&toasts](const std::string& issue) {
        return std::any_of(toasts.History().begin(), toasts.History().end(), [&issue](const ToastHistoryEntry& entry) {
            return entry.Message.find(issue) != std::string::npos;
        });
    };

    AppController app;
    StartWithOneCachedRow(app, first, question);
    app.SyncWithBackendMode(&first, nullptr, smatchet::sync::SyncMode::Full);
    REQUIRE(FramesUntil(app, [&]() { return !app.IsSyncPendingOrActive() && app.GetActiveTickets().size() == 2u; }));
    REQUIRE(app.LeftViewHistory()->Flush(std::chrono::seconds(20)));

    bool userChanged = false;
    // In this order: a pane's news equal to its last is dropped, so news for the same user first would hide a leak.
    SUBCASE("another user is not told") { userChanged = true; }
    SUBCASE("the same user is") {}
    const auto changeUser = [&]() {
        app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(userChanged ? second : first));
    };

    // The change monitor asks; the user changes; Linear answers.
    GridLiveContext* const pane = app.EnsurePaneContextLive("main", "Linear");
    REQUIRE(pane != nullptr);
    {
        std::vector<TrackerField> fields(1);
        fields[0].Id = "summary";
        fields[0].Name = "Summary";
        std::lock_guard<std::mutex> lock(pane->fieldCatalog.availableFieldsMutex_);
        pane->fieldCatalog.AvailableFields = std::make_shared<const std::vector<TrackerField>>(std::move(fields));
    }
    TrackerConfig monitored = first;
    monitored.TicketChangeMonitorEnabled = true;
    REQUIRE(FramesUntil(app, [&]() {
        app.TickTrackerConnectivityMonitor(monitored);
        pane->nextChangePollAt = std::chrono::steady_clock::time_point();
        if (question->Probes.load() == 0) {
            app.TickChangeMonitors(monitored);
        }
        return question->Probes.load() > 0; // a busy machine may start two
    }));
    changeUser();
    question->AnswerProbe = true;
    REQUIRE(FramesUntil(app, [&]() { // the row itself is updated: it stays the first user's
        std::lock_guard<std::mutex> lock(pane->activeTicketsMutex_);
        return std::any_of(pane->ActiveTickets.begin(), pane->ActiveTickets.end(),
                           [](const CachedTicket& row) { return row.GetFieldValue("summary") == "renamed"; });
    }));
    CHECK(told("ENG-1") == !userChanged);

    // A reload that no longer lists ENG-2 ends after the change.
    app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(first));
    question->ListsSecondIssue = false;
    question->EndSync = false;
    app.SyncWithBackendMode(&first, nullptr, smatchet::sync::SyncMode::Full);
    changeUser();
    question->EndSync = true;
    REQUIRE(FramesUntil(app, [&]() { return !app.IsSyncPendingOrActive(); }));
    REQUIRE(app.LeftViewHistory()->Flush(std::chrono::seconds(20)));
    app.mainThreadDispatcher.Drain();
    CHECK(told("ENG-2") == !userChanged);
    app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(first));
    CHECK(FramesUntil(app, [&]() { return app.LeftViewHistory()->Rows().size() == 1u; })); // recorded all the same
    toasts.DismissAllLive();
    toasts.ClearHistory();
}

TEST_CASE("Linear account: rows a pane keeps when its user becomes known survive the read of the saved rows") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig before = SavedLinearSettings();
    const auto question = std::make_shared<Question>();
    TrackerReachabilityProbeResult offline;
    offline.Kind = TrackerReachabilityProbeKind::TransportDown;
    question->Reply.set_value(offline);
    question->IssuesFail = true;
    std::atomic<int> reads{0};
    AppController app;
    app.SetPaneRereadHookForTest([&reads](const std::string&) { ++reads; });
    StartWithOneCachedRow(app, before, question);
    GridContextDepsAdapter deps(app);
    CachedTicket row;
    row.id = "ENG-1";
    row.fieldValues["url"] = "https://linear.app/acme/issue/ENG-1";
    deps.CacheShared()->SaveTicket(smatchet::cache_keys::TrackerCacheBackendKey(before), row);
    bool kicked = false;
    SUBCASE("the focused pane") {}
    SUBCASE("a pane synced by a kick") { kicked = true; }
    const std::string id = kicked ? "second" : "main";
    GridLiveContext* const pane = app.EnsurePaneContextLive(id, "Linear");
    REQUIRE(pane != nullptr);
    if (kicked) {
        app.EnsurePaneLiveSyncStarted(id, before, "");
    } else {
        app.RefreshLocalData();
        app.SyncWithBackend(&before, nullptr);
    }
    REQUIRE(FramesUntil(app, [&]() {
        return std::atomic_load(&pane->Backend) != nullptr && RowCount(*pane) == 1u && question->Asked.load() > 0;
    }));
    REQUIRE(FramesUntil(app, [&]() {
        return !app.IsSyncPendingOrActive() && !(pane->ticketSync_ && pane->ticketSync_->HasPendingWork());
    }));
    const std::string oldKey = pane->CacheBackendKeyCopy();

    smatchet::linear_account::LinearAccount known = smatchet_tests::KnownLinearAccount("key", "org-1", "user-1");
    known.WorkspaceUrlName = "acme";
    REQUIRE(ConfigManager::RememberLinearAccount(known));
    const TrackerConfig after = ConfigManager::Load();
    const std::string newKey = smatchet::cache_keys::TrackerCacheBackendKey(after);
    REQUIRE(newKey != oldKey);
    CachedTicket saved;
    saved.id = "ENG-2";
    deps.CacheShared()->SaveTicket(newKey, saved);
    const int readsBefore = reads.load();
    if (kicked) {
        (void)app.ResyncPanesOffActiveSite(after, true);
        app.EnsurePaneLiveSyncStarted(id, after, "");
    } else {
        app.SyncWithBackend(&after, nullptr);
    }
    REQUIRE(FramesUntil(app, [&]() { return pane->CacheBackendKeyCopy() == newKey; }));
    CHECK(FramesUntil(app, [&]() { return reads.load() > readsBefore && RowCount(*pane) == 2u; }));
    CHECK(RowCount(*pane) == 2u);
}

TEST_CASE("Linear account: a bulk edit does not give a script the rows of a user the settings no longer name") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SavedLinearSettings();
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second", "org-1", "user-2")));
    TrackerConfig cfg = ConfigManager::Load();
    const auto question = std::make_shared<Question>();
    question->IssuesFail = true;
    AppController app;
    StartWithOneCachedRow(app, cfg, question);
    app.RefreshLocalData();
    REQUIRE(FramesUntil(app, [&]() { return app.GetActiveTicketsSnapshot()->size() == 1u; }));
    GridLiveContext* const pane = app.EnsurePaneContextLive("main", "Linear");
    REQUIRE(pane != nullptr);
    {
        std::vector<TrackerField> fields(1);
        fields[0].Id = "summary";
        fields[0].Name = "Summary";
        fields[0].Type = "string";
        std::lock_guard<std::mutex> lock(pane->fieldCatalog.availableFieldsMutex_);
        pane->fieldCatalog.AvailableFields = std::make_shared<const std::vector<TrackerField>>(std::move(fields));
    }
    const auto dryRun = [&app]() {
        smatchet::cmd::CommandContext ctx;
        ctx.Source = smatchet::cmd::CommandSource::Mcp;
        ctx.Threading = &app;
        ctx.DryRun = true;
        nlohmann::json args = nlohmann::json::object();
        args["ids"] = nlohmann::json::array();
        args["ids"].push_back("ENG-1");
        args["field"] = "summary";
        args["value"] = "x";
        const smatchet::cmd::CommandResult r = app.Commands().Dispatch("ticket.set_field_bulk", args, ctx);
        return r.Ok && r.Data ? r.Data->dump() : r.Error.Message;
    };
    CHECK(dryRun().find("cached") != std::string::npos);
    cfg.LinearApiKey = "second";
    ConfigManager::Save(cfg);
    app.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(cfg));
    REQUIRE(app.GetActiveTicketsSnapshot()->empty());
    const std::string hidden = dryRun();
    CHECK_MESSAGE(hidden.find("cached") == std::string::npos, hidden);
}
