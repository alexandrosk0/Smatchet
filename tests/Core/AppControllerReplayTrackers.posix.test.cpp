// Which queued writes a real headless AppController sends while panes on two trackers are open (#3303).

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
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

    /// Focuses the Jira pane once the services know what the test queued for it. Nothing is sent yet.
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
    const auto oneField = [](const char* id) {
        TrackerField field;
        field.Id = id;
        return std::make_shared<std::vector<TrackerField>>(1, field);
    };
    {
        std::lock_guard<std::mutex> lock(rig.JiraPane->fieldCatalog.availableFieldsMutex_);
        rig.JiraPane->fieldCatalog.AvailableFields = oneField("jira_field");
    }
    {
        std::lock_guard<std::mutex> lock(rig.GitHubPane->fieldCatalog.availableFieldsMutex_);
        rig.GitHubPane->fieldCatalog.AvailableFields = oneField("github_field");
    }
    // The focus moves after the client was latched and before the worker builds the issue.
    rig.QueueCreate(kJiraKey);
    rig.FocusJiraWithQueuesLoaded();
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
        const LatchedReplayBackend latched = GridContextDepsAdapter(rig.App, *rig.JiraPane).LatchReplayBackend();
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
