// Which queued writes a real headless AppController sends while panes on two trackers are open (#3303).

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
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

    static void SetIssueTypes(GridLiveContext& pane, std::vector<TrackerIssueTypeCreateMeta> types) {
        std::lock_guard<std::mutex> lock(pane.fieldCatalog.availableFieldsMutex_);
        pane.fieldCatalog.AvailableIssueTypeMeta = std::move(types);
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

TEST_CASE("Replay trackers: the queued writes of an unfocused pane's tracker wait for the focus (#3303)") {
    Rig rig;
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    rig.QueueOneOfEach(kJiraKey, "PROJ-1");
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(kGitHubKey));
    rig.RunFrames(std::chrono::milliseconds(300));
    CHECK(rig.GitHub->Edits == 1);
    CHECK(rig.GitHub->Creates == 1);
    CHECK(rig.GitHub->Comments == 1);
    CHECK(rig.Jira->Sent() == 0);
    CHECK(rig.WaitingFor(kJiraKey).Rows == 3);
    CHECK(rig.WaitingFor(kJiraKey).Attempts == 0);

    rig.App.SetFocusedPane("jira");
    rig.App.RetryOfflineQueuesNow();
    REQUIRE(rig.Drains(kJiraKey));
    CHECK(rig.Jira->Edits == 1);
    CHECK(rig.Jira->Creates == 1);
    CHECK(rig.Jira->Comments == 1);
    CHECK(rig.GitHub->Sent() == 3);
}

TEST_CASE("Replay trackers: a failed sync of an unfocused pane pauses the focused tracker's queue too (#3303)") {
    Rig rig;
    rig.QueueOneOfEach(kGitHubKey, "owner/repo#1");
    rig.App.RetryOfflineQueuesNow(); // rereads the queues; the first tick after it only waits for that
    GridContextDepsAdapter(rig.App, *rig.JiraPane)
        .PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::now());
    const int before = rig.GitHub->Sent();
    rig.RunFrames(std::chrono::milliseconds(300));
    CHECK(rig.GitHub->Sent() == before);
    CHECK(rig.WaitingFor(kGitHubKey).Attempts == 0);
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

TEST_CASE("Replay trackers: a queued create is checked by the rules of the pane focused at that moment (#3303)") {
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
    CHECK(rig.Jira->Creates == 1); // the second is refused for a field that only GitHub asks for
    CHECK(rig.WaitingFor(kJiraKey).Attempts == 1);
    CHECK(rig.GitHub->Sent() == 0);
}
