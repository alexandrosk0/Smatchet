// Which queued writes a real headless AppController sends while panes on two trackers are open (#3303).

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "GridPaneEvictionPolicy.h" // SetHiddenPaneGraceForTest
#include "ISyncCache.h"
#include "IssueDraft.h"
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h"
#include "TrackerFieldSchema.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

const char* const kJiraKey = "Jira@replay-trackers.example";
const char* const kGitHubKey = "GitHub@api.github.com/owner/repo";
const char* const kClosedKey = "Jira@closed.example";

/// Counts what it was sent, across threads.
class SentCounter : public smatchet_tests::FakeTrackerClient {
  public:
    explicit SentCounter(const std::string& type) : FakeTrackerClient(type) {
        EnableCollaboration(true);
        SetBuildCreatePayloadResult(true, nlohmann::json::object());
        SetOnUpdateIssueFields([this]() { ++Edits; });
        OnCreateIssue = [this]() { ++Creates; };
        OnAddComment = [this]() { ++Comments; };
    }
    int Sent() const { return Edits + Creates + Comments; }
    std::atomic<int> Edits{0};
    std::atomic<int> Creates{0};
    std::atomic<int> Comments{0};
    /// The tracker kind named by the settings of the last reachability check. Read it on the thread that asked.
    std::string AskedAsKind;
    TrackerReachabilityProbeResult ProbeReachability(const TrackerConfig& cfg) override {
        AskedAsKind = cfg.TrackerType;
        return FakeTrackerClient::ProbeReachability(cfg);
    }
    /// Runs once, when the client is next asked for its mutations: in the middle of a latch.
    std::function<void()> OnNextMutations;
    ITrackerIssueMutations* Mutations() override {
        std::function<void()> act;
        act.swap(OnNextMutations);
        if (act) {
            act();
        }
        return FakeTrackerClient::Mutations();
    }
    Result<nlohmann::json, TrackerError> BuildCreatePayload(const IssueDraft& draft,
                                                            const std::vector<TrackerField>& catalog) override {
        std::vector<std::string> ids;
        for (const TrackerField& field : catalog) {
            ids.push_back(field.Id);
        }
        builtWithFields_.push_back(std::move(ids));
        return FakeTrackerClient::BuildCreatePayload(draft, catalog);
    }
    /// The field ids each issue was built with. Read it once those creates have settled.
    const std::vector<std::vector<std::string>>& BuiltWithFields() const { return builtWithFields_; }

  private:
    std::vector<std::vector<std::string>> builtWithFields_;
};

/// Also answers a field catalog fetch.
class CatalogClient : public SentCounter {
  public:
    CatalogClient() : SentCounter("Jira") {}
    std::atomic<int> Fetches{0};
    Result<TrackerFieldCatalogResult, TrackerError> FetchFieldCatalog(const TrackerConfig&,
                                                                      const std::string&) override {
        ++Fetches;
        TrackerFieldCatalogResult result;
        TrackerField field;
        field.Id = "jira_field";
        result.Fields.push_back(field);
        return Result<TrackerFieldCatalogResult, TrackerError>::Ok(result);
    }
    std::string ExtractProjectFromQuery(const std::string& query) const override {
        return query.empty() ? std::string() : std::string("PROJ");
    }
};

template <typename Pred> bool WaitUntil(Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

/// What still waits under one tracker's key.
struct Waiting {
    int Rows = 0;
    int Attempts = 0;
};

/// A focused GitHub pane and a second pane on Jira, each with a client of its own.
struct Rig {
    smatchet_tests::OfflineQueueTestEnvGuard Env;
    AppController App;
    std::shared_ptr<SentCounter> GitHub = std::make_shared<SentCounter>("GitHub");
    std::shared_ptr<SentCounter> Jira = std::make_shared<SentCounter>("Jira");
    GridLiveContext* GitHubPane = nullptr;
    GridLiveContext* JiraPane = nullptr;
    std::shared_ptr<ISyncCache> Cache;

    Rig() {
        App.SetLegacyCacheImportEnabled(false);
        App.Initialize(":memory:", "Jira");
        REQUIRE(App.WaitForLocalCacheOpen(std::chrono::seconds(20)));
        GitHubPane = App.EnsurePaneContextLive("github", "GitHub");
        JiraPane = App.EnsurePaneContextLive("jira", "Jira");
        REQUIRE(GitHubPane != nullptr);
        REQUIRE(JiraPane != nullptr);
        (void)GitHubPane->InstallBackend(GitHub, kGitHubKey);
        (void)JiraPane->InstallBackend(Jira, kJiraKey);
        App.SetFocusedPane("github");
        Cache = GridContextDepsAdapter(App).CacheShared();
        REQUIRE(Cache);
    }

    void QueueCreate(const std::string& key) {
        IssueDraft draft;
        draft.ProjectKey = "PROJ";
        draft.IssueTypeId = "10001";
        draft.IssueTypeName = "Story";
        draft.FieldValues["summary"] = "new";
        REQUIRE(Cache->EnqueuePendingCreate(key, IssueDraftHelpers::ToJson(draft)) > 0);
    }

    static void SetFields(GridLiveContext& pane, const char* fieldId) {
        TrackerField field;
        field.Id = fieldId;
        std::lock_guard<std::mutex> lock(pane.fieldCatalog.availableFieldsMutex_);
        pane.fieldCatalog.AvailableFields = std::make_shared<std::vector<TrackerField>>(1, field);
    }

    static void SetIssueTypes(GridLiveContext& pane, std::vector<TrackerIssueTypeCreateMeta> types) {
        std::lock_guard<std::mutex> lock(pane.fieldCatalog.availableFieldsMutex_);
        pane.fieldCatalog.AvailableIssueTypeMeta =
            std::make_shared<std::vector<TrackerIssueTypeCreateMeta>>(std::move(types));
    }

    /// Queues an edit, a create and a comment under `key`.
    void QueueOneOfEach(const std::string& key, const std::string& issue) {
        QueueCreate(key);
        REQUIRE(Cache->EnqueuePendingFieldEdit(key, issue, "summary", R"({"summary":"mine"})") > 0);
        REQUIRE(
            Cache->EnqueuePendingAction(key, "comment_add", issue,
                                        smatchet::pendingaction::BuildCommentActionPayload("hello", std::time(nullptr)),
                                        PendingActionState::kPending) > 0);
    }

    Waiting WaitingFor(const std::string& key) {
        Waiting out;
        const auto count = [&out, &key](const std::string& rowKey, int attempts) {
            if (rowKey == key) {
                ++out.Rows;
                out.Attempts += attempts;
            }
        };
        for (const PendingFieldEditRecord& row : Cache->LoadPendingFieldEdits()) {
            count(row.BackendKey, row.Attempts);
        }
        for (const PendingCreate& row : Cache->LoadPendingCreates()) {
            count(row.BackendKey, row.Attempts);
        }
        for (const PendingActionRecord& row : Cache->LoadPendingActions()) {
            count(row.BackendKey, row.Attempts);
        }
        return out;
    }

    /// Focuses the Jira pane once the services know the create queued for it. It was not sent: that pane has no
    /// catalog.
    void FocusJiraWithQueuesLoaded() {
        App.SetFocusedPane("github");
        App.RetryOfflineQueuesNow();
        REQUIRE(WaitUntil([this]() {
            App.TickOfflineCreates();
            return !App.GetOfflineQueueSnapshot()->PendingCreates.empty();
        }));
        App.SetFocusedPane("jira");
    }

    void Tick() {
        App.TickOfflineCreates();
        App.TickOfflineFieldEdits();
        App.TickPendingActions();
    }

    /// Runs frames until nothing waits under `key`. False when that takes too long.
    bool Drains(const std::string& key) {
        return WaitUntil([&]() {
            Tick();
            return WaitingFor(key).Rows == 0;
        });
    }

    void RunFrames(std::chrono::milliseconds time) {
        const auto end = std::chrono::steady_clock::now() + time;
        while (std::chrono::steady_clock::now() < end) {
            Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
};

} // namespace

TEST_CASE("Replay trackers: the queued writes of every open pane's tracker are sent, whatever has the focus (#3303)") {
    Rig rig;
    rig.SetFields(*rig.JiraPane, "jira_field");
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    rig.QueueOneOfEach(kJiraKey, "PROJ-1");
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(kGitHubKey));
    REQUIRE(rig.Drains(kJiraKey));
    for (const std::shared_ptr<SentCounter>& client : {rig.GitHub, rig.Jira}) { // each its own rows, once
        CHECK(client->Edits == 1);
        CHECK(client->Creates == 1);
        CHECK(client->Comments == 1);
    }
}

TEST_CASE("Replay trackers: a tracker that hangs does not hold up another one's queue (#3303)") {
    Rig rig;
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    rig.Jira->SetOnUpdateIssueFields([&rig, released]() {
        ++rig.Jira->Edits;
        released.wait();
    });
    REQUIRE(rig.Cache->EnqueuePendingFieldEdit(kJiraKey, "PROJ-1", "summary", R"({"summary":"mine"})") > 0);
    rig.App.RetryOfflineQueuesNow();
    const bool hangs = WaitUntil([&rig]() {
        rig.Tick();
        return rig.Jira->Edits == 1;
    });
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    rig.App.RetryOfflineQueuesNow();
    const bool drained = rig.Drains(kGitHubKey);
    CHECK(rig.WaitingFor(kJiraKey).Rows == 1);
    release.set_value();
    CHECK(hangs);
    CHECK(drained);
    CHECK(rig.Drains(kJiraKey));
    CHECK(rig.Jira->Edits == 1); // the retry above started no second pass for it
}

TEST_CASE("Replay trackers: two panes on one tracker send its rows once (#3303)") {
    Rig rig;
    GridLiveContext* const second = rig.App.EnsurePaneContextLive("jira-2", "Jira");
    REQUIRE(second != nullptr);
    const std::shared_ptr<SentCounter> client = std::make_shared<SentCounter>("Jira");
    (void)second->InstallBackend(client, kJiraKey);
    rig.SetFields(*second, "jira_field"); // only one of the two has loaded its catalog
    rig.QueueOneOfEach(kJiraKey, "PROJ-1");
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(kJiraKey));
    rig.RunFrames(std::chrono::milliseconds(100));
    CHECK(rig.Jira->Sent() + client->Sent() == 3);
}

TEST_CASE("Replay trackers: a create of an unfocused pane waits for that pane's catalog (#3303)") {
    Rig rig;
    rig.QueueCreate(kJiraKey);
    rig.App.RetryOfflineQueuesNow();
    rig.RunFrames(std::chrono::milliseconds(200));
    CHECK(rig.Jira->Creates == 0);
    CHECK(rig.WaitingFor(kJiraKey).Attempts == 0);
    CHECK(rig.App.ReplayOfflineQueuesNow(true).Reason == "held-rows");
    rig.SetFields(*rig.JiraPane, "jira_field");
    REQUIRE(rig.Drains(kJiraKey));
    CHECK(rig.Jira->Creates == 1);
}

TEST_CASE("Replay trackers: replay-now sends to the trackers that answer and counts only those (#3303)") {
    Rig rig;
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    REQUIRE(rig.Cache->EnqueuePendingFieldEdit(kJiraKey, "PROJ-1", "summary", R"({"summary":"mine"})") > 0);
    GridContextDepsAdapter github(rig.App, *rig.GitHubPane);
    github.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    const OfflineReplayStart start = rig.App.ReplayOfflineQueuesNow(true);
    CHECK(start.Started);
    CHECK(start.FieldEdits == 1);
    CHECK(start.Creates == 0);
    CHECK(start.Actions == 0);
    GridContextDepsAdapter jira(rig.App, *rig.JiraPane);
    jira.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    const OfflineReplayStart none = rig.App.ReplayOfflineQueuesNow(true);
    CHECK_FALSE(none.Started);
    CHECK(none.Reason == "tracker-offline");
    CHECK(none.FieldEdits == 2);
}

TEST_CASE("Replay trackers: a failed sync of an unfocused pane holds only its own tracker's queue (#3303)") {
    Rig rig;
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    GridContextDepsAdapter jira(rig.App, *rig.JiraPane);
    jira.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    jira.PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::now());
    CHECK(jira.AskReplayGate(kJiraKey) == smatchet::sync::ReplayGate::Wait);
    REQUIRE(rig.Drains(kGitHubKey));
    CHECK(rig.GitHub->Sent() == 3);
    CHECK(rig.GitHub->ProbeReachabilityCallCount() == 0u); // it was never in doubt
}

TEST_CASE("Replay trackers: a tracker that was down is asked once before anything is sent (#3303)") {
    Rig rig;
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    GridContextDepsAdapter github(rig.App, *rig.GitHubPane);
    github.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    rig.GitHub->SetReachabilityResult(TrackerReachabilityProbeKind::ServiceUnavailable, "maintenance");
    rig.App.RetryOfflineQueuesNow(); // its check is due now
    REQUIRE(WaitUntil([&]() {
        rig.Tick();
        return github.AskReplayGate(kGitHubKey) == smatchet::sync::ReplayGate::Wait;
    }));
    rig.RunFrames(std::chrono::milliseconds(300));
    CHECK(rig.GitHub->Sent() == 0);
    CHECK(rig.WaitingFor(kGitHubKey).Rows == 3);
    CHECK(rig.WaitingFor(kGitHubKey).Attempts == 0);
    CHECK(rig.GitHub->ProbeReachabilityCallCount() == 1u); // for all three queues

    rig.GitHub->SetReachabilityResult(TrackerReachabilityProbeKind::AuthenticatedReachable);
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(kGitHubKey));
    CHECK(rig.GitHub->Sent() == 3);
    CHECK(rig.GitHub->ProbeReachabilityCallCount() == 2u);
}

TEST_CASE("Replay trackers: a send that fails in an outage makes the next pass ask first, focused or not (#3303)") {
    Rig rig;
    rig.App.SetFocusedPane("jira");
    REQUIRE(rig.Cache->EnqueuePendingFieldEdit(kGitHubKey, "owner/repo#1", "summary", R"({"summary":"mine"})") > 0);
    rig.GitHub->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("no route"));
    rig.GitHub->SetReachabilityResult(TrackerReachabilityProbeKind::TransportDown, "no route");
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(WaitUntil([&rig]() {
        rig.Tick();
        return rig.WaitingFor(kGitHubKey).Attempts == 1;
    }));
    for (int retry = 0; retry < 12; ++retry) { // more passes than a row has attempts
        rig.App.RetryOfflineQueuesNow();
        rig.RunFrames(std::chrono::milliseconds(20));
    }
    CHECK(rig.GitHub->Edits == 1);
    CHECK(rig.GitHub->ProbeReachabilityCallCount() > 0u);
    CHECK(rig.WaitingFor(kGitHubKey).Attempts == 1);
}

TEST_CASE("Replay trackers: a tracker that answers its check may be sent to at once (#3303)") {
    using smatchet::sync::ReplayGate;
    Rig rig;
    rig.App.SetFocusedPane("jira");
    GridContextDepsAdapter github(rig.App, *rig.GitHubPane);
    const LatchedReplayBackend target = github.LatchReplayTargets().front();
    REQUIRE(target.CacheKey == kGitHubKey);
    github.RequestConnectivityProbe(kGitHubKey); // a send failed
    REQUIRE(github.AskReplayGate(kGitHubKey) == ReplayGate::CheckFirst);
    CHECK(github.CheckTargetAnswers(target));
    CHECK(github.AskReplayGate(kGitHubKey) == ReplayGate::Send); // though no row was sent yet
    CHECK(rig.GitHub->AskedAsKind == "GitHub");                  // the settings name the focused tracker's kind
}

TEST_CASE("Replay trackers: only a send to the focused tracker says that tracker is back (#3303)") {
    Rig rig;
    const char* sentTo = nullptr;
    SUBCASE("the other pane's") { sentTo = kJiraKey; }
    SUBCASE("the focused pane's") { sentTo = kGitHubKey; }
    REQUIRE(rig.Cache->EnqueuePendingFieldEdit(sentTo, "ONE-1", "summary", R"({"summary":"mine"})") > 0);
    (void)rig.App.ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny();
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(sentTo));
    if (sentTo == kGitHubKey) {
        CHECK(WaitUntil([&rig]() { return rig.App.ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny(); }));
    } else {
        rig.RunFrames(std::chrono::milliseconds(100));
        CHECK_FALSE(rig.App.ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny());
    }
}

TEST_CASE("Replay trackers: the rows of a tracker that was down go as soon as it answers (#3303)") {
    Rig rig;
    REQUIRE(rig.Cache->EnqueuePendingFieldEdit(kGitHubKey, "owner/repo#1", "summary", R"({"summary":"mine"})") > 0);
    rig.App.SetFocusedPane("jira");
    GridContextDepsAdapter github(rig.App, *rig.GitHubPane);
    github.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    github.PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::now()); // by 25 s
    rig.RunFrames(std::chrono::milliseconds(100));
    REQUIRE(rig.GitHub->Sent() == 0);
    const auto from = std::chrono::steady_clock::now();
    SUBCASE("to the connectivity monitor") { github.NoteProbedTracker(kGitHubKey, false); }
    SUBCASE("to its own pane's sync") { github.RequestDeferredLiveTrackerBackendSuccessNotify(); }
    SUBCASE("to the check that replay-now asks for") {
        CHECK(rig.App.ReplayOfflineQueuesNow(false).Reason == "tracker-offline");
        REQUIRE(WaitUntil([&rig]() {
            rig.App.mainThreadDispatcher.Drain();
            rig.Tick();
            return rig.GitHub->ProbeReachabilityCallCount() > 0u;
        }));
    }
    REQUIRE(rig.Drains(kGitHubKey));
    CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(15));
    CHECK(rig.GitHub->Edits == 1);
}

TEST_CASE("Replay trackers: a live write in an outage makes the monitor ask the focused tracker at once (#3303)") {
    Rig rig;
    const TrackerConfig cfg = ConfigManager::Load();
    GridContextDepsAdapter github(rig.App, *rig.GitHubPane);
    const auto probes = [&]() {
        rig.App.TickTrackerConnectivityMonitor(cfg);
        return rig.GitHub->ProbeReachabilityCallCount();
    };
    REQUIRE(WaitUntil([&]() { return probes() == 1u; })); // the first scheduled probe; the next one is far away
    REQUIRE(WaitUntil([&]() {
        (void)probes();
        return rig.App.GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable;
    }));
    const GridContextDepsAdapter& liveWrites = github;
    liveWrites.RequestDeferredLiveTrackerBackendSuccessNotify(); // nothing is in doubt: no extra probe
    for (int frame = 0; frame < 50; ++frame) {
        CHECK(probes() == 1u);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    github.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    REQUIRE(github.AskReplayGate(kGitHubKey) == smatchet::sync::ReplayGate::Wait);
    liveWrites.RequestDeferredLiveTrackerBackendSuccessNotify();
    CHECK(WaitUntil([&]() {
        (void)probes();
        return github.AskReplayGate(kGitHubKey) == smatchet::sync::ReplayGate::Send;
    }));
}

TEST_CASE("Replay trackers: a pane that goes away during its tracker's pass loses and doubles nothing (#3303)") {
    Rig rig;
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    rig.Jira->SetOnUpdateIssueFields([&rig, released]() {
        ++rig.Jira->Edits;
        released.wait();
    });
    REQUIRE(rig.Cache->EnqueuePendingFieldEdit(kJiraKey, "PROJ-1", "summary", R"({"summary":"mine"})") > 0);
    rig.App.RetryOfflineQueuesNow();
    const bool sending = WaitUntil([&rig]() {
        rig.Tick();
        return rig.Jira->Edits == 1;
    });
    bool gone = true;
    SUBCASE("it is closed, and retired") {
        smatchet::SetHiddenPaneGraceForTest(std::chrono::milliseconds(1));
        gone = WaitUntil([&rig]() {
            rig.App.TickAllContexts();
            const std::vector<LatchedReplayBackend> open = GridContextDepsAdapter(rig.App).LatchReplayTargets();
            return std::none_of(open.begin(), open.end(),
                                [](const LatchedReplayBackend& target) { return target.CacheKey == kJiraKey; });
        });
        smatchet::SetHiddenPaneGraceForTest(std::chrono::milliseconds(0)); // the usual one again
    }
    SUBCASE("a new pane takes its id") { rig.App.ErasePaneOwnedTicketIds("jira"); }
    rig.App.RetryOfflineQueuesNow();
    release.set_value(); // before any REQUIRE: the pass must end
    REQUIRE(sending);
    REQUIRE(gone);
    REQUIRE(rig.Drains(kJiraKey));
    rig.RunFrames(std::chrono::milliseconds(100));
    CHECK(rig.Jira->Edits == 1);
}

TEST_CASE("Replay trackers: a quit during a pass waits for the row being sent and sends no other (#3303)") {
    std::unique_ptr<Rig> rig = std::make_unique<Rig>();
    const std::shared_ptr<SentCounter> client = rig->Jira;
    const GridContextDepsAdapter app(rig->App);
    std::atomic<bool> sawQuit{false};
    client->SetOnUpdateIssueFields([&client, &app, &sawQuit]() {
        ++client->Edits;
        sawQuit = WaitUntil([&app]() { return app.IsShuttingDown(); });
    });
    for (const char* issue : {"PROJ-1", "PROJ-2"}) {
        REQUIRE(rig->Cache->EnqueuePendingFieldEdit(kJiraKey, issue, "summary", R"({"summary":"mine"})") > 0);
    }
    rig->App.RetryOfflineQueuesNow();
    REQUIRE(WaitUntil([&]() {
        rig->Tick();
        return client->Edits == 1;
    }));
    rig.reset();
    CHECK(sawQuit);
    CHECK(client->Edits == 1);
}

TEST_CASE("Replay trackers: a tracker in doubt that the settings do not name now is not asked (#3303)") {
    Rig rig; // the Jira pane's site is not the active one
    REQUIRE(rig.Cache->EnqueuePendingFieldEdit(kJiraKey, "PROJ-1", "summary", R"({"summary":"mine"})") > 0);
    const GridContextDepsAdapter focused(rig.App);
    CHECK(rig.App.ReplayOfflineQueuesNow(true).Started);
    GridContextDepsAdapter(rig.App, *rig.JiraPane).RequestConnectivityProbe(kJiraKey); // a send failed
    CHECK(focused.AskReplayGate(kJiraKey) == smatchet::sync::ReplayGate::Wait);
    const OfflineReplayStart start = rig.App.ReplayOfflineQueuesNow(true);
    CHECK_FALSE(start.Started);
    CHECK(start.Reason == "tracker-offline");
    CHECK(start.FieldEdits == 1);
    rig.App.RetryOfflineQueuesNow();
    rig.RunFrames(std::chrono::milliseconds(200));
    CHECK(rig.Jira->Sent() == 0);
    CHECK(rig.Jira->ProbeReachabilityCallCount() == 0u);
}

TEST_CASE("Replay trackers: the writes of a tracker with no open pane stay queued with no attempt spent (#3303)") {
    Rig rig;
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    rig.QueueOneOfEach(kClosedKey, "GONE-1");
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(kGitHubKey));
    rig.RunFrames(std::chrono::milliseconds(300));
    CHECK(rig.WaitingFor(kClosedKey).Rows == 3);
    CHECK(rig.WaitingFor(kClosedKey).Attempts == 0);
    CHECK(rig.Jira->Sent() == 0);
    CHECK(rig.GitHub->Sent() == 3);
}

TEST_CASE("Replay trackers: a queued create is checked by the rules of its own tracker, not the focused one (#3303)") {
    Rig rig;
    TrackerIssueTypeCreateMeta strict; // only the GitHub pane asks for this field
    strict.IssueTypeId = "10001";
    strict.RequiredFieldIds = {"only_there"};
    rig.SetIssueTypes(*rig.GitHubPane, {strict});
    rig.App.SetFocusedPane("jira");
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    rig.Jira->OnCreateIssue = [&rig, released]() {
        ++rig.Jira->Creates;
        released.wait();
    };
    rig.QueueCreate(kJiraKey);
    rig.QueueCreate(kJiraKey);
    rig.App.RetryOfflineQueuesNow();
    const bool sending = WaitUntil([&rig]() {
        rig.Tick();
        return rig.Jira->Creates == 1;
    });
    rig.App.SetFocusedPane("github"); // while the first of the two is out
    release.set_value();
    REQUIRE(sending);
    CHECK(WaitUntil([&rig]() { return rig.WaitingFor(kJiraKey).Rows == 0 || rig.WaitingFor(kJiraKey).Attempts > 0; }));
    CHECK(rig.Jira->Creates == 2);
    CHECK(rig.WaitingFor(kJiraKey).Attempts == 0);
    CHECK(rig.GitHub->Sent() == 0);
}

TEST_CASE("Replay trackers: a queued create is built with the fields of its own tracker (#3303)") {
    Rig rig;
    rig.SetFields(*rig.GitHubPane, "github_field");
    // The focus moves after the client was latched and before the worker builds the issue.
    rig.QueueCreate(kJiraKey);
    rig.FocusJiraWithQueuesLoaded();
    rig.SetFields(*rig.JiraPane, "jira_field");
    rig.Jira->OnNextMutations = [&rig]() { rig.App.SetFocusedPane("github"); };
    rig.App.TickOfflineCreates();
    REQUIRE(WaitUntil([&rig]() { return rig.WaitingFor(kJiraKey).Rows == 0; }));
    CHECK(rig.Jira->Creates == 1);
    REQUIRE(rig.Jira->BuiltWithFields().size() == 1u);
    CHECK(rig.Jira->BuiltWithFields()[0] == std::vector<std::string>{"jira_field"});
}

TEST_CASE("Replay trackers: a create waits when the pane changes its client while a tick reads it (#3303)") {
    Rig rig;
    rig.QueueCreate(kJiraKey);
    rig.FocusJiraWithQueuesLoaded();
    rig.Jira->OnNextMutations = [&rig]() { (void)rig.JiraPane->InstallBackend(rig.Jira, kJiraKey); };
    SUBCASE("the latch gives neither list") {
        const LatchedReplayBackend latched =
            GridContextDepsAdapter(rig.App, *rig.JiraPane).LatchReplayTargets().front();
        CHECK(latched.CacheKey == kJiraKey);
        CHECK_FALSE(latched.Fields);
        CHECK_FALSE(latched.IssueTypes);
    }
    SUBCASE("the tick after it sends the create") {
        rig.App.TickOfflineCreates();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(rig.Jira->Creates == 0);
        rig.App.TickOfflineCreates();
        CHECK(WaitUntil([&rig]() { return rig.WaitingFor(kJiraKey).Rows == 0; }));
        CHECK(rig.Jira->Creates == 1);
    }
}

TEST_CASE("Replay trackers: a site switch drops the old site's rules with its client (#3303)") {
    Rig rig;
    const char* const second = "Jira@second.example";
    TrackerIssueTypeCreateMeta strict;
    strict.IssueTypeId = "10001";
    strict.RequiredFieldIds = {"only_there"};
    rig.SetIssueTypes(*rig.JiraPane, {strict}); // the first site's
    rig.QueueCreate(second);
    rig.FocusJiraWithQueuesLoaded();
    std::unique_ptr<SentCounter> client = std::make_unique<SentCounter>("Jira");
    const SentCounter& sent = *client;
    GridContextDepsAdapter(rig.App, *rig.JiraPane).SetBackend(std::move(client), second);
    rig.App.TickOfflineCreates(); // before the frame has noticed the switch
    REQUIRE(WaitUntil([&]() { return rig.WaitingFor(second).Rows == 0 || rig.WaitingFor(second).Attempts > 0; }));
    CHECK(rig.WaitingFor(second).Attempts == 0);
    CHECK(sent.Creates == 1);
}

TEST_CASE("Replay trackers: a pane that takes over a closed pane's id loads its own catalog (#3303)") {
    Rig rig;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "recycled.example";
    cfg.Email = "someone@example.invalid";
    ConfigManager::Save(cfg);
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    {
        GridContextFieldCatalog& catalog = rig.GitHubPane->fieldCatalog;
        TrackerField field;
        field.Id = "github_field";
        std::lock_guard<std::mutex> lock(catalog.availableFieldsMutex_);
        catalog.ReplaceListsLocked(std::vector<TrackerField>(1, field), {}, {});
        catalog.fieldCatalogEverLoaded_ = true;
        catalog.currentCatalogProjectKey_ = "owner/repo";
    }
    rig.App.SetFocusedPane("jira");
    // The GitHub tab is closed, and a new Jira tab gets its id while the old pane's state is still there.
    rig.App.ErasePaneOwnedTicketIds("github");
    REQUIRE(rig.App.EnsurePaneContextLive("github", "Jira") == rig.GitHubPane);
    rig.QueueCreate(key);
    std::unique_ptr<CatalogClient> client = std::make_unique<CatalogClient>();
    const CatalogClient& sent = *client;
    GridContextDepsAdapter(rig.App, *rig.GitHubPane).SetBackend(std::move(client), key);
    SUBCASE("a view of no single project") { rig.App.KickPaneCatalogFetchForTest("github", cfg, ""); }
    SUBCASE("a view of one project") { rig.App.KickPaneCatalogFetchForTest("github", cfg, "project = PROJ"); }
    const auto fieldId = [&rig]() {
        std::lock_guard<std::mutex> lock(rig.GitHubPane->fieldCatalog.availableFieldsMutex_);
        const std::vector<TrackerField>& fields = *rig.GitHubPane->fieldCatalog.AvailableFields;
        return fields.empty() ? std::string() : fields.front().Id;
    };
    REQUIRE(WaitUntil([&]() {
        rig.App.mainThreadDispatcher.Drain();
        return fieldId() == "jira_field";
    }));
    CHECK(sent.Fetches == 1);
    rig.App.SetFocusedPane("github");
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(key));
    CHECK(sent.Creates == 1);
    REQUIRE(sent.BuiltWithFields().size() == 1u);
    const std::vector<std::string>& builtWith = sent.BuiltWithFields()[0]; // Jira's standard fields are in it too
    CHECK(std::count(builtWith.begin(), builtWith.end(), "jira_field") == 1);
    CHECK(std::count(builtWith.begin(), builtWith.end(), "github_field") == 0);
}
