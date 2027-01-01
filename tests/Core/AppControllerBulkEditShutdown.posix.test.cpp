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
#include "BackendAuditTrail.h"
#include "CachedTicketTypes.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/SerialWorkLane.h"
#include "Commands/IAppThreading.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "Interfaces/IAppTicketMutations.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "MainThreadDispatcher.h"
#include "Persistence/FieldEditAuditSource.h"
#include "StagedCopyLeases.h"
#include "Sync/OfflineQueueTypes.h"
#include "Sync/PendingCreateHold.h"
#include "Sync/QueueCreateOfflineAsync.h"
#include "Sync/QueuedRowDiscards.h"
#include "Tracker/IssueDraft.h"
#include "TrackerError.h"
#include "TrackerFieldSchema.h"
#include "UnappliedFieldEdits.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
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
        client->EnableCollaboration(true);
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
    std::size_t CommentsSent() const { return Sum(&smatchet_tests::FakeTrackerClient::AddCommentCallCount); }
    std::size_t CreatesSent() const { return Sum(&smatchet_tests::FakeTrackerClient::CreateIssueCallCount); }

  private:
    std::size_t Sum(std::size_t (smatchet_tests::FakeTrackerClient::*count)() const) const {
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t n = 0;
        for (const smatchet_tests::FakeTrackerClient* c : clients_) {
            n += (c->*count)();
        }
        return n;
    }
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
std::unique_ptr<AppController>
MakeApp(const std::string& dbPath, CountingBackendFactory*& factory,
        const std::function<void(CountingBackendFactory&)>& configure = std::function<void(CountingBackendFactory&)>(),
        const char* tracker = "Jira") {
    auto app = std::unique_ptr<AppController>(new AppController());
    auto owned = std::unique_ptr<CountingBackendFactory>(new CountingBackendFactory());
    if (configure) {
        configure(*owned);
    }
    factory = owned.get();
    app->SetBackendFactory(std::move(owned));
    app->SetLegacyCacheImportEnabled(false);
    app->Initialize(dbPath, tracker);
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

TEST_CASE("a bulk edit builds on an edit of the same ticket that no frame has applied yet (#2826)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_after_unapplied.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    GridLiveContext* const pane = OpenJiraPane(*app);
    ShowTickets(*pane, {{"PROJ-1", {{kFieldId, "a"}}}});
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(kFieldId);
    REQUIRE(field);
    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    app->BeginClosing(); // a batch then queues its rows

    std::thread([&]() { // this thread, the UI thread, draws no frame between the two
        CHECK(app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"b"}).K ==
              PendingActionSubmitResult::Kind::Queued);
        app->SubmitFieldEditBatch(offline, *field, {"c"}, {"PROJ-1"},
                                  [](std::size_t, PendingActionSubmitResult&& result) {
                                      CHECK(result.K == PendingActionSubmitResult::Kind::Queued);
                                  });
    })
        .join();
    LocalCacheManager reopened(db.Path);
    const std::vector<PendingFieldEditRecord> rows = reopened.LoadPendingFieldEdits();
    REQUIRE(rows.size() == 2);
    CHECK(rows[1].OriginalValue == "b"); // "a" would conflict with the user's own first edit on replay
}

TEST_CASE("an edit whose grid update is dropped from a full queue does not go into later edits") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("unapplied_dropped.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    GridLiveContext* const pane = OpenJiraPane(*app);
    ShowTickets(*pane, {{"PROJ-1", {{kFieldId, "a"}}}});
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(kFieldId);
    REQUIRE(field);
    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    const auto shown = [&]() {
        CachedTicket ticket;
        ticket.id = "PROJ-1";
        ticket.fieldValues[kFieldId] = "synced";
        app->AddUnappliedFieldEdits(offline, ticket);
        return ticket.GetFieldValue(kFieldId);
    };

    std::thread([&]() { // no frame runs, so its update waits in the queue
        CHECK(app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"b"}).K ==
              PendingActionSubmitResult::Kind::Queued);
    })
        .join();
    CHECK(shown() == "b");
    for (std::size_t i = 0; i < std::size_t{MainThreadDispatcher::kMaxCompletionQueueSize}; ++i) {
        app->PostCompletionToMainThread([]() {});
    }
    CHECK(shown() == "synced");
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

TEST_CASE("a late row of a bulk edit takes along an estimate that no frame has applied yet") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("bulk_refresh_unapplied.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    GridLiveContext* const pane = OpenJiraPane(*app);
    const std::unordered_map<std::string, std::string> estimates = {{"timeoriginalestimate", "2d"},
                                                                    {"timeestimate", "1d"}};
    ShowTickets(*pane, {{"PROJ-1", estimates}, {"PROJ-2", estimates}});
    app->BeginClosing(); // queues, so that what would be sent can be read back
    TrackerField original;
    original.Id = "timeoriginalestimate";
    original.Family = TrackerFieldFamily::Text;
    TrackerField remaining = original;
    remaining.Id = "timeestimate";
    const PendingActionTarget target = app->LatchPendingActionTarget();
    app->SubmitFieldEditBatch(
        target, original, {"5d"}, {"PROJ-1", "PROJ-2"}, [&](std::size_t i, PendingActionSubmitResult&&) {
            if (i == 0) { // a script on a worker; this thread, the UI thread, draws no frame
                std::thread([&]() { app->QueueFieldEditWithoutSending(target, "PROJ-2", remaining, {"3h"}); }).join();
            }
        });
    LocalCacheManager reopened(db.Path);
    const std::vector<PendingFieldEditRecord> queued = reopened.LoadPendingFieldEdits();
    REQUIRE(queued.size() == 3);
    CHECK(queued[2].FieldId == "timeoriginalestimate");
    CHECK(nlohmann::json::parse(queued[2].FieldsPayloadJson)["timetracking"]["remainingEstimate"] == "3h");
}

TEST_CASE("a GitHub write that waited while the site changed is queued, not sent to the new site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("site_changed.sqlite");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    cfg.GitHubBaseUrl = "https://api.github.com";
    ConfigManager::Save(cfg);
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory, nullptr, "GitHub");
    PendingActionTarget target = app->LatchPendingActionTarget();
    target.Connectivity = TrackerConnectivityState::AuthenticatedReachable;
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(kFieldId);
    REQUIRE(field);
    IssueDraft draft;
    draft.ProjectKey = "octo/one";
    draft.IssueTypeId = draft.IssueTypeName = "issue";
    draft.FieldValues["summary"] = "New";

    const auto sends = [&]() {
        CHECK(app->SubmitFieldEditOrQueue(target, "octo/one#1", *field, {"v"}).K ==
              PendingActionSubmitResult::Kind::Sent);
        CHECK(app->SubmitOrQueueComment(target, "octo/one#1", "hi").K == PendingActionSubmitResult::Kind::Sent);
        CHECK(app->CreateOrQueueIssueAsync(draft).get().QueuedOfflineId <= 0);
        CHECK(factory->UpdatesSent() == 1);
        CHECK(factory->CommentsSent() == 1);
        CHECK(factory->CreatesSent() == 1);
    };
    SUBCASE("the same site: sent") { sends(); }
    SUBCASE("only the default repo changed: sent, because the issue and the create name theirs") {
        cfg.GitHubRepo = "two";
        ConfigManager::Save(cfg);
        sends();
    }
    SUBCASE("another host: queued") {
        cfg.GitHubBaseUrl = "https://github.example.com/api/v3";
        ConfigManager::Save(cfg); // the pane still has the client of the first host
        const PendingActionSubmitResult edit = app->SubmitFieldEditOrQueue(target, "octo/one#1", *field, {"v"});
        CHECK(edit.K == PendingActionSubmitResult::Kind::Queued);
        CHECK(edit.HeldForSite); // so the toast does not say that the tracker is unreachable
        const PendingActionSubmitResult comment = app->SubmitOrQueueComment(target, "octo/one#1", "hi");
        CHECK(comment.K == PendingActionSubmitResult::Kind::Queued);
        CHECK(comment.HeldForSite);
        const IssueCreateResult create = app->CreateOrQueueIssueAsync(draft).get();
        CHECK(create.QueuedOfflineId > 0);
        CHECK(create.HeldForSite);
        CHECK_FALSE(create.HeldForAccount);
        const IssueCreateResult unqueued = app->CreateIssueAsync(draft).get(); // what a script's create gets
        CHECK_FALSE(unqueued.Ok);
        CHECK(unqueued.QueuedOfflineId == 0);
        CHECK(unqueued.Error.find("Not created") == 0);

        // Its files stay leased, and the lease is a full one: a deletion that was under way is over by then.
        smatchet::staging::StagedCopyLeases& leases = GridContextDepsAdapter(*app).StagedLeases();
        const auto isLeased = [&leases](const std::string& id) {
            std::set<std::string> leased;
            leases.AddLeased(leased);
            return leased.count(id) != 0;
        };
        StagedAttachment file;
        file.StagedId = std::string(32, 'a');
        file.FileName = "a.png";
        draft.StagedAttachments.push_back(file);
        {
            std::unique_lock<std::mutex> deletion = leases.LockForDeletion();
            std::future<IssueCreateResult> waiting = app->CreateIssueAsync(draft);
            CHECK(isLeased(file.StagedId));
            // Long enough for a create that does not wait to be seen; a slow machine only makes the check weaker.
            CHECK(waiting.wait_for(std::chrono::milliseconds(200)) == std::future_status::timeout);
            deletion.unlock();
            const IssueCreateResult held = waiting.get();
            CHECK(held.HeldForSite);
            CHECK(isLeased(file.StagedId));
        }
        CHECK_FALSE(isLeased(file.StagedId));
        CHECK(factory->UpdatesSent() == 0);
        CHECK(factory->CommentsSent() == 0);
        CHECK(factory->CreatesSent() == 0);
        LocalCacheManager reopened(db.Path);
        REQUIRE(reopened.LoadPendingFieldEdits().size() == 1);
        REQUIRE(reopened.LoadPendingActions().size() == 1);
        REQUIRE(reopened.LoadPendingCreates().size() == 1);
        CHECK(reopened.LoadPendingFieldEdits()[0].BackendKey == target.BackendKey); // waits for the first host
        CHECK(reopened.LoadPendingActions()[0].BackendKey == target.BackendKey);
        CHECK(reopened.LoadPendingCreates()[0].BackendKey == target.BackendKey);
    }
}

namespace {

/// Refuses a create without sending it, as the GitHub client does when it finds another server in the settings.
class RefusingClient : public smatchet_tests::FakeTrackerClient {
  public:
    std::function<void()> BeforeRefusal;
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json&) override {
        if (BeforeRefusal) {
            BeforeRefusal();
        }
        return Result<std::string, TrackerError>::Err(TrackerErrorTransportNotSent("nothing was sent"));
    }
};

} // namespace

TEST_CASE("a create the client did not send says whether it waits for the settings or for the tracker") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("create_refused.sqlite");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    cfg.GitHubBaseUrl = "https://api.github.com";
    ConfigManager::Save(cfg);
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory, nullptr, "GitHub");
    std::unique_ptr<RefusingClient> client = std::make_unique<RefusingClient>();
    bool otherSite = false;
    SUBCASE("the settings changed after the first check") {
        otherSite = true;
        client->BeforeRefusal = [cfg]() mutable {
            cfg.GitHubBaseUrl = "https://github.example.com/api/v3";
            ConfigManager::Save(cfg);
        };
    }
    SUBCASE("the tracker could not be reached") {}
    GridContextDepsAdapter(*app).SetBackend(std::move(client));
    IssueDraft draft;
    draft.ProjectKey = "octo/one";
    draft.IssueTypeId = draft.IssueTypeName = "issue";
    draft.FieldValues["summary"] = "New";
    const IssueCreateResult r = app->CreateOrQueueIssueAsync(draft).get();
    CHECK(r.QueuedOfflineId > 0);
    CHECK(r.HeldForSite == otherSite);
    CHECK_FALSE(r.HeldForAccount);
}

TEST_CASE("a draft that updates a GitHub issue waits when its Projects field would go to another owner's project") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("update_draft_owner.sqlite");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    ConfigManager::Save(cfg);
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory, nullptr, "GitHub");
    app->SetNoFrameLoop(true); // the replay below only counts
    IssueDraft draft;
    draft.ProjectKey = "octo/one";
    draft.ExistingIssueKey = "octo/one#1";
    draft.FieldValues["summary"] = "New";
    bool held = false;
    SUBCASE("no Projects field") {}
    SUBCASE("a Projects field") {
        draft.FieldValues["pv2.sprint"] = "Next";
        held = true;
    }
    SUBCASE("a Projects field in a draft that names the issue in its key field, as old rows do") {
        draft.ExistingIssueKey.clear();
        draft.FieldValues["key"] = "octo/one#1";
        draft.FieldValues["pv2.sprint"] = "Next";
        held = true;
    }
    SUBCASE("an empty Projects field, which an update does not send") { draft.FieldValues["pv2.sprint"] = " "; }
    LocalCacheManager other(db.Path);
    other.EnqueuePendingCreate(app->LatchPendingActionTarget().BackendKey, IssueDraftHelpers::ToJson(draft));
    CHECK(app->ReplayOfflineQueuesNow(true).Creates == 1);
    cfg.GitHubOwner = "other";
    ConfigManager::Save(cfg);
    CHECK(app->ReplayOfflineQueuesNow(true).Creates == (held ? 0 : 1));
    const IssueCreateResult r = app->CreateIssueAsync(draft).get();
    CHECK(r.HeldForSite == held);
    CHECK((r.Error.find("Not updated") == 0) == held);
    CHECK(factory->CreatesSent() == 0); // an update in either case
}

TEST_CASE("a draft saved to the queue by a click never holds up the thread that clicked (DAT-22)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("queue_create_async.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    IssueDraft draft;
    draft.ProjectKey = "PROJ";
    draft.FieldValues["summary"] = "New";
    draft.QueuedAccount = "first-account";
    const auto queued = [&db]() { return LocalCacheManager(db.Path).LoadPendingCreates(); };

    SUBCASE("another program uses the database") {
        SQLite::Database other(db.Path, SQLite::OPEN_READWRITE);
        other.exec("BEGIN IMMEDIATE");
        std::future<IssueCreateResult> saved = smatchet::QueueCreateOfflineAsync(*app, draft, "Jira@clicked.example");
        CHECK(saved.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
        other.exec("ROLLBACK");
        const IssueCreateResult r = saved.get();
        CHECK_FALSE(r.Ok);
        CHECK(r.QueuedAccount == "first-account");
        const std::vector<PendingCreate> rows = queued();
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].Id == r.QueuedOfflineId);
        CHECK(rows[0].BackendKey == "Jira@clicked.example");
        CHECK(rows[0].Payload.find("first-account") != std::string::npos);
    }
    SUBCASE("its files are leased until the row names them, also when the draft is closed meanwhile") {
        StagedAttachment file;
        file.StagedId = std::string(32, 'a');
        file.FileName = "a.png";
        draft.StagedAttachments.push_back(file);
        smatchet::staging::StagedCopyLeases& leases = GridContextDepsAdapter(*app).StagedLeases();
        const auto leased = [&leases] {
            std::set<std::string> out;
            leases.AddLeased(out);
            return out;
        };
        SQLite::Database other(db.Path, SQLite::OPEN_READWRITE);
        other.exec("BEGIN IMMEDIATE");
        std::future<IssueCreateResult> saved = smatchet::QueueCreateOfflineAsync(*app, draft, "Jira@clicked.example");
        CHECK(leased() == std::set<std::string>{file.StagedId});
        CHECK(saved.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
        CHECK(leased() == std::set<std::string>{file.StagedId});
        other.exec("ROLLBACK");
        CHECK(saved.get().QueuedOfflineId > 0);
        CHECK(leased().empty()); // or the replay of the saved row could not delete them
    }
    SUBCASE("without a key it is the pane's that had the focus at the click") {
        const std::string clicked = app->FocusedCacheBackendKey();
        REQUIRE_FALSE(clicked.empty());
        SQLite::Database other(db.Path, SQLite::OPEN_READWRITE);
        other.exec("BEGIN IMMEDIATE");
        std::future<IssueCreateResult> saved = smatchet::QueueCreateOfflineAsync(*app, draft, std::string());
        app->EnsurePaneContextLive("p", "Jira")
            ->InstallBackend(std::make_shared<smatchet_tests::FakeTrackerClient>(), "Jira@focused-later.example");
        app->SetFocusedPane("p");
        other.exec("ROLLBACK");
        CHECK(saved.get().QueuedOfflineId > 0);
        const std::vector<PendingCreate> rows = queued();
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].BackendKey == clicked);
    }
    SUBCASE("a refusal names its reason, and the draft can be saved again") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.ReadOnlyMode = true;
        ConfigManager::Save(cfg);
        const IssueCreateResult r = smatchet::QueueCreateOfflineAsync(*app, draft, "Jira@clicked.example").get();
        CHECK(r.QueuedOfflineId <= 0);
        CHECK(r.Error.find("Read-only") != std::string::npos);
        CHECK(IsOfflineQueueableFailure(r));
        CHECK(queued().empty());
    }
    SUBCASE("a text that cannot be stored is a failed save, not a create that may have happened") {
        draft.FieldValues["summary"] = "\xff";
        const IssueCreateResult r = smatchet::QueueCreateOfflineAsync(*app, draft, "Jira@clicked.example").get();
        CHECK(r.QueuedOfflineId <= 0);
        CHECK_FALSE(r.Error.empty());
        CHECK_FALSE(IsAmbiguousCreateFailure(r));
        CHECK(IsOfflineQueueableFailure(r));
        CHECK(queued().empty());
    }
    SUBCASE("a quit still settles it") {
        app->BeginClosing();
        std::future<IssueCreateResult> saved = smatchet::QueueCreateOfflineAsync(*app, draft, "Jira@clicked.example");
        app.reset();
        const IssueCreateResult r = saved.get();
        CHECK((r.QueuedOfflineId > 0) == (queued().size() == 1u)); // saved or said not to be, never lost silently
        CHECK((r.QueuedOfflineId > 0 || r.NotStarted || !r.Error.empty()));
    }
}

TEST_CASE("a Linear create that is held keeps the account it was made with, so it goes out after a switch back") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("held_team_id_create.sqlite");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamId = "3f2504e0-4f89-41d3-9a0c-0305e82c3301";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_workspace";
    ConfigManager::Save(cfg);
    const TrackerConfig first = cfg;
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory, nullptr, "Linear");
    const PendingActionTarget latched = app->LatchPendingActionTarget();
    IssueDraft draft;
    draft.ProjectKey = "ENG";
    draft.QueuedAccount = latched.QueuedAccount;
    cfg.LinearTeamId = "9b2504e0-4f89-41d3-9a0c-0305e82c3302";
    cfg.LinearTeamKey = "OPS";
    cfg.LinearApiKey = "lin_api_second_workspace";
    ConfigManager::Save(cfg);
    std::string refusal;
    REQUIRE(app->QueueCreateOffline(draft, latched.BackendKey, refusal) > 0);
    LocalCacheManager reopened(db.Path);
    const std::vector<PendingCreate> rows = reopened.LoadPendingCreates();
    REQUIRE(rows.size() == 1);
    IssueDraft queued;
    std::string error;
    REQUIRE(IssueDraftHelpers::FromJson(rows[0].Payload, queued, error));
    using smatchet::cache_keys::QueuedWriteHoldReason;
    CHECK_FALSE(QueuedWriteHoldReason(cfg, rows[0].BackendKey, queued.QueuedAccount).empty());
    CHECK(QueuedWriteHoldReason(first, rows[0].BackendKey, queued.QueuedAccount).empty());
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

TEST_CASE("a comment and a create a quit destroyed unrun are in the offline queue on the next start (#2826, #3093)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("writes_unrun_palette.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        PaletteThreading ui;

        REQUIRE(
            reg.Dispatch("ticket.set_field", {{"id", "PROJ-1"}, {"field", kFieldId}, {"value", "v"}}, ConfirmedCtx(ui))
                .Ok);
        ui.Held = nullptr;
        REQUIRE(reg.Dispatch("ticket.add_comment", {{"id", "PROJ-1"}, {"body", "hi"}}, ConfirmedCtx(ui)).Ok);
        ui.Held = nullptr;
        REQUIRE(reg.Dispatch("ticket.create", {{"projectKey", "PROJ"}, {"summary", "s"}, {"offline", true}},
                             ConfirmedCtx(ui))
                    .Ok);
        ui.Held = nullptr;
    }
    CHECK(QueuedIssueIds(db.Path) == std::vector<std::string>{"PROJ-1"});
    LocalCacheManager reopened(db.Path);
    CHECK(reopened.LoadPendingCreates().size() == 1);
    CHECK(reopened.LoadPendingActions().size() == 1);
}

TEST_CASE("a live create the quit drops before it starts is in the offline queue on the next start (#3093)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("live_create_unrun.sqlite");
    CommandResult answer;
    CommandRegistry reg;
    McpPoolThreading pool;
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        AppController* const raw = app.get();
        // A worker the quit joins. It creates only once the quit drops new tasks, so the create never starts.
        std::atomic<bool> started{false};
        app->LaunchBackgroundTask([raw, &reg, &pool, &answer, &started]() {
            started.store(true);
            const auto dropsNewTasks = [raw]() {
                const auto ran = std::make_shared<std::atomic<bool>>(false);
                raw->LaunchBackgroundTask([ran]() { ran->store(true); });
                while (ran.use_count() > 1) {
                    std::this_thread::yield(); // the probe is running or about to
                }
                std::atomic_thread_fence(std::memory_order_acquire); // use_count() is a relaxed read
                return !ran->load();
            };
            while (!dropsNewTasks()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            answer = reg.Dispatch("ticket.create", {{"projectKey", "PROJ"}, {"summary", "s"}}, ConfirmedCtx(pool));
        });
        while (!started.load()) { // a quit that came first would drop this worker instead
            std::this_thread::yield();
        }
        app.reset(); // the quit, while `started` is alive
    }
    REQUIRE(answer.Ok);
    CHECK((*answer.Data)["queued"] == true);
    LocalCacheManager reopened(db.Path);
    CHECK(reopened.LoadPendingCreates().size() == 1);
}

TEST_CASE("the second edit of one ticket builds on the first although no frame has applied it (#2826)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("edits_same_ticket.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    CachedTicket ticket;
    ticket.id = "PROJ-1";
    ticket.fieldValues[kFieldId] = "a";
    app->UpdateTicket(ticket); // saved on a worker, then published
    REQUIRE(app->FlushPendingCacheWrites(std::chrono::seconds(20)));
    REQUIRE(app->GetActiveTicketsSnapshot()->size() == 1);
    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(kFieldId);
    REQUIRE(field);

    std::thread([&]() { // a lane worker: this thread, the UI thread, draws no frame between the two
        CHECK(app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"b"}).K ==
              PendingActionSubmitResult::Kind::Queued);
        CHECK(app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"c"}).K ==
              PendingActionSubmitResult::Kind::Queued);
    })
        .join();
    {
        LocalCacheManager reopened(db.Path);
        const std::vector<PendingFieldEditRecord> rows = reopened.LoadPendingFieldEdits();
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].OriginalValue == "a");
        CHECK(rows[1].OriginalValue == "b"); // "a" would conflict with the user's own first edit on replay
    }
    while (app->mainThreadDispatcher.QueueLen() != 0) {
        app->DrainMainThreadOnce();
    }
    REQUIRE(app->FlushPendingCacheWrites(std::chrono::seconds(20)));
    CHECK(app->GetActiveTicketsSnapshot()->front().GetFieldValue(kFieldId) == "c");
    CachedTicket copy = ticket;
    app->AddUnappliedFieldEdits(offline, copy);
    CHECK(copy.GetFieldValue(kFieldId) == "a"); // both were applied, so nothing is left to add
}

TEST_CASE("the second edit of a rich text field builds on the first although no frame has applied it (#2826)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("rich_edits_same_ticket.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    CachedTicket ticket;
    ticket.id = "PROJ-1";
    ticket.fieldValues[kFieldId] = "a";
    ticket.fieldRichValues[kFieldId] = "RICH-a";
    app->UpdateTicket(ticket);
    REQUIRE(app->FlushPendingCacheWrites(std::chrono::seconds(20)));
    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(kFieldId);
    REQUIRE(field);
    CachedTicket seen = ticket;
    std::thread([&]() { // no frame between the two
        CHECK(app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"b"}).K ==
              PendingActionSubmitResult::Kind::Queued);
        app->AddUnappliedFieldEdits(offline, seen);
        CHECK(app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"c"}).K ==
              PendingActionSubmitResult::Kind::Queued);
    })
        .join();
    CHECK(seen.fieldValues[kFieldId] == "b");
    CHECK(seen.fieldRichValues.count(kFieldId) == 0); // a plain edit wrote no document
    const std::vector<PendingFieldEditRecord> rows = LocalCacheManager(db.Path).LoadPendingFieldEdits();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].OriginalRichValue == "RICH-a");
    CHECK(rows[1].OriginalRichValue.empty()); // the old document would merge the first edit back in on replay
    CHECK(rows[1].OriginalValue == "b");
}

TEST_CASE("an unapplied edit that wrote a document puts it into the ticket (#2826)") {
    UnappliedFieldEdits edits;
    CachedTicket ticket;
    ticket.id = "PROJ-1";
    ticket.fieldRichValues["description"] = "old";
    const std::uint64_t id = edits.Add("key", "PROJ-1", {{"description", "new"}}, {{"description", "<p>new</p>"}});
    edits.ApplyTo("key", ticket);
    CHECK(ticket.fieldValues["description"] == "new");
    CHECK(ticket.fieldRichValues["description"] == "<p>new</p>");
    edits.Remove(id);
    ticket.fieldRichValues["description"] = "old";
    edits.ApplyTo("key", ticket);
    CHECK(ticket.fieldRichValues["description"] == "old");
}

TEST_CASE("an edit job a quit destroyed is audited under the one who started it, not as the user's") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::vector<std::string> sources;
    const auto lane = std::make_shared<smatchet::cmd::SerialWorkLane>();
    PaletteThreading threading;
    {
        const FieldEditAuditSource::ScopedOverride byScript(FieldEditAuditSource::kLua);
        smatchet::cmd::SerialWorkLane::Job job;
        job.Run = []() {};
        job.OnUnrun = [&sources]() { sources.push_back(FieldEditAuditSource::Current()); };
        lane->Submit(threading, std::move(job));
    }
    threading.Held = nullptr;
    CHECK(sources == std::vector<std::string>{"lua"});

    // And the queued row's audit entry, written by the shutdown's own worker.
    TempDb db("unrun_audit_source.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        UnrunFieldEditJob unrun;
        unrun.Target = app->LatchPendingActionTarget();
        unrun.Field = app->FindFieldSnapshotById(kFieldId);
        REQUIRE(unrun.Field);
        unrun.Rows.push_back(UnrunFieldEditRow{"PROJ-1", {"b"}});
        const FieldEditAuditSource::ScopedOverride byScript(FieldEditAuditSource::kLua);
        app->StashUnrunFieldEdits(std::move(unrun));
        UnrunWrite write;
        write.What = "a comment";
        write.QueueOffline = [&sources]() {
            sources.push_back(FieldEditAuditSource::Current());
            return true;
        };
        app->StashUnrunWrite(std::move(write));
    }
    CHECK(sources == std::vector<std::string>{"lua", "lua"});
    CHECK(QueuedIssueIds(db.Path) == std::vector<std::string>{"PROJ-1"});
    REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(10)));
    std::ifstream audit(BackendAuditTrail::GetAuditFilePath(), std::ios::binary);
    int edits = 0;
    for (std::string line; std::getline(audit, line);) {
        if (line.find("\"field_edit_diff\"") != std::string::npos ||
            line.find("\"offline_queue_field_edit\"") != std::string::npos) {
            ++edits;
            CAPTURE(line);
            CHECK(line.find("\"source\":\"lua\"") != std::string::npos);
        }
    }
    CHECK(edits == 3); // begin, the queued row, result
}

TEST_CASE("jobs a quit destroyed are queued as if each ran after the one before (#2826)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("unrun_same_ticket.sqlite");
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        TrackerField labels;
        labels.Id = "labels";
        labels.Name = "Labels";
        labels.Family = TrackerFieldFamily::Labels;
        app->SetFieldCatalog({labels}, {}, std::string());
        CachedTicket ticket;
        ticket.id = "PROJ-1";
        ticket.fieldValues["labels"] = "a";
        app->UpdateTicket(ticket);
        REQUIRE(app->FlushPendingCacheWrites(std::chrono::seconds(20)));

        PaletteThreading threading; // holds the lane's worker, then drops it as a quit does
        CommandRegistry reg;
        smatchet::cmd::RegisterTicketMutationCommands(reg, *app);
        const auto bulk = [&](const char* mode, const char* value) {
            return reg.Dispatch("ticket.set_field_bulk",
                                {{"ids", {"PROJ-1"}}, {"field", "labels"}, {"values", {value}}, {"mode", mode}},
                                ConfirmedCtx(threading));
        };
        REQUIRE(bulk("add", "x").Ok);
        REQUIRE(bulk("add", "y").Ok);
        REQUIRE(bulk("remove", "x").Ok); // planned as "no x to remove" while the first add had not run
        threading.Held = nullptr;
    }
    LocalCacheManager reopened(db.Path);
    const std::vector<PendingFieldEditRecord> rows = reopened.LoadPendingFieldEdits();
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].OriginalValue == "a");
    CHECK(rows[1].OriginalValue.find('x') != std::string::npos);
    CHECK(rows[1].FieldsPayloadJson.find("\"x\"") != std::string::npos); // the second add keeps the first one's label
    CHECK(rows[2].OriginalValue.find('y') != std::string::npos);
    CHECK(rows[2].FieldsPayloadJson.find("\"x\"") == std::string::npos);
    CHECK(rows[2].FieldsPayloadJson.find("\"y\"") != std::string::npos);
}

TEST_CASE("jobs behind a worker that could not start are released, not lost") {
    struct FailingLaunch : PaletteThreading {
        std::function<void()> BeforeThrow;
        void LaunchBackgroundTask(std::function<void()>) override {
            BeforeThrow();
            throw std::runtime_error("no thread");
        }
    } threading;
    const auto lane = std::make_shared<smatchet::cmd::SerialWorkLane>();
    int ran = 0;
    std::vector<std::string> unrun;
    const auto job = [&](const char* name) {
        smatchet::cmd::SerialWorkLane::Job j;
        j.Run = [&ran]() { ++ran; };
        j.OnUnrun = [&unrun, name]() { unrun.push_back(name); };
        return j;
    };
    threading.BeforeThrow = [&]() { lane->Submit(threading, job("second")); }; // arrives while the launch fails
    CHECK_THROWS(lane->Submit(threading, job("first")));
    CHECK(ran == 0);
    CHECK(unrun == std::vector<std::string>{"second"}); // the first one's caller got the exception instead
}

TEST_CASE("debug.grid.edit-burst changes no ticket and queues nothing, with a tracker connected (#3095)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("edit_burst.sqlite");
    std::size_t sent = 0;
    {
        CountingBackendFactory* factory = nullptr;
        std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
        CachedTicket ticket;
        ticket.id = "PROJ-1";
        app->UpdateTicket(ticket);
        CommandRegistry reg;
        smatchet::cmd::RegisterPerfCommands(reg, *app);
        const CommandResult r =
            reg.Dispatch("debug.grid.edit-burst", {{"count", 5}, {"field", kFieldId}}, ConfirmedCtx(*app));
        REQUIRE(r.Ok);
        for (int i = 0; i < 100; ++i) { // the commits run on workers and report back
            app->DrainMainThreadOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        sent = factory->UpdatesSent();
    }
    CHECK(sent == 0);
    CHECK(QueuedIssueIds(db.Path).empty());
}

TEST_CASE("offline.replay_now says whether a replay starts and why not (#2989)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("replay_answer.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    CHECK(app->ReplayOfflineQueuesNow(true).Reason == "nothing-queued");

    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(kFieldId);
    REQUIRE(field);
    REQUIRE(app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"b"}).K == PendingActionSubmitResult::Kind::Queued);
    REQUIRE(app->SubmitOrQueueComment(offline, "PROJ-1", "hi").K == PendingActionSubmitResult::Kind::Queued);
    const OfflineReplayStart start = app->ReplayOfflineQueuesNow(true);
    CHECK(start.Started);
    CHECK(start.FieldEdits == 1);
    CHECK(start.Actions == 1);

    app->SetNoFrameLoop(true);
    CHECK(app->ReplayOfflineQueuesNow(true).Reason == "no-frame-loop");
    app->SetNoFrameLoop(false);

    GridContextDepsAdapter connectivity(*app);
    connectivity.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    for (const bool dryRun : {true, false}) { // the replay passes send nothing to a tracker known to be down
        const OfflineReplayStart down = app->ReplayOfflineQueuesNow(dryRun);
        CHECK_FALSE(down.Started);
        CHECK(down.Reason == "tracker-offline");
        CHECK(down.FieldEdits == 1);
    }
    connectivity.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);

    LocalCacheManager other(db.Path);
    const std::vector<PendingActionRecord> actions = other.LoadPendingActions();
    REQUIRE(actions.size() == 1);
    // The app decides from its own view of the queue, so a row written past it waits for a command that rereads it.
    const auto framesUntilSent = [&](int frames) {
        for (int i = 0; i < frames && !other.LoadPendingActions().empty(); ++i) {
            app->DrainMainThreadOnce();
            app->TickPendingActions();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return other.LoadPendingActions().empty();
    };
    REQUIRE(framesUntilSent(10000)); // the frames send the queued comment on their own
    const PendingActionRecord& sent = actions.front();
    REQUIRE(other.EnqueuePendingAction(sent.BackendKey, sent.Kind, sent.IssueKey, sent.PayloadJson,
                                       PendingActionState::kPending) > 0);
    CHECK(app->ReplayOfflineQueuesNow(true).Started);
    CHECK_FALSE(framesUntilSent(50)); // a dry run starts nothing
    REQUIRE(app->ReplayOfflineQueuesNow(false).Started);
    CHECK(framesUntilSent(10000));
    for (const PendingFieldEditRecord& row : other.LoadPendingFieldEdits()) {
        other.DeletePendingFieldEdit(row.Id);
    }
    for (const PendingActionRecord& row : other.LoadPendingActions()) {
        other.DeletePendingAction(row.Id);
    }
    other.EnqueuePendingCreate("Jira@elsewhere", "{}");
    const OfflineReplayStart held = app->ReplayOfflineQueuesNow(false);
    CHECK_FALSE(held.Started);
    CHECK(held.Reason == "held-rows");
}

TEST_CASE("offline.replay_now asks at once whether a tracker that is down is back, a dry run does not (#2989)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("replay_probe.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    REQUIRE(app->SubmitOrQueueComment(offline, "PROJ-1", "hi").K == PendingActionSubmitResult::Kind::Queued);
    const TrackerConfig cfg = ConfigManager::Load();
    // The fake tracker answers every probe, so the state says whether one went out.
    const auto backWithin = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            app->TickTrackerConnectivityMonitor(cfg);
            if (app->GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    GridContextDepsAdapter connectivity(*app);
    connectivity.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    REQUIRE(backWithin(10000)); // the first scheduled probe; the next one is many seconds away
    connectivity.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);

    CHECK(app->ReplayOfflineQueuesNow(true).Reason == "tracker-offline");
    CHECK_FALSE(backWithin(100));
    CHECK(app->ReplayOfflineQueuesNow(false).Reason == "tracker-offline");
    CHECK(backWithin(10000));
}

TEST_CASE("offline.replay_now does not promise to send a create that is open as a draft") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("replay_open_draft.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    IssueDraft draft;
    draft.ProjectKey = "PROJ";
    draft.IssueTypeId = draft.IssueTypeName = "Task";
    draft.FieldValues["summary"] = "New";
    std::string error;
    REQUIRE(app->QueueCreateOffline(draft, error) > 0);
    const std::vector<PendingCreate> rows = LocalCacheManager(db.Path).LoadPendingCreates();
    REQUIRE(rows.size() == 1);
    std::shared_ptr<const smatchet::sync::PendingCreateHold> hold = app->HoldPendingCreate(rows.front());
    REQUIRE(hold);
    const OfflineReplayStart open = app->ReplayOfflineQueuesNow(true);
    CHECK_FALSE(open.Started);
    CHECK(open.Reason == "held-rows");
    CHECK(open.Creates == 0);
    hold.reset(); // the draft was closed
    const OfflineReplayStart closed = app->ReplayOfflineQueuesNow(true);
    CHECK(closed.Started);
    CHECK(closed.Creates == 1);
}

TEST_CASE("offline.replay_now does not count a row whose discard can still be undone") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("replay_discarded.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(kFieldId);
    REQUIRE(field);
    const PendingActionSubmitResult queued = app->SubmitFieldEditOrQueue(offline, "PROJ-1", *field, {"b"});
    REQUIRE(queued.K == PendingActionSubmitResult::Kind::Queued);
    // A discarded conflict stays in the queue table until its Undo is over.
    LocalCacheManager(db.Path).MarkFieldEditConflict(queued.QueueId, "{}");
    CHECK(app->ReplayOfflineQueuesNow(true).Reason == "held-rows");
    smatchet::sync::QueuedRowDiscards* const discards = app->QueueDiscards();
    REQUIRE(discards != nullptr);
    smatchet::sync::QueuedRowRef row;
    row.Queue = SyncQueue::FieldEdits;
    row.Id = queued.QueueId;
    REQUIRE(discards->Discard({row}, nullptr) != 0);
    REQUIRE(discards->Flush(std::chrono::seconds(20)));
    REQUIRE(LocalCacheManager(db.Path).LoadPendingFieldEdits().size() == 1);
    CHECK(app->ReplayOfflineQueuesNow(true).Reason == "nothing-queued");
}

TEST_CASE("offline.replay_now does not count what waits for another Linear account") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("replay_account.sqlite");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearApiKey = "key-of-the-first-workspace";
    cfg.LinearTeamId.clear();
    ConfigManager::Save(cfg);
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory, nullptr, "Linear");
    app->SetNoFrameLoop(true); // counts only: nothing is sent
    PendingActionTarget offline = app->LatchPendingActionTarget();
    offline.Connectivity = TrackerConnectivityState::TransportDown;
    REQUIRE(app->SubmitOrQueueComment(offline, "ENG-1", "hi").K == PendingActionSubmitResult::Kind::Queued);
    IssueDraft draft;
    draft.ProjectKey = "ENG";
    draft.QueuedAccount = offline.QueuedAccount;
    LocalCacheManager other(db.Path);
    other.EnqueuePendingCreate(offline.BackendKey, IssueDraftHelpers::ToJson(draft));
    other.EnqueuePendingFieldEdit(offline.BackendKey, "ENG-1", "status", "{}", "", "", false, offline.QueuedAccount);

    OfflineReplayStart start = app->ReplayOfflineQueuesNow(true);
    CHECK(start.Reason == "no-frame-loop"); // there is something to send
    CHECK(start.Creates == 1);
    CHECK(start.FieldEdits == 1);
    CHECK(start.Actions == 1);

    cfg.LinearApiKey = "key-of-another-workspace";
    ConfigManager::Save(cfg);
    start = app->ReplayOfflineQueuesNow(true);
    CHECK(start.Reason == "held-rows");
    CHECK(start.Creates == 0);
    CHECK(start.FieldEdits == 0);
    CHECK(start.Actions == 0);
}

TEST_CASE("offline.replay_now counts a GitHub edit that waits for another owner's project as held") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("replay_project_owner.sqlite");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    ConfigManager::Save(cfg);
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory, nullptr, "GitHub");
    app->SetNoFrameLoop(true); // counts only: nothing is sent
    const std::string key = app->LatchPendingActionTarget().BackendKey;
    LocalCacheManager other(db.Path);
    other.EnqueuePendingFieldEdit(key, "octo/one#1", "labels", "{}", "", "", false, "");
    other.EnqueuePendingFieldEdit(key, "octo/one#1", "pv2.sprint", "{}", "", "", false, "");
    CHECK(app->ReplayOfflineQueuesNow(true).FieldEdits == 2);
    cfg.GitHubOwner = "other";
    ConfigManager::Save(cfg);
    CHECK(app->ReplayOfflineQueuesNow(true).FieldEdits == 1);
}

TEST_CASE("offline.replay_now holds the creates without an account mark, and counts a row it cannot read") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("replay_unmarked.sqlite");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearApiKey = "key-of-a-workspace";
    cfg.LinearTeamId.clear();
    ConfigManager::Save(cfg);
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory, nullptr, "Linear");
    app->SetNoFrameLoop(true); // counts only: nothing is sent
    const std::string key = app->LatchPendingActionTarget().BackendKey;
    LocalCacheManager other(db.Path);
    IssueDraft draft;
    for (const char* const team : {"ENG", "0f8fad5b-d9cb-469f-a165-70867728950e"}) {
        draft.ProjectKey = team; // a team id does not say who made the issue (ADR-0028)
        other.EnqueuePendingCreate(key, IssueDraftHelpers::ToJson(draft));
    }
    CHECK(app->ReplayOfflineQueuesNow(true).Reason == "held-rows");
    other.EnqueuePendingCreate(key, "not json"); // the replay moves it to the failed ones
    const OfflineReplayStart start = app->ReplayOfflineQueuesNow(true);
    CHECK(start.Reason == "no-frame-loop");
    CHECK(start.Creates == 1);
}

TEST_CASE("a fetch with no tracker or no database says so instead of finding nothing (#3102)") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    CHECK_FALSE(app.FetchIssuesForActiveView(nullptr, nullptr).FetchError.empty());
}

TEST_CASE("sync.fetch_active_view: closing the app stops the fetch at its next page") {
    smatchet_tests::TestEnvGuard env;
    TempDb db("fetch_view_closing.sqlite");
    CountingBackendFactory* factory = nullptr;
    std::unique_ptr<AppController> app = MakeApp(db.Path, factory);
    GridLiveContext* const pane = OpenJiraPane(*app);
    auto pagesStarted = std::make_shared<std::atomic<int>>(0);
    auto client = std::make_shared<smatchet_tests::FakeTrackerClient>();
    client->SetSlowStreamedPages(200, std::chrono::milliseconds(20));
    client->SetOnSlowPageStarted(pagesStarted);
    pane->InstallBackend(client, "Jira");
    std::future<TrackerIssueFetchPack> fetch =
        std::async(std::launch::async, [&app]() { return app->FetchIssuesForActiveView(nullptr, nullptr); });
    const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (pagesStarted->load() == 0 && std::chrono::steady_clock::now() < giveUp) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    app->BeginClosing();
    const TrackerIssueFetchPack pack = fetch.get();
    CHECK(pagesStarted->load() > 0);
    CHECK(pagesStarted->load() < 200);
    CHECK_FALSE(pack.FullSyncCompleted);
    CHECK(pack.FetchError.find("closing") != std::string::npos);
}
