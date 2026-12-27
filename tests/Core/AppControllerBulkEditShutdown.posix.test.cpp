// ticket.set_field_bulk at quit, over the real headless AppController (a full Initialize over a fake tracker and a
// temp-dir cache file). Linked into SmatchetCommandsTests.
//
// #2698: the host calls BeginClosing before PluginHost::OnStop joins the MCP pool, and from then on IsShuttingDown is
// true. So an MCP bulk call that is still running queues its remaining rows offline instead of sending them, and the
// quit does not wait on their round-trips.
//
// #2700: a palette / Lua-action bulk job runs on a LaunchBackgroundTask worker. If the quit destroys that task before
// its body runs, the task's LaunchClaim hands the rows to the controller, and ~AppController queues them after the
// worker join. They replay on the next start instead of being dropped unseen.
//
// The rows are read back from the cache file after the controller is gone, which is what the next start sees.

#include <doctest/doctest.h>

#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"
#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h"

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IAppThreading.h"
#include "ConfigManager.h"
#include "Interfaces/IAppTicketMutations.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandResult;
using smatchet::cmd::CommandSource;

namespace {

constexpr const char* kFieldId = "customfield_10042";

struct TempDb {
    std::string Path;
    explicit TempDb(const char* name) { Path = ConfigManager::GetUserDataDirectory() + name; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
    TempDb(const TempDb&) = delete;
    TempDb& operator=(const TempDb&) = delete;
};

/// Hands the controller fake trackers and keeps a pointer to each, so a test can count the field updates sent. The
/// clients are owned by the controller: read them only while it is alive.
class CountingBackendFactory : public ITrackerBackendFactory {
  public:
    std::unique_ptr<ITrackerBackend> Create(const std::string&, const TrackerConfig&) override {
        auto client = std::unique_ptr<smatchet_tests::FakeTrackerClient>(new smatchet_tests::FakeTrackerClient());
        std::lock_guard<std::mutex> lock(mu_);
        client->BulkLimits = BulkLimits;
        client->OnBulkUpdate = OnBulkUpdate;
        clients_.push_back(client.get());
        return std::unique_ptr<ITrackerBackend>(std::move(client));
    }
    /// Given to every client created after they are set.
    TrackerBulkLimits BulkLimits;
    std::function<std::vector<TrackerBulkRowResult>(const std::vector<std::string>&, const std::function<bool()>&)>
        OnBulkUpdate;
    std::size_t BulkRequestsSent() const {
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t n = 0;
        for (const smatchet_tests::FakeTrackerClient* c : clients_) {
            n += c->BulkUpdateCalls.size();
        }
        return n;
    }
    std::size_t UpdatesSent() const {
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t n = 0;
        for (const smatchet_tests::FakeTrackerClient* c : clients_) {
            n += c->UpdateIssueFieldsCallCount();
        }
        return n;
    }

  private:
    mutable std::mutex mu_;
    std::vector<const smatchet_tests::FakeTrackerClient*> clients_;
};

/// Gives the focused pane a catalog with one text field.
void SetNotesCatalog(AppController& app) {
    TrackerField notes;
    notes.Id = kFieldId;
    notes.Name = "Notes";
    notes.Family = TrackerFieldFamily::Text;
    app.SetFieldCatalog({notes}, {}, std::string());
    REQUIRE(app.FindFieldSnapshotById(kFieldId));
}

/// A controller initialized over a fake tracker and a temp cache file, with one text field in its catalog.
std::unique_ptr<AppController> MakeApp(
    const std::string& dbPath, CountingBackendFactory*& factory,
    const std::function<void(CountingBackendFactory&)>& configure = std::function<void(CountingBackendFactory&)>()) {
    auto app = std::unique_ptr<AppController>(new AppController());
    auto owned = std::unique_ptr<CountingBackendFactory>(new CountingBackendFactory());
    if (configure) {
        configure(*owned);
    }
    factory = owned.get();
    app->SetBackendFactory(std::move(owned));
    app->SetLegacyCacheImportEnabled(false);
    app->Initialize(dbPath, "Jira");
    REQUIRE(app->WaitForLocalCacheOpen(std::chrono::seconds(20)));
    SetNotesCatalog(*app);
    return app;
}

/// A second Jira pane "p" with a fake tracker and the text field, in focus.
GridLiveContext* OpenJiraPane(AppController& app) {
    GridLiveContext* const pane = app.EnsurePaneContextLive("p", "Jira");
    REQUIRE(pane != nullptr);
    pane->InstallBackend(std::make_shared<smatchet_tests::FakeTrackerClient>(), "Jira");
    app.SetFocusedPane("p");
    SetNotesCatalog(app);
    return pane;
}

/// Makes the pane show these tickets (id, field values). A field that is not named is one the row does not hold.
void ShowTickets(GridLiveContext& pane,
                 const std::vector<std::pair<std::string, std::unordered_map<std::string, std::string>>>& tickets) {
    std::lock_guard<std::mutex> lock(pane.activeTicketsMutex_);
    pane.ActiveTickets.clear();
    for (const std::pair<std::string, std::unordered_map<std::string, std::string>>& one : tickets) {
        CachedTicket ticket;
        ticket.id = one.first;
        ticket.fieldValues = one.second;
        pane.ActiveTickets.push_back(ticket);
    }
    pane.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(pane.ActiveTickets);
}

/// The queued field edits a new start would replay, oldest first.
std::vector<std::string> QueuedIssueIds(const std::string& dbPath) {
    LocalCacheManager reopened(dbPath);
    std::vector<std::string> ids;
    for (const PendingFieldEditRecord& r : reopened.LoadPendingFieldEdits()) {
        CHECK(r.FieldId == kFieldId);
        ids.push_back(r.IssueKey);
    }
    return ids;
}

nlohmann::json BulkArgs() {
    return {{"ids", nlohmann::json::array({"PROJ-1", "PROJ-2", "PROJ-3"})}, {"field", kFieldId}, {"value", "late"}};
}

CommandContext ConfirmedCtx(IAppThreading& threading) {
    CommandContext ctx;
    ctx.Source = CommandSource::Cli;
    ctx.ConfirmedDestructive = true;
    ctx.Threading = &threading;
    return ctx;
}

// An MCP pool thread: the command is not on the UI thread, so the bulk call runs its rows inline.
struct McpPoolThreading : IAppThreading {
    bool IsOnUiThread() const override { return false; }
    void PostToMainThread(std::function<void()>) override {}
    void LaunchBackgroundTask(std::function<void()> task) override { task(); }
};

// The UI thread of a running app, as the palette and a Lua ticket action see it. What becomes of a launched task is
// the test's choice: `Hold` keeps it so the test can destroy it unrun (a quit that came first: the worker skips the
// body), `Run` runs it on a joined thread, `Throw` fails the launch.
struct PaletteThreading : IAppThreading {
    enum class Launch { Hold, Run, Throw };
    Launch Mode = Launch::Hold;
    std::function<void()> Held;
    std::vector<std::thread> Workers;

    ~PaletteThreading() override { JoinWorkers(); }
    bool IsOnUiThread() const override { return true; }
    bool HasFrameLoop() const override { return true; }
    void PostToMainThread(std::function<void()>) override {} // the totals toast: no frame drains it here
    void LaunchBackgroundTask(std::function<void()> task) override {
        if (Mode == Launch::Throw) {
            throw std::runtime_error("no thread");
        }
        if (Mode == Launch::Run) {
            Workers.emplace_back(std::move(task));
            return;
        }
        Held = std::move(task);
    }
    void JoinWorkers() {
        for (std::thread& w : Workers) {
            if (w.joinable()) {
                w.join();
            }
        }
        Workers.clear();
    }
};

} // namespace

TEST_CASE("AppController::BeginClosing turns IsShuttingDown on before the host joins the plugin workers (#2698)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::atomic<bool> workerSawClosing{false};
    std::atomic<bool> workerRan{false};
    {
        AppController app;
        CHECK_FALSE(app.IsShuttingDown());
        CHECK(app.AcceptsPosts());
        app.BeginClosing();
        CHECK(app.IsShuttingDown());
        CHECK_FALSE(app.AcceptsPosts()); // the dispatcher's queued tasks are released, as the hosts did before
        app.BeginClosing();              // idempotent
        CHECK(app.IsShuttingDown());
        // The pool still runs and joins its workers: closing stops sends, not the work that queues them.
        app.LaunchBackgroundTask([&app, &workerSawClosing, &workerRan]() {
            workerSawClosing.store(app.IsShuttingDown());
            workerRan.store(true);
        });
        // Wait for the body: a worker that first runs after ~AppController sets its own flag skips it (#2700).
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!workerRan.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        REQUIRE(workerRan.load());
    } // ~AppController joins the task
    CHECK(workerSawClosing.load());
}

TEST_CASE("an MCP ticket.set_field_bulk still running when the app starts closing queues its rows, sending none "
          "(#2698)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_closing_mcp.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        McpPoolThreading pool;

        app->BeginClosing(); // the host's step before PluginHost::OnStop joins the MCP pool
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", BulkArgs(), ConfirmedCtx(pool));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["queued"] == 3);
        CHECK((*r.Data)["saved"] == 0);
        CHECK((*r.Data)["failed"] == 0);
        CHECK(factory->UpdatesSent() == 0);
    }
    CHECK(QueuedIssueIds(db.Path) == std::vector<std::string>{"PROJ-1", "PROJ-2", "PROJ-3"});
}

TEST_CASE("a tracker with bulk requests: an app that is closing sends none and queues every row") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_request_closing.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory, [](CountingBackendFactory& f) {
            f.BulkLimits.MinRows = 2;
            f.BulkLimits.MaxRows = 50;
        });
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        McpPoolThreading pool;
        app->BeginClosing();
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", BulkArgs(), ConfirmedCtx(pool));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["queued"] == 3);
        CHECK(factory->BulkRequestsSent() == 0);
        CHECK(factory->UpdatesSent() == 0);
    }
    CHECK(QueuedIssueIds(db.Path) == std::vector<std::string>{"PROJ-1", "PROJ-2", "PROJ-3"});
}

TEST_CASE("a bulk edit queued offline keeps each ticket's own value as its conflict base") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_request_bases.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        GridLiveContext* const pane = OpenJiraPane(*app);
        // Not the order of the edit. PROJ-2's view did not ask for the field: its value is unknown, not blank.
        ShowTickets(
            *pane,
            {{"PROJ-3", {{kFieldId, "before PROJ-3"}}}, {"PROJ-1", {{kFieldId, "before PROJ-1"}}}, {"PROJ-2", {}}});
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        McpPoolThreading pool;
        app->BeginClosing();
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", BulkArgs(), ConfirmedCtx(pool));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["queued"] == 3);
    }
    LocalCacheManager reopened(db.Path);
    const std::vector<PendingFieldEditRecord> queued = reopened.LoadPendingFieldEdits();
    REQUIRE(queued.size() == 3);
    for (const PendingFieldEditRecord& record : queued) {
        const bool known = record.IssueKey != "PROJ-2";
        CHECK(record.HasOriginalValue == known);
        CHECK(record.OriginalValue == (known ? "before " + record.IssueKey : std::string()));
    }
}

TEST_CASE("a late row of a bulk edit takes the ticket's current estimate along, and keeps its conflict base") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_request_refresh.sqlite");
    const auto tickets = [](const char* original, const char* remaining) {
        return std::unordered_map<std::string, std::string>{{"timeoriginalestimate", original},
                                                            {"timeestimate", remaining}};
    };
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory); // no bulk request: one row after the other
        GridLiveContext* const pane = OpenJiraPane(*app);
        ShowTickets(
            *pane, {{"PROJ-1", tickets("2d", "1d")}, {"PROJ-2", tickets("2d", "1d")}, {"PROJ-3", tickets("2d", "1d")}});
        app->BeginClosing(); // queues, so that what would be sent can be read back
        TrackerField estimate;
        estimate.Id = "timeoriginalestimate";
        estimate.Family = TrackerFieldFamily::Text;
        app->SubmitFieldEditBatch(app->LatchPendingActionTarget(), estimate, {"5d"}, {"PROJ-1", "PROJ-2", "PROJ-3"},
                                  [pane, &tickets](std::size_t i, PendingActionSubmitResult&&) {
                                      if (i == 0) { // a sync: PROJ-2 changed, PROJ-3 left the view
                                          ShowTickets(*pane, {{"PROJ-2", tickets("4d", "3h")}});
                                      }
                                  });
    }
    LocalCacheManager reopened(db.Path);
    const std::vector<PendingFieldEditRecord> queued = reopened.LoadPendingFieldEdits();
    REQUIRE(queued.size() == 3);
    const char* const remaining[] = {"1d", "3h", "1d"};
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(nlohmann::json::parse(queued[i].FieldsPayloadJson)["timetracking"] ==
              nlohmann::json{{"originalEstimate", "5d"}, {"remainingEstimate", remaining[i]}});
        CHECK(queued[i].HasOriginalValue);
        CHECK(queued[i].OriginalValue == "2d");
    }
}

TEST_CASE("a quit while a bulk request is out queues only the rows without an answer, once each") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_request_quit_midway.sqlite");
    {
        AppController* running = nullptr;
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory, [&running](CountingBackendFactory& f) {
            f.BulkLimits.MinRows = 2;
            f.BulkLimits.MaxRows = 50;
            f.OnBulkUpdate = [&running](const std::vector<std::string>& ids, const std::function<bool()>& shouldStop) {
                running->BeginClosing(); // the request is out, and the answer covers the first issue only
                CHECK(shouldStop());
                std::vector<TrackerBulkRowResult> rows =
                    MakeTrackerBulkRows(ids, TrackerBulkRowState::Unknown, TrackerErrorTransport("no answer"));
                rows[0].State = TrackerBulkRowState::Applied;
                rows[0].Error = TrackerError::Ok();
                return rows;
            };
        });
        running = app.get();
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        McpPoolThreading pool;
        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", BulkArgs(), ConfirmedCtx(pool));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["saved"] == 1);
        CHECK((*r.Data)["queued"] == 2);
        CHECK((*r.Data)["unconfirmed"] == 0);
        CHECK(factory->BulkRequestsSent() == 1);
        CHECK(factory->UpdatesSent() == 0);
    }
    CHECK(QueuedIssueIds(db.Path) == std::vector<std::string>{"PROJ-2", "PROJ-3"});
}

TEST_CASE("a palette ticket.set_field_bulk whose task a quit destroyed unrun queues every row at shutdown (#2700)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_unrun_palette.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        PaletteThreading ui;

        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", BulkArgs(), ConfirmedCtx(ui));
        REQUIRE(r.Ok);
        CHECK((*r.Data)["started"] == true);
        CHECK((*r.Data)["rowCount"] == 3);
        REQUIRE(ui.Held);
        // The worker first runs after shutdown began, skips the body and destroys the task: it never ran.
        ui.Held = nullptr;
        CHECK(factory->UpdatesSent() == 0);
    } // ~AppController: join the workers, then queue the stashed rows
    CHECK(QueuedIssueIds(db.Path) == std::vector<std::string>{"PROJ-1", "PROJ-2", "PROJ-3"});
}

TEST_CASE("a palette ticket.set_field_bulk that runs leaves nothing for the shutdown to queue (#2700)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_ran_palette.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        PaletteThreading ui;
        ui.Mode = PaletteThreading::Launch::Run;

        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", BulkArgs(), ConfirmedCtx(ui));
        REQUIRE(r.Ok);
        ui.JoinWorkers();
        CHECK(factory->UpdatesSent() == 3); // sent online by the job itself
    }
    CHECK(QueuedIssueIds(db.Path).empty()); // the claim was taken: no row is queued a second time
}

TEST_CASE("a palette ticket.set_field_bulk whose launch fails reports it and leaves nothing to queue (#2700)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_launch_failed.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        PaletteThreading ui;
        ui.Mode = PaletteThreading::Launch::Throw;

        const CommandResult r = reg.Dispatch("ticket.set_field_bulk", BulkArgs(), ConfirmedCtx(ui));
        CHECK_FALSE(r.Ok);
        CHECK(r.Error.Message.find("could not start") != std::string::npos);
        CHECK(factory->UpdatesSent() == 0);
    }
    CHECK(QueuedIssueIds(db.Path).empty()); // the user was told nothing ran: the quit must not queue it anyway
}

TEST_CASE("an unrun field-edit job stashed on a controller with no field-edit service is logged at shutdown (#2700)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    // A never-initialized controller has no field-edit service, so the shutdown cannot queue the rows: it logs their
    // loss instead of crashing or dropping them unseen.
    Logger::Instance().Clear();
    {
        AppController app;
        UnrunFieldEditJob job;
        TrackerField field;
        field.Id = kFieldId;
        job.Field = std::make_shared<const TrackerField>(field);
        job.Rows.push_back(UnrunFieldEditRow{"PROJ-9", {"v"}});
        app.StashUnrunFieldEdits(std::move(job));
    }
    bool logged = false;
    for (const LogEntry& e : Logger::Instance().GetEntriesSnapshot()) {
        logged =
            logged || (e.level == LogLevel::Warn &&
                       e.message.find("no field-edit service; 0 unsent field edit(s) and 1 unrun job(s) are lost") !=
                           std::string::npos);
    }
    CHECK(logged);
    Logger::Instance().Clear();
}
