// The offline queues of two trackers over one shared queue database (plan offline-replay-every-open-tracker, #3303).
//
// The app has one pair of queue services. A tick starts one pass per open tracker, on workers that run at the same
// time; the last case here drives that with real threads. The cases before it use one service per tracker over one
// cache and interleave them in a fixed order: whatever the order, each sends only the rows of its own `backend_key`.
// LocalCacheManager serializes its one SQLite connection itself, and FakeSyncCache locks every method.

#include "../support/AuditEventWindow.h"
#include "../support/FakeOfflineQueueDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "IssueDraft.h"
#include "OfflineQueueService.h"
#include "PendingActionPolicyPure.h"
#include "Persistence/FieldEditAuditSource.h"
#include "Sync/PendingActionQueueService.h"

#include <nlohmann/json.hpp>
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using smatchet_tests::FakeOfflineQueueDeps;
using smatchet_tests::FakeTrackerClient;
using smatchet_tests::OfflineQueueTestEnvGuard;

namespace {

// Two services share ONE queue DB. `SharedCacheDeps` points its `Cache()` at the externally-owned shared
// manager and carries this context's backend key + its own `FakeTrackerClient` backend.
class SharedCacheDeps : public FakeOfflineQueueDeps {
  public:
    SharedCacheDeps(ISyncCache* shared, std::string key) : shared_(shared) { CacheBackendKeyImpl = std::move(key); }
    ISyncCache* Cache() override { return shared_; }
    // DR6: match the overridden Cache() — a non-owning aliasing shared_ptr over the SAME
    // externally-owned shared cache. Without this, the base CacheShared() would hand back the
    // orphaned per-fixture fake cache, not shared_.
    std::shared_ptr<ISyncCache> CacheShared() override {
        return std::shared_ptr<ISyncCache>(std::shared_ptr<void>(), shared_);
    }

  private:
    ISyncCache* shared_;
};

IssueDraft MakeDraft(const std::string& summary) {
    IssueDraft d;
    d.ProjectKey = "PROJ";
    d.IssueTypeId = "10001";
    d.IssueTypeName = "Story";
    d.FieldValues["summary"] = summary;
    return d;
}

// Prime a deps' backend so `QueueCreateOffline` replay can build + create. The build payload is
// tagged per backend so a leaked cross-backend create would be visible in the call recording.
void PrimeCreate(FakeOfflineQueueDeps& deps, const std::string& tag) {
    deps.BackendImpl->SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"origin", tag}}}});
    TrackerField f;
    f.Id = "summary";
    f.Name = "summary";
    f.Type = "string";
    deps.Fields = {f};
}

std::string FieldPayload(const std::string& v) { return nlohmann::json{{"summary", v}}.dump(); }

} // namespace

TEST_CASE("two-backend interleaved offline replay: each backend replays ONLY its own backend_key rows; "
          "the other backend's rows stay queued untouched (multi-grid Slice 4 isolation)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::FakeSyncCache sharedCache; // ONE shared queue store for both panes

    SharedCacheDeps jira(&sharedCache, "Jira");
    SharedCacheDeps github(&sharedCache, "GitHub");
    PrimeCreate(jira, "jira-origin");
    PrimeCreate(github, "github-origin");

    // Script two create successes + two field-edit successes per backend.
    jira.BackendImpl->EnqueueCreateIssueSuccess("JIRA-101");
    jira.BackendImpl->EnqueueCreateIssueSuccess("JIRA-102");
    jira.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    jira.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    github.BackendImpl->EnqueueCreateIssueSuccess("GH-1");
    github.BackendImpl->EnqueueCreateIssueSuccess("GH-2");
    github.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    github.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcJiraOwner = smatchet_tests::NewQueueService(jira);
    OfflineQueueService& svcJira = *svcJiraOwner;
    const auto svcGitHubOwner = smatchet_tests::NewQueueService(github);
    OfflineQueueService& svcGitHub = *svcGitHubOwner;

    // --- Both panes queue while offline, fully INTERLEAVED (the logical-concurrency schedule).
    std::string err;
    const std::int64_t jc1 = svcJira.QueueCreateOffline(MakeDraft("j-create-1"));
    const std::int64_t gc1 = svcGitHub.QueueCreateOffline(MakeDraft("g-create-1"));
    const std::int64_t je1 =
        svcJira.QueueFieldEditOffline("JIRA-5", "summary", FieldPayload("jv1"), err, std::string());
    const std::int64_t ge1 =
        svcGitHub.QueueFieldEditOffline("OWN/REPO#5", "summary", FieldPayload("gv1"), err, std::string());
    const std::int64_t gc2 = svcGitHub.QueueCreateOffline(MakeDraft("g-create-2"));
    const std::int64_t jc2 = svcJira.QueueCreateOffline(MakeDraft("j-create-2"));
    const std::int64_t ge2 =
        svcGitHub.QueueFieldEditOffline("OWN/REPO#6", "summary", FieldPayload("gv2"), err, std::string());
    const std::int64_t je2 =
        svcJira.QueueFieldEditOffline("JIRA-6", "summary", FieldPayload("jv2"), err, std::string());
    REQUIRE(jc1 > 0);
    REQUIRE(gc1 > 0);
    REQUIRE(je1 > 0);
    REQUIRE(ge1 > 0);
    REQUIRE(gc2 > 0);
    REQUIRE(jc2 > 0);
    REQUIRE(ge2 > 0);
    REQUIRE(je2 > 0);

    // The shared queue now holds 4 creates + 4 edits, each stamped with its OWNING pane's key.
    {
        const auto creates = sharedCache.LoadPendingCreates();
        REQUIRE(creates.size() == 4);
        const auto edits = sharedCache.LoadPendingFieldEdits();
        REQUIRE(edits.size() == 4);
    }

    // --- Jira comes online and replays. Strict-equality filter ⇒ only the 2 Jira rows fire.
    svcJira.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svcJira.TickOfflineCreates();
    svcJira.TickOfflineFieldEdits();

    // Only the Jira backend was touched; the GitHub backend never saw a single call.
    CHECK(jira.BackendImpl->CreateIssueCallCount() == 2u);
    CHECK(jira.BackendImpl->UpdateIssueFieldsCallCount() == 2u);
    CHECK(github.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(github.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    // Every create the Jira backend processed carried the Jira-origin build payload — no
    // GitHub-origin payload ever reached the wrong backend.
    for (const auto& call : jira.BackendImpl->CreateIssueCalls()) {
        CHECK(call.Fields.at("fields").at("origin") == "jira-origin");
    }

    // The GitHub rows remain queued, UNTOUCHED: exactly the GitHub ids, GitHub key, attempts 0,
    // nothing dead-lettered.
    {
        const auto remCreates = sharedCache.LoadPendingCreates();
        REQUIRE(remCreates.size() == 2);
        CHECK(remCreates[0].Id == gc1);
        CHECK(remCreates[1].Id == gc2);
        for (const auto& r : remCreates) {
            CHECK(r.BackendKey == "GitHub");
            CHECK(r.Attempts == 0);
        }
        const auto remEdits = sharedCache.LoadPendingFieldEdits();
        REQUIRE(remEdits.size() == 2);
        CHECK(remEdits[0].Id == ge1);
        CHECK(remEdits[1].Id == ge2);
        for (const auto& r : remEdits) {
            CHECK(r.BackendKey == "GitHub");
            CHECK(r.Attempts == 0);
        }
        CHECK(svcGitHub.GetDeadPendingCreateCount() == 0u);
        CHECK(svcGitHub.GetDeadPendingFieldEdits().empty());
    }

    // --- GitHub comes online and replays. Its 2 rows fire; the Jira backend is unchanged.
    svcGitHub.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svcGitHub.TickOfflineCreates();
    svcGitHub.TickOfflineFieldEdits();

    CHECK(github.BackendImpl->CreateIssueCallCount() == 2u);
    CHECK(github.BackendImpl->UpdateIssueFieldsCallCount() == 2u);
    CHECK(jira.BackendImpl->CreateIssueCallCount() == 2u); // unchanged — Jira backend never re-touched
    CHECK(jira.BackendImpl->UpdateIssueFieldsCallCount() == 2u);
    for (const auto& call : github.BackendImpl->CreateIssueCalls()) {
        CHECK(call.Fields.at("fields").at("origin") == "github-origin");
    }

    // The shared queue is now fully drained, nothing dead-lettered on either side.
    CHECK(sharedCache.LoadPendingCreates().empty());
    CHECK(sharedCache.LoadPendingFieldEdits().empty());
    CHECK(sharedCache.LoadDeadPendingCreates().empty());
    CHECK(sharedCache.LoadDeadPendingFieldEdits().empty());
}

TEST_CASE("two-backend dead-letter coexistence: dead rows under both keys restore under their OWN backend_key, "
          "restoring one never disturbs the other (multi-grid Slice 4)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::FakeSyncCache sharedCache;

    SharedCacheDeps jira(&sharedCache, "Jira");
    SharedCacheDeps github(&sharedCache, "GitHub");
    const auto svcJiraOwner = smatchet_tests::NewQueueService(jira);
    OfflineQueueService& svcJira = *svcJiraOwner;
    const auto svcGitHubOwner = smatchet_tests::NewQueueService(github);
    OfflineQueueService& svcGitHub = *svcGitHubOwner;

    // Dead CREATE under each key, present simultaneously.
    const std::int64_t jCreate =
        sharedCache.EnqueuePendingCreate("Jira", IssueDraftHelpers::ToJson(MakeDraft("jdead")));
    const std::int64_t gCreate =
        sharedCache.EnqueuePendingCreate("GitHub", IssueDraftHelpers::ToJson(MakeDraft("gdead")));
    sharedCache.ArchivePendingCreate(jCreate, "max_attempts", "terminal");
    sharedCache.ArchivePendingCreate(gCreate, "max_attempts", "terminal");

    // Dead FIELD EDIT under each key, present simultaneously (with merge bases).
    const std::int64_t jEdit =
        sharedCache.EnqueuePendingFieldEdit("Jira", "JIRA-9", "summary", FieldPayload("jx"), "jrich", "jscalar", true);
    const std::int64_t gEdit = sharedCache.EnqueuePendingFieldEdit("GitHub", "OWN/REPO#9", "summary",
                                                                   FieldPayload("gx"), "grich", "gscalar", true);
    sharedCache.ArchivePendingFieldEdit(jEdit, "replay_rejected", "terminal");
    sharedCache.ArchivePendingFieldEdit(gEdit, "replay_rejected", "terminal");

    REQUIRE(sharedCache.LoadDeadPendingCreates().size() == 2);
    REQUIRE(sharedCache.LoadDeadPendingFieldEdits().size() == 2);

    // Restore ONLY the GitHub dead create, via the GitHub service. It re-queues under "GitHub";
    // the Jira dead create is wholly undisturbed (still dead, still "Jira").
    const auto gSummary = svcGitHub.RestoreDeadPendingCreates({gCreate});
    CHECK(gSummary.Restored == 1);
    CHECK(gSummary.Failed == 0);
    {
        const auto active = sharedCache.LoadPendingCreates();
        REQUIRE(active.size() == 1);
        CHECK(active.front().BackendKey == "GitHub"); // restored under its OWN key (only gCreate was dead+GitHub)
        CHECK(active.front().Attempts == 0);
        const auto dead = sharedCache.LoadDeadPendingCreates();
        REQUIRE(dead.size() == 1);
        CHECK(dead.front().OriginalId == jCreate);
        CHECK(dead.front().BackendKey == "Jira"); // Jira dead row untouched + key intact
    }

    // Restore ONLY the Jira dead edit, via the Jira service. Mirror invariant for field edits:
    // re-queues under "Jira" with both bases; the GitHub dead edit stays dead under "GitHub".
    const auto jSummary = svcJira.RestoreDeadPendingFieldEdits({jEdit});
    CHECK(jSummary.Restored == 1);
    CHECK(jSummary.Failed == 0);
    {
        const auto active = sharedCache.LoadPendingFieldEdits();
        REQUIRE(active.size() == 1);
        CHECK(active.front().BackendKey == "Jira"); // restored under its OWN key
        CHECK(active.front().IssueKey == "JIRA-9"); // identity: the Jira edit, not the GitHub one
        CHECK(active.front().OriginalRichValue == "jrich");
        CHECK(active.front().OriginalValue == "jscalar");
        CHECK(active.front().HasOriginalValue);
        const auto dead = sharedCache.LoadDeadPendingFieldEdits();
        REQUIRE(dead.size() == 1);
        CHECK(dead.front().OriginalId == gEdit);
        CHECK(dead.front().BackendKey == "GitHub"); // GitHub dead edit untouched + key intact
    }
}

TEST_CASE("two-backend swap-mid-replay: a deferred Jira replay completes ONLY against Jira rows even after the "
          "Jira backend is swapped; GitHub rows + the GitHub backend are never touched (multi-grid Slice 4)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::FakeSyncCache sharedCache;

    SharedCacheDeps jira(&sharedCache, "Jira");
    SharedCacheDeps github(&sharedCache, "GitHub");
    PrimeCreate(jira, "jira-origin");
    jira.BackendImpl->EnqueueCreateIssueSuccess("JIRA-201");

    // Defer the Jira replay worker so a backend swap can land inside the replay window (the
    // Slice-3 latch seam). The GitHub service stays inline (default runner).
    std::function<void()> capturedJira;
    jira.BackgroundTaskRunner = [&capturedJira](std::function<void()> t) { capturedJira = std::move(t); };

    const auto svcJiraOwner = smatchet_tests::NewQueueService(jira);
    OfflineQueueService& svcJira = *svcJiraOwner;
    const auto svcGitHubOwner = smatchet_tests::NewQueueService(github);
    OfflineQueueService& svcGitHub = *svcGitHubOwner;

    const std::int64_t jc = svcJira.QueueCreateOffline(MakeDraft("jira swap victim"));
    const std::int64_t gc = svcGitHub.QueueCreateOffline(MakeDraft("github bystander"));
    REQUIRE(jc > 0);
    REQUIRE(gc > 0);
    // Enqueueing republishes the queue view on a worker; run it, so the tick below decides from it.
    REQUIRE(capturedJira);
    capturedJira();
    capturedJira = nullptr;

    svcJira.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svcJira.TickOfflineCreates();
    REQUIRE(capturedJira); // worker latched the Jira backend + deferred — swap window open

    // Swap the Jira backend mid-replay; the latched strong handle inside `capturedJira` keeps
    // the old Jira backend alive. The GitHub pane is entirely independent.
    std::weak_ptr<FakeTrackerClient> oldJira = jira.BackendImpl;
    jira.BackendImpl = std::make_shared<FakeTrackerClient>();
    REQUIRE_FALSE(oldJira.expired());

    capturedJira(); // Jira replay runs against the latched (old) Jira backend

    {
        std::shared_ptr<FakeTrackerClient> old = oldJira.lock();
        REQUIRE(old);
        CHECK(old->CreateIssueCallCount() == 1u);              // Jira row replayed
        CHECK(jira.BackendImpl->CreateIssueCallCount() == 0u); // new Jira backend untouched
    }
    CHECK(github.BackendImpl->CreateIssueCallCount() == 0u); // GitHub backend never touched

    // The GitHub row is still queued under "GitHub", attempts 0 — never swept into the Jira
    // replay despite running across the swap.
    const auto remaining = sharedCache.LoadPendingCreates();
    REQUIRE(remaining.size() == 1);
    CHECK(remaining.front().Id == gc);
    CHECK(remaining.front().BackendKey == "GitHub");
    CHECK(remaining.front().Attempts == 0);

    // Dropping the worker capture releases the latched old-Jira handle — no leak.
    capturedJira = nullptr;
    CHECK(oldJira.expired());
}

namespace {

/// One service's view of two open trackers. Every pass gets a thread of its own; what a pass reports is dropped,
/// because the counters of the fake are not guarded.
class ThreadedDeps : public FakeOfflineQueueDeps {
  public:
    ~ThreadedDeps() override { Join(); }
    void Join() {
        std::vector<std::thread> done;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            done.swap(threads_);
        }
        for (std::thread& thread : done) {
            thread.join();
        }
    }
    void LaunchBackgroundTask(std::function<void()> task) override {
        std::lock_guard<std::mutex> lock(mutex_);
        threads_.emplace_back(std::move(task));
    }
    void ShowCreatedIssues(const LatchedReplayBackend&, const std::vector<std::string>&) override {}
    void NoteTrackerAnswered(const std::string&) override {}
    void NoteFieldEditSent(const std::string&, const std::string&, const std::string&) override {}
    CreateLeftoverOutcome QueueCreateLeftovers(const std::string&, const std::string&,
                                               const IssueCreateResult&) override {
        return CreateLeftoverOutcome();
    }

  private:
    std::mutex mutex_;
    std::vector<std::thread> threads_;
};

} // namespace

TEST_CASE("one service sends the queues of two trackers at the same time (#3303)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    ThreadedDeps deps;
    PrimeCreate(deps, "jira-origin");
    FakeOfflineQueueDeps other; // only lends its client and lists
    other.CacheBackendKeyImpl = "GitHub";
    PrimeCreate(other, "github-origin");
    deps.OtherTargets = {other.LatchOwnBackend()};
    const auto serviceOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& service = *serviceOwner;

    constexpr int kEach = 6;
    std::atomic<int> inside{0};
    std::atomic<bool> overlapped{false};
    const auto meet = [&]() { // the two passes meet in their first send, or the wait ends
        ++inside;
        for (int i = 0; i < 2000 && inside < 2; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        overlapped = overlapped || inside >= 2;
    };
    for (FakeTrackerClient* const client : {deps.BackendImpl.get(), other.BackendImpl.get()}) {
        client->OnCreateIssue = meet;
        for (int i = 0; i < kEach; ++i) {
            client->EnqueueCreateIssueSuccess("NEW-" + std::to_string(i));
            client->EnqueueUpdateIssueFieldsSuccess();
        }
    }
    const std::string draft = IssueDraftHelpers::ToJson(MakeDraft("queued"));
    for (const char* const key : {"Jira", "GitHub"}) {
        for (int i = 0; i < kEach; ++i) {
            REQUIRE(deps.CacheImpl->EnqueuePendingCreate(key, draft) > 0);
            REQUIRE(deps.CacheImpl->EnqueuePendingFieldEdit(key, "PROJ-" + std::to_string(i), "summary",
                                                            FieldPayload("v")) > 0);
        }
    }
    service.RequestSnapshotRefresh();
    // The user opens and closes a queued draft meanwhile, and a tick can start at any time.
    const PendingCreate opened = deps.CacheImpl->LoadPendingCreates().back();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline &&
           (!deps.CacheImpl->LoadPendingCreates().empty() || !deps.CacheImpl->LoadPendingFieldEdits().empty())) {
        {
            const std::shared_ptr<const smatchet::sync::PendingCreateHold> hold = service.HoldPendingCreate(opened);
            service.RestartReplayTimersNow(std::chrono::steady_clock::now());
            service.TickOfflineCreates();
            service.TickOfflineFieldEdits();
        }
        service.RestartReplayTimersNow(std::chrono::steady_clock::now());
        service.TickOfflineCreates(); // the draft is closed: its row can go now
        (void)service.GetPendingCreateCount();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    deps.Join();
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
    CHECK(service.GetDeadPendingCreateCount() == 0u);
    CHECK(overlapped);
    for (FakeTrackerClient* const client : {deps.BackendImpl.get(), other.BackendImpl.get()}) {
        CHECK(client->CreateIssueCallCount() == static_cast<std::size_t>(kEach)); // its own rows, each once
        CHECK(client->UpdateIssueFieldsCallCount() == static_cast<std::size_t>(kEach));
    }
}

TEST_CASE("the replay of every open tracker is audited as the replay, whoever's tick started it (#3303)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreate(deps, "jira-origin");
    FakeOfflineQueueDeps other; // only lends its client and lists
    other.CacheBackendKeyImpl = "GitHub";
    PrimeCreate(other, "github-origin");
    for (const FakeOfflineQueueDeps* const owner : {&deps, &other}) {
        FakeTrackerClient& client = *owner->BackendImpl;
        client.EnableCollaboration(true);
        client.EnqueueCreateIssueSuccess(owner->CacheBackendKeyImpl + "-new");
        client.EnqueueUpdateIssueFieldsSuccess();
        const std::string& key = owner->CacheBackendKeyImpl;
        REQUIRE(deps.CacheImpl->EnqueuePendingCreate(key, IssueDraftHelpers::ToJson(MakeDraft("queued"))) > 0);
        REQUIRE(deps.CacheImpl->EnqueuePendingFieldEdit(key, key + "-1", "summary", FieldPayload("v")) > 0);
        REQUIRE(deps.CacheImpl->EnqueuePendingAction(
                    key, PendingActionKindWire(PendingActionKind::CommentAdd), key + "-1",
                    smatchet::pendingaction::BuildCommentActionPayload("hello", 1780000000),
                    PendingActionState::kPending) > 0);
    }
    deps.OtherTargets = {other.LatchOwnBackend()};
    OfflineQueueService service(deps);
    PendingActionQueueService actions(deps);
    service.RequestSnapshotRefresh();
    actions.RequestSnapshotRefresh();

    const smatchet_tests::AuditEventWindow audit;
    {
        const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp); // e.g. offline.replay_now
        service.RestartReplayTimersNow(std::chrono::steady_clock::now());
        actions.RestartReplayTimersNow(std::chrono::steady_clock::now());
        service.TickOfflineCreates();
        service.TickOfflineFieldEdits();
        actions.Tick();
    }
    CHECK(audit.Attributions("offline_replay_create") == std::vector<std::string>(2, "result offline_replay replay"));
    CHECK(audit.Attributions("offline_replay_field_edit") ==
          std::vector<std::string>(2, "result offline_field_replay replay"));
    CHECK(audit.Attributions("offline_replay_action") ==
          std::vector<std::string>(2, "result offline_action_replay replay"));
    for (const char* const key : {"Jira", "GitHub"}) { // one row each, not two of one tracker
        CHECK(audit.Holds("offline_replay_create", std::string(key) + "-new"));
        CHECK(audit.Holds("offline_replay_field_edit", std::string(key) + "-1"));
        CHECK(audit.Holds("offline_replay_action", std::string(key) + "-1"));
    }
}
