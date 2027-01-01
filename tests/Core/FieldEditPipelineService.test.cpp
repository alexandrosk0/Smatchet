// FieldEditPipelineService bucket-A tests — exercise the field-edit pipeline extracted from
// AppController (god-object decomposition Phase 2) through the IFieldEditDeps interface bundle.
// Each case builds a FakeFieldEditDeps + FakeEditMetaDeps + a real EditMetaCacheService (driven by
// the FakeEditMetaDeps) + a FieldEditPipelineService(fakeFieldEditDeps, editMeta). No AppController,
// ImGui, cpr, HTTP, or SQLite surface is touched — the fakes are header-only and SQLite-free.
//
// Every edit commits through CommitOrQueue (Quality Pillar 6: queue-first offline, network-first with
// a queue fallback online) and is applied with ApplyFieldEditResult. Requests are bound to the pane the
// user acted in (#2260); the pane-binding cases pin that a focus move never redirects an edit.
//
// A per-case OfflineQueueTestEnvGuard (OfflineQueueTestEnv.h) points ConfigManager at a temp dir with
// `read_only_mode=false` (a missing config defaults ReadOnlyMode=true, which blocks every edit) and
// redirects the BackendAuditTrail file there, so the read-only gate + audit writes do not depend on the
// developer's real config.
//
// Per-case isolation: every TEST_CASE constructs its own fakes + fresh services. No statics, no
// shared world state, no order dependencies (the OfflineQueueTestEnvGuard's process-wide config is set+reset
// per case; doctest's single-threaded runner prevents races).

#include "../support/FakeEditMetaDeps.h"
#include "../support/FakeFieldEditDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/JiraFieldListTracker.h"
#include "../support/OfflineQueueTestEnv.h" // OfflineQueueTestEnvGuard (read_only_mode=false + audit temp dir)

#include "BackendAuditTrail.h"
#include "CachedTicketTypes.h"
#include "EditMetaCacheService.h"
#include "Config/CacheBackendKeyPure.h"
#include "FieldEditPipelineService.h"
#include "IssueTransitionsCacheService.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Types/FieldEditTypes.h"

#include "Config/ConfigManager.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

using smatchet_tests::FakeEditMetaDeps;
using smatchet_tests::FakeFieldEditDeps;
using smatchet_tests::FakeTrackerClient;
using smatchet_tests::JiraFieldListTracker;
using smatchet_tests::OfflineQueueTestEnvGuard;

namespace {

CachedTicket MakeTicket(const std::string& id, const std::string& issueType = "story") {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = "old summary";
    t.fieldValues["issuetype"] = issueType;
    return t;
}

TrackerField MakeTextField(const std::string& id) {
    TrackerField f;
    f.Id = id;
    f.Name = id;
    f.Family = TrackerFieldFamily::Text;
    return f;
}

TrackerField MakeSprintField() {
    TrackerField f;
    f.Id = "customfield_sprint";
    f.Name = "Sprint";
    f.Family = TrackerFieldFamily::Sprint;
    // A sprint option so the optimistic display value resolves to the option label.
    TrackerFieldOption opt;
    opt.Id = "42";
    opt.Value = "Sprint 42";
    f.AllowedValueOptions.push_back(opt);
    return f;
}

TrackerField MakeStatusField() {
    TrackerField f;
    f.Id = "status";
    f.Name = "Status";
    f.Family = TrackerFieldFamily::Status;
    TrackerFieldOption inProgress;
    inProgress.Id = "2";
    inProgress.Value = "In Progress";
    f.AllowedValueOptions.push_back(inProgress);
    return f;
}

TrackerField MakeTimetrackingField(const std::string& id = "timeoriginalestimate") {
    TrackerField f;
    f.Id = id;
    f.Name = "Estimate";
    f.Family = TrackerFieldFamily::Text;
    return f;
}

// An edit of `field` on ABC-1, unbound (it binds to the focused pane), kicked while the tracker was in
// `connectivity`.
FieldEditCommitRequest MakeCommit(const TrackerField& field, const std::vector<std::string>& values,
                                  TrackerConnectivityState connectivity) {
    FieldEditCommitRequest req;
    req.IssueId = "ABC-1";
    req.Field = field;
    req.Values = values;
    req.OriginalValue = "To Do";
    req.HasOriginalValue = true;
    req.IssueTypeKeySnapshot = "story";
    req.Target.Connectivity = connectivity;
    return req;
}

// A status edit on ABC-1 (base "To Do").
FieldEditCommitRequest MakeStatusCommit(TrackerConnectivityState connectivity) {
    return MakeCommit(MakeStatusField(), {"2"}, connectivity);
}

const TrackerConnectivityState kOnline = TrackerConnectivityState::AuthenticatedReachable;
const TrackerConnectivityState kOffline = TrackerConnectivityState::TransportDown;

// The (deps, editMeta, transitions, service) set. Editmeta shares the field-edit fake backend, as the one
// production adapter does, so scripting either Fake() scripts the same tracker.
struct Rig {
    FakeFieldEditDeps fieldDeps;
    FakeEditMetaDeps editMetaDeps;
    EditMetaCacheService editMeta{editMetaDeps};
    IssueTransitionsCacheService transitions{editMetaDeps};
    FieldEditPipelineService svc{fieldDeps, editMeta, transitions};

    Rig() {
        editMetaDeps.BackendImpl = fieldDeps.BackendImpl;
        fieldDeps.ActiveTicketsImpl.push_back(MakeTicket("ABC-1"));
    }

    // Commit online, then apply to the focused pane, as the grid and SubmitFieldEditOrQueue do.
    FieldEditCommitOutcome CommitAndApply(const FieldEditCommitRequest& req) {
        const FieldEditCommitOutcome o = svc.CommitOrQueue(req);
        if (o.Kind != FieldEditCommitKind::Failed) {
            CHECK(svc.ApplyFieldEditResult(fieldDeps.FocusedTarget(), req.IssueId, o.Apply).has_value());
        }
        return o;
    }
};

// A pane on a Jira tracker whose row holds only what its view asked for (`rowEstimates`), and a server that holds
// `serverEstimates` (seconds), so an estimate edit starts from the snapshots a real pane gives it.
struct EstimateRig : Rig {
    std::shared_ptr<JiraFieldListTracker> Tracker = std::make_shared<JiraFieldListTracker>();

    EstimateRig(const std::unordered_map<std::string, std::string>& rowEstimates,
                const nlohmann::json& serverEstimates) {
        Tracker->ServerFields = serverEstimates;
        fieldDeps.BackendImpl = Tracker;
        editMetaDeps.BackendImpl = Tracker;
        fieldDeps.ActiveTicketsImpl.front().fieldValues.insert(rowEstimates.begin(), rowEstimates.end());
    }

    FieldEditCommitRequest Edit(const std::string& fieldId, const std::string& value,
                                TrackerConnectivityState connectivity = kOnline) const {
        FieldEditCommitRequest req = MakeCommit(MakeTimetrackingField(fieldId), {value}, connectivity);
        FieldEditPipelineService::CaptureTicketSnapshots(fieldDeps.ActiveTicketsImpl.front(), true, req);
        return req;
    }

    // What the tracker was sent; null when nothing was.
    nlohmann::json Sent() const {
        const auto& calls = Tracker->UpdateIssueFieldsCalls();
        return calls.empty() ? nlohmann::json() : calls.back().Fields;
    }
};

nlohmann::json EstimatePayload(const nlohmann::json& estimates) { return {{"timetracking", estimates}}; }

void WriteReadOnlyConfig() {
    const std::string cfgPath = ConfigManager::GetUserDataDirectory() + "smatchet_config.json";
    std::ofstream f(cfgPath, std::ios::binary | std::ios::trunc);
    f << "{\"read_only_mode\":true}";
    f.close();
    ConfigManager::InvalidateCache();
}

} // namespace

TEST_CASE("FieldEditPipelineService::CommitOrQueue saves a regular edit online and applies it + notifies") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});

    const FieldEditCommitOutcome o = rig.CommitAndApply(MakeCommit(MakeTextField("summary"), {"new summary"}, kOnline));

    CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    REQUIRE(rig.fieldDeps.UpdatedTickets.size() == 1);
    CHECK(rig.fieldDeps.UpdatedTickets.front().GetFieldValue("summary") == "new summary");
    CHECK_FALSE(rig.fieldDeps.LastUpdateWasQueued);
    CHECK(rig.fieldDeps.DeferredNotifyCalls >= 1);
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue re-reads a several-people assignee before writing it" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->SetReplacesAllAssignees(true);
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"assignee", true}});
    TrackerField assignee;
    assignee.Id = "assignee";
    assignee.Name = "Assignee";
    assignee.Family = TrackerFieldFamily::UserMulti;
    CachedTicket server; // someone added bob after the pane last synced
    server.id = "ABC-1";
    server.fieldValues["assignee"] = "alice, bob";
    FieldEditCommitRequest request = MakeCommit(assignee, {"alice", "carol"}, kOnline);
    request.OriginalValue = "alice";
    std::size_t reads = 1;
    std::size_t writes = 1;

    SUBCASE("a tracker with one assignee, as Jira, needs no re-read") {
        rig.fieldDeps.Fake()->SetReplacesAllAssignees(false);
        reads = 0;
    }
    SUBCASE("a catalog saved by an older version still calls the field single: checked all the same") {
        request.Field.Family = TrackerFieldFamily::UserSingle;
        request.Values = {"carol"};
        writes = 0;
    }
    SUBCASE("unchanged since the edit began, whatever the order") { request.OriginalValue = "bob, alice"; }
    SUBCASE("already the wanted people") { request.Values = {"bob", "alice"}; }
    SUBCASE("only added to since, and the edit keeps everyone (a second tick while the first was being sent)") {
        request.Values = {"alice", "bob", "carol"};
    }
    SUBCASE("nobody before and now") {
        server.fieldValues["assignee"] = "";
        request.OriginalValue = "";
    }
    SUBCASE("changed meanwhile: nothing is written") { writes = 0; }
    SUBCASE("a row cached with only the first name") {
        request.OriginalValue = "alice";
        request.Values = {"carol"};
        writes = 0;
    }
    SUBCASE("cleared meanwhile") {
        server.fieldValues["assignee"] = "";
        writes = 0;
    }
    SUBCASE("no starting value, only adds") {
        request.HasOriginalValue = false;
        request.OriginalValue.clear();
        request.Values = {"alice", "bob", "carol"};
    }
    SUBCASE("no starting value, would remove bob") {
        request.HasOriginalValue = false;
        request.OriginalValue.clear();
        writes = 0;
    }
    SUBCASE("the issue is gone") {
        server.id = "ABC-2";
        writes = 0;
    }
    rig.fieldDeps.Fake()->SetFetchIssuesForKeysResult(true, {server});

    const FieldEditCommitOutcome o = rig.CommitAndApply(request);
    CHECK(rig.fieldDeps.Fake()->FetchIssuesForKeysCallCount() == reads);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == writes);
    CHECK((o.Kind == FieldEditCommitKind::SavedOnline) == (writes == 1));
    CHECK(rig.fieldDeps.Enqueued.empty());
    if (writes == 0) {
        CHECK(o.Error.find(server.id == "ABC-1" ? "changed since" : "was not found") != std::string::npos);
        CHECK(o.Error.find("alice") == std::string::npos); // kept in the audit trail, so it names nobody
    }
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue adds an assignee without removing the others" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->SetReplacesAllAssignees(true);
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"assignee", true}});
    TrackerField assignee;
    assignee.Id = "assignee";
    assignee.Family = TrackerFieldFamily::UserMulti;
    CachedTicket server;
    server.id = "ABC-1";
    server.fieldValues["assignee"] = "alice, bob";
    FieldEditCommitRequest request = MakeCommit(assignee, {"carol"}, kOnline);
    request.OriginalValue = "alice, bob";
    request.AddsAssignee = true;
    std::string shown = "alice, bob, carol";
    FieldEditCommitKind kind = FieldEditCommitKind::SavedOnline;

    SUBCASE("the others stay") {}
    SUBCASE("already assigned: nobody is listed twice") {
        request.Values = {"bob"};
        shown = "alice, bob";
    }
    SUBCASE("nobody was assigned") {
        server.fieldValues["assignee"] = "";
        request.OriginalValue.clear();
        shown = "carol";
    }
    SUBCASE("a tracker with one assignee replaces them") {
        rig.fieldDeps.Fake()->SetReplacesAllAssignees(false);
        shown = "carol";
    }
    SUBCASE("offline: the whole list waits in the queue") {
        request.Target.Connectivity = kOffline;
        kind = FieldEditCommitKind::QueuedOffline;
    }
    SUBCASE("someone was added since the row was read: refused, as any edit") {
        server.fieldValues["assignee"] = "alice, bob, dave";
        kind = FieldEditCommitKind::Failed;
    }
    SUBCASE("the issue is not loaded and has assignees: refused") {
        request.HasOriginalValue = false;
        request.OriginalValue.clear();
        kind = FieldEditCommitKind::Failed;
    }
    rig.fieldDeps.Fake()->SetFetchIssuesForKeysResult(true, {server});

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(request);
    CHECK(o.Kind == kind);
    if (kind != FieldEditCommitKind::Failed) {
        REQUIRE(o.Apply.UpdatedDisplayValues.count("assignee") == 1);
        CHECK(o.Apply.UpdatedDisplayValues.at("assignee") == shown);
    } else {
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    }
}

TEST_CASE("FieldEditPipelineService: a GitHub edit while the settings name another place (#3444)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    const auto useGitHub = [](const char* url, const char* repo) {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "GitHub";
        cfg.GitHubBaseUrl = url;
        cfg.GitHubOwner = "octo";
        cfg.GitHubRepo = repo;
        ConfigManager::Save(cfg);
    };
    const char* const kMade = "https://git.example.com/api/v3";
    const char* const kOther = "https://api.github.com";
    useGitHub(kMade, "one");
    Rig rig;
    rig.fieldDeps.BackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    FieldEditCommitRequest edit = MakeCommit(MakeTextField("summary"), {"x"}, kOnline);
    const auto checkHeld = [&rig](const FieldEditCommitOutcome& held, int sends) {
        CHECK(held.Kind == FieldEditCommitKind::QueuedOffline);
        CHECK(held.HeldForSite);
        CHECK_FALSE(held.HeldForAccount);
        CHECK(held.Apply.Queued);
        CHECK_FALSE(held.QueuedAfterTransportFailure); // the tracker is not down: no probe
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == sends);
        REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
        CHECK(rig.fieldDeps.Enqueued[0].BackendKey == rig.fieldDeps.BackendKeyImpl);
    };

    SUBCASE("another repository of the same server: sent, because the key names the repository") {
        useGitHub(kMade, "two");
        CHECK(rig.svc.CommitOrQueue(edit).Kind == FieldEditCommitKind::SavedOnline);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    SUBCASE("another server: kept for the one it was made for") {
        useGitHub(kOther, "one");
        checkHeld(rig.svc.CommitOrQueue(edit), 0);
    }
    SUBCASE("another server while offline: it waits for the server, not only for the connection") {
        useGitHub(kOther, "one");
        edit.Target.Connectivity = kOffline;
        checkHeld(rig.svc.CommitOrQueue(edit), 0);
    }
    SUBCASE("another server, and a field the queue cannot hold: refused with the reason") {
        useGitHub(kOther, "one");
        edit.Field.Family = TrackerFieldFamily::Unknown;
        const FieldEditCommitOutcome refused = rig.svc.CommitOrQueue(edit);
        CHECK(refused.Kind == FieldEditCommitKind::Failed);
        CHECK_FALSE(refused.HeldForSite);
        CHECK(refused.Error.find("another site") != std::string::npos);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    SUBCASE("the client finds another server and refuses: the reason is the server, not the connection") {
        rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});
        rig.editMetaDeps.Fake()->SetFetchIssueEditMetaHook([&](const std::string&) { useGitHub(kOther, "one"); });
        rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorTransportNotSent("nothing was sent"));
        checkHeld(rig.svc.CommitOrQueue(edit), 1);
    }
    SUBCASE("a send that may have arrived, then another server: queued, but never called unsent") {
        rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});
        rig.editMetaDeps.Fake()->SetFetchIssueEditMetaHook([&](const std::string&) { useGitHub(kOther, "one"); });
        rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("timed out"));
        const FieldEditCommitOutcome queued = rig.svc.CommitOrQueue(edit);
        CHECK(queued.Kind == FieldEditCommitKind::QueuedOffline);
        CHECK_FALSE(queued.HeldForSite);
        CHECK(queued.QueuedAfterTransportFailure);
        CHECK(rig.fieldDeps.Enqueued.size() == 1);
    }
    SUBCASE("another server between a refused send and its retry: the retry is not sent") {
        rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsFailure("HTTP 400 Bad Request");
        rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});
        rig.editMetaDeps.Fake()->SetFetchIssueEditMetaHook([&](const std::string&) {
            if (rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1) { // the read after the refusal
                useGitHub(kOther, "one");
            }
        });
        checkHeld(rig.svc.CommitOrQueue(edit), 1);
        CHECK(ConfigManager::Load().GitHubBaseUrl == kOther);
    }
}

TEST_CASE("FieldEditPipelineService: a queued Linear edit names the account it was made with (#2922)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_workspace";
    ConfigManager::Save(cfg);
    Rig rig;
    rig.fieldDeps.BackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const std::string account = smatchet::cache_keys::QueuedAccountMark(cfg, rig.fieldDeps.BackendKeyImpl);
    CHECK_FALSE(account.empty());
    SUBCASE("queued at once") {
        CHECK(rig.svc.CommitOrQueue(MakeCommit(MakeTextField("summary"), {"x"}, kOffline)).Kind ==
              FieldEditCommitKind::QueuedOffline);
    }
    SUBCASE("the API key changes while the edit is under way, and then it fails") {
        rig.fieldDeps.Fake()->SetReplacesAllAssignees(true);
        rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"assignee", true}});
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysError(TrackerErrorTransport("connection reset"));
        rig.fieldDeps.Fake()->OnRereadBySync = [&cfg]() {
            cfg.LinearApiKey = "lin_api_second_workspace";
            ConfigManager::Save(cfg);
        };
        TrackerField assignee;
        assignee.Id = "assignee";
        assignee.Family = TrackerFieldFamily::UserMulti;
        FieldEditCommitRequest request = MakeCommit(assignee, {"carol"}, kOnline);
        request.OriginalValue = "alice";
        CHECK(rig.svc.CommitOrQueue(request).Kind == FieldEditCommitKind::QueuedOffline);
        CHECK(ConfigManager::Load().LinearApiKey == "lin_api_second_workspace");
    }
    SUBCASE("the API key changed while a grid edit waited for its turn: nothing is sent") {
        FieldEditCommitRequest request = MakeCommit(MakeTextField("summary"), {"x"}, kOnline);
        request.Target = rig.fieldDeps.LatchFocusedPaneTarget();
        request.Target.PaneId = "pane";
        request.Target.Connectivity = kOnline;
        request.Target.QueuedAccount = account;
        cfg.LinearApiKey = "lin_api_second_workspace";
        ConfigManager::Save(cfg);
        const FieldEditCommitOutcome held = rig.svc.CommitOrQueue(request);
        CHECK(held.Kind == FieldEditCommitKind::QueuedOffline);
        CHECK(held.HeldForAccount);
        CHECK(held.Apply.Queued); // the tracker does not have it (#3497)
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
        // A field the queue cannot hold is refused with the reason.
        request.Field.Family = TrackerFieldFamily::Unknown;
        const FieldEditCommitOutcome refused = rig.svc.CommitOrQueue(request);
        CHECK(refused.Kind == FieldEditCommitKind::Failed);
        CHECK(refused.Error.find("API key") != std::string::npos);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    }
    SUBCASE("the API key changes between a refused send and its retry: the retry is not sent") {
        rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsFailure("HTTP 400 Bad Request");
        rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});
        rig.editMetaDeps.Fake()->SetFetchIssueEditMetaHook([&](const std::string&) {
            if (rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1) { // the read after the refusal
                cfg.LinearApiKey = "lin_api_second_workspace";
                ConfigManager::Save(cfg);
            }
        });
        const FieldEditCommitOutcome held = rig.svc.CommitOrQueue(MakeCommit(MakeTextField("summary"), {"x"}, kOnline));
        CHECK(held.Kind == FieldEditCommitKind::QueuedOffline);
        CHECK(held.HeldForAccount);
        CHECK(held.Apply.Queued); // the tracker does not have it (#3497)
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    }
    SUBCASE("the API key changed and the app quits before the edit is sent") {
        FieldEditCommitRequest request = MakeCommit(MakeTextField("summary"), {"x"}, kOnline);
        request.Target = rig.fieldDeps.FocusedTarget();
        request.Target.QueuedAccount = account;
        cfg.LinearApiKey = "lin_api_second_workspace";
        ConfigManager::Save(cfg);
        UnsentFieldEdits edits;
        edits.Waiting.push_back(request);
        CHECK(QueueUnsentFieldEdits(rig.svc, edits).Queued == 1);
    }
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    CHECK(rig.fieldDeps.Enqueued.front().QueuedAccount == account);
}

TEST_CASE("FieldEditPipelineService: a GitHub host that changes between a refused send and its retry stops the retry" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    ConfigManager::Save(cfg);
    Rig rig;
    rig.fieldDeps.BackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsFailure("HTTP 400 Bad Request");
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});
    rig.editMetaDeps.Fake()->SetFetchIssueEditMetaHook([&](const std::string&) {
        if (rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1) { // the read after the refusal
            cfg.GitHubBaseUrl = "https://github.example.com/api/v3";
            ConfigManager::Save(cfg);
        }
    });
    const FieldEditCommitOutcome held = rig.svc.CommitOrQueue(MakeCommit(MakeTextField("summary"), {"x"}, kOnline));
    CHECK(held.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(held.HeldForSite);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    CHECK(rig.fieldDeps.Enqueued.front().BackendKey == rig.fieldDeps.BackendKeyImpl);
}

TEST_CASE("FieldEditPipelineService: a GitHub Projects field waits when the owner changed, other fields are sent" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    Rig rig;
    rig.fieldDeps.BackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    cfg.GitHubOwner = "other";
    ConfigManager::Save(cfg);
    CHECK(rig.svc.CommitOrQueue(MakeCommit(MakeTextField("summary"), {"x"}, kOnline)).Kind ==
          FieldEditCommitKind::SavedOnline);
    const FieldEditCommitOutcome held = rig.svc.CommitOrQueue(MakeCommit(MakeTextField("pv2.sprint"), {"x"}, kOnline));
    CHECK(held.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(held.HeldForSite);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue when the assignees cannot be re-read" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->SetReplacesAllAssignees(true);
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"assignee", true}});
    TrackerField assignee;
    assignee.Id = "assignee";
    assignee.Family = TrackerFieldFamily::UserMulti;
    FieldEditCommitRequest request = MakeCommit(assignee, {"carol"}, kOnline);
    request.OriginalValue = "alice";

    SUBCASE("a retryable failure queues the edit with its starting value, which the replay compares") {
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysError(TrackerErrorTransport("connection reset"));
        CHECK(rig.svc.CommitOrQueue(request).Kind == FieldEditCommitKind::QueuedOffline);
        REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
        CHECK(rig.fieldDeps.Enqueued.front().HasOriginalValue);
        CHECK(rig.fieldDeps.Enqueued.front().OriginalValue == "alice");
    }
    SUBCASE("any other failure is reported") {
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysError(TrackerErrorAuth("HTTP 401"));
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(request);
        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(o.Error.find("HTTP 401") != std::string::npos);
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue never queues an assignee edit the replay could not compare" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->SetReplacesAllAssignees(true);
    TrackerField assignee;
    assignee.Id = "assignee";
    assignee.Family = TrackerFieldFamily::UserMulti;
    FieldEditCommitRequest request = MakeCommit(assignee, {"carol"}, kOffline);
    request.HasOriginalValue = false; // the issue is not loaded
    request.OriginalValue.clear();
    SUBCASE("known to be offline") {}
    SUBCASE("the re-read fails") {
        request.Target.Connectivity = kOnline;
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysError(TrackerErrorTransport("connection reset"));
    }
    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(request);
    CHECK(o.Kind == FieldEditCommitKind::Failed);
    CHECK(o.Error.find("unknown") != std::string::npos);
    CHECK(rig.fieldDeps.Enqueued.empty());
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue refuses assignees it cannot tell apart, and shows names sorted") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->SetReplacesAllAssignees(true);
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"assignee", true}});
    TrackerField assignee;
    assignee.Id = "assignee";
    assignee.Family = TrackerFieldFamily::UserMulti;
    for (const char* id : {"u1", "u2"}) {
        TrackerFieldOption option;
        option.Id = id;
        option.Value = "Alex";
        assignee.AllowedValueOptions.push_back(option);
    }
    CachedTicket server;
    server.id = "ABC-1";
    FieldEditCommitRequest request = MakeCommit(assignee, {"zoe", "bob"}, kOnline);
    SUBCASE("assigned to one of two people called Alex") {
        server.fieldValues["assignee"] = "Alex";
        request.OriginalValue = "Alex";
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysResult(true, {server});
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(request);
        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(o.Error.find("shares a name") != std::string::npos);
        CHECK(o.Error.find("Alex") == std::string::npos); // kept in the audit trail, so it names nobody
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    }
    SUBCASE("the same while offline: not queued") {
        request.Target.Connectivity = kOffline;
        request.OriginalValue = "Alex";
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(request);
        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(o.Error.find("shares a name") != std::string::npos);
        CHECK(o.Error.find("Alex") == std::string::npos); // kept in the audit trail, so it names nobody
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    SUBCASE("one person listed twice is still one person") {
        request.Field.AllowedValueOptions.back().Id = "u1";
        server.fieldValues["assignee"] = "Alex";
        request.OriginalValue = "Alex";
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysResult(true, {server});
        CHECK(rig.svc.CommitOrQueue(request).Kind == FieldEditCommitKind::SavedOnline);
    }
    SUBCASE("saved: the row gets the names in the order the tracker's rows use") {
        server.fieldValues["assignee"] = "ann";
        request.OriginalValue = "ann";
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysResult(true, {server});
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(request);
        REQUIRE(o.Kind == FieldEditCommitKind::SavedOnline);
        CHECK(o.Apply.UpdatedDisplayValues.at("assignee") == "bob, zoe");
    }
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue reports an edit editmeta denies and never queues it") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetIssueEditMetaSuccess("ABC-1", {{"summary", false}});

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeCommit(MakeTextField("summary"), {"new"}, kOnline));

    CHECK(o.Kind == FieldEditCommitKind::Failed);
    CHECK(o.Error.find("edit metadata") != std::string::npos);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue neither sends nor queues an edit of a commit row") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    for (const TrackerConnectivityState connectivity : {kOnline, kOffline}) {
        FieldEditCommitRequest edit = MakeStatusCommit(connectivity);
        edit.IssueId = "o/r@0123456789abcdef0123456789abcdef01234567";
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(edit);
        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(o.Error == "This row cannot be edited.");
    }
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue retries after a 400 once editmeta is refreshed") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsFailure("HTTP 400 Bad Request");
    rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsSuccess();
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});

    const FieldEditCommitOutcome o = rig.CommitAndApply(MakeCommit(MakeTextField("summary"), {"new summary"}, kOnline));

    CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 2); // initial + retry
    REQUIRE(rig.fieldDeps.UpdatedTickets.size() == 1);
    CHECK(rig.fieldDeps.UpdatedTickets.front().GetFieldValue("summary") == "new summary");
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue adds to a sprint online and shows its name") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->SetDefaultAddIssueToSprintResult(true);
    std::string value = "42";
    SUBCASE("by sprint id") { value = "42"; }
    SUBCASE("by sprint name") { value = "Sprint 42"; }

    const FieldEditCommitOutcome o = rig.CommitAndApply(MakeCommit(MakeSprintField(), {value}, kOnline));

    CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
    REQUIRE(rig.fieldDeps.Fake()->AddIssueToSprintCallCount() == 1);
    CHECK(rig.fieldDeps.Fake()->AddIssueToSprintCalls().front().SprintId == "42");
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0); // sprint path never PUTs fields
    REQUIRE(rig.fieldDeps.UpdatedTickets.size() == 1);
    CHECK(rig.fieldDeps.UpdatedTickets.front().GetFieldValue("customfield_sprint") == "Sprint 42");
    CHECK(rig.fieldDeps.DeferredNotifyCalls >= 1);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue rejects clearing or an unknown sprint, online or offline") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    TrackerConnectivityState state = kOnline;
    SUBCASE("online") { state = kOnline; }
    SUBCASE("offline") { state = kOffline; }

    const FieldEditCommitOutcome cleared = rig.svc.CommitOrQueue(MakeCommit(MakeSprintField(), {}, state));
    CHECK(cleared.Kind == FieldEditCommitKind::Failed);
    CHECK(cleared.Error == "Clearing sprint is not supported by this action.");

    const FieldEditCommitOutcome unknown = rig.svc.CommitOrQueue(MakeCommit(MakeSprintField(), {"Backlog"}, state));
    CHECK(unknown.Kind == FieldEditCommitKind::Failed);
    CHECK(unknown.Error == "Unknown sprint: Backlog");

    CHECK(rig.fieldDeps.Fake()->AddIssueToSprintCallCount() == 0); // rejected before any backend call
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue sends both estimates in one timetracking payload") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    FieldEditCommitRequest req = MakeCommit(MakeTimetrackingField(), {"3d"}, kOnline);
    req.RemainingEstimateSnapshot = "1d";
    req.OtherEstimateKnown = true;

    const FieldEditCommitOutcome o = rig.CommitAndApply(req);

    CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
    REQUIRE(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    const nlohmann::json& fields = rig.fieldDeps.Fake()->UpdateIssueFieldsCalls().front().Fields;
    CHECK(fields == nlohmann::json{{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}});
    REQUIRE(rig.fieldDeps.UpdatedTickets.size() == 1);
    CHECK(rig.fieldDeps.UpdatedTickets.front().GetFieldValue("timeoriginalestimate") == "3d");
    CHECK(rig.fieldDeps.UpdatedTickets.front().GetFieldValue("timeestimate") == "1d");
}

// Both estimates are in the row, or one is there and blank: the edit needs no read of its own.
TEST_CASE("FieldEditPipelineService::CommitOrQueue sends an estimate from the row that holds the other one" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    EstimateRig both({{"timeoriginalestimate", "4h"}, {"timeestimate", "3h"}}, {{"timeoriginalestimate", 28800}});
    const FieldEditCommitOutcome sent = both.CommitAndApply(both.Edit("timeestimate", "2h"));
    CHECK(sent.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(both.Sent() == EstimatePayload({{"originalEstimate", "4h"}, {"remainingEstimate", "2h"}}));
    CHECK(both.Tracker->KeyedReads == 0);

    EstimateRig blank({{"timeoriginalestimate", ""}, {"timeestimate", "3h"}}, {{"timeoriginalestimate", nullptr}});
    const FieldEditCommitOutcome alone = blank.CommitAndApply(blank.Edit("timeestimate", "2h"));
    CHECK(alone.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(blank.Sent() == EstimatePayload({{"remainingEstimate", "2h"}}));
    CHECK(alone.Apply.UpdatedDisplayValues.at("timeoriginalestimate").empty());
    CHECK(blank.Tracker->KeyedReads == 0);
}

// #3387: the row has no column for the other estimate, so nobody knows it. Sent alone, the edit could overwrite it
// (JRACLOUD-94324), and the row would show it as blank.
TEST_CASE("FieldEditPipelineService::CommitOrQueue reads the other estimate the row does not hold" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    const nlohmann::json server = {{"timeoriginalestimate", 14400}, {"timeestimate", 10800}};

    EstimateRig remaining({{"timeestimate", "3h"}}, server);
    const FieldEditCommitOutcome r = remaining.CommitAndApply(remaining.Edit("timeestimate", "2h"));
    CHECK(r.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(remaining.Sent() == EstimatePayload({{"originalEstimate", "4h"}, {"remainingEstimate", "2h"}}));
    REQUIRE(remaining.fieldDeps.UpdatedTickets.size() == 1);
    CHECK(remaining.fieldDeps.UpdatedTickets.front().fieldValues.count("timeoriginalestimate") == 0); // still no column
    CHECK(remaining.fieldDeps.UpdatedTickets.front().GetFieldValue("timeestimate") == "2h");

    EstimateRig original({{"timeoriginalestimate", "4h"}}, server);
    const FieldEditCommitOutcome o = original.CommitAndApply(original.Edit("timeoriginalestimate", "5h"));
    CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(original.Sent() == EstimatePayload({{"originalEstimate", "5h"}, {"remainingEstimate", "3h"}}));

    // An issue the pane does not show gives no snapshot at all (a command that names it).
    EstimateRig unlisted({}, server);
    const FieldEditCommitOutcome u =
        unlisted.svc.CommitOrQueue(MakeCommit(MakeTimetrackingField("timeestimate"), {"2h"}, kOnline));
    CHECK(u.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(unlisted.Sent() == EstimatePayload({{"originalEstimate", "4h"}, {"remainingEstimate", "2h"}}));

    // Jira answers a moved issue under its new key.
    EstimateRig moved({{"timeestimate", "3h"}}, server);
    moved.Tracker->AnswerKey = "NEW-7";
    const FieldEditCommitOutcome m = moved.CommitAndApply(moved.Edit("timeestimate", "2h"));
    CHECK(m.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(moved.Sent() == EstimatePayload({{"originalEstimate", "4h"}, {"remainingEstimate", "2h"}}));
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue sends an estimate alone once the tracker says there is no other" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    EstimateRig rig({{"timeestimate", "3h"}}, {{"timeoriginalestimate", nullptr}, {"timeestimate", 10800}});
    const FieldEditCommitOutcome o = rig.CommitAndApply(rig.Edit("timeestimate", "2h"));
    CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
    CHECK(rig.Tracker->KeyedReads == 1);
    CHECK(rig.Sent() == EstimatePayload({{"remainingEstimate", "2h"}}));
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue sends no estimate while the other one is unknown" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    const auto run = [](const std::function<void(FakeTrackerClient&)>& script) {
        std::unique_ptr<Rig> rig(new Rig());
        rig->fieldDeps.ActiveTicketsImpl.front().fieldValues["timeestimate"] = "3h";
        script(*rig->fieldDeps.Fake());
        FieldEditCommitRequest req = MakeCommit(MakeTimetrackingField("timeestimate"), {"2h"}, kOnline);
        FieldEditPipelineService::CaptureTicketSnapshots(rig->fieldDeps.ActiveTicketsImpl.front(), true, req);
        const FieldEditCommitOutcome o = rig->svc.CommitOrQueue(req);
        CHECK(rig->fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
        CHECK(rig->fieldDeps.Enqueued.size() == (o.Kind == FieldEditCommitKind::QueuedOffline ? 1u : 0u));
        return o;
    };

    // The replay reads the issue again before it sends (#3384), so a tracker that dropped keeps the edit.
    const FieldEditCommitOutcome dropped =
        run([](FakeTrackerClient& t) { t.SetFetchIssuesForKeysError(TrackerErrorTransport("timeout")); });
    CHECK(dropped.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(dropped.QueuedAfterTransportFailure);
    CHECK(dropped.Apply.UpdatedDisplayValues.at("timeestimate") == "2h");
    CHECK(dropped.Apply.UpdatedDisplayValues.count("timeoriginalestimate") == 0);

    const FieldEditCommitOutcome refused =
        run([](FakeTrackerClient& t) { t.SetFetchIssuesForKeysError(TrackerErrorInvalidRequest("no access", 400)); });
    CHECK(refused.Kind == FieldEditCommitKind::Failed);
    CHECK(refused.Error.find("no access") != std::string::npos);

    const FieldEditCommitOutcome missing = run([](FakeTrackerClient& t) { t.SetFetchIssuesForKeysResult(true, {}); });
    CHECK(missing.Kind == FieldEditCommitKind::Failed);
    CHECK(missing.Error.find("ABC-1") != std::string::npos);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue queues an estimate without showing the unknown one as blank" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    EstimateRig rig({{"timeestimate", "3h"}}, {{"timeoriginalestimate", 14400}});
    const FieldEditCommitOutcome o = rig.CommitAndApply(rig.Edit("timeestimate", "2h", kOffline));
    CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(rig.Tracker->KeyedReads == 0); // offline: nothing is asked
    REQUIRE(rig.fieldDeps.UpdatedTickets.size() == 1);
    CHECK(rig.fieldDeps.LastUpdateWasQueued);
    CHECK(rig.fieldDeps.UpdatedTickets.front().GetFieldValue("timeestimate") == "2h");
    CHECK(rig.fieldDeps.UpdatedTickets.front().fieldValues.count("timeoriginalestimate") == 0);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue rejects clearing an estimate") {
    OfflineQueueTestEnvGuard env;
    Rig rig;

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeCommit(MakeTimetrackingField(), {}, kOnline));

    CHECK(o.Kind == FieldEditCommitKind::Failed);
    CHECK(o.Error == "Clearing Jira timetracking estimates is not supported by this editor.");
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue queues on a retryable kind and reports the rest" *
          doctest::test_suite("[high-risk]")) {
    // N12 item 13b: the queue fallback branches on the mutation's TrackerError kind, never on the
    // flattened text.
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});
    const FieldEditCommitRequest req = MakeCommit(MakeTextField("summary"), {"v"}, kOnline);

    SUBCASE("a retryable kind (5xx) queues even with bland text") {
        rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorServer("backend said no"));
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);
        CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
        CHECK(o.QueuedAfterTransportFailure);
    }
    SUBCASE("a send the quit cancelled is queued, with no probe (#2697)") {
        rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorCancelled("cancelled by shutdown"));
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);
        CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
        CHECK_FALSE(o.QueuedAfterTransportFailure);
        REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
        CHECK(rig.fieldDeps.Enqueued.front().FieldId == "summary");
    }
    SUBCASE("a non-retryable kind is reported even with transport-shaped text") {
        rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsError(
            TrackerErrorInvalidRequest("Connection timeout while validating payload"));
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);
        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    SUBCASE("a local validation failure is reported") {
        FieldEditCommitRequest noIssue = req;
        noIssue.IssueId.clear();
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(noIssue);
        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(o.Error == "Issue id is empty.");
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
}

TEST_CASE("FieldEditPipelineService::ApplyFieldEditResult applies a successful result to the pane") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    FieldEditResult result;
    result.Ok = true;
    result.UpdatedDisplayValues["summary"] = "applied summary";

    SUBCASE("an unbound target applies to the focused pane") {
        CHECK(rig.svc.ApplyFieldEditResult(PendingActionTarget(), "ABC-1", result).has_value());
    }
    SUBCASE("a bound target applies to its own pane") {
        CHECK(rig.svc.ApplyFieldEditResult(rig.fieldDeps.FocusedTarget(), "ABC-1", result).has_value());
    }

    REQUIRE(rig.fieldDeps.UpdatedTickets.size() == 1);
    CHECK(rig.fieldDeps.UpdatedTickets.front().GetFieldValue("summary") == "applied summary");
}

TEST_CASE("FieldEditPipelineService::ApplyFieldEditResult rejects a not-ok result") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    FieldEditResult result;
    result.Ok = false;
    result.Error = "backend rejected the edit";

    const VoidResult r = rig.svc.ApplyFieldEditResult(PendingActionTarget(), "ABC-1", result);

    CHECK_FALSE(r.has_value());
    CHECK(r.error() == "backend rejected the edit");
    CHECK(rig.fieldDeps.UpdatedTickets.empty());
}

TEST_CASE("FieldEditPipelineService::ApplyFieldEditResult fails when no cache is initialized") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.HasCacheImpl = false; // simulate cache-not-initialized
    FieldEditResult result;
    result.Ok = true;
    result.UpdatedDisplayValues["summary"] = "x";

    const VoidResult r = rig.svc.ApplyFieldEditResult(PendingActionTarget(), "ABC-1", result);

    CHECK_FALSE(r.has_value());
    CHECK(r.error().find("Local cache is unavailable") != std::string::npos);
    CHECK(rig.fieldDeps.UpdatedTickets.empty());
}

TEST_CASE("FieldEditPipelineService::FieldEditSupportsOfflineQueue covers status, sprint and estimate edits") {
    CHECK(FieldEditPipelineService::FieldEditSupportsOfflineQueue(MakeStatusField()));
    CHECK(FieldEditPipelineService::FieldEditSupportsOfflineQueue(MakeTextField("summary")));
    CHECK(FieldEditPipelineService::FieldEditSupportsOfflineQueue(MakeSprintField()));
    CHECK(FieldEditPipelineService::FieldEditSupportsOfflineQueue(MakeTimetrackingField("timeoriginalestimate")));
    CHECK(FieldEditPipelineService::FieldEditSupportsOfflineQueue(MakeTimetrackingField("timeestimate")));
    // Derived / worklog-backed time fields cannot be edited at all, so they never queue.
    CHECK_FALSE(FieldEditPipelineService::FieldEditSupportsOfflineQueue(MakeTimetrackingField("timespent")));
    TrackerField unknown = MakeTextField("customfield_opaque");
    unknown.Family = TrackerFieldFamily::Unknown;
    CHECK_FALSE(FieldEditPipelineService::FieldEditSupportsOfflineQueue(unknown));
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue queues an offline edit with no network request" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"status", true}});
    TrackerConnectivityState offline = TrackerConnectivityState::TransportDown;
    SUBCASE("transport down") { offline = TrackerConnectivityState::TransportDown; }
    SUBCASE("service unavailable") { offline = TrackerConnectivityState::ServiceUnavailable; }

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeStatusCommit(offline));

    CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(o.Error.empty());
    CHECK(o.QueueId == 1);
    CHECK_FALSE(o.QueuedAfterTransportFailure);
    // No update and no editmeta fetch: the edit never waits on the network while offline.
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    CHECK(rig.editMetaDeps.Fake()->FetchIssueEditMetaCallCount() == 0);
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    const FakeFieldEditDeps::EnqueuedEdit& queued = rig.fieldDeps.Enqueued.front();
    CHECK(queued.BackendKey == "Jira");
    CHECK(queued.IssueKey == "ABC-1");
    CHECK(queued.FieldId == "status");
    CHECK_FALSE(queued.FieldsPayloadJson.empty());
    // The conflict base travels with the row so replay can detect a server-side move (ADR-0016).
    CHECK(queued.OriginalValue == "To Do");
    CHECK(queued.HasOriginalValue);
    // The optimistic local apply carries the new status straight away (the fake backend resolves
    // display values verbatim; JiraClient maps "2" to its option label).
    CHECK(o.Apply.Ok);
    REQUIRE(o.Apply.UpdatedDisplayValues.count("status") == 1);
    CHECK(o.Apply.UpdatedDisplayValues.at("status") == "2");
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue queues an offline sprint edit as sprint_add" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeCommit(MakeSprintField(), {"Sprint 42"}, kOffline));

    CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(rig.fieldDeps.Fake()->AddIssueToSprintCallCount() == 0);
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    CHECK(nlohmann::json::parse(rig.fieldDeps.Enqueued.front().FieldsPayloadJson) ==
          nlohmann::json{{"sprint_add", "42"}});
    CHECK(o.Apply.UpdatedDisplayValues.at("customfield_sprint") == "Sprint 42");
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue queues an offline estimate edit as timetracking" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    FieldEditCommitRequest req = MakeCommit(MakeTimetrackingField("timeestimate"), {"2h"}, kOffline);
    req.OriginalEstimateSnapshot = "1d";
    req.OtherEstimateKnown = true;

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);

    CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    CHECK(nlohmann::json::parse(rig.fieldDeps.Enqueued.front().FieldsPayloadJson) ==
          nlohmann::json{{"timetracking", {{"originalEstimate", "1d"}, {"remainingEstimate", "2h"}}}});
    CHECK(o.Apply.UpdatedDisplayValues.at("timeoriginalestimate") == "1d");
    CHECK(o.Apply.UpdatedDisplayValues.at("timeestimate") == "2h");
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue queues after a retryable failure online") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"summary", true}});
    rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("connection refused"));

    const FieldEditCommitOutcome o =
        rig.svc.CommitOrQueue(MakeCommit(MakeTextField("summary"), {"new summary"}, kOnline));

    CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(o.QueuedAfterTransportFailure);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    // Only the network attempt fetched editmeta; preparing the queued edit fetched nothing more.
    CHECK(rig.editMetaDeps.Fake()->FetchIssueEditMetaCallCount() == 1);
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    CHECK(rig.fieldDeps.Enqueued.front().FieldId == "summary");
    CHECK(o.Apply.Ok);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue reports a rejected edit and never queues it") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorInvalidRequest("status transition not allowed"));

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeStatusCommit(kOnline));

    CHECK(o.Kind == FieldEditCommitKind::Failed);
    CHECK(o.Error == "status transition not allowed");
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue reports why an offline edit could not be queued") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.EnqueueFailImpl = "Local cache is unavailable, so this edit cannot be queued offline.";

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeStatusCommit(kOffline));

    CHECK(o.Kind == FieldEditCommitKind::Failed);
    CHECK(o.Error == "Local cache is unavailable, so this edit cannot be queued offline.");
    CHECK(o.QueueId == 0);
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue goes network-first when not known offline") {
    OfflineQueueTestEnvGuard env;
    Rig rig;

    SUBCASE("unknown (before the first probe) saves online") {
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeStatusCommit(TrackerConnectivityState::Unknown));
        CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    }
    SUBCASE("an offline edit the queue cannot hold still goes to the network") {
        TrackerField opaque = MakeTextField("customfield_opaque");
        opaque.Family = TrackerFieldFamily::Unknown;
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeCommit(opaque, {"v"}, kOffline));
        CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 1);
    }
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue rejects every edit in read-only mode") {
    OfflineQueueTestEnvGuard env;
    WriteReadOnlyConfig();
    Rig rig;

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(MakeStatusCommit(kOffline));

    CHECK(o.Kind == FieldEditCommitKind::Failed);
    CHECK(o.Error.find("Read-only") != std::string::npos);
    CHECK(rig.fieldDeps.Enqueued.empty());
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
}

// #2260: an edit is bound to the pane the user acted in. Here that pane ("board", tracker "Plane") is not
// the focused one — focus moved after the edit was latched — and nothing may reach the focused tracker.
TEST_CASE("FieldEditPipelineService keeps an edit on its latched pane after focus moves" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::shared_ptr<FakeTrackerClient> boundClient = std::make_shared<FakeTrackerClient>();
    boundClient->SetDefaultIssueEditMetaSuccess({{"summary", true}});
    PendingActionTarget bound;
    bound.Backend = boundClient;
    bound.BackendKey = "Plane";
    bound.PaneId = "board";
    bound.BackendGeneration = 7;
    FieldEditCommitRequest req = MakeCommit(MakeTextField("summary"), {"moved"}, kOnline);

    SUBCASE("online: sent to, and checked against, the latched tracker only") {
        bound.Connectivity = kOnline;
        req.Target = bound;
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);
        CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
        CHECK(boundClient->UpdateIssueFieldsCallCount() == 1);
        CHECK(boundClient->FetchIssueEditMetaCallCount() == 1);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
        CHECK(rig.fieldDeps.Fake()->FetchIssueEditMetaCallCount() == 0);
    }
    SUBCASE("offline: queued under the latched tracker's namespace") {
        bound.Connectivity = kOffline;
        req.Target = bound;
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);
        CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
        REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
        CHECK(rig.fieldDeps.Enqueued.front().BackendKey == "Plane");
        CHECK(boundClient->UpdateIssueFieldsCallCount() == 0);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    }
    SUBCASE("the local update never lands in the focused pane") {
        FieldEditResult saved;
        saved.Ok = true;
        saved.UpdatedDisplayValues["summary"] = "moved";
        CHECK(rig.svc.ApplyFieldEditResult(bound, "ABC-1", saved).has_value());
        CHECK(rig.fieldDeps.UpdatedTickets.empty());
    }
    SUBCASE("a pane that switched tracker since the edit gets no local update") {
        PendingActionTarget stale = rig.fieldDeps.FocusedTarget();
        stale.BackendGeneration = rig.fieldDeps.GenerationImpl + 1;
        FieldEditResult saved;
        saved.Ok = true;
        saved.UpdatedDisplayValues["summary"] = "stale";
        CHECK(rig.svc.ApplyFieldEditResult(stale, "ABC-1", saved).has_value());
        CHECK(rig.fieldDeps.UpdatedTickets.empty());
    }
}

TEST_CASE("FieldEditPipelineService refuses to queue an edit that names no tracker") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    FieldEditCommitRequest req = MakeStatusCommit(kOffline);
    req.Target.PaneId = "closed-pane"; // latched from a pane with no live context: no backend, no key
    req.Target.Connectivity = kOffline;

    const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);

    CHECK(o.Kind == FieldEditCommitKind::Failed);
    CHECK(o.Error.find("not tied to a tracker") != std::string::npos);
    CHECK(rig.fieldDeps.Enqueued.empty());
}

TEST_CASE("FieldEditPipelineService::CaptureTicketSnapshots takes the base the pane shows") {
    CachedTicket ticket = MakeTicket("ABC-1", " Bug ");
    ticket.fieldValues["timeoriginalestimate"] = "1d";
    ticket.fieldValues["timeestimate"] = "4h";
    ticket.fieldValues["priority"] = "High";
    ticket.fieldRichValues["description"] = "{\"type\":\"doc\"}";

    FieldEditCommitRequest scalar;
    scalar.Field = MakeTextField("priority");
    FieldEditPipelineService::CaptureTicketSnapshots(ticket, true, scalar);
    CHECK(scalar.OriginalEstimateSnapshot == "1d");
    CHECK(scalar.RemainingEstimateSnapshot == "4h");
    CHECK(scalar.IssueTypeKeySnapshot == "bug");
    CHECK(scalar.OriginalValue == "High");
    CHECK(scalar.HasOriginalValue);
    CHECK(scalar.OriginalRichValue.empty());

    FieldEditCommitRequest rich;
    rich.Field = MakeTextField("description");
    FieldEditPipelineService::CaptureTicketSnapshots(ticket, true, rich);
    CHECK(rich.OriginalRichValue == "{\"type\":\"doc\"}");
    CHECK_FALSE(rich.HasOriginalValue);

    FieldEditCommitRequest keep;
    keep.Field = MakeTextField("priority");
    keep.OriginalValue = "Low";
    keep.HasOriginalValue = true;
    FieldEditPipelineService::CaptureTicketSnapshots(ticket, false, keep);
    CHECK(keep.OriginalValue == "Low"); // the grid's base, captured when the cell was edited, stays
    CHECK(keep.IssueTypeKeySnapshot == "bug");
}

// #3384: a Jira row holds only the fields its view asked for. A missing one is unknown, so there is no base to compare.
TEST_CASE("FieldEditPipelineService::CaptureTicketSnapshots takes no base from a field Jira did not send" *
          doctest::test_suite("[high-risk]")) {
    CachedTicket ticket = MakeTicket("ABC-1", "Bug");
    ticket.fieldValues["priority"] = "";
    const auto hasBase = [&ticket](const std::string& backendKey, const std::string& fieldId) {
        FieldEditCommitRequest req;
        req.Field = MakeTextField(fieldId);
        req.Target.BackendKey = backendKey;
        FieldEditPipelineService::CaptureTicketSnapshots(ticket, true, req);
        CHECK(req.OriginalValue.empty());
        return req.HasOriginalValue;
    };
    CHECK_FALSE(hasBase("Jira@acme.atlassian.net#0123456789ab", "duedate"));
    CHECK(hasBase("Jira@acme.atlassian.net#0123456789ab", "priority")); // fetched, and blank
    CHECK(hasBase("GitHub", "milestone"));                              // GitHub leaves out a blank milestone
}

// #2448: a quit queues the grid edits it left unsent, through QueueWithoutSending, so they replay on the next start.
TEST_CASE("FieldEditPipelineService::QueueWithoutSending queues even while the tracker reads as online" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"status", true}});

    const FieldEditCommitOutcome o = rig.svc.QueueWithoutSending(MakeStatusCommit(kOnline));

    CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
    CHECK(o.Error.empty());
    CHECK(o.QueueId == 1);
    CHECK_FALSE(o.QueuedAfterTransportFailure);
    // Quitting must not wait on the tracker: no update, no editmeta fetch.
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    CHECK(rig.editMetaDeps.Fake()->FetchIssueEditMetaCallCount() == 0);
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    const FakeFieldEditDeps::EnqueuedEdit& queued = rig.fieldDeps.Enqueued.front();
    CHECK(queued.BackendKey == "Jira");
    CHECK(queued.IssueKey == "ABC-1");
    CHECK(queued.FieldId == "status");
    CHECK(queued.OriginalValue == "To Do"); // the conflict base travels with the row (ADR-0016)
    CHECK(queued.HasOriginalValue);
}

TEST_CASE("FieldEditPipelineService::QueueWithoutSending refuses a field the queue cannot hold and read-only mode") {
    OfflineQueueTestEnvGuard env;
    SUBCASE("a field family the offline queue cannot hold") {
        Rig rig;
        TrackerField issueType = MakeTextField("issuetype");
        issueType.Family = TrackerFieldFamily::IssueType;

        const FieldEditCommitOutcome o = rig.svc.QueueWithoutSending(MakeCommit(issueType, {"Bug"}, kOffline));

        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(o.Error == "This field cannot be saved offline.");
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    SUBCASE("read-only mode") {
        WriteReadOnlyConfig();
        Rig rig;

        const FieldEditCommitOutcome o = rig.svc.QueueWithoutSending(MakeStatusCommit(kOffline));

        CHECK(o.Kind == FieldEditCommitKind::Failed);
        CHECK(o.Error.find("Read-only") != std::string::npos);
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
}

namespace {

// A status edit of `issueId` to option `value`, bound to the focused pane as the grid binds it at dispatch.
FieldEditCommitRequest MakeUnsentStatusEdit(const FakeFieldEditDeps& deps, const std::string& issueId,
                                            const std::string& value) {
    FieldEditCommitRequest req = MakeCommit(MakeStatusField(), {value}, kOnline);
    req.IssueId = issueId;
    req.Target = deps.FocusedTarget();
    return req;
}

std::vector<std::string> EnqueuedIssueKeys(const FakeFieldEditDeps& deps) {
    std::vector<std::string> keys;
    for (const FakeFieldEditDeps::EnqueuedEdit& e : deps.Enqueued) {
        keys.push_back(e.IssueKey);
    }
    return keys;
}

} // namespace

TEST_CASE("QueueUnsentFieldEdits queues a never-started in-flight edit first, then the waiting ones in order" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    UnsentFieldEdits unsent;
    unsent.InFlightStarted = std::make_shared<const std::atomic<bool>>(false); // its worker never ran
    unsent.InFlight.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-1", "2"));
    unsent.Waiting.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-2", "2"));
    unsent.Waiting.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-3", "2"));

    const UnsentFieldEditsSummary summary = QueueUnsentFieldEdits(rig.svc, unsent);

    CHECK(summary.Queued == 3);
    CHECK(summary.NotQueued == 0);
    // Replay sends rows oldest first: the in-flight edit must precede a later edit that may be of the same cell.
    CHECK(EnqueuedIssueKeys(rig.fieldDeps) == std::vector<std::string>{"ABC-1", "ABC-2", "ABC-3"});
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
}

TEST_CASE("QueueUnsentFieldEdits leaves a started in-flight commit to its own worker") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    UnsentFieldEdits unsent;
    unsent.InFlightStarted = std::make_shared<const std::atomic<bool>>(true); // it sent or queued itself
    unsent.InFlight.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-1", "2"));
    unsent.Waiting.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-2", "2"));

    const UnsentFieldEditsSummary summary = QueueUnsentFieldEdits(rig.svc, unsent);

    CHECK(summary.Queued == 1);
    CHECK(summary.NotQueued == 0);
    CHECK(EnqueuedIssueKeys(rig.fieldDeps) == std::vector<std::string>{"ABC-2"}); // never a second copy of ABC-1
}

TEST_CASE("QueueUnsentFieldEdits counts a row with no queue namespace and still queues the rest") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    UnsentFieldEdits unsent; // nothing in flight
    unsent.Waiting.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-1", "2"));
    FieldEditCommitRequest orphan = MakeUnsentStatusEdit(rig.fieldDeps, "ABC-2", "2");
    orphan.Target = PendingActionTarget();
    orphan.Target.PaneId = "unbound-pane"; // a target with no tracker key: replay could never pick the row up
    unsent.Waiting.push_back(orphan);
    unsent.Waiting.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-3", "2"));

    const UnsentFieldEditsSummary summary = QueueUnsentFieldEdits(rig.svc, unsent);

    CHECK(summary.Queued == 2);
    CHECK(summary.NotQueued == 1);
    CHECK(EnqueuedIssueKeys(rig.fieldDeps) == std::vector<std::string>{"ABC-1", "ABC-3"});
}

TEST_CASE("QueueUnsentFieldEdits with nothing unsent queues nothing") {
    OfflineQueueTestEnvGuard env;
    Rig rig;

    const UnsentFieldEditsSummary summary = QueueUnsentFieldEdits(rig.svc, UnsentFieldEdits());

    CHECK(summary.Queued == 0);
    CHECK(summary.NotQueued == 0);
    CHECK(rig.fieldDeps.Enqueued.empty());
}

namespace {

// Answers BuildFieldPayload with the one-field payload the test names, as the Jira and Plane builders shape it.
class DocumentPayloadClient : public FakeTrackerClient {
  public:
    nlohmann::json Payload;
    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField&,
                                                           const std::vector<std::string>&) override {
        return Result<nlohmann::json, TrackerError>::Ok(Payload);
    }
};

} // namespace

// #2978: the editor, the tooltip and the next edit's conflict base all prefer the rich value, so it must follow a save.
TEST_CASE("FieldEditPipelineService replaces the cached rich value with the document that was sent" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    CachedTicket& row = rig.fieldDeps.ActiveTicketsImpl.front();
    row.fieldValues["description"] = "old";
    row.fieldRichValues["description"] = R"({"type":"doc","text":"old"})";
    row.fieldRichValues["environment"] = "untouched";
    const std::shared_ptr<DocumentPayloadClient> client = std::make_shared<DocumentPayloadClient>();
    client->SetDefaultIssueEditMetaSuccess({{"description", true}});
    const nlohmann::json sentDoc = {{"type", "doc"}, {"text", "new"}};

    FieldEditCommitRequest req = MakeCommit(MakeTextField("description"), {"new"}, kOnline);
    req.Target = rig.fieldDeps.FocusedTarget();
    req.Target.Backend = client;
    const auto commit = [&](TrackerConnectivityState connectivity) {
        req.Target.Connectivity = connectivity;
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(req);
        REQUIRE(o.Kind != FieldEditCommitKind::Failed);
        REQUIRE(rig.svc.ApplyFieldEditResult(req.Target, "ABC-1", o.Apply).has_value());
        REQUIRE(rig.fieldDeps.UpdatedTickets.size() == 1);
        return rig.fieldDeps.UpdatedTickets.front();
    };

    SUBCASE("a Jira document saved online") {
        client->Payload["description"] = sentDoc;
        const CachedTicket saved = commit(kOnline);
        CHECK(saved.GetFieldRichValue("description") == sentDoc.dump());
        CHECK(saved.GetFieldValue("description") == "new");
        CHECK(saved.GetFieldRichValue("environment") == "untouched");

        FieldEditCommitRequest next;
        next.Field = MakeTextField("description");
        FieldEditPipelineService::CaptureTicketSnapshots(saved, true, next);
        CHECK(next.OriginalRichValue == sentDoc.dump());
    }
    SUBCASE("a Jira document queued offline") {
        client->Payload["description"] = sentDoc;
        CHECK(commit(kOffline).GetFieldRichValue("description") == sentDoc.dump());
    }
    SUBCASE("Plane HTML") {
        client->Payload["description_html"] = "<p>new</p>";
        CHECK(commit(kOnline).GetFieldRichValue("description") == "<p>new</p>");
    }
    SUBCASE("a cleared document leaves no old text behind") {
        client->Payload["description"] = nullptr;
        CHECK(commit(kOnline).fieldRichValues.count("description") == 0);
    }
    SUBCASE("cleared Plane HTML leaves no old text behind") {
        client->Payload["description_html"] = "";
        CHECK(commit(kOffline).fieldRichValues.count("description") == 0);
    }
}

// #2971: only the issue key of a pasted link is sent, and the same key can exist on the installed site.
TEST_CASE("FieldEditPipelineService refuses a parent link to another site, online and offline") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::shared_ptr<DocumentPayloadClient> client = std::make_shared<DocumentPayloadClient>();
    client->SetDefaultIssueEditMetaSuccess({{"parent", true}});
    client->Payload["parent"]["key"] = "PROJ-7";
    for (const TrackerConnectivityState connectivity : {kOnline, kOffline}) {
        FieldEditCommitRequest req =
            MakeCommit(MakeTextField("parent"), {" https://other.atlassian.net/browse/PROJ-7 "}, connectivity);
        req.Target = rig.fieldDeps.FocusedTarget();
        req.Target.Backend = client;
        req.Target.BackendKey = "Jira@acme.atlassian.net#0123abcd";
        req.Target.Connectivity = connectivity;
        const FieldEditCommitOutcome refused = rig.svc.CommitOrQueue(req);
        CHECK(refused.Kind == FieldEditCommitKind::Failed);
        CHECK(refused.Error.find("another site") != std::string::npos);

        req.Values = {"", "https://other.atlassian.net/browse/PROJ-7"}; // the first value that is not blank is sent
        CHECK(rig.svc.CommitOrQueue(req).Kind == FieldEditCommitKind::Failed);

        req.Values = {"https://acme.atlassian.net/browse/PROJ-7"};
        CHECK(rig.svc.CommitOrQueue(req).Kind != FieldEditCommitKind::Failed);
        req.Values = {"PROJ-7"};
        CHECK(rig.svc.CommitOrQueue(req).Kind != FieldEditCommitKind::Failed);
    }
}

TEST_CASE("FieldEditPipelineService refuses a parent link to another Plane workspace") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::shared_ptr<DocumentPayloadClient> client = std::make_shared<DocumentPayloadClient>();
    client->SetDefaultIssueEditMetaSuccess({{"parent", true}});
    client->Payload["parent"] = "WEB-7";
    for (const TrackerConnectivityState connectivity : {kOnline, kOffline}) {
        FieldEditCommitRequest req =
            MakeCommit(MakeTextField("parent"), {"https://app.plane.so/other/browse/WEB-7/"}, connectivity);
        req.Target = rig.fieldDeps.FocusedTarget();
        req.Target.Backend = client;
        req.Target.BackendKey = "Plane@api.plane.so/acme";
        req.Target.Connectivity = connectivity;
        const FieldEditCommitOutcome refused = rig.svc.CommitOrQueue(req);
        CHECK(refused.Kind == FieldEditCommitKind::Failed);
        CHECK(refused.Error.find("another site or workspace") != std::string::npos);

        req.Values = {"https://app.plane.so/acme/browse/WEB-7/"};
        CHECK(rig.svc.CommitOrQueue(req).Kind != FieldEditCommitKind::Failed);
    }
}

TEST_CASE("FieldEditPipelineService refuses an edit that keeps only a part of a label with a comma in its name") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::shared_ptr<DocumentPayloadClient> client = std::make_shared<DocumentPayloadClient>();
    client->SetDefaultIssueEditMetaSuccess({{"labels", true}});
    client->Payload["labelIds"] = nlohmann::json::array({"id-1"});
    TrackerField labels = MakeTextField("labels");
    for (const char* name : {"bug, urgent", "urgent"}) {
        TrackerFieldOption option;
        option.Value = name;
        labels.AllowedValueOptions.push_back(option);
    }
    for (const TrackerConnectivityState connectivity : {kOnline, kOffline}) {
        FieldEditCommitRequest req = MakeCommit(labels, {"urgent"}, connectivity);
        req.OriginalValue = "bug, urgent";
        req.Target = rig.fieldDeps.FocusedTarget();
        req.Target.Backend = client;
        req.Target.BackendKey = "Linear@api.linear.app#0123abcd";
        req.Target.Connectivity = connectivity;
        const FieldEditCommitOutcome refused = rig.svc.CommitOrQueue(req);
        CHECK(refused.Kind == FieldEditCommitKind::Failed);
        CHECK(refused.Error.find("bug, urgent") != std::string::npos);

        req.OriginalValue = "urgent"; // the issue never held the comma label
        CHECK(rig.svc.CommitOrQueue(req).Kind != FieldEditCommitKind::Failed);
    }
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue logs the value the edit replaced, not its older conflict base") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"environment", true}});
    FieldEditCommitRequest req = MakeCommit(MakeTextField("environment"), {"new"}, kOnline);
    // Not the summary: the log hides the text of private fields.
    req.OriginalValue = "opened on this";

    const auto loggedBefore = [&rig, &req]() {
        CHECK(rig.svc.CommitOrQueue(req).Kind == FieldEditCommitKind::SavedOnline);
        REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5)));
        const auto events = BackendAuditTrail::ReadRecentEvents(1);
        REQUIRE(events.has_value());
        REQUIRE(events.value().size() == 1);
        return events.value().front().at("data").at("before").get<std::string>();
    };
    CHECK(loggedBefore() == "opened on this"); // nothing changed the cell while its editor was open
    req.ReplacedValue = "refreshed to this";
    req.HasReplacedValue = true;
    CHECK(loggedBefore() == "refreshed to this");
    req.ReplacedValue.clear();
    CHECK(loggedBefore().empty()); // refreshed to blank
}

TEST_CASE("UseWriteAsConflictBase compares with the written value, drops the older rich base and keeps the order") {
    FieldEditCommitRequest req;
    req.OriginalValue = "shown";
    req.OriginalRichValue = "{\"type\":\"doc\"}";
    UseWriteAsConflictBase(req, "written");
    CHECK(req.OriginalValue == "written");
    CHECK(req.OriginalRichValue.empty());
    CHECK(req.HasOriginalValue);
    CHECK(req.QueueBehindPending);
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue keeps a write that takes an edit back behind the queued edit" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"status", true}});
    REQUIRE(rig.svc.CommitOrQueue(MakeStatusCommit(kOffline)).Kind == FieldEditCommitKind::QueuedOffline);

    FieldEditCommitRequest back = MakeStatusCommit(kOnline);
    back.QueueBehindPending = true;

    SUBCASE("the cell is still queued: queued after it, so replay ends at the newer value") {
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(back);
        CHECK(o.Kind == FieldEditCommitKind::QueuedOffline);
        CHECK_FALSE(o.QueuedAfterTransportFailure);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
        CHECK(rig.fieldDeps.Enqueued.size() == 2);
    }
    SUBCASE("another cell of the issue is queued: this one is sent now") {
        rig.fieldDeps.Enqueued.front().FieldId = "summary";
        const FieldEditCommitOutcome o = rig.svc.CommitOrQueue(back);
        CHECK(o.Kind == FieldEditCommitKind::SavedOnline);
        CHECK(rig.fieldDeps.Enqueued.size() == 1);
    }
}

TEST_CASE("FieldEditPipelineService::CommitOrQueue takes a several-people assignee edit back against what it wrote" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.fieldDeps.Fake()->SetReplacesAllAssignees(true);
    rig.editMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"assignee", true}});
    TrackerField assignee;
    assignee.Id = "assignee";
    assignee.Family = TrackerFieldFamily::UserMulti;
    CachedTicket server;
    server.id = "ABC-1";
    server.fieldValues["assignee"] = "carol, bob"; // in the tracker's own order
    FieldEditCommitRequest revert = MakeCommit(assignee, {"alice"}, kOnline);
    UseWriteAsConflictBase(revert, "bob, carol"); // what the bulk edit left

    SUBCASE("unchanged since: the earlier people come back") {
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysResult(true, {server});
        CHECK(rig.svc.CommitOrQueue(revert).Kind == FieldEditCommitKind::SavedOnline);
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    SUBCASE("someone was added since: nothing is written") {
        server.fieldValues["assignee"] = "bob, carol, dave";
        rig.fieldDeps.Fake()->SetFetchIssuesForKeysResult(true, {server});
        CHECK(rig.svc.CommitOrQueue(revert).Kind == FieldEditCommitKind::Failed);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
        CHECK(rig.fieldDeps.Enqueued.empty());
    }
    SUBCASE("the edit is still queued: queued behind it, with the people it left as the starting value") {
        REQUIRE(rig.svc.CommitOrQueue(MakeCommit(assignee, {"bob", "carol"}, kOffline)).Kind ==
                FieldEditCommitKind::QueuedOffline);
        CHECK(rig.svc.CommitOrQueue(revert).Kind == FieldEditCommitKind::QueuedOffline);
        CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
        REQUIRE(rig.fieldDeps.Enqueued.size() == 2);
        CHECK(rig.fieldDeps.Enqueued.back().OriginalValue == "bob, carol");
    }
}

TEST_CASE("PrepareKeptEdit gives the queue's own row plus the value the tracker will show" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const FieldEditCommitRequest req = MakeUnsentStatusEdit(rig.fieldDeps, "ABC-1", "2");
    const KeptFieldEdit kept = rig.svc.PrepareKeptEdit(req);

    REQUIRE(kept.Ok);
    CHECK(rig.fieldDeps.Enqueued.empty()); // nothing written or sent
    CHECK(rig.fieldDeps.Fake()->UpdateIssueFieldsCallCount() == 0);
    const FieldEditCommitOutcome queued = rig.svc.QueueWithoutSending(req);
    REQUIRE(queued.Kind == FieldEditCommitKind::QueuedOffline);
    REQUIRE(rig.fieldDeps.Enqueued.size() == 1);
    CHECK(kept.Row.IssueKey == rig.fieldDeps.Enqueued.front().IssueKey);
    CHECK(kept.Row.FieldsPayloadJson == rig.fieldDeps.Enqueued.front().FieldsPayloadJson);
    CHECK(kept.Row.HasSentDisplayValue);
    CHECK(kept.Row.SentDisplayValue == queued.Apply.UpdatedDisplayValues.at(req.Field.Id));
}

TEST_CASE("PrepareKeptEdit refuses a field the queue cannot hold") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    FieldEditCommitRequest req = MakeUnsentStatusEdit(rig.fieldDeps, "ABC-1", "2");
    req.Field.Family = TrackerFieldFamily::StructuredSingle;
    const KeptFieldEdit kept = rig.svc.PrepareKeptEdit(req);
    CHECK_FALSE(kept.Ok);
    CHECK_FALSE(kept.Error.empty());
}

TEST_CASE("QueueUnsentFieldEdits drops the kept copies only once every edit is queued") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    UnsentFieldEdits unsent;
    int dropped = 0;
    unsent.DropKeptRows = [&]() { ++dropped; };
    unsent.Waiting.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-1", "2"));
    int expected = 1;
    SUBCASE("all queued") {}
    SUBCASE("one refused") {
        unsent.Waiting.push_back(MakeUnsentStatusEdit(rig.fieldDeps, "ABC-2", "2"));
        unsent.Waiting.back().Field.Family = TrackerFieldFamily::StructuredSingle;
        expected = 0;
    }
    (void)QueueUnsentFieldEdits(rig.svc, unsent);
    CHECK(dropped == expected);
}
