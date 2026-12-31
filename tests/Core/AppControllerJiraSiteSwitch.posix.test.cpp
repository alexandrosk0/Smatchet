// AppController::ResyncPanesOffActiveSite (#2446): after the active Jira site switches, every pane context still on
// the previous Jira site is re-armed to sync again on the new one, so no pane keeps one site's rows while its field
// catalog and lookups follow the other. Panes of another tracker, panes
// already on the active site and (when asked) the focused pane are left alone, and nothing is cleared here: the
// re-sync's backend swap replaces the rows with the active site's cached ones (Pillar 6). Linked into
// SmatchetCommandsTests: it needs the real (headless) AppController, which only the posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "BackendAuditTrail.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/JiraBackendInstancesPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "ISyncCache.h"
#include "ITrackerBackendFactory.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "JiraClient.h"
#include "Persistence/FieldEditAuditSource.h"
#include "Ui/GuardedFutureGet.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// Two Jira sites, the second one active (the state right after the switch).
TrackerConfig TwoSitesSecondActive() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "first.atlassian.net";
    cfg.Email = "a@example.com";
    smatchet::jira_backends::EnsureHydrated(cfg);
    JiraBackendInstance extra;
    extra.Domain = "second.atlassian.net";
    REQUIRE(smatchet::jira_backends::AddExtra(cfg, extra));
    REQUIRE(smatchet::jira_backends::SelectActive(cfg, "second.atlassian.net"));
    return cfg;
}

/// A pane that already made its first sync on `key` and shows one row from it.
GridLiveContext* SyncedPane(AppController& app, const std::string& paneId, const std::string& kind,
                            const std::string& key) {
    GridLiveContext* const ctx = app.EnsurePaneContextLive(paneId, kind);
    REQUIRE(ctx != nullptr);
    ctx->SetCacheBackendKey(key);
    {
        std::lock_guard<std::mutex> lock(ctx->activeTicketsMutex_);
        CachedTicket row;
        row.id = "OLD-1";
        ctx->ActiveTickets.push_back(row);
        ctx->activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx->ActiveTickets);
    }
    ctx->initialSyncKicked = true;
    ctx->lastSyncedJql = "project = OLD";
    return ctx;
}

std::size_t RowCount(GridLiveContext& ctx) {
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    return ctx.ActiveTickets.size();
}

} // namespace

TEST_CASE("Jira site switch (#2446): a non-focused pane on the previous Jira site is re-armed to sync on the new one") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const TrackerConfig cfg = TwoSitesSecondActive();
    const std::string oldSite = smatchet::cache_keys::JiraSiteCacheKey(cfg, "first.atlassian.net");
    const std::string newSite = smatchet::cache_keys::ActiveJiraSiteCacheKey(cfg);
    REQUIRE(oldSite != newSite);

    GridLiveContext* const stale = SyncedPane(app, "stale-jira", "Jira", oldSite);
    GridLiveContext* const current = SyncedPane(app, "current-jira", "Jira", newSite);
    GridLiveContext* const plane = SyncedPane(app, "plane", "Plane", "Plane@api.plane.so/ws");
    // The stale pane's last session failed on the old site: its retry window must not delay the new site's sync.
    stale->syncRetryAfter = std::chrono::steady_clock::now() + std::chrono::hours(1);

    CHECK(app.ResyncPanesOffActiveSite(cfg, /*skipFocused=*/true) == 1u);

    // The pane on the previous site syncs again next frame (EnsurePaneLiveSyncStarted kicks an un-latched pane).
    CHECK_FALSE(stale->initialSyncKicked);
    CHECK(stale->lastSyncedJql.empty());
    CHECK(stale->syncRetryAfter == std::chrono::steady_clock::time_point());
    CHECK_FALSE(app.IsPaneSyncLive("stale-jira"));
    // Nothing is wiped here: the rows stay until the re-sync's backend swap replaces them (Pillar 6).
    CHECK(RowCount(*stale) == 1u);

    // A pane already on the active site and a pane of another tracker keep their sync.
    CHECK(current->initialSyncKicked);
    CHECK(current->lastSyncedJql == "project = OLD");
    CHECK(plane->initialSyncKicked);
    CHECK(plane->lastSyncedJql == "project = OLD");
}

TEST_CASE("Jira site switch (#2446): the focused pane is left to its caller's own sync only when asked") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const TrackerConfig cfg = TwoSitesSecondActive();
    const std::string oldSite = smatchet::cache_keys::JiraSiteCacheKey(cfg, "first.atlassian.net");

    {
        AppController app;
        GridLiveContext* const focused = SyncedPane(app, "focused-jira", "Jira", oldSite);
        app.SetFocusedPane("focused-jira");
        // The caller syncs the focused pane itself (switchActiveJiraSite's SyncWithBackend): not re-armed twice.
        CHECK(app.ResyncPanesOffActiveSite(cfg, /*skipFocused=*/true) == 0u);
        CHECK(focused->initialSyncKicked);
    }
    {
        AppController app;
        GridLiveContext* const focused = SyncedPane(app, "focused-jira", "Jira", oldSite);
        app.SetFocusedPane("focused-jira");
        // A switch that does not sync the focused pane (it was not a Jira pane when asked) re-arms it like the rest.
        CHECK(app.ResyncPanesOffActiveSite(cfg, /*skipFocused=*/false) == 1u);
        CHECK_FALSE(focused->initialSyncKicked);
    }
}

namespace {

/// A fake Jira client that keeps the shutdown cancel token it was given (null: none).
class TokenKeepingClient : public smatchet_tests::FakeTrackerClient {
  public:
    std::shared_ptr<std::atomic<bool>> Token;
    TokenKeepingClient() : FakeTrackerClient("Jira") {}
    void SetMutationCancelToken(std::shared_ptr<std::atomic<bool>> token) override { Token = std::move(token); }
};

/// Fake Jira clients, in build order. The pointers live as long as the controller: a replaced client is retired, not
/// freed (ADR-0012). UI thread only.
class RecordingJiraFactory : public ITrackerBackendFactory {
  public:
    std::vector<TokenKeepingClient*> Built;
    bool IssuesFail = false; ///< the clients built from now on get no issues, as offline
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        std::unique_ptr<TokenKeepingClient> client = std::make_unique<TokenKeepingClient>();
        if (IssuesFail) {
            client->SetFetchIssuesResult({}, /*fullSyncCompleted=*/false, "not reachable");
        }
        Built.push_back(client.get());
        return std::unique_ptr<ITrackerBackend>(std::move(client));
    }
};

/// Starts `app` on first.atlassian.net and returns its factory, which has built the startup client.
RecordingJiraFactory* StartOnFirstSite(AppController& app, const std::string& dbPath = ":memory:") {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "first.atlassian.net";
    cfg.Email = "a@example.com";
    cfg.ApiToken = "token";
    ConfigManager::Save(cfg);

    std::unique_ptr<RecordingJiraFactory> owned = std::make_unique<RecordingJiraFactory>();
    RecordingJiraFactory* const factory = owned.get();
    app.SetBackendFactory(std::move(owned));
    app.SetLegacyCacheImportEnabled(false);
    app.Initialize(dbPath, "Jira");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(factory->Built.size() == 1u);
    return factory;
}

} // namespace

TEST_CASE("Jira site switch (#2734): a switch before the first sync replaces the client built at startup") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    RecordingJiraFactory* const factory = StartOnFirstSite(app);

    TrackerConfig live = ConfigManager::Load();
    std::size_t expected = 1;
    SUBCASE("same site: the startup client stays") {}
    SUBCASE("another site: the client bound to the first one is replaced") {
        live.Domain = "second.atlassian.net";
        expected = 2;
    }
    const ViewsStore views;
    app.SyncWithBackend(&live, &views);
    CHECK(factory->Built.size() == expected);
}

TEST_CASE("Jira site switch: offline, the pane shows the saved rows of the site it switched to, both ways") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    RecordingJiraFactory* const factory = StartOnFirstSite(app);
    factory->IssuesFail = true;
    const TrackerConfig first = ConfigManager::Load();
    TrackerConfig second = first;
    second.Domain = "second.atlassian.net";
    GridContextDepsAdapter deps(app);
    for (const TrackerConfig* cfg : {&first, static_cast<const TrackerConfig*>(&second)}) {
        CachedTicket row;
        row.id = cfg == &first ? "ONE-1" : "TWO-1";
        deps.CacheShared()->SaveTicket(smatchet::cache_keys::TrackerCacheBackendKey(*cfg), row);
    }
    const ViewsStore views;
    for (const TrackerConfig* cfg : {static_cast<const TrackerConfig*>(&second), &first}) {
        const std::string expected = cfg == &first ? "ONE-1" : "TWO-1";
        CAPTURE(expected);
        app.SyncWithBackend(cfg, &views);
        std::shared_ptr<const std::vector<CachedTicket>> rows;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        do {
            app.mainThreadDispatcher.Drain();
            app.TickAllContexts();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            rows = app.GetActiveTicketsSnapshot();
            // The rows of the site it leaves stay until its running sync has ended and the client can be replaced.
        } while ((rows->empty() || rows->front().id != expected) && std::chrono::steady_clock::now() < end);
        REQUIRE(rows->size() == 1u);
        CHECK((*rows)[0].id == expected);
    }
}

TEST_CASE("Jira site switch: after it, a write target names the new client and the new site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    RecordingJiraFactory* const factory = StartOnFirstSite(app);
    const PendingActionTarget before = app.LatchPendingActionTarget();
    CHECK(before.Backend.get() == factory->Built[0]);
    CHECK(before.BackendKey == smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load()));

    TrackerConfig live = ConfigManager::Load();
    live.Domain = "second.atlassian.net";
    const ViewsStore views;
    app.SyncWithBackend(&live, &views);
    REQUIRE(factory->Built.size() == 2u);

    const PendingActionTarget after = app.LatchPendingActionTarget();
    CHECK(after.Backend.get() == factory->Built[1]);
    CHECK(after.BackendKey == smatchet::cache_keys::TrackerCacheBackendKey(live));
    CHECK(after.BackendKey != before.BackendKey);
    CHECK(after.BackendGeneration != before.BackendGeneration);
}

TEST_CASE("Jira site switch (#2895): the new client gets the shutdown cancel token, which quitting raises") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::shared_ptr<std::atomic<bool>> token;
    {
        AppController app;
        RecordingJiraFactory* const factory = StartOnFirstSite(app);
        REQUIRE(factory->Built[0]->Token != nullptr);

        TrackerConfig live = ConfigManager::Load();
        live.Domain = "second.atlassian.net";
        const ViewsStore views;
        app.SyncWithBackend(&live, &views);
        REQUIRE(factory->Built.size() == 2u);
        token = factory->Built[1]->Token;
        REQUIRE(token != nullptr);
        CHECK(token == factory->Built[0]->Token);
        CHECK_FALSE(token->load());
    }
    CHECK(token->load()); // a field write or an upload blocked in the new client is aborted at quit
}

TEST_CASE("Jira site switch (#2895): quitting stops an upload blocked in the client the switch installed") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    // The server takes the upload and then never answers it until the test lets go.
    std::promise<void> arrived;
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    JiraCatalogHttpFixture site;
    site.ScriptHandler(
        "/rest/api/3/issue/SMT-1/attachments",
        [&arrived, released](const httplib::Request&) {
            arrived.set_value();
            released.wait_for(std::chrono::seconds(60));
            return nlohmann::json::array();
        },
        "POST");
    const std::string file = ConfigManager::GetConfigPath() + ".upload.txt";
    ghc::filesystem::ofstream(file, std::ios::binary) << "hello";

    std::future<bool> uploaded;
    std::unique_ptr<AppController> app = std::make_unique<AppController>();
    StartOnFirstSite(*app);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = site.Config().Domain;
    ConfigManager::Save(cfg);
    GridContextDepsAdapter(*app).SetBackend(std::make_unique<JiraClient>(cfg),
                                            smatchet::cache_keys::TrackerCacheBackendKey(cfg));
    const std::shared_ptr<ITrackerBackend> client = app->LatchPendingActionTarget().Backend;
    REQUIRE(client != nullptr);
    uploaded = std::async(std::launch::async, [client, file]() {
        return client->Mutations()->UploadIssueAttachment("SMT-1", file).has_value();
    });
    const bool sent = arrived.get_future().wait_for(std::chrono::seconds(20)) == std::future_status::ready;
    app.reset();
    const bool stopped = uploaded.wait_for(std::chrono::seconds(20)) == std::future_status::ready;
    release.set_value(); // before any check, so a failure cannot leave the server waiting
    CHECK(sent);
    CHECK(stopped);
    CHECK_FALSE(uploaded.get());
}

TEST_CASE("Jira site switch (#2871): a write or replay latched on another thread never mixes two sites") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    GridLiveContext* const pane = app.EnsurePaneContextLive("switching", "Jira");
    REQUIRE(pane != nullptr);
    // Each fake client reports the key of the site it was built for as its tracker type, so a mixed pair shows.
    const std::string sites[2] = {"Jira@first.atlassian.net", "Jira@second.atlassian.net"};
    GridContextDepsAdapter adapter(app, *pane);
    const auto install = [&](const std::string& site) {
        adapter.SetBackend(std::make_unique<smatchet_tests::FakeTrackerClient>(site), site);
    };
    install(sites[0]);

    std::atomic<bool> reading{false};
    std::atomic<bool> stop{false};
    std::size_t mixed = 0;
    std::thread reader([&]() { // as an MCP command does while the UI thread switches sites
        while (!stop.load()) {
            const PendingActionTarget target = app.LatchPendingActionTargetForPane("switching");
            if (!target.Backend || target.Backend->Connectivity().GetTrackerType() != target.BackendKey) {
                ++mixed;
            }
            const LatchedReplayBackend replay = adapter.LatchReplayTargets().front(); // offline.replay_now over MCP
            const auto* const client = dynamic_cast<const smatchet_tests::FakeTrackerClient*>(replay.Mutations.get());
            if (client == nullptr || client->GetTrackerType() != replay.CacheKey) {
                ++mixed;
            }
            reading.store(true);
        }
    });
    while (!reading.load()) {
        std::this_thread::yield();
    }
    constexpr std::size_t kSwitches = 4000; // every replaced client stays in the graveyard until the app goes
    for (std::size_t i = 1; i <= kSwitches; ++i) {
        install(sites[i % 2]);
    }
    stop.store(true);
    reader.join();
    CHECK(mixed == 0u);
}

namespace {

/// A client that lets the test act at the moment a create has taken it but has not sent anything yet, and counts the
/// ticket re-reads it serves.
class SwitchingCreateClient : public smatchet_tests::FakeTrackerClient {
  public:
    std::function<void()> OnMutations; ///< runs once, on the thread that starts the create
    std::function<void()> OnCreate;    ///< runs on the worker, while the tracker creates the issue
    const std::shared_ptr<std::atomic<int>> Rereads = std::make_shared<std::atomic<int>>(0); ///< outlives the client
    SwitchingCreateClient() : FakeTrackerClient("Jira") {
        SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"summary", "X"}}}});
    }

    ITrackerIssueMutations* Mutations() override {
        if (OnMutations) {
            const std::function<void()> act = std::move(OnMutations);
            OnMutations = nullptr;
            act();
        }
        return FakeTrackerClient::Mutations();
    }
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override {
        if (OnCreate) {
            OnCreate();
        }
        return FakeTrackerClient::CreateIssue(fields);
    }
    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override {
        Result<std::vector<CachedTicket>, TrackerError> result =
            FakeTrackerClient::FetchIssuesForKeys(cfg, issueKeys, views);
        ++*Rereads;
        return result;
    }
};

/// `app`'s focused pane on `firstKey`, which switches to `secondKey` while the create that uses it is being started.
struct SwitchDuringCreate {
    SwitchingCreateClient* First = nullptr;
    SwitchingCreateClient* Second = nullptr;

    explicit SwitchDuringCreate(AppController& app, const std::string& firstKey = "site-a",
                                const std::string& secondKey = "site-b") {
        StartOnFirstSite(app);
        std::unique_ptr<SwitchingCreateClient> first = std::make_unique<SwitchingCreateClient>();
        First = first.get();
        GridContextDepsAdapter(app).SetBackend(std::move(first), firstKey);
        First->OnMutations = [this, &app, secondKey]() {
            std::unique_ptr<SwitchingCreateClient> second = std::make_unique<SwitchingCreateClient>();
            Second = second.get();
            GridContextDepsAdapter(app).SetBackend(std::move(second), secondKey);
        };
    }
};

IssueDraft DraftForCreate() {
    IssueDraft draft;
    draft.ProjectKey = "PROJ";
    draft.IssueTypeId = "10001";
    draft.IssueTypeName = "Story";
    draft.FieldValues["summary"] = "X";
    return draft;
}

} // namespace

TEST_CASE("Issue create (#2871): a site switch while it starts queues the unsent draft under the client's own site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    SwitchDuringCreate pane(app);
    // Refused before anything was created: a dropped connection would not be queued, as the issue may exist by then.
    pane.First->EnqueueCreateIssueFailure(TrackerErrorRateLimited("slow down"));

    const IssueCreateResult result = app.CreateOrQueueIssueAsync(DraftForCreate()).get();
    REQUIRE(pane.Second != nullptr); // the switch happened
    INFO("create error: ", result.Error);
    REQUIRE(result.QueuedOfflineId > 0);
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    const std::vector<PendingCreate> queued = cache->LoadPendingCreates();
    REQUIRE(queued.size() == 1u);
    CHECK(queued[0].BackendKey == "site-a");
}

TEST_CASE("Issue create: a failed create belongs to the Linear account it was submitted with") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::unique_ptr<AppController> app = std::make_unique<AppController>();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_workspace";
    ConfigManager::Save(cfg);
    const std::string eng = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    const std::string mark = smatchet::cache_keys::QueuedAccountMark(cfg, eng);
    SwitchDuringCreate pane(*app, eng, eng);
    const auto switchKey = [cfg]() mutable {
        cfg.LinearApiKey = "lin_api_second_workspace";
        ConfigManager::Save(cfg);
    };
    std::size_t sent = 1;
    bool queuedByTheCreate = false;
    const auto switchWhileSending = [&]() {
        pane.First->OnCreate = switchKey;
        pane.First->EnqueueCreateIssueFailure(TrackerErrorRateLimited("slow down"));
    };
    const auto switchBeforeSending = [&]() { // then it is not sent as the other account
        pane.First->OnMutations = switchKey;
        sent = 0;
    };
    SUBCASE("changed while it is sent, queued by the create") {
        switchWhileSending();
        queuedByTheCreate = true;
    }
    SUBCASE("changed while it is sent, queued by the caller") { switchWhileSending(); }
    SUBCASE("changed before it is sent, queued by the create") {
        switchBeforeSending();
        queuedByTheCreate = true;
    }
    SUBCASE("changed before it is sent, queued by the caller") { switchBeforeSending(); }

    // A field edit takes its account here too, when the user makes it (#2922).
    CHECK(app->LatchPendingActionTarget().QueuedAccount == mark);

    if (queuedByTheCreate) {
        const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
        const IssueCreateResult result = app->CreateOrQueueIssueAsync(DraftForCreate()).get();
        REQUIRE(result.QueuedOfflineId > 0);
        CHECK(result.HeldForAccount); // the toast says that it waits for the settings, not for the network
        CHECK_FALSE(result.HeldForSite);
        // Queued on the create's own worker, and still the MCP client's.
        REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(10)));
        std::ifstream audit(BackendAuditTrail::GetAuditFilePath(), std::ios::binary);
        int rows = 0;
        for (std::string line; std::getline(audit, line);) {
            if (line.find("\"offline_queue_create\"") != std::string::npos) {
                ++rows;
                CAPTURE(line);
                CHECK(line.find("\"source\":\"mcp\"") != std::string::npos);
            }
        }
        CHECK(rows == 1);
        const std::vector<PendingCreate> queued = GridContextDepsAdapter(*app).CacheShared()->LoadPendingCreates();
        REQUIRE(queued.size() == 1u);
        CHECK(queued[0].Payload.find(mark) != std::string::npos);
    } else { // the caller may queue it afterwards
        const IssueCreateResult result = app->CreateIssueAsync(DraftForCreate()).get();
        CHECK(result.QueuedAccount == mark);
        CHECK(IsOfflineQueueableFailure(result));
    }
    CHECK(pane.First->CreateIssueCallCount() == sent);
    CHECK(ConfigManager::Load().LinearApiKey == "lin_api_second_workspace");
}

TEST_CASE(
    "Issue create (#2871): the new issue is read back from the tracker that created it, not the one switched to") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    SwitchDuringCreate pane(app);
    pane.First->EnqueueCreateIssueSuccess("PROJ-9");

    const IssueCreateResult result = app.CreateIssueAsync(DraftForCreate()).get();
    REQUIRE(pane.Second != nullptr);
    REQUIRE(result.Ok);
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (pane.First->Rereads->load() + pane.Second->Rereads->load() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(pane.First->Rereads->load() == 1);
    CHECK(pane.Second->Rereads->load() == 0);
}

TEST_CASE("Issue create (#2900): an issue that was created is reported so when the local refresh fails") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const std::string path = env.DirWithSep() + "create_refresh.db";
    AppController app;
    StartOnFirstSite(app, path);
    std::unique_ptr<SwitchingCreateClient> owned = std::make_unique<SwitchingCreateClient>();
    owned->EnqueueCreateIssueSuccess("PROJ-9");
    // The refresh after the create reads this table, and throws without it.
    owned->OnMutations = [&path]() {
        SQLite::Database other(path, SQLite::OPEN_READWRITE);
        other.setBusyTimeout(5000);
        other.exec("ALTER TABLE tickets_v2 RENAME TO tickets_away");
    };
    GridContextDepsAdapter(app).SetBackend(std::move(owned), "site-a");

    std::future<IssueCreateResult> created = app.CreateIssueAsync(DraftForCreate());
    const IssueCreateResult result =
        smatchet::ui::GetFutureOr(created, smatchet::ui::CreateResultForFailedTask); // as the windows take it
    INFO("create error: ", result.Error);
    CHECK(result.Ok);
    CHECK(result.IssueKey == "PROJ-9");
}

TEST_CASE("Issue create (#2871): the read-back is skipped once the settings name another team than the ticket's") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::unique_ptr<AppController> app = std::make_unique<AppController>();
    TrackerConfig cfg;
    cfg.LinearTeamKey = "ENG";
    const std::string eng = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    cfg.LinearTeamKey = "OPS";
    const std::string ops = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    REQUIRE(eng != ops);
    SwitchDuringCreate pane(*app, eng, ops);

    // A Linear client reads with whatever address and API key the saved settings hold. The team in the cache key is
    // the part of that site this test changes.
    std::string savedTeam = "OPS";
    int rereads = 0;
    SUBCASE("moved to another team: no read, the draft's row stays") {}
    SUBCASE("still the ticket's team: read as before") {
        savedTeam = "ENG";
        rereads = 1;
    }
    TrackerConfig saved = ConfigManager::Load();
    saved.LinearTeamKey = "ENG";
    ConfigManager::Save(saved);
    pane.First->OnCreate = [&saved, savedTeam]() { // a create for another team than the settings name is not sent
        saved.LinearTeamKey = savedTeam;
        ConfigManager::Save(saved);
    };
    CachedTicket answer;
    answer.id = "ENG-9";
    answer.fieldValues["summary"] = "from the read-back";
    pane.First->SetFetchIssuesForKeysResult(true, {answer});
    pane.First->EnqueueCreateIssueSuccess("ENG-9");

    REQUIRE(app->CreateIssueAsync(DraftForCreate()).get().Ok);
    REQUIRE(pane.Second != nullptr);
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(*app).CacheShared();
    REQUIRE(cache);
    const std::shared_ptr<std::atomic<int>> reads = pane.First->Rereads;
    GridContextDepsAdapter(*app).SetCacheBackendKey(
        eng); // the in-flight question below is asked for the focused pane's site
    const auto readBackIsOver = [&app]() {
        const std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (app->IsBulkImportPrefetchInFlight("ENG-9") && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return !app->IsBulkImportPrefetchInFlight("ENG-9");
    };
    REQUIRE(readBackIsOver()); // the create marked it in flight before it returned
    if (rereads == 0) {
        // Bulk Import asks every frame: the skip holds the key back for a while, even from a read that would now pass.
        saved.LinearTeamKey = "ENG";
        ConfigManager::Save(saved);
        app->PrefetchIssueTicketsForKeys({"ENG-9"}, true);
        REQUIRE(readBackIsOver());
        CHECK(pane.Second->Rereads->load() == 0);
    }
    app.reset(); // joins the read-back's worker, which saves its rows after it releases the key
    CHECK(reads->load() == rereads);
    CachedTicket row; // the create itself saved the draft's row
    REQUIRE(cache->TryGetTicket(eng, "ENG-9", row));
    CHECK((row.GetFieldValue("summary") == "from the read-back") == (rereads == 1));
}

TEST_CASE("the offline queue waits only while the tracker is known to be down (#2977)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app);
    GridContextDepsAdapter adapter(app);
    const IOfflineQueueDeps& queueDeps = adapter;
    using State = ITicketSyncDeps::ConnectivityState;
    const std::string key = adapter.CacheBackendKey();
    const auto waitsIn = [&](State state) {
        adapter.NoteTrackerAnswered(key);
        adapter.SetLastTrackerConnectivityState(state);
        return queueDeps.AskReplayGate(key) == smatchet::sync::ReplayGate::Wait;
    };
    CHECK(waitsIn(State::TransportDown));
    CHECK(waitsIn(State::ServiceUnavailable));
    CHECK_FALSE(waitsIn(State::Unknown));
    CHECK_FALSE(waitsIn(State::AuthenticatedReachable));
    CHECK_FALSE(waitsIn(State::ReachableAuthOrConfigError));
}
