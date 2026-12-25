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

  private:
    mutable std::mutex mutex_;
    std::vector<std::string> queries_;
};

class QueryRecordingBackend : public smatchet_tests::FakeTrackerClient {
  public:
    QueryRecordingBackend(const std::string& type, std::shared_ptr<QueryLog> log)
        : FakeTrackerClient(type), log_(std::move(log)) {}
    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted, const TrackerConfig* configOverride,
                                          const ViewsStore* viewsOverride, std::string* outFetchError,
                                          std::string* outWarning, TrackerError* outFetchErrorStructured) override {
        log_->Add(configOverride != nullptr ? configOverride->JqlQuery : std::string("(no configuration)"));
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
