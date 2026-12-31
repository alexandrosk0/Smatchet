// The answer of `fields.list_available` for the default pane of a Jira profile, in the orders of catalog events
// that lost the synthetic History and Comments fields in the published 0.6.9 and 0.7.0 (Issue #3482): the pane's
// own catalog result published the tracker's list as fetched, so whenever it landed last the command listed 5
// fields and not 7. Every catalog writer now publishes a corrected list (AppController::ApplyCatalogCorrections),
// and a pane result is dropped once a live catalog answers its scope.
//
// Each case drives the order itself: the tracker's fetch is held on a gate the test releases, the main-thread queue
// is drained by the test thread (it stands in for the frame loop), and the answer is read through the command
// registry after every step. Linked into SmatchetCommandsTests: it needs the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/DrainDispatcher.h"
#include "../support/FakeTrackerClient.h"
#include "../support/TestEnvGuard.h"

#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h"

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "Tracker/JqlProjectScope.h"
#include "Tracker/TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandResult;

/// The default pane's id (AppController::kDefaultPaneId, which is private).
const char* const kDefaultPane = "main";
/// The project the default pane's view names, so its own catalog fetch is scoped to it.
const char* const kViewProject = "KEY";
const char* const kViewQuery = "project = KEY ORDER BY updated DESC";

/// How long a step may take before the case fails instead of hanging. Never a pacing delay: every wait below ends
/// as soon as its condition holds.
const std::chrono::seconds kStepTimeout(20);

TrackerField RawField(const std::string& id, const std::string& name, const std::string& type) {
    TrackerField field;
    field.Id = id;
    field.Name = name;
    field.Type = type;
    return field;
}

/// The five fields the tracker serves: the ids of the differential run's Jira stand-in
/// (scripts/publish/lib/differential_jira.py). None is synthetic.
std::vector<TrackerField> TrackerFields() {
    return {RawField("summary", "Summary", "string"), RawField("status", "Status", "status"),
            RawField("issuetype", "Issue Type", "issuetype"), RawField("created", "Created", "datetime"),
            RawField("updated", "Updated", "datetime")};
}

/// What the command must list for those five fields: the tracker's own, then the two the app adds.
const char* const kSevenFields = "summary,status,issuetype,created,updated,history,comments";

/// A Jira backend whose catalog fetch can be held on a gate (once), and can fail like a tracker that is unreachable.
class HeldCatalogBackend : public smatchet_tests::FakeTrackerClient {
  public:
    HeldCatalogBackend()
        : FakeTrackerClient("Jira"), entered_(enteredPromise_.get_future()),
          gate_(releasePromise_.get_future().share()) {
        TrackerFieldCatalogResult catalog;
        catalog.Fields = TrackerFields();
        SetFieldCatalogResult(catalog);
    }
    ~HeldCatalogBackend() override { Release(); }

    std::atomic<bool> Fail{false};

    /// The next catalog fetch announces itself and then waits for Release().
    void HoldNextFetch() { hold_.store(true); }

    /// Blocks until the held fetch is inside the tracker call. False when it did not get there in time.
    bool WaitUntilFetchEntered() { return entered_.wait_for(kStepTimeout) == std::future_status::ready; }

    void Release() {
        if (!released_.exchange(true)) {
            releasePromise_.set_value();
        }
    }

    int Fetches() const { return fetches_.load(); }

    std::string ExtractProjectFromQuery(const std::string& query) const override {
        return JqlProjectScope::ExtractSingleProject(query);
    }

    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig& cfg,
                                                                      const std::string& projectKey) override {
        fetches_.fetch_add(1);
        if (hold_.exchange(false)) {
            enteredPromise_.set_value();
            gate_.wait();
        }
        if (Fail.load()) {
            return Result<TrackerFieldCatalogResult, TrackerError>::Err(
                TrackerErrorInvalidRequest("the tracker is unreachable"));
        }
        return FakeTrackerClient::FetchFieldCatalog(cfg, projectKey);
    }

  private:
    std::promise<void> enteredPromise_;
    std::promise<void> releasePromise_;
    std::future<void> entered_;
    std::shared_future<void> gate_;
    std::atomic<bool> hold_{false};
    std::atomic<bool> released_{false};
    std::atomic<int> fetches_{0};
};

/// A Jira profile's configuration on one site.
TrackerConfig JiraConfig() {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://acme.atlassian.net";
    return cfg;
}

/// One run of the app: the headless controller with the default pane's Jira backend installed, as its first sync
/// installs it. Leaving scope releases a fetch still held before the controller joins its workers, so a failed
/// REQUIRE never blocks in that join.
struct JiraSession {
    AppController App;
    HeldCatalogBackend* Backend = nullptr; ///< owned by App

    explicit JiraSession(const TrackerConfig& cfg) {
        std::unique_ptr<HeldCatalogBackend> backend = std::make_unique<HeldCatalogBackend>();
        Backend = backend.get();
        GridContextDepsAdapter adapter(App);
        adapter.SetBackend(std::move(backend), smatchet::cache_keys::TrackerCacheBackendKey(cfg));
    }
    ~JiraSession() {
        Backend->Release();
        (void)App.FlushFieldCatalogSnapshotIo(); // a queued snapshot save must not outlive the case's temp dir
    }
    JiraSession(const JiraSession&) = delete;
    JiraSession& operator=(const JiraSession&) = delete;
};

/// What `fields.list_available` answered: the listed ids in order, joined with commas, and `data.total`.
struct FieldListAnswer {
    std::string Ids;
    int Total = -1;
};

/// Sends `fields.list_available` through the command registry, as the CLI and the MCP server do.
FieldListAnswer ListAvailableFields(AppController& app) {
    CommandRegistry registry;
    smatchet::cmd::RegisterFieldsCommands(registry, app);
    CommandContext ctx;
    ctx.Source = smatchet::cmd::CommandSource::Mcp;
    const CommandResult result = registry.Dispatch("fields.list_available", nlohmann::json::object(), ctx);
    REQUIRE(result.Ok);
    REQUIRE(result.Data != nullptr);
    const nlohmann::json& data = *result.Data;
    REQUIRE(data.contains("items"));
    REQUIRE(data["items"].is_array());
    FieldListAnswer answer;
    for (const nlohmann::json& item : data["items"]) {
        if (!answer.Ids.empty()) {
            answer.Ids += ',';
        }
        answer.Ids += item.value("id", std::string("<no id>"));
    }
    answer.Total = data.value("total", -1);
    return answer;
}

/// The command lists exactly the tracker's five fields plus History and Comments, and counts seven.
void CheckSevenFields(AppController& app) {
    const FieldListAnswer answer = ListAvailableFields(app);
    CHECK(answer.Ids == std::string(kSevenFields));
    CHECK(answer.Total == 7);
}

/// The focused grid's catalog fetch landing for `project` ("" = unscoped), applied on the UI thread as production
/// applies it: the tracker's list as fetched goes in, and the apply corrects it.
void LandGridCatalog(AppController& app, const TrackerConfig& cfg, const std::string& project) {
    REQUIRE(app.ApplyGridFieldCatalogResult(app.LatchGridCatalogFetch(), cfg, project, TrackerFields(), {}, {},
                                            std::string(), false));
}

/// Runs `step` on this thread, the UI thread of the case, until `done` holds. False when it did not hold in time.
template <typename Done, typename Step> bool RunUntil(Done done, Step step) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + kStepTimeout;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        step();
        std::this_thread::yield(); // the condition is set by a worker: let it run
    }
    return true;
}

/// Runs the main-thread queue until the default pane's own catalog fetch has been applied or dropped.
void SettlePaneFetch(AppController& app) {
    REQUIRE(RunUntil([&app]() { return !app.GetPaneCatalogFetchStatus(kDefaultPane).InFlight; },
                     [&app]() { smatchet_tests::DrainAll(app.mainThreadDispatcher); }));
}

/// Starts the default pane's own catalog fetch for its view, held inside the tracker call.
void StartHeldPaneFetch(JiraSession& session, const TrackerConfig& cfg) {
    session.Backend->HoldNextFetch();
    session.App.KickPaneCatalogFetchForTest(kDefaultPane, cfg, kViewQuery);
    REQUIRE(session.Backend->WaitUntilFetchEntered());
    REQUIRE(session.App.GetPaneCatalogFetchStatus(kDefaultPane).InFlight);
}

/// Starts the startup restore of the saved catalog as InitFieldCatalog does: the latch, then the read on a worker.
/// Nothing is installed until FinishStartupRestore polls it.
void StartStartupRestore(AppController& app, const TrackerConfig& cfg) {
    app.LaunchStartupCatalogRestoreForTest(cfg, "Jira");
}

/// Polls the started startup restore, as the frame loop does, until its UI-thread install has run.
void FinishStartupRestore(AppController& app) {
    REQUIRE(RunUntil([&app]() { return !app.IsStartupCatalogRestorePending(); },
                     [&app]() { app.PollStartupCatalogRestore(); }));
}

/// The first session of a profile: the grid's unscoped catalog lands and is saved as the offline snapshot, which
/// production saves as fetched (uncorrected).
void RunFirstSession(const TrackerConfig& cfg) {
    JiraSession first(cfg);
    LandGridCatalog(first.App, cfg, std::string());
    CheckSevenFields(first.App);
    REQUIRE(first.App.FlushFieldCatalogSnapshotIo());
}

} // namespace

TEST_CASE("fields.list_available on Jira keeps History and Comments when the default pane's own catalog lands last") {
    smatchet_tests::TestEnvGuard env;
    const TrackerConfig cfg = JiraConfig();
    JiraSession session(cfg);
    AppController& app = session.App;
    REQUIRE(ListAvailableFields(app).Total == 0); // nothing loaded yet: every field below comes from a catalog load

    SUBCASE("over a catalog that was loaded before the pane fetch started") {
        LandGridCatalog(app, cfg, std::string());
        CheckSevenFields(app);

        // The unscoped catalog does not answer the view's project, so the pane fetches its own and replaces it.
        StartHeldPaneFetch(session, cfg);
        CheckSevenFields(app);
        session.Backend->Release();
        SettlePaneFetch(app);

        CHECK(app.GetFieldCatalogProjectKey() == kViewProject); // the pane's result did replace the catalog
        CheckSevenFields(app);
    }

    SUBCASE("over a grid catalog of another scope that landed while the pane fetch was out") {
        // The order the published builds lost the fields in: the pane fetch starts with nothing loaded, the grid's
        // catalog lands, and the pane's result arrives last.
        StartHeldPaneFetch(session, cfg);
        LandGridCatalog(app, cfg, std::string());
        CheckSevenFields(app);
        session.Backend->Release();
        SettlePaneFetch(app);

        CHECK(app.GetFieldCatalogProjectKey() == kViewProject); // the pane's result did replace the catalog
        CheckSevenFields(app);
    }

    SUBCASE("and when the grid catalog already answers the pane's scope, the pane's result is dropped") {
        StartHeldPaneFetch(session, cfg);
        LandGridCatalog(app, cfg, kViewProject);
        CheckSevenFields(app);
        // Every catalog write publishes a new list, so the same list afterwards means nothing was written.
        const std::shared_ptr<const std::vector<TrackerField>> gridCatalog = app.GetAvailableFields();
        session.Backend->Release();
        SettlePaneFetch(app);

        CHECK(app.GetAvailableFields() == gridCatalog); // dropped: the grid's list is still the published one
        CHECK(session.Backend->Fetches() == 1);         // and not fetched again
        CHECK(app.GetFieldCatalogProjectKey() == kViewProject);
        CheckSevenFields(app);
    }
}

TEST_CASE("fields.list_available on Jira keeps History and Comments after a restart and the pane fetch after it") {
    smatchet_tests::TestEnvGuard env;
    const TrackerConfig cfg = JiraConfig();
    RunFirstSession(cfg);

    JiraSession second(cfg);
    AppController& app = second.App;
    REQUIRE(ListAvailableFields(app).Total == 0); // a new process: the catalog is not in memory

    SUBCASE("the saved catalog is restored, then the pane's live fetch replaces it") {
        StartStartupRestore(app, cfg);
        FinishStartupRestore(app);
        CheckSevenFields(app);

        StartHeldPaneFetch(second, cfg);
        CheckSevenFields(app);
        second.Backend->Release();
        SettlePaneFetch(app);

        CHECK(app.GetFieldCatalogProjectKey() == kViewProject); // the pane's result did replace the restored one
        CheckSevenFields(app);
    }

    SUBCASE("offline, the pane's failed fetch restores the saved catalog before the startup restore installs") {
        second.Backend->Fail.store(true);
        StartStartupRestore(app, cfg);
        StartHeldPaneFetch(second, cfg);
        second.Backend->Release();
        SettlePaneFetch(app);
        CheckSevenFields(app); // the pane's fallback to the saved copy, corrected on its worker

        const std::shared_ptr<const std::vector<TrackerField>> paneCatalog = app.GetAvailableFields();
        FinishStartupRestore(app);
        CHECK(app.GetAvailableFields() == paneCatalog); // it found a catalog in place and installed nothing
        CheckSevenFields(app);
    }

    SUBCASE("offline, the grid's failed fetch restores the saved catalog") {
        // Nothing is in memory, so the failure reads the saved copy on a worker and installs it from the main-thread
        // queue: wait for the read, then run the install.
        CHECK_FALSE(app.ApplyGridFieldCatalogResult(app.LatchGridCatalogFetch(), cfg, std::string(), {}, {}, {},
                                                    "the tracker is unreachable", true));
        REQUIRE(app.FlushFieldCatalogSnapshotIo());
        smatchet_tests::DrainAll(app.mainThreadDispatcher);
        CheckSevenFields(app);
    }
}
