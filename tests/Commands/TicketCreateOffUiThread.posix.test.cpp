// ticket.create off the UI thread (#2580). The command palette dispatches on the UI thread with a frame loop
// running: a live create must not wait there for the tracker round trip, nor an offline create for the SQLite
// queue insert (Pillar 2). The handler hands both to a tracked worker, returns {started:true} at once and reports
// the new key, the queue id or the error as a toast. A refusal known before any work is still returned inline, so
// the palette shows it. A caller with no frame loop (the one-shot CLI) or on its own thread (MCP) keeps the
// synchronous result.
//
// The fake tracker's create and queue insert block on a gate the test opens only AFTER Dispatch has returned: a
// handler that waits for them inline cannot return {started:true}. A gate that is never opened settles after
// kGateTimeout as a failure, so a handler regressed to an inline wait fails the case instead of hanging the suite.

#include <doctest/doctest.h>

#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h"
#include "../support/TestEnvGuard.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IAppThreading.h"
#include "Interfaces/IAppTicketMutations.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "SmatchetLocalization.h"
#include "TrackerFieldSchema.h"
#include "Ui/SmatchetToast.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandResult;
using smatchet::cmd::CommandSource;
using smatchet::cmd::ErrorCode;

namespace {

constexpr std::chrono::seconds kGateTimeout(5);

// The UI thread of a running app, as the palette sees it: the constructing (test) thread is the UI thread, a
// launched task runs on a real thread, and posts wait in a queue until Drain runs them on the test thread the way
// the frame loop drains the dispatcher.
class FakeFrameLoop : public IAppThreading {
  public:
    bool FrameLoop = true;

    ~FakeFrameLoop() override { JoinWorkers(); }

    bool IsOnUiThread() const override { return std::this_thread::get_id() == uiThread_; }
    bool HasFrameLoop() const override { return FrameLoop; }
    void PostToMainThread(std::function<void()> fn) override {
        std::lock_guard<std::mutex> lock(mu_);
        posted_.push_back(std::move(fn));
    }
    void LaunchBackgroundTask(std::function<void()> task) override {
        ++launches_;
        workers_.emplace_back(std::move(task));
    }

    int Launches() const { return launches_; }
    std::size_t PostedCount() {
        std::lock_guard<std::mutex> lock(mu_);
        return posted_.size();
    }
    void JoinWorkers() {
        for (std::thread& w : workers_) {
            if (w.joinable()) {
                w.join();
            }
        }
        workers_.clear();
    }
    // Runs every queued post on the calling (UI) thread; returns how many ran.
    std::size_t Drain() {
        std::vector<std::function<void()>> run;
        {
            std::lock_guard<std::mutex> lock(mu_);
            run.swap(posted_);
        }
        for (const std::function<void()>& fn : run) {
            fn();
        }
        return run.size();
    }

  private:
    std::thread::id uiThread_ = std::this_thread::get_id();
    std::mutex mu_;
    std::vector<std::function<void()>> posted_;
    std::vector<std::thread> workers_;
    int launches_ = 0;
};

// A tracker whose create and offline-queue insert finish only once the test opens the gate.
class GatedTracker : public IAppTicketMutations {
  public:
    bool CreateOk = true;
    IssueCreateResult Failure; // what else a failed create reports (queued, may have landed, never started)
    std::int64_t QueuedId = 77;
    std::string QueueRefusal;
    // A refusal the app knows before any work: OfflineCreateRefusal's answer, and an up-front CreateIssueAsync
    // refusal (its future is already settled when it returns, as AppController's read-only / no-backend checks do).
    std::string OfflinePrecheckRefusal;
    std::string LiveUpfrontRefusal;
    bool LiveNeverStarted = false; // the create's own task could not start: its future is settled as such
    // CreateIssueAsync hands out a future whose promise the test holds, so Abandon() can break it the way an app
    // shutting down destroys the create task unrun.
    bool HoldPromise = false;

    GatedTracker() : gateOpen_(gate_.get_future().share()) {}
    ~GatedTracker() override { Open(); } // a case that failed early still lets the pending create settle

    void Open() {
        if (!opened_.exchange(true)) {
            gate_.set_value();
        }
    }
    bool CreateFinished() const { return createFinished_.load(); }
    bool QueueFinished() const { return queueFinished_.load(); }
    std::thread::id QueueThread() const {
        std::lock_guard<std::mutex> lock(mu_);
        return queueThread_;
    }
    int QueueCalls() const { return queueCalls_.load(); }
    int CreateCalls() const { return createCalls_.load(); }
    // Destroys the held create promise without a value: its future reports std::future_errc::broken_promise.
    void Abandon() {
        std::lock_guard<std::mutex> lock(mu_);
        held_.reset();
    }
    bool PromiseHandedOut() const { return handedOut_.load(); }
    // The focused pane's cache namespace, as the app's focus-following deps read it. A script's pane.next moves it.
    void Focus(const std::string& backendKey) {
        std::lock_guard<std::mutex> lock(mu_);
        focusedKey_ = backendKey;
    }
    // The user the settings name; a new API key changes it.
    void SignIn(const std::string& account) {
        std::lock_guard<std::mutex> lock(mu_);
        account_ = account;
    }
    // The account the queued create was stamped with.
    std::string QueuedAccount() const {
        std::lock_guard<std::mutex> lock(mu_);
        return queuedAccount_;
    }
    // The namespace the queued create was stamped with.
    std::string QueuedNamespace() const {
        std::lock_guard<std::mutex> lock(mu_);
        return queuedNamespace_;
    }

    std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string&) const override { return Field; }
    std::shared_ptr<const TrackerField> Field; // null: not in the catalog
    PendingActionTarget LatchPendingActionTarget() const override {
        PendingActionTarget target;
        std::lock_guard<std::mutex> lock(mu_);
        target.BackendKey = focusedKey_;
        target.QueuedAccount = account_;
        return target;
    }
    PendingActionTarget LatchPendingActionTargetForPane(const std::string&) const override {
        return PendingActionTarget();
    }
    TrackerConnectivityState GetLastTrackerConnectivityState() const override {
        return TrackerConnectivityState::AuthenticatedReachable;
    }
    bool IsShuttingDown() const override { return false; }
    PendingActionSubmitResult SubmitFieldEditOrQueue(const PendingActionTarget&, const std::string&,
                                                     const TrackerField&, const std::vector<std::string>&) override {
        return WriteResult;
    }
    PendingActionSubmitResult QueueFieldEditWithoutSending(const PendingActionTarget&, const std::string&,
                                                           const TrackerField&,
                                                           const std::vector<std::string>&) override {
        return PendingActionSubmitResult();
    }
    void StashUnrunFieldEdits(UnrunFieldEditJob) override {}
    void StashUnrunWrite(UnrunWrite) override {}
    PendingActionSubmitResult SubmitOrQueueComment(const PendingActionTarget&, const std::string&,
                                                   const std::string&) override {
        return WriteResult;
    }
    PendingActionSubmitResult WriteResult; // of a comment or field edit; set before the dispatch
    PendingActionSubmitResult SubmitOrQueueWorklog(const PendingActionTarget&, const std::string&, const std::string&,
                                                   const std::string&, const std::string&, const std::string&,
                                                   const std::string&) override {
        return PendingActionSubmitResult();
    }
    std::int64_t QueueCreateOffline(const IssueDraft& draft) override {
        std::string ignored;
        return QueueCreateOffline(draft, std::string(), ignored);
    }
    std::int64_t QueueCreateOffline(const IssueDraft& draft, std::string& outError) override {
        return QueueCreateOffline(draft, std::string(), outError);
    }
    // The SQLite insert stand-in: blocks the calling thread until the gate opens, then stamps the create the way
    // OfflineQueueService does: the given namespace and account, or with none the focused pane's, read at insert time.
    std::int64_t QueueCreateOffline(const IssueDraft& draft, const std::string& backendKey,
                                    std::string& outError) override {
        ++queueCalls_;
        {
            std::lock_guard<std::mutex> lock(mu_);
            queueThread_ = std::this_thread::get_id();
        }
        const bool opened = gateOpen_.wait_for(kGateTimeout) == std::future_status::ready;
        {
            std::lock_guard<std::mutex> lock(mu_);
            queuedNamespace_ = backendKey.empty() ? focusedKey_ : backendKey;
            queuedAccount_ = draft.QueuedAccount.empty() ? account_ : draft.QueuedAccount;
        }
        queueFinished_ = true;
        if (!opened) {
            outError = "gate never opened";
            return 0;
        }
        outError = QueueRefusal;
        return QueuedId;
    }
    // The tracker round trip stand-in: the returned future settles once the gate opens.
    std::string OfflineCreateRefusal() const override { return OfflinePrecheckRefusal; }
    std::future<IssueCreateResult> CreateIssueAsync(const IssueDraft&, smatchet::ui::CancelToken) override {
        return std::future<IssueCreateResult>(); // ticket.create must queue a create the tracker cannot take (#3093)
    }
    std::future<IssueCreateResult> CreateOrQueueIssueAsync(const IssueDraft& draft,
                                                           smatchet::ui::CancelToken) override {
        ++createCalls_;
        if (!LiveUpfrontRefusal.empty() || LiveNeverStarted) {
            std::promise<IssueCreateResult> refused;
            IssueCreateResult err;
            err.Error = LiveUpfrontRefusal;
            err.NotStarted = LiveNeverStarted;
            refused.set_value(err);
            return refused.get_future();
        }
        if (HoldPromise) {
            std::lock_guard<std::mutex> lock(mu_);
            held_ = std::make_unique<std::promise<IssueCreateResult>>();
            std::future<IssueCreateResult> fut = held_->get_future();
            handedOut_ = true;
            return fut;
        }
        const std::shared_future<void> open = gateOpen_;
        const std::string key = draft.ProjectKey + "-101";
        const bool ok = CreateOk;
        const IssueCreateResult failure = Failure;
        std::atomic<bool>* finished = &createFinished_;
        return std::async(std::launch::async, [open, key, ok, failure, finished]() {
            IssueCreateResult r;
            if (open.wait_for(kGateTimeout) != std::future_status::ready) {
                r.Error = "gate never opened";
            } else {
                r = ok ? IssueCreateResult() : failure;
                r.Ok = ok;
                r.IssueKey = ok ? key : std::string();
                r.Error = ok ? std::string() : std::string("backend down");
            }
            finished->store(true);
            return r;
        });
    }
    std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const override { return nullptr; }

  private:
    std::promise<void> gate_;
    std::unique_ptr<std::promise<IssueCreateResult>> held_;
    std::shared_future<void> gateOpen_;
    std::atomic<bool> opened_{false};
    std::atomic<bool> handedOut_{false};
    std::atomic<bool> createFinished_{false};
    std::atomic<bool> queueFinished_{false};
    std::atomic<int> queueCalls_{0};
    std::atomic<int> createCalls_{0};
    mutable std::mutex mu_;
    std::thread::id queueThread_;
    std::string focusedKey_ = "jira:A";
    std::string queuedNamespace_;
    std::string account_ = "userA";
    std::string queuedAccount_;
};

// The palette's context: an explicit confirm (Shift+Enter) and the app's threading facet.
CommandContext PaletteCtx(IAppThreading& threading) {
    CommandContext ctx;
    ctx.Source = CommandSource::Palette;
    ctx.ConfirmedDestructive = true;
    ctx.Threading = &threading;
    return ctx;
}

const ToastHistoryEntry* LastToast() {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    return history.empty() ? nullptr : &history.back();
}

std::string NewIssueTitle() { return SmatchetLocalization::T("toast.new_issue", "New issue"); }

const nlohmann::json kLiveArgs = {{"projectKey", "PROJ"}, {"summary", "Fix auth bug"}};
const nlohmann::json kOfflineArgs = {{"projectKey", "PROJ"}, {"summary", "Fix auth bug"}, {"offline", true}};

} // namespace

TEST_CASE("ticket.create from the palette returns before the tracker's create completes and toasts the new key") {
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult r = reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui));
    // Dispatch is back while the gate is still shut: the create cannot have finished, so nothing waited for it.
    CHECK_FALSE(tracker.CreateFinished());
    REQUIRE(r.Ok);
    REQUIRE(r.Data);
    CHECK((*r.Data)["started"] == true);
    CHECK((*r.Data)["offline"] == false);
    CHECK((*r.Data)["projectKey"] == "PROJ");
    CHECK_FALSE(r.Data->contains("issueKey"));
    CHECK(tracker.CreateCalls() == 1);
    CHECK(ui.Launches() == 1);

    tracker.Open();
    ui.JoinWorkers();
    CHECK(tracker.CreateFinished());
    // The outcome waits for the frame loop: nothing is pushed off the UI thread.
    CHECK(SmatchetToastManager::Instance().History().empty());
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Title == NewIssueTitle());
    CHECK(toast->Message == SmatchetLocalization::Format("quickcreate.created", "Created %s", "PROJ-101"));
    CHECK(toast->Type == ToastType::Success);
}

TEST_CASE("a write queued from the palette says when it waits for the settings") {
    const smatchet_tests::TestEnvGuard env; // a profile with no setup is read-only
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.WriteResult.K = PendingActionSubmitResult::Kind::Queued;
    tracker.Field = std::make_shared<const TrackerField>();
    const char* command = "ticket.add_comment";
    nlohmann::json args = {{"id", "PROJ-1"}, {"body", "hi"}};
    const char* reason = nullptr;
    SUBCASE("a comment waits for the tracker") {}
    SUBCASE("a comment waits for the site") {
        tracker.WriteResult.HeldForSite = true;
        reason = "another site";
    }
    SUBCASE("a comment waits for the key") {
        tracker.WriteResult.HeldForAccount = true;
        reason = "API key";
    }
    SUBCASE("several fields wait for the key") {
        tracker.WriteResult.HeldForAccount = true;
        reason = "API key";
        command = "ticket.set_fields";
        args = nlohmann::json::object();
        args["id"] = "PROJ-1";
        args["fields"]["summary"] = "x";
    }
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    REQUIRE(reg.Dispatch(command, args, PaletteCtx(ui)).Ok);
    ui.JoinWorkers();
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Type == (reason != nullptr ? ToastType::Warning : ToastType::Info));
    CHECK((toast->Message.find("Not sent") != std::string::npos) == (reason != nullptr));
    CHECK((reason == nullptr || toast->Message.find(reason) != std::string::npos));
}

TEST_CASE("ticket.create from the palette reports a failed create as an error toast") {
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.CreateOk = false;
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult r = reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui));
    REQUIRE(r.Ok); // the start succeeded; the failure arrives with the toast
    CHECK((*r.Data)["started"] == true);

    tracker.Open();
    ui.JoinWorkers();
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Title == NewIssueTitle());
    CHECK(toast->Type == ToastType::Error);
    CHECK(toast->Message.find("backend down") != std::string::npos);
}

TEST_CASE("ticket.create --offline from the palette queues on a worker, not on the UI thread") {
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult r = reg.Dispatch("ticket.create", kOfflineArgs, PaletteCtx(ui));
    CHECK_FALSE(tracker.QueueFinished());
    REQUIRE(r.Ok);
    CHECK((*r.Data)["started"] == true);
    CHECK((*r.Data)["offline"] == true);
    CHECK_FALSE(r.Data->contains("offlineId"));
    CHECK(tracker.CreateCalls() == 0); // an offline create never reaches the tracker

    tracker.Open();
    ui.JoinWorkers();
    REQUIRE(tracker.QueueCalls() == 1);
    CHECK(tracker.QueueThread() != std::this_thread::get_id()); // the insert ran off the UI thread
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Title == SmatchetLocalization::T("toast.queued_offline", "Queued Offline"));
    CHECK(toast->Message == SmatchetLocalization::Format("toast.lua_queued", "Queued: %s", "Fix auth bug"));
    CHECK(toast->Type == ToastType::Info);
}

TEST_CASE("ticket.create --offline from the palette queues under the pane focused at dispatch, not when it runs") {
    // A Lua ticket action runs ticket.create {offline=true} and then pane.next: focus moves to a pane on another
    // tracker before the worker inserts. Replay matches the stamped namespace exactly, so the create must carry the
    // namespace of the pane that was focused when it was dispatched.
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.Focus("jira:A");
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult r = reg.Dispatch("ticket.create", kOfflineArgs, PaletteCtx(ui));
    REQUIRE(r.Ok);
    CHECK((*r.Data)["started"] == true);
    CHECK_FALSE(tracker.QueueFinished());
    tracker.Focus("plane:B"); // pane.next, before the worker's insert completes

    tracker.Open();
    ui.JoinWorkers();
    REQUIRE(tracker.QueueCalls() == 1);
    CHECK(tracker.QueuedNamespace() == "jira:A");
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Type == ToastType::Info);
}

TEST_CASE("ticket.create --offline keeps the account it was made under when the API key changes before the insert") {
    // The mark of another user under this user's namespace would hold the create for good.
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);
    SUBCASE("from the palette, on a worker") {
        FakeFrameLoop ui;
        REQUIRE(reg.Dispatch("ticket.create", kOfflineArgs, PaletteCtx(ui)).Ok);
        tracker.SignIn("userB");
        tracker.Open();
        ui.JoinWorkers();
        CHECK(ui.Drain() == 1);
    }
    SUBCASE("from a confirmed button, on the caller's thread") {
        CommandContext ctx;
        ctx.ConfirmedDestructive = true;
        ctx.ConfirmedTarget = std::make_shared<const PendingActionTarget>(tracker.LatchPendingActionTarget());
        tracker.SignIn("userB");
        tracker.Open();
        REQUIRE(reg.Dispatch("ticket.create", kOfflineArgs, ctx).Ok);
    }
    REQUIRE(tracker.QueueCalls() == 1);
    CHECK(tracker.QueuedNamespace() == "jira:A");
    CHECK(tracker.QueuedAccount() == "userA");
}

TEST_CASE("ticket.create --offline from the palette toasts the queue's refusal") {
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.QueuedId = 0;
    tracker.QueueRefusal = "The local database is being recreated, retry in a moment.";
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult r = reg.Dispatch("ticket.create", kOfflineArgs, PaletteCtx(ui));
    REQUIRE(r.Ok);
    tracker.Open();
    ui.JoinWorkers();
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Type == ToastType::Error);
    CHECK(toast->Message.find(tracker.QueueRefusal) != std::string::npos);
}

TEST_CASE("ticket.create with no frame loop (one-shot CLI) stays synchronous and returns the result") {
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.Open(); // the inline wait must not block on the gate
    FakeFrameLoop ui;
    ui.FrameLoop = false;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);
    CommandContext ctx = PaletteCtx(ui);
    ctx.Source = CommandSource::Cli;

    const CommandResult live = reg.Dispatch("ticket.create", kLiveArgs, ctx);
    REQUIRE(live.Ok);
    CHECK((*live.Data)["issueKey"] == "PROJ-101");
    CHECK_FALSE(live.Data->contains("started"));

    const CommandResult queued = reg.Dispatch("ticket.create", kOfflineArgs, ctx);
    REQUIRE(queued.Ok);
    CHECK((*queued.Data)["offlineId"] == 77);
    CHECK(tracker.QueueThread() == std::this_thread::get_id()); // inline: the caller's thread

    tracker.CreateOk = false;
    const CommandResult fail = reg.Dispatch("ticket.create", kLiveArgs, ctx);
    REQUIRE_FALSE(fail.Ok);
    CHECK(fail.Error.Code == ErrorCode::BackendError);
    CHECK(fail.Error.Message == "Create failed: backend down");

    CHECK(ui.Launches() == 0);
    CHECK(ui.PostedCount() == 0);
    CHECK(SmatchetToastManager::Instance().History().empty());
}

TEST_CASE("ticket.create from a worker thread (MCP) waits on that thread and returns the result") {
    GatedTracker tracker;
    tracker.Open();
    FakeFrameLoop ui; // constructed here: the test thread is the UI thread, the dispatch below is not on it
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);
    CommandContext ctx = PaletteCtx(ui);
    ctx.Source = CommandSource::Mcp;

    CommandResult live;
    CommandResult queued;
    std::thread mcp([&]() {
        live = reg.Dispatch("ticket.create", kLiveArgs, ctx);
        queued = reg.Dispatch("ticket.create", kOfflineArgs, ctx);
    });
    mcp.join();
    REQUIRE(live.Ok);
    CHECK((*live.Data)["issueKey"] == "PROJ-101");
    REQUIRE(queued.Ok);
    CHECK((*queued.Data)["offlineId"] == 77);
    CHECK(ui.Launches() == 0);
}

TEST_CASE("ticket.create from the palette returns a refusal known up front inline, with no worker and no toast") {
    // The palette shows a failed result inline and stays open; only work that has started reports by toast.
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.LiveUpfrontRefusal = "Read-only mode is enabled in Preferences.";
    tracker.OfflinePrecheckRefusal = "The local database is being recreated, retry in a moment.";
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult live = reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui));
    REQUIRE_FALSE(live.Ok);
    CHECK(live.Error.Code == ErrorCode::BackendError);
    CHECK(live.Error.Message == "Create failed: Read-only mode is enabled in Preferences.");

    const CommandResult queued = reg.Dispatch("ticket.create", kOfflineArgs, PaletteCtx(ui));
    REQUIRE_FALSE(queued.Ok);
    CHECK(queued.Error.Code == ErrorCode::HandlerError);
    CHECK(queued.Error.Message == tracker.OfflinePrecheckRefusal);
    CHECK(tracker.QueueCalls() == 0); // refused before the insert was attempted

    CHECK(ui.Launches() == 0);
    CHECK(ui.PostedCount() == 0);
    CHECK(SmatchetToastManager::Instance().History().empty());
}

TEST_CASE("ticket.create from the palette reports a create abandoned at shutdown (broken promise) as an error toast") {
    // The worker is already waiting when the create's promise is destroyed unrun: WaitCreateResult turns the
    // broken promise into a failed create, never an exception out of the background task.
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.HoldPromise = true;
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult r = reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui));
    REQUIRE(r.Ok);
    CHECK((*r.Data)["started"] == true);
    CHECK(ui.Launches() == 1);

    tracker.Abandon();
    ui.JoinWorkers();
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Title == NewIssueTitle());
    CHECK(toast->Type == ToastType::Error);
    CHECK(toast->Message.find("abandoned") != std::string::npos);
}

TEST_CASE("ticket.create inline (one-shot CLI) returns a create abandoned at shutdown as a failure") {
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.HoldPromise = true;
    FakeFrameLoop ui;
    ui.FrameLoop = false;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);
    CommandContext ctx = PaletteCtx(ui);
    ctx.Source = CommandSource::Cli;

    CommandResult r;
    std::thread caller([&]() { r = reg.Dispatch("ticket.create", kLiveArgs, ctx); });
    // The caller blocks in fut.get() until the promise goes; wait for the create to be handed out first.
    while (!tracker.PromiseHandedOut()) {
        std::this_thread::yield();
    }
    tracker.Abandon();
    caller.join();
    REQUIRE_FALSE(r.Ok);
    CHECK(r.Error.Code == ErrorCode::BackendError);
    CHECK(r.Error.Message.find("abandoned") != std::string::npos);
    CHECK(ui.Launches() == 0);
}

TEST_CASE("ticket.create from the palette toasts a create the unreachable tracker sent to the offline queue (#3093)") {
    SmatchetToastManager::Instance().ClearHistory();
    GatedTracker tracker;
    tracker.CreateOk = false;
    tracker.Failure.QueuedOfflineId = 12;
    SUBCASE("the tracker cannot be reached") {}
    SUBCASE("the site changed before it was sent: the toast and the result say so") {
        tracker.Failure.HeldForSite = true;
    }
    const bool held = tracker.Failure.HeldForSite;
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    REQUIRE(reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui)).Ok);
    tracker.Open();
    ui.JoinWorkers();
    CHECK(ui.Drain() == 1);
    const ToastHistoryEntry* toast = LastToast();
    REQUIRE(toast != nullptr);
    CHECK(toast->Title == SmatchetLocalization::T("toast.queued_offline", "Queued Offline"));
    CHECK(toast->Type == (held ? ToastType::Warning : ToastType::Info));
    CHECK((toast->Message.find("another site") != std::string::npos) == held);

    ui.FrameLoop = false; // the same outcome for a caller that waits
    const CommandResult inlineRun = reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui));
    REQUIRE(inlineRun.Ok);
    CHECK((*inlineRun.Data)["queued"] == true);
    CHECK((*inlineRun.Data)["offlineId"] == 12);
    CHECK(inlineRun.Data->contains("message") == held);
}

TEST_CASE("ticket.create queues a create the quit dropped before it started, under the pane it was made in (#3093)") {
    GatedTracker tracker;
    tracker.CreateOk = false;
    tracker.Failure.NotStarted = true;
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    REQUIRE(reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui)).Ok);
    tracker.Focus("plane:B");
    tracker.Open();
    ui.JoinWorkers();
    CHECK(tracker.QueueCalls() == 1);
    CHECK(tracker.QueuedNamespace() == "jira:A");
}

TEST_CASE("ticket.create from the palette says whether a create whose wait no worker can take was sent") {
    class NoWorkers : public FakeFrameLoop {
      public:
        std::function<void()> Meanwhile;
        void LaunchBackgroundTask(std::function<void()>) override {
            if (Meanwhile) {
                Meanwhile();
            }
            throw std::runtime_error("no thread");
        }
    };
    GatedTracker tracker;
    NoWorkers ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    bool sent = false;
    SUBCASE("it runs: a second try could make a duplicate") {
        sent = true;
        tracker.HoldPromise = true; // pending, with no thread behind it to wait for
    }
    SUBCASE("it has just ended, and may have reached the tracker") {
        sent = true;
        tracker.HoldPromise = true;
        ui.Meanwhile = [&tracker]() { tracker.Abandon(); };
    }
    SUBCASE("it never started either: nothing was sent") { tracker.LiveNeverStarted = true; }
    const CommandResult r = reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui));
    REQUIRE_FALSE(r.Ok);
    CHECK((r.Error.Message.find("could not start") != std::string::npos));
    CHECK((r.Error.Message.find("was sent") != std::string::npos) == sent);
    CHECK((r.Error.Details && r.Error.Details->contains("mayHaveBeenCreated")) == sent);
    CHECK(tracker.QueueCalls() == 0);
}

TEST_CASE("ticket.create queues with the account it was submitted for, whatever the settings say later") {
    // Two Linear workspaces can have the same issue keys, so replay also compares the account.
    GatedTracker tracker;
    tracker.CreateOk = false;
    tracker.Failure.NotStarted = true;
    FakeFrameLoop ui;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    REQUIRE(reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui)).Ok); // a live create the quit drops
    tracker.SignIn("userB");
    tracker.Open();
    ui.JoinWorkers();
    REQUIRE(tracker.QueueCalls() == 1);
    CHECK(tracker.QueuedAccount() == "userA");
}

TEST_CASE("ticket.create warns that a create which timed out may exist, and never queues it (#3105)") {
    GatedTracker tracker;
    tracker.CreateOk = false;
    tracker.Failure.ReplayMayDuplicate = true;
    tracker.Open();
    FakeFrameLoop ui;
    ui.FrameLoop = false;
    CommandRegistry reg;
    smatchet::cmd::RegisterTicketMutationCommands(reg, tracker);

    const CommandResult r = reg.Dispatch("ticket.create", kLiveArgs, PaletteCtx(ui));
    REQUIRE_FALSE(r.Ok);
    CHECK_FALSE(r.Error.Hint.empty());
    REQUIRE(r.Error.Details);
    CHECK((*r.Error.Details)["mayHaveBeenCreated"] == true);
    CHECK(tracker.QueueCalls() == 0);
}
