// AppController::ResyncPanesOffActiveJiraSite (#2446): after the active Jira site switches, every pane context still on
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

    CHECK(app.ResyncPanesOffActiveJiraSite(cfg, /*skipFocused=*/true) == 1u);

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
        CHECK(app.ResyncPanesOffActiveJiraSite(cfg, /*skipFocused=*/true) == 0u);
        CHECK(focused->initialSyncKicked);
    }
    {
        AppController app;
        GridLiveContext* const focused = SyncedPane(app, "focused-jira", "Jira", oldSite);
        app.SetFocusedPane("focused-jira");
        // A switch that does not sync the focused pane (it was not a Jira pane when asked) re-arms it like the rest.
        CHECK(app.ResyncPanesOffActiveJiraSite(cfg, /*skipFocused=*/false) == 1u);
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
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        std::unique_ptr<TokenKeepingClient> client = std::make_unique<TokenKeepingClient>();
        Built.push_back(client.get());
        return std::unique_ptr<ITrackerBackend>(std::move(client));
    }
};

/// Starts `app` on first.atlassian.net and returns its factory, which has built the startup client.
RecordingJiraFactory* StartOnFirstSite(AppController& app) {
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
    app.Initialize(":memory:", "Jira");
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
            const LatchedReplayBackend replay = adapter.LatchReplayBackend(); // offline.replay_now over MCP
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
    saved.LinearTeamKey = savedTeam;
    ConfigManager::Save(saved);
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

namespace {

/// A client whose queries name a project that spells the query out.
class QueryNamingClient : public smatchet_tests::FakeTrackerClient {
  public:
    using FakeTrackerClient::FakeTrackerClient;
    std::string ExtractProjectFromQuery(const std::string& query) const override { return "project of " + query; }
};

/// Two live panes on different trackers: `run` (GitHub unless a case names another), where a script was started, and
/// the focused `other` on Jira.
struct TwoTrackerPanes {
    GridLiveContext* Run = nullptr;
    GridLiveContext* Other = nullptr;
    std::shared_ptr<smatchet_tests::FakeTrackerClient> RunClient;
    std::shared_ptr<smatchet_tests::FakeTrackerClient> OtherClient;

    explicit TwoTrackerPanes(AppController& app, const std::string& runKind = "GitHub") {
        Run = Pane(app, "run", runKind, "github@acme/run", RunClient);
        Other = Pane(app, "other", "Jira", "site-b", OtherClient);
        ShowRow(*Run, "acme/run#7", "Bug");
        ShowRow(*Other, "OTHER-3", "Story");
        app.SetFocusedPane("other");
    }

  private:
    static GridLiveContext* Pane(AppController& app, const std::string& id, const std::string& kind,
                                 const std::string& key, std::shared_ptr<smatchet_tests::FakeTrackerClient>& client) {
        client = std::make_shared<smatchet_tests::FakeTrackerClient>(kind);
        client->SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"summary", "X"}}}});
        GridLiveContext* const pane = app.EnsurePaneContextLive(id, kind);
        REQUIRE(pane != nullptr);
        pane->InstallBackend(client, key);
        return pane;
    }
    static void ShowRow(GridLiveContext& pane, const std::string& id, const std::string& type) {
        CachedTicket row;
        row.id = id;
        row.fieldValues["issuetype"] = type;
        row.fieldValues["priority"] = "from " + id;
        std::lock_guard<std::mutex> lock(pane.activeTicketsMutex_);
        pane.ActiveTickets.assign(1, row);
        pane.activeTicketsPublished_.reset();
    }
};

} // namespace

TEST_CASE("Issue create (#3045): a create for a pane goes to its tracker while a pane on another one is focused") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app);
    TwoTrackerPanes panes(app);
    panes.RunClient->EnqueueCreateIssueSuccess("acme/run#8");
    const PendingActionTarget target = app.LatchPendingActionTargetForPane("run");

    IssueDraft draft = app.BuildDraftForTarget(target, ConfigManager::Load());
    draft.ProjectKey = "acme/run";
    draft.IssueTypeId = "10001";
    draft.FieldValues["summary"] = "X";
    const IssueCreateResult result = app.CreateIssueForTargetAsync(target, draft).get();

    INFO("create error: ", result.Error);
    REQUIRE(result.Ok);
    CHECK(result.IssueKey == "acme/run#8");
    CHECK(panes.RunClient->CreateIssueCallCount() == 1u);
    CHECK(panes.OtherClient->CreateIssueCallCount() == 0u);
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    CachedTicket row;
    CHECK(cache->TryGetTicket("github@acme/run", "acme/run#8", row));
    CHECK_FALSE(cache->TryGetTicket("site-b", "acme/run#8", row));
    // The pane that got the issue is the one that is refreshed.
    const auto shown = panes.Run->ActiveTicketsSnapshot();
    CHECK(std::any_of(shown->begin(), shown->end(), [](const CachedTicket& t) { return t.id == "acme/run#8"; }));
}

TEST_CASE("Issue create (#3045): the draft and the required fields come from the pane, not from the focused one") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app);
    TwoTrackerPanes panes(app);
    TrackerIssueTypeCreateMeta meta;
    meta.IssueTypeId = "10001";
    meta.RequiredFieldIds.insert("customfield_1");
    const PendingActionTarget target = app.LatchPendingActionTargetForPane("run");

    IssueDraft draft;
    draft.ProjectKey = "acme/run";
    draft.IssueTypeId = "10001";
    draft.FieldValues["summary"] = "X";
    panes.RunClient->SetDefaultCreateIssueResult(true, "acme/run#8");
    SUBCASE("a field that only the focused pane's tracker requires is not asked for") {
        panes.Other->fieldCatalog.AvailableIssueTypeMeta.assign(1, meta);
        CHECK(app.CreateIssueForTargetAsync(target, draft).get().Ok);
    }
    SUBCASE("a field that the pane's own tracker requires is") {
        panes.Run->fieldCatalog.AvailableIssueTypeMeta.assign(1, meta);
        const IssueCreateResult result = app.CreateIssueForTargetAsync(target, draft).get();
        CHECK_FALSE(result.Ok);
        CHECK(result.MissingFieldIds == std::vector<std::string>(1, "customfield_1"));
        CHECK(panes.RunClient->CreateIssueCallCount() == 0u);
    }
    SUBCASE("the inherited fields are the ones set for the pane's tracker") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "Jira";
        cfg.NewIssueInheritFieldIds.assign(1, "labels");
        cfg.NewIssueInheritFieldIdsGitHub.assign(1, "priority");
        const IssueDraft seeded = app.BuildDraftForTarget(target, cfg);
        const auto it = seeded.FieldValues.find("priority");
        REQUIRE(it != seeded.FieldValues.end());
        CHECK(it->second == "from acme/run#7");
    }
}

TEST_CASE("Issue create (#3045): an empty pane takes its project from its own query, not from the focused pane's") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app);
    TwoTrackerPanes panes(app);
    {
        std::lock_guard<std::mutex> lock(panes.Run->activeTicketsMutex_);
        panes.Run->ActiveTickets.clear();
        panes.Run->activeTicketsPublished_.reset();
    }
    const std::shared_ptr<ITrackerBackend> replaced =
        panes.Run->InstallBackend(std::make_shared<QueryNamingClient>("GitHub"), "github@acme/run");
    panes.Run->lastSyncedJql = "run query";
    TrackerConfig cfg = ConfigManager::Load();
    cfg.JqlQuery = "focused query";
    CHECK(app.BuildDraftForTarget(app.LatchPendingActionTargetForPane("run"), cfg).ProjectKey ==
          "project of run query");
}

TEST_CASE("Issue create (#3045): a pane that switched tracker since gets nothing") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app);
    TwoTrackerPanes panes(app);
    const PendingActionTarget target = app.LatchPendingActionTargetForPane("run");
    const auto second = std::make_shared<smatchet_tests::FakeTrackerClient>("GitHub");
    const std::shared_ptr<ITrackerBackend> replaced = panes.Run->InstallBackend(second, "github@acme/second");

    CHECK(app.BuildDraftForTarget(target, ConfigManager::Load()).ProjectKey.empty());
    const IssueCreateResult result = app.CreateIssueForTargetAsync(target, DraftForCreate()).get();
    CHECK_FALSE(result.Ok);
    CHECK(result.Error.find("switched tracker") != std::string::npos);
    CHECK(panes.RunClient->CreateIssueCallCount() == 0u);
    CHECK(second->CreateIssueCallCount() == 0u);
    CHECK(panes.OtherClient->CreateIssueCallCount() == 0u);
}

TEST_CASE("Issue create (#3045): a Plane pane that is not focused gets nothing, as its client ignores the project") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app);
    TwoTrackerPanes panes(app, "Plane");
    panes.RunClient->SetDefaultCreateIssueResult(true, "PROJ-9");
    const PendingActionTarget target = app.LatchPendingActionTargetForPane("run");

    CHECK_FALSE(app.CreateRefusalForTarget(target).empty());
    CHECK_FALSE(app.CreateIssueForTargetAsync(target, DraftForCreate()).get().Ok);
    CHECK(panes.RunClient->CreateIssueCallCount() == 0u);
    CHECK(panes.OtherClient->CreateIssueCallCount() == 0u);

    app.SetFocusedPane("run");
    CHECK(app.CreateRefusalForTarget(target).empty());
    CHECK(app.CreateIssueForTargetAsync(target, DraftForCreate()).get().Ok);
    CHECK(panes.RunClient->CreateIssueCallCount() == 1u);
}

TEST_CASE("Issue create (#3045): the focused pane's own tracker and query win over settings that lag behind it") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app);
    TwoTrackerPanes panes(app);
    app.SetFocusedPane("run");
    panes.Run->lastSyncedJql = "run query";
    const std::shared_ptr<ITrackerBackend> replaced =
        panes.Run->InstallBackend(std::make_shared<QueryNamingClient>("GitHub"), "github@acme/run");
    TrackerConfig cfg = ConfigManager::Load(); // still describes the pane that was focused before
    cfg.TrackerType = "Jira";
    cfg.JqlQuery = "other query";
    cfg.NewIssueInheritFieldIds.assign(1, "labels");
    cfg.NewIssueInheritFieldIdsGitHub.assign(1, "priority");
    const IssueDraft draft = app.BuildDraftForTarget(app.LatchPendingActionTargetForPane("run"), cfg);
    CHECK(draft.ProjectKey == "project of run query");
    CHECK(draft.FieldValues.count("priority") == 1u);
}

TEST_CASE("Issue create (#3045): the pane's tracker, not the one in Settings, says whether a type is required") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    StartOnFirstSite(app); // Settings say Jira
    TwoTrackerPanes panes(app, "Plane");
    CHECK(app.GetRequiredFieldSet("PROJ", "", "").RequiresIssueType); // the Jira pane is focused
    app.SetFocusedPane("run");
    CHECK_FALSE(app.GetRequiredFieldSet("PROJ", "", "").RequiresIssueType);
}

TEST_CASE("Issue create (#3045): a tracker switch during the create leaves the rows of the new tracker alone") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    SwitchDuringCreate pane(app);
    pane.First->EnqueueCreateIssueSuccess("PROJ-9");
    // The read-back runs on its own worker and refreshes the pane when it succeeds: not what this case is about.
    pane.First->SetFetchIssuesForKeysResult(false, {}, "offline");
    GridLiveContext* const shown = app.EnsurePaneContextLive(app.LatchPendingActionTarget().PaneId, "Jira");
    const std::function<void()> switchTracker = pane.First->OnMutations;
    pane.First->OnMutations = [switchTracker, shown]() {
        switchTracker();
        CachedTicket row;
        row.id = "NEW-1"; // on screen, but not in the cache yet
        std::lock_guard<std::mutex> lock(shown->activeTicketsMutex_);
        shown->ActiveTickets.assign(1, row);
        shown->activeTicketsPublished_.reset();
    };
    REQUIRE(app.CreateIssueAsync(DraftForCreate()).get().Ok);
    const auto rows = shown->ActiveTicketsSnapshot();
    REQUIRE(rows->size() == 1u);
    CHECK(rows->front().id == "NEW-1");
}
