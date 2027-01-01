// Bucket A: what the Offline Queue panel does to queued rows, and the clean-up at start, against a replay that is
// running or a cache that is replaced or refuses the write (#2994, #2995, #2996).

#include "Persistence/FieldEditAuditSource.h"
#include "Ui/BusyToken.h"
#include "Ui/ConflictResolveRun.h"
#include "BackendAuditTrail.h"
#include "CachedTicketTypes.h"
#include "IssueDraft.h"
#include "OfflineQueueService.h"
#include "PendingActionTypes.h"

#include "../support/FakeOfflineQueueDeps.h"
#include "../support/FakeSyncCache.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using smatchet_tests::FakeOfflineQueueDeps;
using smatchet_tests::FakeSyncCache;
using smatchet_tests::FakeTrackerClient;
using smatchet_tests::OfflineQueueTestEnvGuard;

namespace {

// A tracker that runs a hook while a request is out, before it answers.
class HookedTracker : public FakeTrackerClient {
  public:
    std::function<void()> OnSend; ///< runs once
    TrackerError UpdateIssueFields(const std::string& issueId, const nlohmann::json& fields) override {
        RunHook();
        return FakeTrackerClient::UpdateIssueFields(issueId, fields);
    }
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override {
        RunHook();
        return FakeTrackerClient::CreateIssue(fields);
    }

  private:
    void RunHook() {
        const std::function<void()> hook = std::move(OnSend);
        OnSend = nullptr;
        if (hook) {
            hook();
        }
    }
};

struct RowActionsRig {
    OfflineQueueTestEnvGuard Env;
    FakeOfflineQueueDeps Deps;
    std::shared_ptr<HookedTracker> Tracker = std::make_shared<HookedTracker>();
    std::unique_ptr<OfflineQueueService> SvcOwner = smatchet_tests::NewQueueService(Deps);
    OfflineQueueService& Svc = *SvcOwner;

    RowActionsRig() {
        Deps.BackendImpl = Tracker;
        Tracker->SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"summary", "X"}}}});
        TrackerField summary;
        summary.Id = "summary";
        Deps.Fields = {summary};
    }

    void ReplayEdits() {
        Svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        Svc.TickOfflineFieldEdits();
    }
    void ReplayCreates() {
        Svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        Svc.TickOfflineCreates();
    }

    std::int64_t QueueEdit(const std::string& issue) {
        std::string err;
        const std::int64_t id = Svc.QueueFieldEditOffline(issue, "summary", R"({"summary":"new"})", err, std::string());
        CHECK(err.empty());
        REQUIRE(id > 0);
        return id;
    }

    std::int64_t QueueCreate(const std::string& summary) {
        IssueDraft draft;
        draft.ProjectKey = "PROJ";
        draft.IssueTypeName = "Bug";
        draft.FieldValues["summary"] = summary;
        const std::int64_t id = Svc.QueueCreateOffline(draft);
        REQUIRE(id > 0);
        return id;
    }
};

} // namespace

TEST_CASE("Offline queue rows: a field edit deleted while an earlier one is sent is not sent (#2996)" *
          doctest::test_suite("[high-risk]")) {
    RowActionsRig rig;
    rig.QueueEdit("PROJ-1");
    const std::int64_t second = rig.QueueEdit("PROJ-2");
    rig.Tracker->OnSend = [&]() {
        const PendingFieldEditDeleteSummary done = rig.Svc.DeletePendingFieldEdits({second});
        CHECK(done.Deleted == 1);
        CHECK(done.Failed == 0);
    };

    rig.ReplayEdits();

    CHECK(rig.Tracker->UpdateIssueFieldsCalls().size() == 1u);
    CHECK(rig.Deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("Offline queue rows: deleting the field edit that is being sent is refused, and says so (#2996)") {
    RowActionsRig rig;
    const std::int64_t id = rig.QueueEdit("PROJ-1");
    bool tried = false;
    rig.Tracker->OnSend = [&]() {
        const PendingFieldEditDeleteSummary done = rig.Svc.DeletePendingFieldEdits({id});
        CHECK(done.Deleted == 0);
        CHECK(done.Failed == 1);
        CHECK(done.Missing == 0); // still there
        tried = true;
    };

    rig.ReplayEdits();

    CHECK(tried);
    CHECK(rig.Deps.CacheImpl->LoadPendingFieldEdits().empty()); // sent, so the replay removed it
    // The gate is open again once the send is over.
    const std::int64_t next = rig.QueueEdit("PROJ-3");
    CHECK(rig.Svc.DeletePendingFieldEdits({next}).Deleted == 1);
}

TEST_CASE("Offline queue rows: a replay sends nothing for an edit that changed after the pass read it (#2996)") {
    RowActionsRig rig;
    rig.QueueEdit("PROJ-1");
    const std::int64_t second = rig.QueueEdit("PROJ-2");
    std::string stored = R"({"summary":"new"})";
    SUBCASE("a conflict was found") {
        rig.Tracker->OnSend = [&]() { rig.Deps.CacheImpl->MarkFieldEditConflict(second, R"({"kind":"scalar"})"); };
    }
    SUBCASE("it was resolved to another value") {
        stored = R"({"summary":"resolved"})";
        rig.Tracker->OnSend = [&]() { rig.Deps.CacheImpl->ResolveFieldEditConflict(second, stored); };
    }
    rig.ReplayEdits();
    REQUIRE(rig.Tracker->UpdateIssueFieldsCalls().size() == 1u);
    const std::vector<PendingFieldEditRecord> left = rig.Deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(left.size() == 1u);
    CHECK(left[0].Id == second);
    CHECK(left[0].FieldsPayloadJson == stored);
}

namespace {

// A cache whose reread of the queued edits outlasts a change of the settings.
class SlowRereadCache : public FakeSyncCache {
  public:
    std::function<void()> OnReread; ///< runs in the second read: the first one is the pass's own
    std::vector<PendingFieldEditRecord> LoadPendingFieldEdits() override {
        if (OnReread && ++reads_ == 2) {
            OnReread();
        }
        return FakeSyncCache::LoadPendingFieldEdits();
    }

  private:
    int reads_ = 0;
};

} // namespace

TEST_CASE("Offline queue rows: an edit is not sent when the settings change to another site during its reread (#2996)" *
          doctest::test_suite("[high-risk]")) {
    RowActionsRig rig;
    auto owned = std::make_unique<SlowRereadCache>();
    SlowRereadCache* const cache = owned.get();
    rig.Deps.CacheImpl = std::move(owned);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "https://plane.example.com";
    cfg.PlaneWorkspaceSlug = "one";
    ConfigManager::Save(cfg);
    TrackerConfig other = cfg;
    other.PlaneWorkspaceSlug = "two";
    rig.Deps.CacheBackendKeyImpl = "Plane@plane.example.com/one";
    const std::int64_t id = rig.QueueEdit("PROJ-1");
    cache->OnReread = [&]() { ConfigManager::Save(other); };

    rig.ReplayEdits();

    CHECK(ConfigManager::Load().PlaneWorkspaceSlug == "two"); // the change came in the middle of the pass
    CHECK(rig.Tracker->UpdateIssueFieldsCalls().empty());
    cache->OnReread = nullptr;
    REQUIRE(cache->LoadPendingFieldEdits().size() == 1u);
    CHECK(cache->LoadPendingFieldEdits()[0].Attempts == 0);
    CHECK(cache->LoadPendingFieldEdits()[0].LastError.find("another site") != std::string::npos);
    CHECK(rig.Svc.DeletePendingFieldEdits({id + 1}).Missing == 1); // the send gate is open again

    ConfigManager::Save(cfg);
    rig.ReplayEdits();
    CHECK(rig.Tracker->UpdateIssueFieldsCalls().size() == 1u);
    CHECK(cache->LoadPendingFieldEdits().empty());
}

TEST_CASE("Offline queue rows: deleting the create that is being sent is refused (#2996)") {
    RowActionsRig rig;
    const std::int64_t id = rig.QueueCreate("one");
    rig.Tracker->EnqueueCreateIssueSuccess("PROJ-1");
    bool tried = false;
    std::int64_t claimAgeSec = 5;
    SUBCASE("sent a moment ago") {}
    SUBCASE("still uploading files after the claim's lease") { claimAgeSec = kMaxSendingClaimLeaseSec + 60; }
    rig.Tracker->OnSend = [&]() {
        rig.Deps.CacheImpl->SetForeignCreateClaim(id, claimAgeSec);
        const PendingQueueDeleteSummary done = rig.Svc.DeletePendingCreates({id});
        CHECK(done.Deleted == 0);
        CHECK(done.Failed == 1);
        tried = true;
    };

    rig.ReplayCreates();

    CHECK(tried);
    CHECK(rig.Tracker->CreateIssueCalls().size() == 1u);
    CHECK(rig.Deps.CacheImpl->LoadPendingCreates().empty());
}

TEST_CASE("Offline queue rows: a create deleted while an earlier one is sent is not sent (#2996)") {
    RowActionsRig rig;
    rig.QueueCreate("one");
    const std::int64_t second = rig.QueueCreate("two");
    rig.Tracker->EnqueueCreateIssueSuccess("PROJ-1");
    rig.Tracker->EnqueueCreateIssueSuccess("PROJ-2");
    rig.Tracker->OnSend = [&]() { CHECK(rig.Svc.DeletePendingCreates({second}).Deleted == 1); };

    rig.ReplayCreates();

    CHECK(rig.Tracker->CreateIssueCalls().size() == 1u);
}

TEST_CASE("Offline queue rows: a delete is audited under the one who asked for it") {
    RowActionsRig rig;
    const std::int64_t create = rig.QueueCreate("one");
    {
        const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
        REQUIRE(rig.Svc.DeletePendingCreates({create}).Deleted == 1);
        rig.Svc.DeleteDeadPendingCreates({9003}); // failed: audited too
    }
    REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(10)));
    int rows = 0;
    for (const nlohmann::json& event : BackendAuditTrail::ReadRecentEvents(50).value_or({})) {
        const std::string action = event.value("action", std::string());
        if (action == "offline_queue_delete" || action == "offline_dead_letter_delete") {
            ++rows;
            CHECK(event.value("source", std::string()) == "mcp");
        }
    }
    CHECK(rows == 2);
}

TEST_CASE("Offline queue rows: a replayed write is sent as the replay, whoever started the pass") {
    RowActionsRig rig;
    std::string sender;
    rig.Tracker->OnSend = [&sender]() { sender = FieldEditAuditSource::Current(); };
    SUBCASE("a create") {
        rig.QueueCreate("one");
        rig.Tracker->EnqueueCreateIssueSuccess("PROJ-1");
        const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
        rig.ReplayCreates();
    }
    SUBCASE("a field edit") {
        rig.QueueEdit("PROJ-1");
        rig.Tracker->EnqueueUpdateIssueFieldsSuccess();
        const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
        rig.ReplayEdits();
    }
    CHECK(sender == "replay");
    CHECK(std::string(FieldEditAuditSource::Current()) == "ui");
}

TEST_CASE("Offline queue rows: a row that is gone counts as failed, never as restored or deleted (#2996)") {
    RowActionsRig rig;
    const std::int64_t create = rig.QueueCreate("one");
    const std::int64_t edit = rig.QueueEdit("PROJ-1");

    const PendingQueueDeleteSummary creates = rig.Svc.DeletePendingCreates({create, 9001});
    CHECK(creates.Deleted == 1);
    CHECK(creates.Failed == 1);
    const PendingFieldEditDeleteSummary edits = rig.Svc.DeletePendingFieldEdits({edit, 9002});
    CHECK(edits.Deleted == 1);
    CHECK(edits.Failed == 1);
    CHECK(edits.Missing == 1);
    CHECK(rig.Svc.DeleteDeadPendingCreates({9003}).Failed == 1);
    CHECK(rig.Svc.DeleteDeadPendingFieldEdits({9004}).Failed == 1);
    CHECK(rig.Svc.RestoreDeadPendingCreates({9005}).Failed == 1);
    CHECK(rig.Svc.RestoreDeadPendingFieldEdits({9006}).Failed == 1);
}

TEST_CASE("Offline queue rows: one panel action over several tables counts every row it was given (#2984)") {
    RowActionsRig rig;
    OfflineRowActionRequest request;
    rig.QueueCreate("one"); // a queued row, which no panel action deletes
    const std::int64_t gone = rig.QueueCreate("two");
    rig.Deps.CacheImpl->ArchivePendingCreate(gone, "test", "refused");
    request.DeleteDeadCreates = {rig.Deps.CacheImpl->LoadDeadPendingCreates().front().DeadId, 9001};
    const std::int64_t edit = rig.QueueEdit("PROJ-1");
    rig.Deps.CacheImpl->ArchivePendingFieldEdit(edit, "test", "refused");
    request.DeleteDeadFieldEdits = {rig.Deps.CacheImpl->LoadDeadPendingFieldEdits().front().DeadId, 9002};
    const std::int64_t dead = rig.QueueCreate("failed");
    rig.Deps.CacheImpl->ArchivePendingCreate(dead, "test", "refused");
    request.RestoreCreates = {dead};

    // A cache recreated since the click: the same ids are other rows there.
    const std::shared_ptr<const void> before = std::make_shared<const int>(0);
    const OfflineRowActionResult refused = rig.Svc.RunRowActionIn(before, request);
    CHECK(refused.Done == 0);
    CHECK(refused.Failed == 5);
    CHECK(rig.Deps.CacheImpl->LoadDeadPendingCreates().size() == 2u);
    CHECK(rig.Deps.CacheImpl->LoadDeadPendingFieldEdits().size() == 1u);

    const OfflineRowActionResult result = rig.Svc.RunRowActionIn(rig.Deps.CacheShared(), request);

    CHECK(result.Done == 3);
    CHECK(result.Failed == 2);
    CHECK(rig.Deps.CacheImpl->LoadPendingCreates().size() == 2u); // the queued one and the restored one
    CHECK(rig.Deps.CacheImpl->LoadDeadPendingFieldEdits().empty());
    CHECK(rig.Deps.CacheImpl->LoadDeadPendingCreates().empty());
}

namespace {

// The local cache as production holds it: a shared handle a database recreate can replace at any moment.
class SwappableCacheDeps : public FakeOfflineQueueDeps {
  public:
    std::shared_ptr<ISyncCache> Live;
    ISyncCache* Cache() override { return Live.get(); }
    std::shared_ptr<ISyncCache> CacheShared() override { return Live; }
};

// A cache that drops the owner's handle in the middle of a read, as StartRecreateLocalCacheDatabase does, and says
// whether it was still alive afterwards.
class RecreatedMidReadCache : public FakeSyncCache {
  public:
    std::function<void()> DropOwner;
    std::vector<PendingCreate> LoadPendingCreates() override {
        Drop();
        return FakeSyncCache::LoadPendingCreates();
    }
    std::vector<PendingFieldEditRecord> LoadPendingFieldEdits() override {
        Drop();
        return FakeSyncCache::LoadPendingFieldEdits();
    }
    bool* DestroyedInRead = nullptr;
    ~RecreatedMidReadCache() override {
        if (reading_ && DestroyedInRead != nullptr) {
            *DestroyedInRead = true;
        }
    }

  private:
    void Drop() {
        if (!DropOwner) {
            return;
        }
        const std::function<void()> drop = std::move(DropOwner);
        DropOwner = nullptr;
        const bool* const destroyed = DestroyedInRead; // read through a copy: `this` can be gone after the drop
        reading_ = true;
        drop(); // without another owner this destroys the cache under the running read
        if (!*destroyed) {
            reading_ = false;
            return;
        }
        throw std::runtime_error("the cache was destroyed while it was read"); // touch no member any more
    }
    bool reading_ = false;
};

} // namespace

TEST_CASE("Offline queue rows: a conflict is resolved only in the database it was in (#2984)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    SwappableCacheDeps deps;
    deps.Live = std::make_shared<FakeSyncCache>();
    const auto serviceOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& service = *serviceOwner;
    const std::int64_t id = deps.Live->EnqueuePendingFieldEdit("Jira", "PROJ-1", "summary", R"({"summary":"mine"})");
    deps.Live->MarkFieldEditConflict(id, R"({"kind":"scalar","mine":"mine","theirs":"theirs"})");
    FieldEditResolution mine;
    mine.Id = id;
    mine.Kind = "scalar_mine";
    const auto conflicted = [&]() {
        const std::vector<PendingFieldEditRecord> rows = deps.Live->LoadPendingFieldEdits();
        REQUIRE(rows.size() == 1u);
        return rows[0].HasMergeConflict;
    };
    // A cache recreated since the choice: the same id is another edit there.
    const std::shared_ptr<const void> before = std::make_shared<const int>(0);
    CHECK_FALSE(service.ResolveFieldEditConflictIn(before, mine));
    CHECK_FALSE(service.ResolveFieldEditConflictIn(std::weak_ptr<const void>(), mine));
    CHECK(conflicted());
    CHECK(service.ResolveFieldEditConflictIn(deps.Live, mine));
    CHECK_FALSE(conflicted());
}

TEST_CASE("Offline queue rows: a database recreate during a panel read does not free the cache under it (#2994)") {
    OfflineQueueTestEnvGuard env;
    SwappableCacheDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const std::vector<std::function<void()>> reads = {
        [&]() { (void)svc.GetPendingCreates(); },
        [&]() { (void)svc.GetPendingCreateCount(); },
        [&]() { (void)svc.GetPendingFieldEdits(); },
    };
    for (const std::function<void()>& read : reads) {
        bool destroyed = false;
        {
            auto cache = std::make_shared<RecreatedMidReadCache>();
            cache->DestroyedInRead = &destroyed;
            cache->DropOwner = [&deps]() { deps.Live.reset(); };
            deps.Live = std::move(cache);
        }
        read();
        CHECK_FALSE(destroyed);
    }
}

namespace {

class RefusingArchiveCache : public FakeSyncCache {
  public:
    bool Refuse = true;
    void ArchivePendingCreate(std::int64_t id, const std::string& reason, const std::string& err) override {
        if (Refuse) {
            throw std::runtime_error("database is locked");
        }
        FakeSyncCache::ArchivePendingCreate(id, reason, err);
    }
};

} // namespace

TEST_CASE("Offline queue rows: a create the start-up clean-up cannot archive is kept and tried again (#2995)" *
          doctest::test_suite("[high-risk]")) {
    RowActionsRig rig;
    auto owned = std::make_unique<RefusingArchiveCache>();
    RefusingArchiveCache* const cache = owned.get();
    rig.Deps.CacheImpl = std::move(owned);
    IssueDraft draft; // names no project, and nothing it could be found from
    draft.IssueTypeName = "Bug";
    draft.FieldValues["summary"] = "typed offline";
    REQUIRE(cache->EnqueuePendingCreate("Jira@test#1", IssueDraftHelpers::ToJson(draft)) > 0);

    rig.Svc.RunLegacyProjectSweepOn(*cache, "Jira");
    CHECK(cache->LoadPendingCreates().size() == 1u);
    CHECK(cache->LoadDeadPendingCreates().empty());
    CHECK_FALSE(cache->HasCacheMetaFlag("legacy_project_swept_v1"));

    cache->Refuse = false;
    rig.Svc.RunLegacyProjectSweepOn(*cache, "Jira");
    CHECK(cache->LoadPendingCreates().empty());
    CHECK(cache->LoadDeadPendingCreates().size() == 1u);
    CHECK(cache->HasCacheMetaFlag("legacy_project_swept_v1"));
}

TEST_CASE("Offline queue rows: the panel is free again when an action's answer never comes (#2984)") {
    smatchet::ui::BusyToken token;
    CHECK_FALSE(token.IsBusy());
    {
        const smatchet::ui::BusyToken::Held held = token.Begin();
        const std::function<void()> callback = [held]() {};
        CHECK(token.IsBusy()); // a second action is refused
    }
    CHECK_FALSE(token.IsBusy()); // the callback was dropped without a call

    const smatchet::ui::BusyToken::Held worker = token.Begin();
    CHECK(token.IsBusy());
    token.End(); // answered, while the worker still holds its copy
    CHECK_FALSE(token.IsBusy());
}

TEST_CASE("Conflict resolver: the worker's answer goes to the edit it was for, wherever the resolver is (#2984)") {
    using smatchet::ui::ConflictResolveRun;
    using Place = ConflictResolveRun::Place;
    const auto pickOf = [](std::int64_t id) {
        ConflictResolveRun::Pick pick;
        pick.DbId = id;
        pick.CaretBackOnRefusal = true;
        pick.SuccessMsg = "done";
        pick.FailureMsg = "refused";
        return pick;
    };
    ConflictResolveRun run;
    CHECK_FALSE(run.InProgress());
    CHECK(run.TakeAnswer(true, 0).Where == Place::Nowhere); // no answer for a resolver that shows nothing

    smatchet::ui::BusyToken::Held held = run.Start(pickOf(7));
    REQUIRE(held);
    CHECK(run.InProgress());
    CHECK_FALSE(run.Start(pickOf(8))); // a second pick is not taken, and does not replace the first
    CHECK(run.TakeAnswer(true, 7).Where == Place::Nowhere);
    CHECK(run.InProgress());

    bool requeued = false;
    SUBCASE("accepted") { requeued = true; }
    SUBCASE("refused") { requeued = false; }
    run.SetAnswer(requeued);
    CHECK(run.InProgress()); // not until it was shown
    CHECK_FALSE(run.Start(pickOf(8)));

    bool drawn = true;
    std::int64_t shown = 7;
    Place expected = Place::Resolver;
    SUBCASE("the resolver still shows the edit, or shows it again") {}
    SUBCASE("it shows another edit by now") {
        shown = 8;
        expected = Place::Panel;
    }
    SUBCASE("it was closed, and the session still names the edit") {
        drawn = false;
        expected = Place::Panel;
    }
    const ConflictResolveRun::Answer answer = run.TakeAnswer(drawn, shown);
    CHECK(answer.Where == expected);
    CHECK(answer.Requeued == requeued);
    CHECK(answer.Of.DbId == 7);
    CHECK(answer.Of.CaretBackOnRefusal);
    CHECK(answer.Of.SuccessMsg == "done");
    CHECK(answer.Of.FailureMsg == "refused");
    CHECK_FALSE(run.InProgress());
    CHECK(run.TakeAnswer(true, 7).Where == Place::Nowhere); // once
    CHECK(run.Start(pickOf(8)));                            // the worker's copy of the first token is still alive
}

TEST_CASE("Conflict resolver: a run whose answer never comes does not block the next one (#2984)") {
    smatchet::ui::ConflictResolveRun run;
    smatchet::ui::BusyToken::Held held = run.Start(smatchet::ui::ConflictResolveRun::Pick());
    REQUIRE(run.InProgress());
    held.reset();
    CHECK_FALSE(run.InProgress());
    CHECK(run.Start(smatchet::ui::ConflictResolveRun::Pick()));
}

namespace {

class UnreadableEditsCache : public FakeSyncCache {
  public:
    std::vector<PendingFieldEditRecord> LoadPendingFieldEdits() override {
        throw std::runtime_error("database disk image is malformed");
    }
};

} // namespace

TEST_CASE("Offline queue rows: a queue that cannot be read may hold an earlier edit of the cell" *
          doctest::test_suite("[high-risk]")) {
    RowActionsRig rig;
    const std::string site = rig.Deps.CacheBackendKeyImpl;
    CHECK_FALSE(rig.Svc.MayHaveQueuedFieldEdit(site, "PROJ-1", "summary"));
    rig.QueueEdit("PROJ-1");
    CHECK(rig.Svc.MayHaveQueuedFieldEdit(site, "PROJ-1", "summary"));
    CHECK_FALSE(rig.Svc.MayHaveQueuedFieldEdit(site, "PROJ-2", "summary"));
    CHECK_FALSE(rig.Svc.MayHaveQueuedFieldEdit(site, "PROJ-1", "priority"));
    CHECK_FALSE(rig.Svc.MayHaveQueuedFieldEdit("Jira@other.example", "PROJ-1", "summary"));

    // An undo sent past the edit that waits would be overwritten when that edit replays.
    rig.Deps.CacheImpl = std::make_unique<UnreadableEditsCache>();
    CHECK(rig.Svc.MayHaveQueuedFieldEdit(site, "PROJ-1", "summary"));
    rig.Deps.CacheImpl.reset(); // withdrawn for a repair, which keeps the queue on disk
    CHECK(rig.Svc.MayHaveQueuedFieldEdit(site, "PROJ-1", "summary"));
}

TEST_CASE("Conflict resolver: a refused save takes the Cancel warning back") {
    smatchet::ui::ConflictCancelWarning warning;
    const std::string text = "a text too long to keep";
    CHECK_FALSE(warning.WarnedAbout(text));
    CHECK_FALSE(warning.WarnedAbout(std::string())); // nothing typed is never "warned about"

    warning.Warn(text);
    CHECK(warning.Shown());
    CHECK(warning.WarnedAbout(text));
    CHECK_FALSE(warning.WarnedAbout(text + " and more"));

    // The reason takes the warning's place, so the next Cancel must warn again and not drop the text.
    std::string line = "press Cancel again";
    warning.ShowRefusal(line, "not saved");
    CHECK(line == "not saved");
    CHECK_FALSE(warning.WarnedAbout(text));
    CHECK_FALSE(warning.Shown());
}

TEST_CASE("Conflict resolver: a refusal shown in the panel still says that the typed text was dropped") {
    using smatchet::ui::PanelAnswerText;
    CHECK(PanelAnswerText(false, "ok", "refused", "too long", "too long") == "refused too long");
    CHECK(PanelAnswerText(false, "ok", "refused", "another message", "too long") == "refused");
    CHECK(PanelAnswerText(false, "ok", "refused", "", "") == "refused");
    CHECK(PanelAnswerText(true, "ok", "refused", "too long", "too long") == "ok"); // the text was saved
}
