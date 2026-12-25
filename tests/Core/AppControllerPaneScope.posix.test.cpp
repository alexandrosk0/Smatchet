// What an AppController call reads or changes when several panes are open: the project a pane's catalog is scoped to,
// the user roster every pane of a site shares, the client a cancel reaches, and the tracker that names a value in the
// pane being drawn. Linked into SmatchetCommandsTests: it needs the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppActivity.h"
#include "AppController.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "ITrackerBackendFactory.h"
#include "Sync/TicketSyncService.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// Records the project every catalog fetch was scoped to. The test calls it from its own thread.
class RecordingCatalogBackend : public smatchet_tests::FakeTrackerClient {
  public:
    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig& cfg,
                                                                      const std::string& projectKey) override {
        fetchedProjects_.push_back(projectKey);
        return smatchet_tests::FakeTrackerClient::FetchFieldCatalog(cfg, projectKey);
    }
    const std::vector<std::string>& FetchedProjects() const { return fetchedProjects_; }

  private:
    std::vector<std::string> fetchedProjects_;
};

} // namespace

TEST_CASE("RefreshFieldCatalog without a project (#3145): keeps the project the pane's catalog is scoped to") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    GridContextDepsAdapter adapter(app);
    auto backend = std::make_unique<RecordingCatalogBackend>();
    TrackerFieldCatalogResult catalog;
    TrackerField components;
    components.Id = "components";
    catalog.Fields.push_back(components);
    backend->SetFieldCatalogResult(catalog);
    RecordingCatalogBackend* const raw = backend.get();
    adapter.SetBackend(std::move(backend));
    const TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(app.RefreshFieldCatalog(cfg, "KEY"));

    CHECK(app.RefreshFieldCatalog(cfg)); // the retry in Preferences and in the new-issue draft
    CHECK(raw->FetchedProjects() == std::vector<std::string>{"KEY", "KEY"});
    CHECK(app.IsFieldCatalogScopedToProject("KEY"));
}

namespace {

std::vector<TrackerUser> OneUserRoster(const std::string& id) {
    std::vector<TrackerUser> users(1);
    users[0].AccountId = id;
    users[0].DisplayName = "User " + id;
    return users;
}

/// Counts the cancels it receives; both sides run on the test thread.
class CancelCountingBackend : public smatchet_tests::FakeTrackerClient {
  public:
    explicit CancelCountingBackend(std::shared_ptr<int> cancels) : cancels_(std::move(cancels)) {
        EnableActivity(true);
    }
    void ClearUserActivity() override { ++*cancels_; }

  private:
    std::shared_ptr<int> cancels_; ///< outlives the client, which the app frees
};

} // namespace

TEST_CASE("User roster (#3148): every pane of the site has it, whichever existed first") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    GridContextDepsAdapter adapter(app);
    adapter.SetBackend(std::make_unique<smatchet_tests::FakeTrackerClient>());
    adapter.SetCacheBackendKey("Jira");
    REQUIRE(app.EnsurePaneContextLive("pane-restored", "Jira") != nullptr);
    REQUIRE(app.EnsurePaneContextLive("pane-elsewhere", "GitHub") != nullptr);

    SUBCASE("a roster that arrives after the pane was restored") {
        app.SetAvailableUsers(OneUserRoster("u1"));
        REQUIRE(app.GetPaneAvailableUsers("pane-restored").size() == 1u);
        CHECK(app.GetPaneAvailableUsers("pane-restored")[0].AccountId == "u1");
        CHECK(app.GetPaneAvailableUsers("pane-elsewhere").empty()); // another site's users stay out
    }
    SUBCASE("a pane created while another pane than the first holds the roster") {
        app.SetFocusedPane("pane-elsewhere");
        app.SetAvailableUsers(OneUserRoster("gh1"));
        REQUIRE(app.EnsurePaneContextLive("pane-new", "GitHub") != nullptr);
        REQUIRE(app.GetPaneAvailableUsers("pane-new").size() == 1u);
        CHECK(app.GetPaneAvailableUsers("pane-new")[0].AccountId == "gh1");
        CHECK(app.GetPaneAvailableUsers("pane-restored").empty());
    }
}

TEST_CASE("ClearPaneUserActivity (#3146): the cancel reaches the client that runs the scan") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const std::shared_ptr<int> scanning = std::make_shared<int>(0);
    const std::shared_ptr<int> other = std::make_shared<int>(0);
    AppController app;
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-activity", "Jira");
    REQUIRE(pane != nullptr);
    GridContextDepsAdapter paneAdapter(app, *pane);
    paneAdapter.SetBackend(std::make_unique<CancelCountingBackend>(scanning));
    TrackerActivityProgress progress;
    REQUIRE(app.FetchPaneUserActivity("pane-activity", "u1", "2026-01-01", "2026-01-02", std::string(), progress)
                .has_value());

    SUBCASE("the pane still runs it") {
        app.ClearPaneUserActivity("pane-activity");
        CHECK(*scanning == 1);
    }
    SUBCASE("the pane switched tracker: the switch itself cancels it, and the new client is not asked for it") {
        paneAdapter.SetBackend(std::make_unique<CancelCountingBackend>(other));
        CHECK(*scanning == 1);
        app.ClearPaneUserActivity("pane-activity");
        CHECK(*scanning == 2);
        CHECK(*other == 0);
    }
}

namespace {

class NamingBackend : public smatchet_tests::FakeTrackerClient {
  public:
    explicit NamingBackend(const std::string& name) : name_(name) {}
    std::string ResolveDisplayValue(const std::string&, const TrackerField*, const std::string& value) const override {
        return name_ + ":" + value;
    }

  private:
    std::string name_;
};

} // namespace

TEST_CASE("ResolveDisplayValue asks the tracker of the pane being drawn, not the focused one") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    GridContextDepsAdapter adapter(app);
    adapter.SetBackend(std::make_unique<NamingBackend>("focused"));
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-other", "Plane");
    REQUIRE(pane != nullptr);

    app.SetDisplayValuePane("pane-other");
    CHECK(app.ResolveDisplayValue("status", nullptr, "7") == "focused:7"); // no tracker of its own yet
    GridContextDepsAdapter paneAdapter(app, *pane);
    paneAdapter.SetBackend(std::make_unique<NamingBackend>("other"));
    CHECK(app.ResolveDisplayValue("status", nullptr, "7") == "other:7");
    app.SetDisplayValuePane(std::string());
    CHECK(app.ResolveDisplayValue("status", nullptr, "7") == "focused:7");
}

namespace {

const char* const kGitHubPane = "pane-github";

/// The query of every fetch, written by the sync worker. Shared, so it outlives the client the app frees.
class QueryLog {
  public:
    void Add(const std::string& query) {
        std::lock_guard<std::mutex> lock(mutex_);
        queries_.push_back(query);
    }
    std::vector<std::string> Get() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queries_;
    }
    void SetFailure(const TrackerError& failure) {
        std::lock_guard<std::mutex> lock(mutex_);
        failure_ = failure;
    }
    TrackerError Failure() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return failure_;
    }

  private:
    mutable std::mutex mutex_;
    std::vector<std::string> queries_;
    TrackerError failure_;
};

class QueryRecordingBackend : public smatchet_tests::FakeTrackerClient {
  public:
    QueryRecordingBackend(const std::string& type, std::shared_ptr<QueryLog> log)
        : FakeTrackerClient(type), log_(std::move(log)) {}
    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted, const TrackerConfig* configOverride,
                                          const ViewsStore* viewsOverride, std::string* outFetchError,
                                          std::string* outWarning, TrackerError* outFetchErrorStructured) override {
        log_->Add(configOverride != nullptr ? configOverride->JqlQuery : std::string("(no configuration)"));
        const TrackerError failure = log_->Failure();
        if (!failure.IsOk()) {
            SetFetchIssuesResult({}, false);
            EnqueueFetchResultWithError({}, false, failure);
        }
        return smatchet_tests::FakeTrackerClient::FetchIssues(outFullSyncCompleted, configOverride, viewsOverride,
                                                              outFetchError, outWarning, outFetchErrorStructured);
    }

  private:
    std::shared_ptr<QueryLog> log_;
};

class QueryRecordingFactory : public ITrackerBackendFactory {
  public:
    explicit QueryRecordingFactory(std::shared_ptr<QueryLog> log) : log_(std::move(log)) {}
    std::unique_ptr<ITrackerBackend> Create(const std::string& trackerType, const TrackerConfig&) override {
        return std::make_unique<QueryRecordingBackend>(trackerType, log_);
    }

  private:
    std::shared_ptr<QueryLog> log_;
};

/// A GitHub pane next to the focused one, whose saved view `v1` queries "is:open".
struct GitHubPaneRig {
    smatchet_tests::OfflineQueueTestEnvGuard Env;
    AppController App;
    std::shared_ptr<QueryLog> Queries = std::make_shared<QueryLog>();
    GridLiveContext* Pane = nullptr;
    TrackerConfig Cfg;

    GitHubPaneRig() {
        Cfg = ConfigManager::Load();
        Cfg.TrackerType = "GitHub";
        Cfg.JqlQuery = "the focused pane's query";
        ViewDefinition view;
        view.Id = "v1";
        view.Name = "Open issues";
        view.Jql = "is:open";
        ViewsStore store;
        store.Views.push_back(view);
        store.ActiveViewId = "v1";
        PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
        ConfigManager::ViewsStoreToViewWorkspace(store, disk.Backends["GitHub"]);
        REQUIRE(ConfigManager::SavePersistentViewsToDisk(disk));
        App.SetBackendFactory(std::make_unique<QueryRecordingFactory>(Queries));
        Pane = App.EnsurePaneContextLive(kGitHubPane, "GitHub");
        REQUIRE(Pane != nullptr);
    }
    ~GitHubPaneRig() { smatchet::activity::ResetForTest(); }

    bool PumpUntilFetched() {
        const std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (Queries->Get().empty() && std::chrono::steady_clock::now() < deadline) {
            App.mainThreadDispatcher.Drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return !Queries->Get().empty();
    }
};

} // namespace

TEST_CASE("EnsurePaneLiveSyncStarted (#3152): a pane whose view is gone never runs the focused pane's query") {
    GitHubPaneRig rig;
    rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "deleted-view");
    REQUIRE(rig.PumpUntilFetched());
    CHECK(rig.Queries->Get().front() == "is:open");
}

TEST_CASE("EnsurePaneLiveSyncStarted (#3306): the retry of a failed sync waits while the app is idle") {
    GitHubPaneRig rig;
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    smatchet::activity::ResetForTest();
    smatchet::activity::NoteFrame(false, false, now - 2 * smatchet::activity::kBackgroundIdleAfter);
    REQUIRE(smatchet::activity::IsBackgroundIdle(now));
    rig.Pane->syncRetryAfter = now - std::chrono::seconds(1); // the 30 s after the failed session are over

    rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1");
    CHECK_FALSE(rig.Pane->initialSyncKicked);

    smatchet::activity::NoteFrame(true, true, now); // the user is back
    rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1");
    CHECK(rig.Pane->initialSyncKicked);
    CHECK(rig.PumpUntilFetched());
}

TEST_CASE("EnsurePaneLiveSyncStarted (#3008): a refused sync waits until what it asks changes") {
    GitHubPaneRig rig;
    rig.Queries->SetFailure(TrackerErrorInvalidRequest("The search is not valid", 422));
    const auto kick = [&](const std::string& viewId) {
        rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, viewId);
        return rig.Pane->initialSyncKicked;
    };
    const auto pumpUntilEnded = [&]() {
        const std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (rig.Pane->initialSyncKicked && std::chrono::steady_clock::now() < deadline) {
            rig.App.mainThreadDispatcher.Drain();
            rig.App.TickAllContexts();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return !rig.Pane->initialSyncKicked;
    };
    REQUIRE(kick("v1"));
    REQUIRE(pumpUntilEnded());
    REQUIRE(rig.Queries->Get().size() == 1u);
    CHECK(rig.Pane->syncRetryAfter > std::chrono::steady_clock::now() + std::chrono::minutes(10));

    SUBCASE("the same request is not sent again") {
        CHECK_FALSE(kick("v1"));
        CHECK_FALSE(kick("v1"));
        rig.Pane->syncRetryAfter = std::chrono::steady_clock::now() - std::chrono::seconds(1);
        CHECK(kick("v1")); // much later it is: the refusal may have been a passing one
    }
    SUBCASE("another query in the focused pane says nothing about this one") {
        rig.Cfg.JqlQuery = "something else";
        CHECK_FALSE(kick("v1"));
    }
    SUBCASE("a new token") {
        rig.Cfg.GitHubPat = "new-token";
        CHECK(kick("v1"));
    }
    SUBCASE("another view") { CHECK(kick("v2")); }
    SUBCASE("a refresh by the user sends it, and no second sync beside it") {
        rig.Queries->SetFailure(TrackerError::Ok());
        rig.App.SetFocusedPane(kGitHubPane);
        ViewsStore views;
        views.ActiveViewId = "v1";
        rig.App.SyncWithBackend(&rig.Cfg, &views);
        CHECK(rig.Pane->initialSyncKicked);
        CHECK(rig.Pane->lastSyncedJql == rig.Cfg.JqlQuery);
    }
    SUBCASE("a refresh with the saved configuration counts as the retry too") {
        rig.App.SetFocusedPane(kGitHubPane);
        rig.App.SyncWithBackend(nullptr, nullptr);
        CHECK(rig.Pane->initialSyncKicked);
        CHECK(rig.Pane->lastSyncFailure == smatchet::PaneSyncFailure::None);
    }
    SUBCASE("rows dropped to save memory are read again when the pane is shown") {
        CachedTicket row;
        row.id = "R-1";
        rig.Pane->ActiveTickets.push_back(row);
        for (const char* id : {"p1", "p2", "p3", "p4", "p5"}) { // more hidden panes than the cap of 4 keeps
            GridLiveContext* const other = rig.App.EnsurePaneContextLive(id, "GitHub");
            REQUIRE(other != nullptr);
            other->ActiveTickets.push_back(row);
        }
        for (int frame = 0; frame < 4; ++frame) {
            rig.App.TickAllContexts();
        }
        REQUIRE(rig.Pane->ActiveTickets.empty());
        CHECK(kick("v1"));
    }
}

TEST_CASE("EnsurePaneLiveSyncStarted (#3008): a failure that may pass keeps its 30 s retry") {
    GitHubPaneRig rig;
    GridContextDepsAdapter adapter(rig.App, *rig.Pane);
    adapter.OnStreamingSyncSessionFinished(TrackerErrorKind::RateLimited);
    CHECK(rig.Pane->syncRetryAfter > std::chrono::steady_clock::now() + std::chrono::seconds(20));
    rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1");
    CHECK_FALSE(rig.Pane->initialSyncKicked);
    rig.Pane->syncRetryAfter = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1");
    CHECK(rig.Pane->initialSyncKicked);
}

namespace {

/// Marks the tracker as down the way a failed sync (or a probe) does, then lets a probe reach it again.
void RecoverTracker(GitHubPaneRig& rig, bool probeSawTheLoss) {
    GridContextDepsAdapter focused(rig.App);
    smatchet_tests::FakeTrackerClient* client = nullptr;
    {
        std::unique_ptr<smatchet_tests::FakeTrackerClient> fake =
            std::make_unique<smatchet_tests::FakeTrackerClient>("Jira");
        client = fake.get();
        focused.SetBackend(std::move(fake));
    }
    const auto probeUntil = [&](TrackerConnectivityState wanted) {
        const std::chrono::steady_clock::time_point deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(20);
        rig.App.RequestTrackerProbeNow();
        while (rig.App.GetLastTrackerConnectivityState() != wanted && std::chrono::steady_clock::now() < deadline) {
            rig.App.TickTrackerConnectivityMonitor(rig.Cfg);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return rig.App.GetLastTrackerConnectivityState() == wanted;
    };
    client->SetReachabilityResult(TrackerReachabilityProbeKind::AuthenticatedReachable, "ok");
    REQUIRE(probeUntil(TrackerConnectivityState::AuthenticatedReachable));
    (void)rig.App.ConsumeTrackerConnectivityRecovery();
    (void)rig.App.TakeRecoveryResync();
    if (probeSawTheLoss) {
        client->SetReachabilityResult(TrackerReachabilityProbeKind::TransportDown, "refused");
        focused.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::Unknown);
        REQUIRE(probeUntil(TrackerConnectivityState::TransportDown));
        client->SetReachabilityResult(TrackerReachabilityProbeKind::AuthenticatedReachable, "ok");
    }
    focused.SetLastTrackerTicketSyncWarning("Showing cached issues — live refresh did not complete: timeout", true);
    focused.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    REQUIRE(probeUntil(TrackerConnectivityState::AuthenticatedReachable));
    REQUIRE(rig.App.ConsumeTrackerConnectivityRecovery());
}

} // namespace

TEST_CASE("TakeRecoveryResync (#2992): a query that times out is not sent again as soon as a probe answers") {
    GitHubPaneRig rig;
    REQUIRE(rig.App.OpenLocalCacheFileForTest(ConfigManager::GetUserDataDirectory() + "pane_scope_test.sqlite"));
    CHECK_FALSE(rig.App.TakeRecoveryResync()); // no recovery yet

    SUBCASE("the pane whose sync failed waits for its retry window, then syncs once") {
        GridContextDepsAdapter focused(rig.App);
        focused.OnStreamingSyncSessionFinished(TrackerErrorKind::Transport);
        RecoverTracker(rig, false);
        CHECK_FALSE(rig.App.TakeRecoveryResync());
        CHECK_FALSE(rig.App.GetLastTicketSyncWarning().empty()); // its rows are still the saved ones
        rig.App.EnsurePaneContextLive("main", "Jira")->syncRetryAfter =
            std::chrono::steady_clock::now() - std::chrono::seconds(1);
        CHECK(rig.App.TakeRecoveryResync());
        CHECK_FALSE(rig.App.TakeRecoveryResync());
    }
    SUBCASE("a pane that did not fail does nothing, and stops saying it is offline") {
        RecoverTracker(rig, false);
        CHECK_FALSE(rig.App.TakeRecoveryResync());
        CHECK(rig.App.GetLastTicketSyncWarning().empty());
    }
    SUBCASE("a loss a probe saw: sync at once, and every refused pane may ask again") {
        GridContextDepsAdapter pane(rig.App, *rig.Pane);
        rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1"); // records what the pane asked
        REQUIRE(rig.PumpUntilFetched());
        rig.Pane->ticketSync_->CancelAndJoinActiveStreamingSync();
        pane.OnStreamingSyncSessionFinished(TrackerErrorKind::Auth);
        rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1");
        REQUIRE_FALSE(rig.Pane->initialSyncKicked);
        RecoverTracker(rig, true);
        CHECK(rig.App.TakeRecoveryResync());
        rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1");
        CHECK(rig.Pane->initialSyncKicked);
    }
}

TEST_CASE("TickChangeMonitors (#3023): a pane that never synced is not probed with the focused pane's query") {
    GitHubPaneRig rig;
    GridContextDepsAdapter adapter(rig.App, *rig.Pane);
    adapter.SetBackend(std::make_unique<QueryRecordingBackend>("GitHub", rig.Queries));
    REQUIRE(rig.App.OpenLocalCacheFileForTest(ConfigManager::GetUserDataDirectory() + "pane_scope_test.sqlite"));
    adapter.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
    REQUIRE(rig.App.GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable);
    TrackerField status;
    status.Id = "status";
    status.Name = "Status";
    rig.Pane->fieldCatalog.AvailableFields =
        std::make_shared<const std::vector<TrackerField>>(std::vector<TrackerField>(1, status));
    rig.Cfg.TicketChangeMonitorEnabled = true;
    rig.App.TickChangeMonitors(rig.Cfg);
    rig.Pane->nextChangePollAt = std::chrono::steady_clock::time_point();
    rig.App.TickChangeMonitors(rig.Cfg);
    // A dispatched probe pushes the next poll out; a skipped pane is asked again as soon as it has synced.
    CHECK(rig.Pane->nextChangePollAt == std::chrono::steady_clock::time_point());
    CHECK(rig.Queries->Get().empty());
}

TEST_CASE("TickChangeMonitors (#3008): the probe does not repeat a query the tracker refused") {
    GitHubPaneRig rig;
    REQUIRE(rig.App.OpenLocalCacheFileForTest(ConfigManager::GetUserDataDirectory() + "pane_scope_test.sqlite"));
    GridContextDepsAdapter adapter(rig.App, *rig.Pane);
    rig.App.EnsurePaneLiveSyncStarted(kGitHubPane, rig.Cfg, "v1");
    REQUIRE(rig.PumpUntilFetched());
    adapter.OnStreamingSyncSessionFinished(TrackerErrorKind::InvalidRequest);
    rig.Pane->ticketSync_->CancelAndJoinActiveStreamingSync();
    adapter.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
    rig.Cfg.TicketChangeMonitorEnabled = true;
    rig.App.TickChangeMonitors(rig.Cfg);
    CHECK_FALSE(rig.Pane->changeBaselineEstablished);
    rig.Pane->lastSyncFailure = smatchet::PaneSyncFailure::None;
    rig.App.TickChangeMonitors(rig.Cfg);
    CHECK(rig.Pane->changeBaselineEstablished);
}
