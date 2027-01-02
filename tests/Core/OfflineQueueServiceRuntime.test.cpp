// OfflineQueueService runtime tests — drive the service through `IOfflineQueueDeps` against
// a `FakeOfflineQueueDeps` + `FakeTrackerClient` + the in-memory `FakeSyncCache` (ADR-0020 —
// contract-suite-verified against the real cache; no SQLite). Every
// case constructs a fresh fixture stack so queue / cache / mock state never leaks across
// `TEST_CASE`s. Each test owns a `OfflineQueueTestEnvGuard` that redirects the audit writer + the
// ConfigManager user-data dir into a private temp dir, and writes a minimal config file
// with `read_only_mode=false` (ConfigManager defaults that to true when no config exists).
//
// `OfflineQueueService.cpp` classifies replay failures by the structured `TrackerError` kind
// (N12 13a — the `IsTrackerTransportErrorText` text sniff is deleted in slice 3). Both the full
// test target and the TSan subset link the cpr-free `TrackerHttpPure.cpp` for `RedactHttpBodyForLog`.

#include "../support/AuditEventWindow.h"
#include "Json/BoundedJsonParse.h"
#include "../support/FakeOfflineQueueDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"

#include "BackendAuditTrail.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "IssueCreatePipeline.h" // kAmbiguousCreateReason
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h" // kMaxSendingClaimLeaseSec
#include "IssueDraft.h"
#include "MarkdownConvert.h"
#include "OfflineQueueReplayPolicy.h"
#include "OfflineQueueService.h"
#include "StringUtil.h"
#include "Sync/PendingActionQueueService.h"
#include "Sync/PendingCreateHold.h"
#include "Tracker/TrackerFieldPayloadPure.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#endif

using smatchet_tests::FakeOfflineQueueDeps;
// Per-test temp dir + ConfigManager redirection + read_only_mode=false config. Extracted to
// tests/support/OfflineQueueTestEnv.h (multi-grid Slice 1c) so the backend-key replay TU
// reuses it; semantics unchanged.
using smatchet_tests::OfflineQueueTestEnvGuard;

namespace {

// Wait for the async audit writer to flush at least `expectedMin` lines that include
// `needle` to the current audit file path. Returns the number observed.
std::size_t WaitForAuditLines(const std::string& needle, std::size_t expectedMin, int timeoutMs = 2000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::size_t matches = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        std::ifstream f(BackendAuditTrail::GetAuditFilePath(), std::ios::binary);
        if (f.is_open()) {
            matches = 0;
            std::string line;
            while (std::getline(f, line)) {
                if (line.find(needle) != std::string::npos)
                    ++matches;
            }
            if (matches >= expectedMin)
                return matches;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return matches;
}

std::size_t CountProbeAuditLines() {
    std::ifstream f(BackendAuditTrail::GetAuditFilePath(), std::ios::binary);
    std::size_t n = 0;
    std::string line;
    while (std::getline(f, line)) {
        if (line.find("audit_drain_probe") != std::string::npos)
            ++n;
    }
    return n;
}

void AppendProbeEvents(int count) {
    for (int i = 0; i < count; ++i) {
        BackendAuditTrail::AuditEvent ev;
        ev.Action = "audit_drain_probe";
        ev.IssueKey = "PROJ-" + std::to_string(i);
        ev.Success = true;
        BackendAuditTrail::AppendEvent(ev);
    }
}

bool PathExists(const std::string& path) {
#if defined(_WIN32)
    struct _stat st;
    return ::_stat(path.c_str(), &st) == 0;
#else
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
#endif
}

TrackerField MakeField(const std::string& id, TrackerFieldFamily family = TrackerFieldFamily::Text) {
    TrackerField f;
    f.Id = id;
    f.Name = id;
    f.Type = "string";
    f.Family = family;
    return f;
}

IssueDraft MakeBasicCreateDraft(const std::string& summary = "Test summary") {
    IssueDraft d;
    d.ProjectKey = "PROJ";
    d.IssueTypeId = "10001";
    d.IssueTypeName = "Story";
    d.FieldValues["summary"] = summary;
    return d;
}

// Configure a deps fixture so its FakeTrackerClient successfully serves `IssueCreatePipeline::Run`:
// BuildCreatePayload returns a non-empty object; CreateIssue defaults to scripted queue.
void PrimeCreatePipelineHappy(FakeOfflineQueueDeps& deps) {
    deps.BackendImpl->SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"summary", "X"}}}});
    deps.Fields = {MakeField("summary"), MakeField("priority")};
}

// Deps variant whose MutationsShared() role can be toggled null at runtime, leaving
// Cache()/ReaderShared() valid — exercises the `if (!reader || !mutations)` early-return
// inside TickOfflineFieldEdits (both other roles must stay non-null to reach that guard).
// #16 regression fixture; latched-handle form since the debt 2026-06-07 fix.
class NullableMutationsDeps : public FakeOfflineQueueDeps {
  public:
    bool MutationsNull = false;
    std::shared_ptr<ITrackerIssueMutations> MutationsShared() const override {
        return MutationsNull ? nullptr : FakeOfflineQueueDeps::MutationsShared();
    }
};

// Deps whose BuildFieldPayload mirrors the PRODUCTION shape for a STRUCTURED field:
// `{ field.Id : { "id": <value> } }` — exactly what JiraClient::BuildFieldPayload emits
// (`{ field.Id : BuildValue(...) }`, where BuildValue for a select/priority/status field
// returns `{"id":...}`; see Source/Core/src/Tracker/JiraIssueMutation.cpp BuildFieldPayload +
// TrackerFieldPayloadPure::BuildFieldOptionPayload). #854 regression fixture: proves the
// scalar conflict-resolve path routes through this builder seam instead of clobbering the
// queued object payload with a bare display string.
class StructuredFieldBackend : public smatchet_tests::FakeTrackerClient {
  public:
    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& field,
                                                           const std::vector<std::string>& values) override {
        if (values.empty()) {
            return Result<nlohmann::json, TrackerError>::Ok(nlohmann::json::object({{field.Id, nullptr}}));
        }
        // Structured single-select shape: `{ fieldId : { "id": value } }`.
        nlohmann::json inner = nlohmann::json::object();
        inner["id"] = values.front();
        return Result<nlohmann::json, TrackerError>::Ok(nlohmann::json::object({{field.Id, std::move(inner)}}));
    }
};

class StructuredFieldDeps : public FakeOfflineQueueDeps {
  public:
    std::shared_ptr<StructuredFieldBackend> Structured{std::make_shared<StructuredFieldBackend>()};
    std::shared_ptr<ITrackerIssueMutations> MutationsShared() const override { return Structured; }
};

// Builds payloads as the real clients do: Jira through TrackerFieldPayloadPure::BuildValue, Plane by putting the
// first value under `state` unmapped (PlaneClient::BuildFieldPayload).
class RealShapeBackend : public smatchet_tests::FakeTrackerClient {
  public:
    explicit RealShapeBackend(bool plane) : plane_(plane) {}
    Result<nlohmann::json, TrackerError> BuildFieldPayload(const TrackerField& field,
                                                           const std::vector<std::string>& values) override {
        using PayloadResult = Result<nlohmann::json, TrackerError>;
        if (plane_) {
            if (field.Id == "labels") {
                return PayloadResult::Ok(nlohmann::json{{"labels", values}});
            }
            if (field.Id == "assignee") {
                return PayloadResult::Ok(nlohmann::json{{"assignee", JoinStrings(values, ", ")}});
            }
            return PayloadResult::Ok(nlohmann::json{{"state", values.empty() ? std::string() : values.front()}});
        }
        Result<nlohmann::json> built = TrackerFieldPayloadPure::BuildValue(field, values);
        if (!built) {
            return PayloadResult::Err(TrackerErrorInvalidRequest(built.error()));
        }
        return PayloadResult::Ok(nlohmann::json::object({{field.Id, std::move(built.value())}}));
    }

  private:
    bool plane_;
};

class RealShapeDeps : public FakeOfflineQueueDeps {
  public:
    explicit RealShapeDeps(const std::string& backendKey)
        : Builder(std::make_shared<RealShapeBackend>(backendKey.compare(0, 5, "Plane") == 0)) {
        CacheBackendKeyImpl = backendKey;
        TrackerConfig cfg = ConfigManager::Load(); // a Plane row is replayed only while the settings name its workspace
        cfg.PlaneUrl = "https://plane.example.com";
        cfg.PlaneWorkspaceSlug = "acme";
        ConfigManager::Save(cfg);
    }
    std::shared_ptr<RealShapeBackend> Builder;
    std::shared_ptr<ITrackerIssueMutations> MutationsShared() const override { return Builder; }
};

TrackerFieldOption MakeOption(const std::string& id, const std::string& value) {
    TrackerFieldOption o;
    o.Id = id;
    o.Value = value;
    return o;
}

const char* const kStateTodo = "3f2504e0-4f89-41d3-9a0c-0305e82c3301";
const char* const kStateDone = "3f2504e0-4f89-41d3-9a0c-0305e82c3302";
const char* const kStateReview = "3f2504e0-4f89-41d3-9a0c-0305e82c3303";

} // namespace

// ---------------------------------------------------------------------------
// Case 1 — Enqueue create-issue → drain 200 OK → row deleted from queue. [high-risk]
// Mutation-sanity (test-side): flipping the expected `Pending=0` to `Pending=1` fails the
// assertion, confirming the post-success delete is what flips the row off the queue.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: create → drain 200 OK deletes row" * doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const auto id = svc.QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);
    CHECK(svc.GetPendingCreateCount() == 1u);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(svc.GetPendingCreateCount() == 0u);
    CHECK(svc.GetDeadPendingCreateCount() == 0u);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.RefreshLocalDataCalls == 1);
    CHECK(deps.DeferredLiveNotifyCalls == 1);
}

// The tracker would refuse every write sent without a token, and a refused row is archived. While the stored token is
// withheld because the site changed, queued writes of all three kinds stay untouched; they go once a token is there.
TEST_CASE("OfflineQueueServiceRuntime: queued writes wait while the stored token is withheld" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.Domain = "a.example.com";
        cfg.ApiToken = "stored";
    });
    REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["domain"] = "http://a.example.com"; }));
    ConfigManager::InvalidateCache();
    REQUIRE(ConfigManager::Load().ApiTokenWithheld);

    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnableCollaboration(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    PendingActionQueueService actions(deps);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("PROJ-1", "summary", nlohmann::json{{"summary", "v"}}.dump(), err,
                                      std::string()) > 0);
    REQUIRE(deps.CacheImpl->EnqueuePendingAction("Jira", PendingActionKindWire(PendingActionKind::CommentAdd), "PROJ-1",
                                                 smatchet::pendingaction::BuildCommentActionPayload("hi", 1700000000),
                                                 PendingActionState::kPending) > 0);
    const auto tickAll = [&]() {
        const auto now = std::chrono::steady_clock::now();
        svc.RestartReplayTimersNow(now);
        svc.TickOfflineCreates();
        svc.TickOfflineFieldEdits();
        actions.RestartReplayTimersNow(now);
        actions.RequestSnapshotRefresh();
        actions.Tick();
    };
    tickAll();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    CHECK(deps.BackendImpl->AddCommentCalls().empty());
    const std::vector<PendingFieldEditRecord> edits = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(edits.size() == 1u);
    CHECK(edits[0].Attempts == 0);
    CHECK(svc.GetPendingCreateCount() == 1u);
    CHECK(deps.CacheImpl->LoadPendingActions().size() == 1u);

    ConfigManager::Update([](TrackerConfig& cfg) { cfg.ApiToken = "entered"; });
    tickAll();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->AddCommentCalls().size() == 1u);
    CHECK(svc.GetPendingCreateCount() == 0u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
    CHECK(deps.CacheImpl->LoadPendingActions().empty());
}

// #2977: an outage longer than the replay hold used to run the passes against the unreachable tracker, so each row
// used up its attempts and was set aside; nothing went out when the tracker came back.
TEST_CASE("OfflineQueueServiceRuntime: a long outage uses up no attempt, and recovery sends everything (#2977)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnableCollaboration(true);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    PendingActionQueueService actions(deps);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("PROJ-1", "summary", nlohmann::json{{"summary", "v"}}.dump(), err,
                                      std::string()) > 0);
    REQUIRE(deps.CacheImpl->EnqueuePendingAction("Jira", PendingActionKindWire(PendingActionKind::CommentAdd), "PROJ-1",
                                                 smatchet::pendingaction::BuildCommentActionPayload("hi", 1700000000),
                                                 PendingActionState::kPending) > 0);
    const auto tickAll = [&]() {
        const auto now = std::chrono::steady_clock::now();
        svc.RestartReplayTimersNow(now); // the hold ran out between two probes
        svc.TickOfflineCreates();
        svc.TickOfflineFieldEdits();
        actions.RestartReplayTimersNow(now);
        actions.RequestSnapshotRefresh();
        actions.Tick();
    };
    SUBCASE("it is not asked again yet") { deps.ReplayGateImpl = smatchet::sync::ReplayGate::Wait; }
    SUBCASE("it is asked first, and does not answer") {
        deps.ReplayGateImpl = smatchet::sync::ReplayGate::CheckFirst;
        deps.TargetAnswersImpl = false;
    }
    for (int pass = 0; pass < 8; ++pass) { // more passes than a row has attempts
        tickAll();
    }
    // The gate alone says when to ask again: a queue whose pass was refused adds no wait of its own.
    const auto due = std::chrono::steady_clock::now();
    CHECK(svc.NextCreateReplayAtForTest(deps.CacheBackendKey()) <= due);
    CHECK(svc.NextFieldEditReplayAtForTest(deps.CacheBackendKey()) <= due);
    CHECK(actions.NextReplayAtForTest(deps.CacheBackendKey()) <= due);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    CHECK(deps.BackendImpl->AddCommentCalls().empty());
    CHECK(svc.GetPendingCreateCount() == 1u);
    CHECK(svc.GetDeadPendingCreateCount() == 0u);
    const std::vector<PendingFieldEditRecord> edits = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(edits.size() == 1u);
    CHECK(edits[0].Attempts == 0);

    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    deps.TargetAnswersImpl = true;
    if (deps.ReplayGateImpl == smatchet::sync::ReplayGate::Wait) {
        CHECK(deps.Checks == 0);
        deps.ReplayGateImpl = smatchet::sync::ReplayGate::Send;
    } else {
        CHECK(deps.Checks == 24); // each queue's every pass
    }
    tickAll();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->AddCommentCalls().size() == 1u);
    CHECK(svc.GetPendingCreateCount() == 0u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
    CHECK(deps.CacheImpl->LoadPendingActions().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a replay that cannot reach the tracker asks for a probe at once (#2977)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnableCollaboration(true);
    std::string err;
    SUBCASE("a create") {
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorTransport("connect timeout"));
        REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
        svc.TickOfflineCreates();
    }
    SUBCASE("a field edit") {
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        deps.BackendImpl->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("connect timeout"));
        REQUIRE(svc.QueueFieldEditOffline("PROJ-1", "summary", nlohmann::json{{"summary", "v"}}.dump(), err,
                                          std::string()) > 0);
        svc.TickOfflineFieldEdits();
    }
    SUBCASE("a field edit that is first checked against the tracker") {
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorTransport("connect timeout"));
        REQUIRE(svc.QueueFieldEditOffline("PROJ-1", "summary", nlohmann::json{{"summary", "v"}}.dump(), err,
                                          std::string(), "old", /*hasOriginalValue=*/true) > 0);
        svc.TickOfflineFieldEdits();
        CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    }
    SUBCASE("a comment") {
        PendingActionQueueService actions(deps);
        deps.BackendImpl->EnqueueAddCommentResult(TrackerErrorTransport("connect timeout"));
        REQUIRE(
            deps.CacheImpl->EnqueuePendingAction("Jira", PendingActionKindWire(PendingActionKind::CommentAdd), "PROJ-1",
                                                 smatchet::pendingaction::BuildCommentActionPayload("hi", 1700000000),
                                                 PendingActionState::kPending) > 0);
        actions.RequestSnapshotRefresh();
        actions.Tick();
    }
    CHECK(deps.ProbeRequests == std::vector<std::string>{"Jira"});
}

// ---------------------------------------------------------------------------
// Case 2 — Enqueue create-issue → drain 4xx → row stays in queue (4xx alone does NOT
// dead-letter; only the cap does for the create path). [high-risk]
// The case description in the plan says "4xx archives". After implementation review of
// `TickOfflineCreates`, the create path never branches on transport-ness —
// only `ShouldArchive(nextAttempts)` decides archive-vs-retry. So a 4xx with attempts < cap
// keeps the row, increments attempts, populates LastError. Documented as a plan deviation
// in `docs/plans/active/applied/test-suite-expansion.md`.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: create → drain 4xx increments attempts, no dead-letter" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueFailure("HTTP 422: validation failed");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const auto id = svc.QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    REQUIRE(svc.GetPendingCreateCount() == 1u);
    const auto rows = svc.GetPendingCreates();
    CHECK(rows.front().Attempts == 1);
    CHECK(rows.front().LastError.find("422") != std::string::npos);
    CHECK(svc.GetDeadPendingCreateCount() == 0u);
}

// ---------------------------------------------------------------------------
// Case 3 — Enqueue create-issue → 5xx may follow a committed create → archive for manual review.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: create → drain 5xx archives an ambiguous create") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorServer("HTTP 503: service unavailable", 503));

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(svc.GetPendingCreateCount() == 0u);
    CHECK(svc.GetDeadPendingCreateCount() == 1u);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
}

// ---------------------------------------------------------------------------
// Case 4 — Enqueue create-issue → a failure that may follow a committed create (a timeout, a success whose
// body could not be read, or created without a usable key) → archive without automatic resend.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: create → drain timeout archives without resending") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    SUBCASE("operation timeout") {
        deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorTransport("Operation timed out after 30000 ms"));
    }
    SUBCASE("2xx whose body could not be read") {
        deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorParse("Created issue response had no key"));
    }
    SUBCASE("created without a usable key") { deps.BackendImpl->EnqueueCreateIssueSuccess(""); }

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(svc.GetPendingCreateCount() == 0u);
    REQUIRE(svc.GetDeadPendingCreateCount() == 1u);
    // The reason the Offline Queue panel keys on: its ordinary "retry" never resends this row.
    CHECK(svc.GetDeadPendingCreates().front().TerminalReason == kAmbiguousCreateReason);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
}

// ---------------------------------------------------------------------------
// Case 5 — Enqueue create-issue → 401 (auth) → row stays in queue, no dead-letter.
// Phase-3 hostile-fixture target: the create path must NOT collapse an auth error into
// dead-letter while attempts << cap. [high-risk]
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: create → 401 stays in queue, no dead-letter on auth" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueFailure("HTTP 401: invalid credentials");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    REQUIRE(svc.GetPendingCreateCount() == 1u);
    CHECK(svc.GetPendingCreates().front().Attempts == 1);
    CHECK(svc.GetPendingCreates().front().LastError.find("401") != std::string::npos);
    CHECK(svc.GetDeadPendingCreateCount() == 0u);
}

// ---------------------------------------------------------------------------
// Case 6 — Repeated failures → row dead-lettered exactly at the
// `OfflineQueueReplayPolicy::kMaxReplayAttempts` boundary.
//
// Setup: pre-load attempts = kMaxReplayAttempts - 1 (boundary minus one). One more failed
// tick takes nextAttempts = kMaxReplayAttempts → `ShouldArchive(nextAttempts)` returns
// true → row archives.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: create → repeated failure archives at kMaxReplayAttempts boundary") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetDefaultCreateIssueResult(false, "HTTP 503: still down");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const auto id = svc.QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);
    // Walk the row to one-below-cap so the next tick tips it over.
    const int preload = OfflineQueueReplayPolicy::kMaxReplayAttempts - 1;
    deps.CacheImpl->UpdatePendingCreate(id, preload, "scripted");
    CHECK(svc.GetPendingCreates().front().Attempts == preload);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(svc.GetPendingCreateCount() == 0u);
    REQUIRE(svc.GetDeadPendingCreateCount() == 1u);
    const auto dead = svc.GetDeadPendingCreates();
    CHECK(dead.front().Attempts == OfflineQueueReplayPolicy::kMaxReplayAttempts);
    CHECK(dead.front().TerminalReason == "max_attempts");
}

// ---------------------------------------------------------------------------
// Case 6b — Pre-attempt cap gate (post-restart): a row that already sits at the cap from a
// previous session must dead-letter on the NEXT tick without calling CreateIssue. Covers
// `OfflineQueueReplayPolicy::ShouldArchive` pre-attempt boundary (the cap check at the very
// top of the replay loop, before the create call).
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: create → already-at-cap row dead-letters without invoking backend") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    // Make the backend explode if it gets called — proves we never reached CreateIssue.
    deps.BackendImpl->SetDefaultCreateIssueResult(false, "should-not-be-called");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const auto id = svc.QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);
    deps.CacheImpl->UpdatePendingCreate(id, OfflineQueueReplayPolicy::kMaxReplayAttempts, "from prior session");

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(svc.GetPendingCreateCount() == 0u);
    CHECK(svc.GetDeadPendingCreateCount() == 1u);
    // Pre-attempt gate: backend was never touched.
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
}

// ---------------------------------------------------------------------------
// Case 7 — Enqueue field-edit → drain 200 OK → row deleted.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: field-edit → drain 200 OK deletes row") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = nlohmann::json{{"summary", "Updated value"}};
    const auto id = svc.QueueFieldEditOffline("PROJ-1", "summary", payload.dump(), err, std::string());
    REQUIRE(err.empty());
    REQUIRE(id > 0);
    CHECK(svc.GetPendingFieldEdits().size() == 1u);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(svc.GetDeadPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.RefreshLocalDataCalls == 1);
    CHECK(deps.DeferredLiveNotifyCalls == 1);
}

// ---------------------------------------------------------------------------
// Case 8 — Enqueue field-edit → drain 4xx (hard rejection) → row archives to dead-letter.
// Unlike the create path, `TickOfflineFieldEdits` does branch on transport-ness (the mutation
// TrackerError's IsRetryable(), N12 13a): non-transient errors archive immediately as `replay_rejected`.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: field-edit → drain 4xx archives to dead-letter") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->EnqueueUpdateIssueFieldsFailure("HTTP 422: Unprocessable Entity");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto id = svc.QueueFieldEditOffline("PROJ-2", "summary", nlohmann::json{{"summary", "Bad value"}}.dump(), err,
                                              std::string());
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    REQUIRE(svc.GetDeadPendingFieldEdits().size() == 1u);
    const auto dead = svc.GetDeadPendingFieldEdits().front();
    CHECK(dead.TerminalReason == "replay_rejected");
    CHECK(dead.OriginalId == id);
    CHECK(dead.IssueKey == "PROJ-2");
    CHECK(dead.FieldId == "summary");
}

// ---------------------------------------------------------------------------
// Case 9 — Audit-trail row emitted per replay attempt. Uses `BackendAuditTrail::ReadRecentEvents`
// filtered by the pending-create id encoded in the event's `operation_id` field.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: replay emits audit-trail row per attempt") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-44");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const auto id = svc.QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    // Wait for the async audit writer to flush. The replay-create event's operation_id is
    // the stringified pending_create id; the queue-create event uses the same id. Both
    // should appear.
    const std::string idStr = std::to_string(id);
    const std::size_t lineMatches = WaitForAuditLines(idStr, 2u);
    CHECK(lineMatches >= 2u);

    const auto readResult = BackendAuditTrail::ReadRecentEvents(500u);
    CHECK(readResult.has_value());
    const std::vector<nlohmann::json> events = readResult.value_or({});
    std::size_t queueCount = 0;
    std::size_t replayCount = 0;
    for (const auto& ev : events) {
        if (ev.value("operation_id", std::string()) != idStr)
            continue;
        const std::string action = ev.value("action", std::string());
        if (action == "offline_queue_create")
            ++queueCount;
        else if (action == "offline_replay_create")
            ++replayCount;
    }
    CHECK(queueCount >= 1u);
    CHECK(replayCount >= 1u);
}

// ---------------------------------------------------------------------------
// Case 10 — Two sequential pending creates both drain in a single tick. Each gets its own
// audit row and the FakeTrackerClient sees CreateIssue twice in stable order. This replaces
// the plan's chained pending-create → field-edit case: production OfflineQueueService does
// not currently rewrite a queued field-edit's IssueKey when its referenced create succeeds
// (no such code path in `TickOfflineCreates`); the plan-intent for `chained replay` was
// "successive rows are processed independently". Documented in plan Deviations.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: two sequential creates both drain in one tick") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-100");
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-101");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft("First")) > 0);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft("Second")) > 0);
    REQUIRE(svc.GetPendingCreateCount() == 2u);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(svc.GetPendingCreateCount() == 0u);
    CHECK(svc.GetDeadPendingCreateCount() == 0u);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 2u);
    // Both successes coalesce into a single RefreshLocalData (called once after the batch).
    CHECK(deps.RefreshLocalDataCalls == 1);
    CHECK(deps.DeferredLiveNotifyCalls == 2);
}

// ---------------------------------------------------------------------------
// Case 11 — Field-edit with merge conflict: drain fetches a server document whose rich value
// differs from the queued `OriginalRichValue` and from the local edit on overlapping lines.
// The 3-way merge surfaces the conflict, row is flagged with `HasMergeConflict=true`, and
// no UpdateIssueFields call is issued. [high-risk]
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: field-edit → merge conflict marks row, no PUT, no dead-letter" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    // Stage a server document with a `summary` field that diverged from base.
    CachedTicket fresh;
    fresh.id = "PROJ-30";
    fresh.fieldValues["summary"] = "Server moved on";
    fresh.fieldRichValues["summary"] = "Server moved on"; // plain-text rich (no '{', no '<') → toMd identity
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    // Local edit: differs from base.
    const nlohmann::json payload = nlohmann::json{{"summary", "My local change"}};
    const std::string originalRich = "Common ancestor"; // base — differs from both mine and theirs
    const auto id = svc.QueueFieldEditOffline("PROJ-30", "summary", payload.dump(), err, originalRich);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    // Conflict path: row stays in active queue, no PUT issued, no dead-letter, conflict flag set.
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(svc.GetPendingFieldEdits().front().HasMergeConflict);
    CHECK(svc.GetDeadPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: a text conflict is recorded when the tracker's text is not valid UTF-8" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "PROJ-31";
    fresh.fieldValues["summary"] = "Server moved on\xC3";
    fresh.fieldRichValues["summary"] = "Server moved on\xC3"; // plain-text rich, ending inside a character
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = nlohmann::json{{"summary", "My local change"}};
    const auto id = svc.QueueFieldEditOffline("PROJ-31", "summary", payload.dump(), err, "Common ancestor");
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    std::string parseErr;
    const nlohmann::json ctx = smatchet::json_safe::ParseBounded(row.ConflictContextJson, parseErr);
    REQUIRE(parseErr.empty());
    CHECK(ctx.value("kind", std::string()) == "text");
    CHECK(ctx.value("theirs", std::string()) == std::string("Server moved on") + u8"\ufffd");
    CHECK(ctx.value("mine", std::string()) == "My local change");
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

// ---------------------------------------------------------------------------
// ADR-0016 — Scalar conflict: server moved since the user edited → suspend (kind:scalar), no PUT.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: scalar conflict suspends with kind:scalar, no PUT" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    // Server's current display value for `status` diverged from the captured base.
    CachedTicket fresh;
    fresh.id = "PROJ-50";
    fresh.fieldValues["status"] = "Done"; // theirs
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "In Review"}}.dump();
    // base="In Progress" (display), no rich base → scalar path. hasOriginalValue=true marks a
    // captured scalar base (ADR-0016 presence flag).
    const auto id = svc.QueueFieldEditOffline("PROJ-50", "status", payload, err, std::string(), "In Progress", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    const smatchet_tests::AuditEventWindow audit;
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    CHECK(audit.Attributions("offline_field_edit_conflict") ==
          std::vector<std::string>{"begin replay replay", "result replay replay"}); // the pass found it, not the user

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    CHECK(row.ConflictContextJson.find("\"kind\":\"scalar\"") != std::string::npos);
    CHECK(row.ConflictContextJson.find("fieldKind") == std::string::npos);
    CHECK(svc.GetDeadPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: a conflict is recorded when the tracker's value is not valid UTF-8" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "PROJ-51";
    fresh.fieldValues["status"] = "Done\xC3"; // theirs, ending inside a character
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "In Review"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-51", "status", payload, err, std::string(), "In Progress", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    std::string parseErr;
    const nlohmann::json ctx = smatchet::json_safe::ParseBounded(row.ConflictContextJson, parseErr);
    REQUIRE(parseErr.empty());
    CHECK(ctx.value("kind", std::string()) == "scalar");
    CHECK(ctx.value("theirs", std::string()) == std::string("Done") + u8"\ufffd");
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

// A description without a rich base: a tracker that stores plain Markdown (Linear), or one that was blank (Jira,
// Plane). Both sides go through the dialog's text pane and back into the tracker's own format, whole and with
// formatting.
TEST_CASE("OfflineQueueServiceRuntime: a description changed on the tracker is resolved as a long text" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string longMine = "**mine** " + std::string(12 * 1024, 'x');
    const std::string theirs = "a **bold** text";
    CachedTicket fresh;
    fresh.id = "ENG-1";
    fresh.fieldValues["description"] = "a bold text";
    std::string base;
    std::string key = "description";
    std::string richKind;
    std::function<nlohmann::json(const std::string&)> stored;
    SUBCASE("plain Markdown") {
        base = "old text";
        richKind = "markdown";
        fresh.fieldValues["description"] = theirs;
        stored = [](const std::string& md) { return nlohmann::json(md); };
    }
    SUBCASE("a Jira document") {
        richKind = "adf";
        stored = [](const std::string& md) { return MarkdownConvert::MarkdownToAdf(md); };
        fresh.fieldRichValues["description"] = stored(theirs).dump();
    }
    SUBCASE("Plane HTML") {
        key = "description_html";
        richKind = "html";
        stored = [](const std::string& md) { return nlohmann::json(MarkdownConvert::MarkdownToHtml(md)); };
        fresh.fieldRichValues["description"] = stored(theirs).get<std::string>();
    }
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{key, stored(longMine)}}.dump();
    const auto id = svc.QueueFieldEditOffline("ENG-1", "description", payload, err, std::string(), base, true);
    REQUIRE(id > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    const auto suspended = svc.GetPendingFieldEdits().front();
    REQUIRE(suspended.HasMergeConflict);
    const nlohmann::json context = nlohmann::json::parse(suspended.ConflictContextJson);
    CHECK(context["kind"] == "text");
    CHECK(context["richKind"] == richKind);
    REQUIRE(svc.ResolveFieldEditConflict(id, std::string(), std::string(), "scalar_mine")); // Use Mine: kept as queued
    CHECK(svc.GetPendingFieldEdits().front().FieldsPayloadJson == payload);
    CHECK_FALSE(svc.GetPendingFieldEdits().front().HasMergeConflict);
    for (const char* side : {"mine", "theirs"}) {
        const std::string chosen = context[side].get<std::string>();
        REQUIRE(svc.ResolveFieldEditConflict(id, chosen, richKind, "text"));
        const auto resolved = svc.GetPendingFieldEdits().front();
        const nlohmann::json expected = {{key, stored(side == std::string("mine") ? longMine : theirs)}};
        CHECK(nlohmann::json::parse(resolved.FieldsPayloadJson) == expected);
    }
}

// ---------------------------------------------------------------------------
// ADR-0016 — Scalar, server unchanged: base == theirs → replay normally (no conflict).
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: scalar unchanged replays (no conflict)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    CachedTicket fresh;
    fresh.id = "PROJ-51";
    fresh.fieldValues["priority"] = "High"; // theirs == base → no divergence
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"priority", "High"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-51", "priority", payload, err, std::string(), "High", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.SentFieldEdits == std::vector<std::string>{deps.CacheBackendKey() + "|PROJ-51|priority"});
}

TEST_CASE("OfflineQueueServiceRuntime: a sent edit is announced only when no other edit of its cell waits") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("PROJ-51", "priority", R"({"priority":"High"})", err, std::string()) > 0);
    REQUIRE(svc.QueueFieldEditOffline("PROJ-51", "priority", R"({"priority":"Low"})", err, std::string()) > 0);
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    deps.BackendImpl->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("connection reset"));

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 2u);
    REQUIRE(svc.GetPendingFieldEdits().size() == 1);
    CHECK(deps.SentFieldEdits.empty()); // the grid shows the second value, which the tracker does not have
}

TEST_CASE("OfflineQueueServiceRuntime: a description the tracker keeps in another form is no conflict") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    deps.BackendImpl->SetResolveDisplayValue([](const std::string& text) { return text == "token" ? "@jo" : text; });
    CachedTicket fresh;
    fresh.id = "PROJ-51";
    std::size_t sent = 0;
    SUBCASE("only the form differs: the edit is sent") {
        fresh.fieldValues["description"] = "@jo";
        sent = 1;
    }
    SUBCASE("somebody changed it: a conflict") { fresh.fieldValues["description"] = "@jo, please"; }
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"description", "mine"}}.dump();
    REQUIRE(svc.QueueFieldEditOffline("PROJ-51", "description", payload, err, std::string(), "token", true) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == sent);
    const std::vector<PendingFieldEditRecord> left = svc.GetPendingFieldEdits();
    REQUIRE(left.size() == 1u - sent);
    if (!left.empty()) {
        // The base is recorded in the tracker's form: the panes compare it with "theirs", and a line that differs only
        // in its form would be marked as changed by somebody.
        const nlohmann::json ctx = nlohmann::json::parse(left.front().ConflictContextJson);
        CHECK(ctx["base"] == "@jo");
        CHECK(ctx["theirs"] == "@jo, please");
    }
}

// ---------------------------------------------------------------------------
// ADR-0016 decision (c) — permanent re-fetch failure with a base captured → kind:unverified
// suspend (never silent dead-letter, never silent overwrite).
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: permanent re-fetch failure with base → unverified suspend" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    // 404 is permanent — the fake's string setter keeps its historical InvalidRequest kind,
    // which IsRetryable() classifies non-retryable (N12 item 13).
    deps.BackendImpl->SetFetchIssuesForKeysResult(false, {}, "HTTP 404: not found");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "Done"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-52", "status", payload, err, std::string(), "In Progress", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    CHECK(row.ConflictContextJson.find("\"kind\":\"unverified\"") != std::string::npos);
    CHECK(svc.GetDeadPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: a board field the server read lacks is read again, then asks the user (#2935)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "o/r#7";
    fresh.fieldValues["summary"] = "seventh"; // the issue was read, its board was not
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh}, "");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"pv2.priority", "Low"}}.dump();
    REQUIRE(svc.QueueFieldEditOffline("o/r#7", "pv2.priority", payload, err, std::string(), "High", true) > 0);

    // The board may be back at the next try, so the edit waits first.
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK_FALSE(svc.GetPendingFieldEdits().front().HasMergeConflict);
    CHECK(svc.GetPendingFieldEdits().front().Attempts == 1);

    for (int tick = 1; tick < OfflineQueueReplayPolicy::kMaxReplayAttempts; ++tick) {
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        svc.TickOfflineFieldEdits();
    }
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    CHECK(row.ConflictContextJson.find("\"kind\":\"unverified\"") != std::string::npos);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);

    // Force Mine ends it: the edit goes out once, though the board still cannot be read.
    REQUIRE(svc.ResolveFieldEditConflict(row.Id, "Low", std::string(), "unverified"));
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(svc.GetPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: replay classifies by the structured kind, not the error text" *
          doctest::test_suite("[high-risk]")) {
    // N12 item 13 regression witness: a re-fetch failure whose TEXT looks like a timeout but
    // whose structured kind is InvalidRequest must take the PERMANENT branch (unverified
    // conflict immediately, no retry) — proving replay no longer sniffs the string.
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->SetFetchIssuesForKeysResult(false, {}, "Operation timed out after 30000 ms");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "Done"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-54", "status", payload, err, std::string(), "In Progress", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    CHECK(row.ConflictContextJson.find("\"kind\":\"unverified\"") != std::string::npos);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

// ---------------------------------------------------------------------------
// ADR-0016 decision (c) — transient re-fetch failure retries (bumps attempts), then routes to
// unverified at the attempt cap. Never silently dead-lettered.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: transient re-fetch failure retries then unverified at cap" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    // Timeout is transient — scripted with the structured Transport kind the real backends now
    // classify at their own error sites (N12 item 13; the text is no longer sniffed).
    SUBCASE("a timeout") {
        deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorTransport("Operation timed out after 30000 ms"));
    }
    SUBCASE("an answer that cannot be read, as a captive portal gives") {
        deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorParse("the answer is not JSON"));
    }
    SUBCASE("a redirect to a sign-in page") {
        deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorFromHttpStatus(302, "sign-in page"));
    }

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "Done"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-53", "status", payload, err, std::string(), "In Progress", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    // First tick: transient + below cap → retry (attempts bumped, no conflict yet).
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK_FALSE(svc.GetPendingFieldEdits().front().HasMergeConflict);
    CHECK(svc.GetPendingFieldEdits().front().Attempts == 1);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);

    // Walk attempts to one-below-cap; the next transient tick would tip it over → unverified.
    deps.CacheImpl->UpdatePendingFieldEdit(id, OfflineQueueReplayPolicy::kMaxReplayAttempts - 1, "transient");
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    CHECK(row.ConflictContextJson.find("\"kind\":\"unverified\"") != std::string::npos);
    CHECK(svc.GetDeadPendingFieldEdits().empty());
}

// ---------------------------------------------------------------------------
// ADR-0016 residue — a row with NO base captured (legacy) still replays (last-write-wins). The
// re-fetch is not even attempted (no base to compare against).
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: no-base row replays (documented last-write-wins residue)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    // Even if a fetch WOULD diverge, no base means we never look.
    deps.BackendImpl->SetFetchIssuesForKeysResult(false, {}, "HTTP 404: not found");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "Done"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-54", "status", payload, err, std::string(), std::string());
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->FetchIssuesForKeysCallCount() == 0u);
}

// ---------------------------------------------------------------------------
// ADR-0016 (#3 regression) — a CAPTURED-but-BLANK scalar base (originalValue=="" with
// hasOriginalValue=true) is still conflict-checked: when the server moved from blank to a value,
// the replay suspends (kind:scalar), NOT silently last-write-wins. Detection keys on the presence
// flag, not emptiness.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: blank-but-captured scalar base still conflict-checks" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    // Server now has a non-empty value; the captured base was blank → server moved.
    CachedTicket fresh;
    fresh.id = "PROJ-57";
    fresh.fieldValues["status"] = "Done"; // theirs (base was "")
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "In Review"}}.dump();
    // base="" but hasOriginalValue=true → presence, not emptiness, drives detection.
    const auto id = svc.QueueFieldEditOffline("PROJ-57", "status", payload, err, std::string(), std::string(), true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    // Without the presence flag this would have last-write-won (PUT issued, queue drained). With
    // it, the blank base is recognized and the conflict suspends.
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict);
    CHECK(row.ConflictContextJson.find("\"kind\":\"scalar\"") != std::string::npos);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

// ---------------------------------------------------------------------------
// ADR-0016 (#1 regression) — resolving a conflict for a NON-EXISTENT row must NOT fabricate a
// payload. The service logs-and-skips; no fabricated `__resolved__`-keyed row is created.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: resolve on missing row does not fabricate a payload") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;

    // No row with id 999999 exists. Resolve must be a no-op (log-and-skip), not a fabricated write.
    svc.ResolveFieldEditConflict(999999, "whatever", std::string(), "scalar");

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(svc.GetDeadPendingFieldEdits().empty());
}

// ---------------------------------------------------------------------------
// ADR-0016 — Discard resolution: hard-deletes the queue row AND emits an audit entry.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: discard hard-deletes row + emits audit entry") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "Done"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-55", "status", payload, err, std::string(), "In Progress", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);

    // The UI "Discard my edit" path routes through DeletePendingFieldEdits (ADR-0016).
    const auto summary = svc.DeletePendingFieldEdits({id});
    CHECK(summary.Deleted == 1);
    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(svc.GetDeadPendingFieldEdits().empty()); // dead-letter stays failures-only.

    // Audit entry for the discard (offline_queue_field_edit_delete) lands in the audit log.
    const std::size_t matches = WaitForAuditLines("offline_queue_field_edit_delete", 1u);
    CHECK(matches >= 1u);
}

// ---------------------------------------------------------------------------
// ADR-0016 — Resolve clears BOTH bases so the next replay performs the consented overwrite.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: resolve clears both rich + scalar bases") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"status", "Done"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-56", "status", payload, err, std::string(), "In Progress", true);
    REQUIRE(id > 0);
    REQUIRE(svc.GetPendingFieldEdits().front().OriginalValue == "In Progress");

    // Resolve a scalar conflict to "Done" — clears bases, rewrites payload value.
    svc.ResolveFieldEditConflict(id, "Done", std::string(), "scalar");

    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.OriginalValue.empty());     // scalar base nulled
    CHECK(row.OriginalRichValue.empty()); // rich base nulled
    CHECK_FALSE(row.HasMergeConflict);
}

// ---------------------------------------------------------------------------
// Case 12 — `OfflineQueueReplayPolicy::ShouldArchive` boundary coverage in isolation, both
// pre-attempt and post-failure shapes. Mirrors how the runtime invokes the policy.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: ShouldArchive boundary — pre-attempt + post-failure") {
    const int cap = OfflineQueueReplayPolicy::kMaxReplayAttempts;
    // Pre-attempt gate shape: a row with attempts == cap must archive without replay.
    CHECK_FALSE(OfflineQueueReplayPolicy::ShouldArchive(cap - 1));
    CHECK(OfflineQueueReplayPolicy::ShouldArchive(cap));
    CHECK(OfflineQueueReplayPolicy::ShouldArchive(cap + 1));
    // Post-failure gate shape: attempts = cap - 1, nextAttempts = cap → archive.
    const int nextAttempts = (cap - 1) + 1;
    CHECK(OfflineQueueReplayPolicy::ShouldArchive(nextAttempts));
    // Below cap → retry.
    CHECK_FALSE(OfflineQueueReplayPolicy::ShouldArchive(0));
    CHECK_FALSE(OfflineQueueReplayPolicy::ShouldArchive(1));
}

// ---------------------------------------------------------------------------
// #16 (build-quality-velocity-hardening) — the null-Mutations early-return inside
// TickOfflineFieldEdits must release the in-flight latch, exactly like the three sibling
// early-returns above it. Discriminating shape: tick once with Mutations()==null + a non-empty
// queue (the previously unguarded path), then restore Mutations() and tick again. WITH the fix
// the second tick replays + drains the row; WITHOUT it the latch is stuck true so the second
// tick short-circuits at the in-flight guard → UpdateIssueFields never runs, the edit is lost
// forever (the permanent wedge). [high-risk]
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: null Mutations early-return resets in-flight latch (#16)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    NullableMutationsDeps deps;
    deps.MutationsNull = true; // live mutations role transiently unavailable

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto id =
        svc.QueueFieldEditOffline("PROJ-16", "summary", nlohmann::json{{"summary", "v"}}.dump(), err, std::string());
    REQUIRE(err.empty());
    REQUIRE(id > 0);
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);

    // First tick hits the null-Mutations early-return: row untouched, backend never called.
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);

    // Mutations comes back online; a later tick MUST proceed (latch released by the fix).
    deps.MutationsNull = false;
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(svc.GetDeadPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
}

// ---------------------------------------------------------------------------
// #854 (DATA-LOSS) — resolving a SCALAR conflict on a STRUCTURED field (priority/status/
// select, whose queued payload is `{"priority":{"id":"3"}}`) must rebuild the payload via the
// PRODUCTION builder (`mutations->BuildFieldPayload`), NOT clobber it with a bare display
// string. The old code wrote `{"priority":"Low"}` verbatim → Jira HTTP 400 → retries →
// dead-letter → the user's resolved offline edit silently lost. Here the structured-shape
// backend returns `{ fieldId : { "id": value } }` (the JiraClient::BuildFieldPayload shape),
// so the resolved payload must keep that object shape, not the flattened label.
//
// "Save" of a typed value — adopt the chosen value: the rebuilt payload is `{"id":...}`.
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: #854 scalar resolve on structured field rebuilds object payload (theirs)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    StructuredFieldDeps deps;
    deps.Fields = {MakeField("priority", TrackerFieldFamily::SelectSingle)};

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    // Queued payload is already the structured object shape (live edit path output).
    const std::string payload = nlohmann::json{{"priority", {{"id", "3"}}}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-854", "priority", payload, err, std::string(), "Low", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    // Resolve to "High" (typed: the same label the server shows). The service feeds the
    // display label into the production builder, which yields `{"id":"High"}` — NOT a bare
    // string.
    svc.ResolveFieldEditConflict(id, "High", std::string(), "scalar");

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    const nlohmann::json resolved = nlohmann::json::parse(row.FieldsPayloadJson);
    REQUIRE(resolved.contains("priority"));
    // The whole bug: the value must stay an OBJECT, not be flattened to a display string.
    CHECK(resolved["priority"].is_object());
    CHECK(resolved["priority"].value("id", std::string()) == "High");
    CHECK_FALSE(resolved["priority"].is_string());
}

// ---------------------------------------------------------------------------
// #854 — a typed value that names the user's own option: rebuilding it through the production builder
// keeps the structured object shape, never a flattened label. (Use Mine does not come this way: it
// re-queues the stored payload as `scalar_mine`, #3291.)
// ---------------------------------------------------------------------------
TEST_CASE("OfflineQueueServiceRuntime: #854 scalar resolve on structured field keeps object payload (mine)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    StructuredFieldDeps deps;
    deps.Fields = {MakeField("priority", TrackerFieldFamily::SelectSingle)};

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"priority", {{"id", "3"}}}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-855", "priority", payload, err, std::string(), "Low", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    // "Save value" passes the typed display label ("Low").
    svc.ResolveFieldEditConflict(id, "Low", std::string(), "scalar");

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    const nlohmann::json resolved = nlohmann::json::parse(row.FieldsPayloadJson);
    REQUIRE(resolved.contains("priority"));
    CHECK(resolved["priority"].is_object()); // object shape preserved, NOT "Low"
    CHECK(resolved["priority"].value("id", std::string()) == "Low");
}

// ---------------------------------------------------------------------------
// #854 — no-regression guard: a genuinely STRING-valued field (summary / free text) still
// resolves to a BARE STRING. The production builder for a string field returns the bare string
// under the field key, so the rebuilt payload is `{"summary":"<value>"}` — matching the old
// behaviour for the only case the pre-#854 test covered. Uses the default FakeOfflineQueueDeps
// whose BuildFieldPayload returns `{"values":[...]}`; what matters is that resolve does NOT
// special-case string fields away from the builder seam. We assert the value is not an object.
// ---------------------------------------------------------------------------
// A value the field's builder rejects (e.g. an option the field does not have) is never written as a bare
// display string: for a structured field that shape would dead-letter on replay. The resolve reports
// failure and the queued payload is left as it was, so the edit stays suspended for another resolution.
TEST_CASE("OfflineQueueServiceRuntime: scalar resolve with a value the field rejects leaves the edit unchanged") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("priority", TrackerFieldFamily::SelectSingle)};
    deps.BackendImpl->SetBuildFieldPayloadResult(false, "No option named 'Urgentest'");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"priority", {{"id", "3"}}}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-857", "priority", payload, err, std::string(), "Low", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    CHECK_FALSE(svc.ResolveFieldEditConflict(id, "Urgentest", std::string(), "scalar"));

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(nlohmann::json::parse(svc.GetPendingFieldEdits().front().FieldsPayloadJson) ==
          nlohmann::json::parse(payload));
}

TEST_CASE("OfflineQueueServiceRuntime: #854 scalar resolve on string field stays a bare string (no regression)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    // No catalog field for "summary" → degraded fallback writes the verbatim string, which is
    // the correct shape for a genuinely string-valued field.
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"summary", "Old summary"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-856", "summary", payload, err, std::string(), "Old summary", true);
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.ResolveFieldEditConflict(id, "New summary", std::string(), "scalar");

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    const nlohmann::json resolved = nlohmann::json::parse(row.FieldsPayloadJson);
    REQUIRE(resolved.contains("summary"));
    CHECK(resolved["summary"].is_string());
    CHECK(resolved["summary"].get<std::string>() == "New summary");
}

// Quality Pillar 6 (offline-first S10): a sprint edit is queued as {"sprint_add": id} and replays
// through the agile API (AddIssueToSprint), exactly like the live edit — never as a `fields` update.
TEST_CASE("OfflineQueueServiceRuntime: a queued sprint_add replays through AddIssueToSprint" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"sprint_add", "42"}}.dump();
    const auto id = svc.QueueFieldEditOffline("PROJ-60", "customfield_sprint", payload, err, std::string());
    REQUIRE(err.empty());
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(svc.GetDeadPendingFieldEdits().empty());
    REQUIRE(deps.BackendImpl->AddIssueToSprintCallCount() == 1u);
    CHECK(deps.BackendImpl->AddIssueToSprintCalls().front().IssueKey == "PROJ-60");
    CHECK(deps.BackendImpl->AddIssueToSprintCalls().front().SprintId == "42");
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: a rejected sprint_add archives like any rejected edit") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->EnqueueAddIssueToSprintFailure("HTTP 400: sprint is closed");

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"sprint_add", "42"}}.dump();
    REQUIRE(svc.QueueFieldEditOffline("PROJ-61", "customfield_sprint", payload, err, std::string()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(svc.GetDeadPendingFieldEdits().size() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: a queued estimate replays its timetracking payload") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    // The re-fetch confirms the untouched Remaining Estimate (1d), so the payload goes out as queued.
    CachedTicket fresh;
    fresh.id = "PROJ-62";
    fresh.fieldValues["timeestimate"] = "1d";
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}};
    REQUIRE(svc.QueueFieldEditOffline("PROJ-62", "timeoriginalestimate", payload.dump(), err, std::string()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields == payload);
    CHECK(deps.BackendImpl->AddIssueToSprintCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: an estimate replay sends the tracker's current other estimate") {
    // Queued offline: Original Estimate 2h -> 3h, with Remaining Estimate 2h copied from the cached
    // ticket. A teammate's worklog has since moved Remaining Estimate to 1h on the tracker; the replay
    // must send that, not write the stale 2h back.
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "PROJ-64";
    fresh.fieldValues["timeoriginalestimate"] = "2h";
    fresh.fieldValues["timeestimate"] = "1h";
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3h"}, {"remainingEstimate", "2h"}}}};
    REQUIRE(svc.QueueFieldEditOffline("PROJ-64", "timeoriginalestimate", payload.dump(), err, std::string(), "2h",
                                      true) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    const nlohmann::json sent = deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields;
    CHECK(sent["timetracking"]["originalEstimate"] == "3h");
    CHECK(sent["timetracking"]["remainingEstimate"] == "1h");
}

// An estimate payload carries the untouched sibling estimate as queued. Without a re-fetch to refresh it,
// replaying could overwrite a newer server value, so an unverifiable estimate edit never replays blind.
TEST_CASE("OfflineQueueServiceRuntime: an estimate edit with an empty re-fetch retries instead of replaying") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess(); // the re-fetch returns no ticket (default)

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}};
    REQUIRE(svc.QueueFieldEditOffline("PROJ-65", "timeoriginalestimate", payload.dump(), err, std::string()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK_FALSE(svc.GetPendingFieldEdits().front().HasMergeConflict);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: an estimate edit whose re-fetch fails permanently asks instead") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorInvalidRequest("issue not visible", 400));
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}};
    REQUIRE(svc.QueueFieldEditOffline("PROJ-66", "timeoriginalestimate", payload.dump(), err, std::string()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    REQUIRE(row.HasMergeConflict);
    CHECK(nlohmann::json::parse(row.ConflictContextJson)["kind"] == "unverified");
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

// A suspended estimate edit keeps its queued sibling estimate in the stored row, which may be stale by the
// time the user resolves the conflict. "Use Mine" clears the captured base but not the estimate payload, so
// the replay after it re-fetches and sends the tracker's current sibling. "Force Mine" on this Original
// Estimate edit drops the sibling instead, so the replay sends the edited estimate alone, which Jira Cloud
// applies without touching the remaining estimate (#2332).
TEST_CASE("OfflineQueueServiceRuntime: a resolved estimate conflict never replays a stale other estimate") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "PROJ-67";
    fresh.fieldValues["timeoriginalestimate"] = "4h"; // moved from the captured base (2h): a conflict
    fresh.fieldValues["timeestimate"] = "1h";         // a teammate's worklog moved Remaining from 2h
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3h"}, {"remainingEstimate", "2h"}}}};
    const auto id =
        svc.QueueFieldEditOffline("PROJ-67", "timeoriginalestimate", payload.dump(), err, std::string(), "2h", true);
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    REQUIRE(svc.GetPendingFieldEdits().front().HasMergeConflict);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);

    nlohmann::json expectedSent;
    SUBCASE("Use Mine") {
        REQUIRE(svc.ResolveFieldEditConflict(id, "3h", std::string(), "scalar"));
        // The stored row still carries the stale 2h sibling; the replay re-fetches and refreshes it.
        REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
        CHECK(nlohmann::json::parse(
                  svc.GetPendingFieldEdits().front().FieldsPayloadJson)["timetracking"]["remainingEstimate"] == "2h");
        expectedSent = {{"timetracking", {{"originalEstimate", "3h"}, {"remainingEstimate", "1h"}}}};
    }
    SUBCASE("Force Mine") {
        REQUIRE(svc.ResolveFieldEditConflict(id, "3h", std::string(), "unverified"));
        REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
        CHECK(nlohmann::json::parse(svc.GetPendingFieldEdits().front().FieldsPayloadJson) ==
              nlohmann::json{{"timetracking", {{"originalEstimate", "3h"}}}});
        expectedSent = {{"timetracking", {{"originalEstimate", "3h"}}}};
    }

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields == expectedSent);
}

// #2332: Force Mine on an Original Estimate edit whose issue cannot be read sends that estimate without another
// re-fetch, instead of asking again after every resolution while the issue stays unreadable.
TEST_CASE("OfflineQueueServiceRuntime: Force Mine sends an unverifiable Original Estimate edit without a re-fetch" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorInvalidRequest("issue not visible", 403));
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}};
    // Queued with a captured base, as a live estimate edit records one (FieldEditPipelineService).
    const auto id =
        svc.QueueFieldEditOffline("PROJ-68", "timeoriginalestimate", payload.dump(), err, std::string(), "2d", true);
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    REQUIRE(svc.GetPendingFieldEdits().front().HasMergeConflict);
    const std::size_t fetchesBeforeResolve = deps.BackendImpl->FetchIssuesForKeysCallCount();
    CHECK(fetchesBeforeResolve >= 1u);

    REQUIRE(svc.ResolveFieldEditConflict(id, "3d", std::string(), "unverified"));
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK(deps.BackendImpl->FetchIssuesForKeysCallCount() == fetchesBeforeResolve);
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields ==
          nlohmann::json{{"timetracking", {{"originalEstimate", "3d"}}}});
}

// A remaining-only update can also overwrite the original estimate on some Jira Cloud sites (JRACLOUD-94324),
// so Force Mine on an unverifiable Remaining Estimate edit keeps the copy of the original: the replay still
// re-reads it first, and the edit waits for the issue to be readable rather than being sent alone.
TEST_CASE("OfflineQueueServiceRuntime: Force Mine never sends a Remaining Estimate edit alone" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorInvalidRequest("issue not visible", 403));
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}};
    const auto id =
        svc.QueueFieldEditOffline("PROJ-70", "timeestimate", payload.dump(), err, std::string(), "2d", true);
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().front().HasMergeConflict);
    const std::size_t fetchesBeforeResolve = deps.BackendImpl->FetchIssuesForKeysCallCount();

    REQUIRE(svc.ResolveFieldEditConflict(id, "1d", std::string(), "unverified"));
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(nlohmann::json::parse(svc.GetPendingFieldEdits().front().FieldsPayloadJson) == payload);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(deps.BackendImpl->FetchIssuesForKeysCallCount() > fetchesBeforeResolve);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(svc.GetPendingFieldEdits().front().HasMergeConflict);
}

// A queued Remaining Estimate payload without the original (none was set when it was queued) still re-reads it:
// if the original was set meanwhile, the replay sends it along rather than risking JRACLOUD-94324. When the issue
// still has no original there is none to overwrite, and the edit goes out alone, as a live edit does.
TEST_CASE("OfflineQueueServiceRuntime: a Remaining Estimate edit queued alone re-reads the original") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "PROJ-71";
    nlohmann::json expectedSent;
    SUBCASE("an original set meanwhile is sent along") {
        fresh.fieldValues["timeoriginalestimate"] = "5h"; // set by a teammate after the edit was queued
        expectedSent = {{"timetracking", {{"originalEstimate", "5h"}, {"remainingEstimate", "2h"}}}};
    }
    SUBCASE("no original: nothing to overwrite") { expectedSent = {{"timetracking", {{"remainingEstimate", "2h"}}}}; }
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const nlohmann::json payload = {{"timetracking", {{"remainingEstimate", "2h"}}}};
    REQUIRE(svc.QueueFieldEditOffline("PROJ-71", "timeestimate", payload.dump(), err, std::string()) > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields == expectedSent);
}

// A queued Original Estimate payload without a usable edited estimate cannot be forced: it would send nothing of
// the user's (only a stale copy, or an empty update). The resolution is refused, so the edit stays suspended for
// the user to discard.
TEST_CASE("OfflineQueueServiceRuntime: Force Mine refuses an estimate payload without the edited estimate") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.BackendImpl->SetFetchIssuesForKeysError(TrackerErrorInvalidRequest("issue not visible", 404));

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    nlohmann::json payload;
    SUBCASE("only the copy of the other estimate") { payload = {{"timetracking", {{"remainingEstimate", "1d"}}}}; }
    SUBCASE("a blank edited estimate, no copy") { payload = {{"timetracking", {{"originalEstimate", " "}}}}; }
    // Queued with a captured base, so a payload without the copy still re-fetches and reaches the dialog.
    const auto id =
        svc.QueueFieldEditOffline("PROJ-69", "timeoriginalestimate", payload.dump(), err, std::string(), "1d", true);
    REQUIRE(id > 0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    REQUIRE(svc.GetPendingFieldEdits().front().HasMergeConflict);

    CHECK_FALSE(svc.ResolveFieldEditConflict(id, std::string(), std::string(), "unverified"));
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(svc.GetPendingFieldEdits().front().HasMergeConflict);
    CHECK(nlohmann::json::parse(svc.GetPendingFieldEdits().front().FieldsPayloadJson) == payload);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
}

// The conflict dialog shows the user's queued value for a sprint / estimate edit, not the base.
TEST_CASE("OfflineQueueServiceRuntime: a sprint conflict shows the queued sprint as mine") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "PROJ-63";
    fresh.fieldValues["customfield_sprint"] = "Sprint 43"; // theirs moved from the captured base
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = nlohmann::json{{"sprint_add", "42"}}.dump();
    REQUIRE(svc.QueueFieldEditOffline("PROJ-63", "customfield_sprint", payload, err, std::string(), "Sprint 41", true) >
            0);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    REQUIRE(row.HasMergeConflict);
    const nlohmann::json ctx = nlohmann::json::parse(row.ConflictContextJson);
    CHECK(ctx["kind"] == "scalar");
    CHECK(ctx["mine"] == "42");
    CHECK(ctx["theirs"] == "Sprint 43");
    CHECK(deps.BackendImpl->AddIssueToSprintCallCount() == 0u);
}

// A Jira sprint is a custom field whose id does not say "sprint", so the conflict context names the kind the
// resolver needs for its hint and rejection text (#2513).
TEST_CASE("OfflineQueueServiceRuntime: a sprint conflict on a custom field id records fieldKind sprint") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    CachedTicket fresh;
    fresh.id = "PROJ-66";
    fresh.fieldValues["customfield_10020"] = "Sprint 43"; // theirs moved from the captured base
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});

    nlohmann::json payload = {{"sprint_add", "42"}};
    SUBCASE("a queued sprint payload, catalog not loaded") {}
    SUBCASE("the catalog field's family") {
        deps.Fields = {MakeField("customfield_10020", TrackerFieldFamily::Sprint)};
        payload = {{"customfield_10020", "Sprint 42"}};
    }
    SUBCASE("the catalog field's gh-sprint schema") {
        TrackerField f = MakeField("customfield_10020");
        f.SchemaCustom = "com.pyxis.greenhopper.jira:gh-sprint";
        deps.Fields = {f};
        payload = {{"customfield_10020", "Sprint 42"}};
    }

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("PROJ-66", "customfield_10020", payload.dump(), err, std::string(), "Sprint 41",
                                      true) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    REQUIRE(row.HasMergeConflict);
    const nlohmann::json ctx = nlohmann::json::parse(row.ConflictContextJson);
    CHECK(ctx["kind"] == "scalar");
    CHECK(ctx["fieldId"] == "customfield_10020");
    CHECK(ctx.value("fieldKind", std::string()) == "sprint");
}

// Queues one edit whose captured base is `base`, makes the server's value `theirs`, and replays: the conflict
// context recorded for it. The edit stays suspended, with its payload as it was queued.
static nlohmann::json RecordScalarConflict(FakeOfflineQueueDeps& deps, OfflineQueueService& svc,
                                           const std::string& fieldId, const nlohmann::json& payload,
                                           const std::string& base, const std::string& theirs) {
    CachedTicket fresh;
    fresh.id = "PROJ-70";
    fresh.fieldValues[fieldId] = theirs;
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("PROJ-70", fieldId, payload.dump(), err, std::string(), base, true) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    REQUIRE(row.HasMergeConflict);
    CHECK(nlohmann::json::parse(row.FieldsPayloadJson) == payload);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    return nlohmann::json::parse(row.ConflictContextJson);
}

// Someone else has already set the field to the value queued offline (#3363). `field` is the only catalog entry, `base`
// the value from before the edit, and `theirs` what the tracker shows now (null: the re-read has no such field).
struct SameValueCase {
    TrackerField Field;
    nlohmann::json Payload;
    std::string Base;
    const char* Theirs = nullptr;
    std::string TheirsRich = std::string(); // the formatted document behind `Theirs`, when there is one
};

// Replays that edit. True when it stopped with a conflict, false when it was sent as queued.
static bool ReplayAsksAboutConflict(const SameValueCase& c, bool catalogLoaded = true) {
    FakeOfflineQueueDeps deps;
    if (catalogLoaded) {
        deps.Fields = {c.Field};
    }
    CachedTicket fresh;
    fresh.id = "PROJ-80";
    if (c.Theirs != nullptr) {
        fresh.fieldValues[c.Field.Id] = c.Theirs;
    }
    if (!c.TheirsRich.empty()) {
        fresh.fieldRichValues[c.Field.Id] = c.TheirsRich;
    }
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("PROJ-80", c.Field.Id, c.Payload.dump(), err, std::string(), c.Base, true) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    CHECK(svc.GetDeadPendingFieldEdits().empty());
    const auto rows = svc.GetPendingFieldEdits();
    if (!rows.empty()) {
        REQUIRE(rows.front().HasMergeConflict);
        const nlohmann::json context = nlohmann::json::parse(rows.front().ConflictContextJson);
        CHECK(context.value("kind", "") == (c.Field.Id == "description" ? "text" : "scalar"));
        CHECK(context.value("theirs", "?") == (c.Theirs != nullptr ? c.Theirs : ""));
        CHECK(nlohmann::json::parse(rows.front().FieldsPayloadJson) == c.Payload);
        CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
        CHECK(deps.BackendImpl->AddIssueToSprintCallCount() == 0u);
        return true;
    }
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields == c.Payload);
    return false;
}

static TrackerField MakeTypedField(const std::string& id, TrackerFieldFamily family, const std::string& type) {
    TrackerField f = MakeField(id, family);
    f.Type = type;
    return f;
}

TEST_CASE("OfflineQueueServiceRuntime: a plain value the tracker already holds is no conflict" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    SameValueCase c;
    SUBCASE("a title") { c = {MakeField("summary"), {{"summary", "New title"}}, "Old title", "New title"}; }
    SUBCASE("a title as Plane names it") {
        c = {MakeField("summary"), {{"name", "New title"}}, "Old title", "New title"};
    }
    SUBCASE("a title an older version queued under Linear's name") {
        c = {MakeField("summary"), {{"title", "New title"}}, "Old title", "New title"};
    }
    SUBCASE("a number") {
        c = {MakeTypedField("customfield_10016", TrackerFieldFamily::Number, "number"),
             {{"customfield_10016", 5.0}},
             "3",
             "5"};
    }
    SUBCASE("a date") {
        c = {MakeTypedField("duedate", TrackerFieldFamily::Date, "date"),
             {{"duedate", "2026-12-20"}},
             "2026-12-01",
             "2026-12-20"};
    }
    SUBCASE("one instant in two time zones") {
        c = {MakeTypedField("customfield_10050", TrackerFieldFamily::DateTime, "datetime"),
             {{"customfield_10050", "2026-01-05T10:00:00.000+0100"}},
             "2026-01-01T08:00:00.000+0000",
             "2026-01-05T09:00:00.000+0000"};
    }
    SUBCASE("a GitHub project number") {
        c = {MakeTypedField("pv2.42", TrackerFieldFamily::Number, "number"),
             {{"pv2.42", {{"fieldId", "PVTF_1"}, {"value", {{"number", 8.0}}}}}},
             "3",
             "8"};
        c.Field.SchemaCustom = "PVTF_1";
    }
    SUBCASE("a cleared date") {
        c = {MakeTypedField("duedate", TrackerFieldFamily::Date, "date"), {{"duedate", nullptr}}, "2026-12-01", ""};
    }
    CHECK_FALSE(ReplayAsksAboutConflict(c));
}

// The shown text does not prove that these are the same value, so the user decides.
TEST_CASE("OfflineQueueServiceRuntime: an equal text asks when it does not identify the value" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    SameValueCase c;
    bool catalogLoaded = true;
    SUBCASE("two options share the name") {
        c = {MakeTypedField("customfield_10100", TrackerFieldFamily::SelectSingle, "option"),
             {{"customfield_10100", {{"id", "1"}}}},
             "Blue",
             "Red"};
        c.Field.AllowedValueOptions = {MakeOption("1", "Red"), MakeOption("2", "Red"), MakeOption("3", "Blue")};
    }
    SUBCASE("an option whose name is unique in a list that may be old") {
        c = {MakeField("status", TrackerFieldFamily::Status), {{"state", kStateDone}}, "Todo", "Done"};
        c.Field.AllowedValueOptions = {MakeOption(kStateTodo, "Todo"), MakeOption(kStateDone, "Done")};
    }
    SUBCASE("a person") {
        c = {MakeTypedField("assignee", TrackerFieldFamily::UserSingle, "user"),
             {{"assignee", {{"accountId", "acc-1"}}}},
             "Bo Ito",
             "Ann Lee"};
        c.Field.IsUserType = true;
        c.Field.AllowedValueOptions = {MakeOption("acc-1", "Ann Lee"), MakeOption("acc-2", "Ann Lee")};
    }
    SUBCASE("a sprint") {
        c = {MakeField("customfield_10020", TrackerFieldFamily::Sprint),
             {{"sprint_add", "42"}},
             "Sprint 41",
             "Sprint 42"};
        c.Field.AllowedValueOptions = {MakeOption("42", "Sprint 42"), MakeOption("43", "Sprint 42")};
    }
    SUBCASE("labels") { c = {MakeField("labels", TrackerFieldFamily::Labels), {{"labels", {"a", "b"}}}, "a", "a, b"}; }
    SUBCASE("GitHub people, whose field is a text one without its people list") {
        c = {MakeField("assignee"), {{"assignee", "octocat"}}, "", "octocat"};
    }
    SUBCASE("a GitHub milestone, whose field is a text one") {
        c = {MakeField("milestone"), {{"milestone", "v2"}}, "v1", "v2"};
    }
    SUBCASE("a choice whose options are not in the catalog") {
        c = {MakeTypedField("customfield_10101", TrackerFieldFamily::Text, "option"),
             {{"customfield_10101", {{"id", "Red"}}}},
             "Blue",
             "Red"};
    }
    SUBCASE("a long text, which the tracker may show shortened") {
        c = {MakeField("description"), {{"description", "new text"}}, "old text", "new text"};
    }
    SUBCASE("a text the tracker holds formatted") {
        c = {MakeField("customfield_10102"), {{"customfield_10102", "bold"}}, "old", "bold"};
        c.TheirsRich = MarkdownConvert::MarkdownToAdf("**bold**").dump();
    }
    SUBCASE("a GitHub project number, whose name another field has now") {
        c = {MakeTypedField("pv2.42", TrackerFieldFamily::Number, "number"),
             {{"pv2.42", {{"fieldId", "PVTF_1"}, {"value", {{"number", 8.0}}}}}},
             "3",
             "8"};
        c.Field.SchemaCustom = "PVTF_2";
    }
    SUBCASE("an estimate, whose shown text depends on the working day") {
        c = {MakeTypedField("timeoriginalestimate", TrackerFieldFamily::Number, "number"),
             {{"timetracking", {{"originalEstimate", "1d"}}}},
             "2d",
             "1d"};
    }
    SUBCASE("a cleared value the re-read does not name") {
        c = {
            MakeTypedField("duedate", TrackerFieldFamily::Date, "date"), {{"duedate", nullptr}}, "2026-12-01", nullptr};
    }
    SUBCASE("a title, but the field list is not loaded") {
        c = {MakeField("summary"), {{"summary", "New title"}}, "Old title", "New title"};
        catalogLoaded = false;
    }
    SUBCASE("another title") { c = {MakeField("summary"), {{"summary", "New title"}}, "Old title", "Their title"}; }
    CHECK(ReplayAsksAboutConflict(c, catalogLoaded));
}

// Equal text proves nothing without the field from the edit's own site: elsewhere the same id can be another field.
TEST_CASE("OfflineQueueServiceRuntime: an equal title asks when no open pane shows the edit's site any more") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("summary")};
    deps.OnBackendKeyRead = [&deps] { ++deps.BackendGenerationImpl; };
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    RecordScalarConflict(deps, svc, "summary", nlohmann::json{{"summary", "New title"}}, "Old title", "New title");
}

// The user focuses a pane of another site while the issue is read again. The edit's own site is still open in its pane.
TEST_CASE("OfflineQueueServiceRuntime: a replay reads the field of the edit's own site, focused or not" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    TrackerField own;
    TrackerField focused;
    const auto focusOtherSiteDuringReread = [&deps, &own, &focused] {
        deps.Fields = {own};
        deps.BackendImpl->OnRereadBySync = [&deps, &own, &focused] {
            QueuedRowTracker unfocused;
            unfocused.Fields = std::make_shared<std::vector<TrackerField>>(1u, own);
            unfocused.Mutations = deps.BackendImpl;
            deps.OtherOpenTrackers["Jira"] = unfocused;
            deps.CacheBackendKeyImpl = "Jira@other";
            deps.Fields = {focused};
            ++deps.BackendGenerationImpl;
        };
    };
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;

    SUBCASE("a title the tracker already holds is sent, not asked about") {
        own = MakeField("summary");
        focused = MakeTypedField("summary", TrackerFieldFamily::SelectSingle, "option");
        focusOtherSiteDuringReread();
        CachedTicket fresh;
        fresh.id = "PROJ-70";
        fresh.fieldValues["summary"] = "New title";
        deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
        deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
        const nlohmann::json payload = {{"summary", "New title"}};
        std::string err;
        REQUIRE(svc.QueueFieldEditOffline("PROJ-70", "summary", payload.dump(), err, std::string(), "Old title", true) >
                0);
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        svc.TickOfflineFieldEdits();
        CHECK(svc.GetPendingFieldEdits().empty());
        CHECK(svc.GetDeadPendingFieldEdits().empty());
        REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
        CHECK(deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields == payload);
    }
    SUBCASE("a conflict shows the option's name on that site") {
        own = MakeTypedField("priority", TrackerFieldFamily::SelectSingle, "option");
        own.AllowedValueOptions = {MakeOption("3", "Low")};
        focused = own;
        focused.AllowedValueOptions = {MakeOption("3", "Urgent")};
        focusOtherSiteDuringReread();
        const nlohmann::json context =
            RecordScalarConflict(deps, svc, "priority", nlohmann::json{{"priority", {{"id", "3"}}}}, "Medium", "High");
        CHECK(context["mineKnown"] == true);
        CHECK(context["mine"] == "Low");
    }
    CHECK(deps.CacheBackendKeyImpl == "Jira@other"); // the switch did happen during the replay
}

// Use Mine on that conflict, then the next replay: what the tracker is sent.
static nlohmann::json SentAfterUseMine(FakeOfflineQueueDeps& deps, OfflineQueueService& svc) {
    REQUIRE(svc.ResolveFieldEditConflict(svc.GetPendingFieldEdits().front().Id, std::string(), std::string(),
                                         "scalar_mine"));
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK_FALSE(row.HasMergeConflict);
    CHECK_FALSE(row.HasOriginalValue); // the base is cleared, so the replay does not ask again
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    CHECK(svc.GetPendingFieldEdits().empty());
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    return deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields;
}

// #3291: the dialog offered the value from before the edit as the user's own, and Use Mine sent it.
TEST_CASE("OfflineQueueServiceRuntime: a labels conflict offers the queued labels as mine, and Use Mine sends them" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("labels", TrackerFieldFamily::Labels)};
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const nlohmann::json payload = {{"labels", {"a", "b"}}};
    const nlohmann::json ctx = RecordScalarConflict(deps, svc, "labels", payload, "a", "a, c");
    CHECK(ctx["base"] == "a");
    CHECK(ctx["mineKnown"] == true);
    CHECK(ctx["mine"] == "a, b");
    CHECK(ctx["theirs"] == "a, c");
    CHECK(SentAfterUseMine(deps, svc) == payload);
}

TEST_CASE("OfflineQueueServiceRuntime: a queued value with no readable form is never replaced by the pre-edit one" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    std::string fieldId;
    nlohmann::json payload;
    SUBCASE("an option id, catalog not loaded") {
        fieldId = "priority";
        payload = {{"priority", {{"id", "3"}}}};
    }
    SUBCASE("a record id under the tracker's own field name") {
        fieldId = "status";
        payload = {{"state", "3f2504e0-4f89-41d3-9a0c-0305e82c3301"}};
    }
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const nlohmann::json ctx = RecordScalarConflict(deps, svc, fieldId, payload, "Low", "High");
    CHECK(ctx["mineKnown"] == false);
    CHECK_FALSE(ctx.contains("mine"));
    CHECK(SentAfterUseMine(deps, svc) == payload);
}

TEST_CASE("OfflineQueueServiceRuntime: Use Mine keeps an edit suspended when its payload holds nothing to send") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string stored;
    std::string fieldId = "labels";
    SUBCASE("not JSON") { stored = "{broken"; }
    SUBCASE("no field") { stored = "{}"; }
    SUBCASE("an estimate payload without the edited estimate") {
        fieldId = "timeoriginalestimate";
        stored = nlohmann::json{{"timetracking", {{"remainingEstimate", "1d"}}}}.dump();
    }
    std::string err;
    const auto id = svc.QueueFieldEditOffline("PROJ-71", fieldId, stored, err, std::string(), "a", true);
    REQUIRE(id > 0);
    CHECK_FALSE(svc.ResolveFieldEditConflict(id, std::string(), std::string(), "scalar_mine"));
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK(svc.GetPendingFieldEdits().front().FieldsPayloadJson == stored);
    CHECK(svc.GetPendingFieldEdits().front().HasOriginalValue);
}

// The estimate the user did not edit is still re-read before the kept payload is sent.
TEST_CASE("OfflineQueueServiceRuntime: Use Mine on an estimate sends the tracker's current other estimate") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}};
    const nlohmann::json ctx = RecordScalarConflict(deps, svc, "timeoriginalestimate", payload, "2d", "5d");
    CHECK(ctx["mine"] == "3d");
    CachedTicket fresh;
    fresh.id = "PROJ-70";
    fresh.fieldValues["timeoriginalestimate"] = "5d";
    fresh.fieldValues["timeestimate"] = "4h";
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    CHECK(SentAfterUseMine(deps, svc) ==
          nlohmann::json{{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "4h"}}}});
}

// Resolving a sprint / estimate conflict rebuilds the payload in its own shape; a value that names no
// sprint leaves the edit suspended (and says so) instead of queueing a payload the tracker rejects.
TEST_CASE("OfflineQueueServiceRuntime: resolving a sprint or estimate conflict keeps its payload shape" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    StructuredFieldDeps deps;
    TrackerField sprint = MakeField("customfield_sprint", TrackerFieldFamily::Sprint);
    TrackerFieldOption s42;
    s42.Id = "42";
    s42.Value = "Sprint 42";
    TrackerFieldOption s43;
    s43.Id = "43";
    s43.Value = "Sprint 43";
    sprint.AllowedValueOptions = {s42, s43};
    deps.Fields = {sprint};

    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto sprintId =
        svc.QueueFieldEditOffline("PROJ-64", "customfield_sprint", nlohmann::json{{"sprint_add", "42"}}.dump(), err,
                                  std::string(), "Sprint 41", true);
    const nlohmann::json estimate = {{"timetracking", {{"originalEstimate", "3d"}, {"remainingEstimate", "1d"}}}};
    const auto estimateId =
        svc.QueueFieldEditOffline("PROJ-65", "timeoriginalestimate", estimate.dump(), err, std::string(), "2d", true);
    REQUIRE(sprintId > 0);
    REQUIRE(estimateId > 0);

    const auto payloadOf = [&svc](std::int64_t id) {
        for (const PendingFieldEditRecord& row : svc.GetPendingFieldEdits()) {
            if (row.Id == id) {
                return nlohmann::json::parse(row.FieldsPayloadJson);
            }
        }
        return nlohmann::json();
    };

    CHECK(svc.ResolveFieldEditConflict(sprintId, "Sprint 43", std::string(), "scalar")); // the server's value, typed
    CHECK(payloadOf(sprintId) == nlohmann::json{{"sprint_add", "43"}});

    CHECK_FALSE(svc.ResolveFieldEditConflict(sprintId, "Sprint 99", std::string(), "scalar"));
    CHECK(payloadOf(sprintId) == nlohmann::json{{"sprint_add", "43"}}); // unchanged: still waiting for the user

    CHECK(svc.ResolveFieldEditConflict(estimateId, " 5d ", std::string(), "scalar"));
    CHECK(payloadOf(estimateId) ==
          nlohmann::json{{"timetracking", {{"originalEstimate", "5d"}, {"remainingEstimate", "1d"}}}});

    CHECK_FALSE(svc.ResolveFieldEditConflict(estimateId, "", std::string(), "scalar")); // clearing is unsupported
    CHECK_FALSE(svc.ResolveFieldEditConflict(999999, "x", std::string(), "scalar"));    // no such row
}

// Resolves the one suspended edit to `text` (typed, possibly equal to the server's value) and returns the payload the
// row then holds. `accepted` says whether the resolution was taken; a refused one leaves the row suspended.
static nlohmann::json PayloadAfterResolve(OfflineQueueService& svc, const std::string& text, bool accepted) {
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const std::int64_t id = svc.GetPendingFieldEdits().front().Id;
    CHECK(svc.ResolveFieldEditConflict(id, text, std::string(), "scalar") == accepted);
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    const auto row = svc.GetPendingFieldEdits().front();
    CHECK(row.HasMergeConflict == !accepted);
    CHECK(row.HasOriginalValue == !accepted);
    return nlohmann::json::parse(row.FieldsPayloadJson);
}

TEST_CASE("OfflineQueueServiceRuntime: a multi-value scalar resolution sends one item per value" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    RealShapeDeps deps("Jira");
    TrackerField colours = MakeField("customfield_10100", TrackerFieldFamily::SelectMulti);
    colours.Type = "array";
    colours.ItemsType = "option";
    colours.IsArray = true;
    colours.AllowedValueOptions = {MakeOption("1", "Red"), MakeOption("2", "Blue"), MakeOption("3", "Green")};
    deps.Fields = {colours};
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const nlohmann::json queued = {{"customfield_10100", {{{"id", "3"}}}}};
    const nlohmann::json ctx = RecordScalarConflict(deps, svc, "customfield_10100", queued, "Red", "Red, Blue");

    SUBCASE("a typed value equal to the server's") {
        CHECK(PayloadAfterResolve(svc, ctx["theirs"].get<std::string>(), true) ==
              nlohmann::json{{"customfield_10100", {{{"id", "1"}}, {{"id", "2"}}}}});
    }
    SUBCASE("a typed value that is not an option") { CHECK(PayloadAfterResolve(svc, "Red, Purple", false) == queued); }
}

TEST_CASE("OfflineQueueServiceRuntime: a Plane status label resolves to its state id" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    RealShapeDeps deps("Plane@plane.example.com/acme");
    TrackerField status = MakeField("status", TrackerFieldFamily::Status);
    status.AllowedValueOptions = {MakeOption(kStateTodo, "Todo"), MakeOption(kStateDone, "Done"),
                                  MakeOption(kStateReview, "In Review")};
    deps.Fields = {status};
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const nlohmann::json queued = {{"state", kStateDone}};
    RecordScalarConflict(deps, svc, "status", queued, "Todo", "In Review");

    SUBCASE("a label") {
        CHECK(PayloadAfterResolve(svc, "In Review", true) == nlohmann::json{{"state", kStateReview}});
    }
    SUBCASE("a label no state has") { CHECK(PayloadAfterResolve(svc, "Reviewed", false) == queued); }
    SUBCASE("the states are not loaded") {
        deps.Fields.front().AllowedValueOptions.clear();
        CHECK(PayloadAfterResolve(svc, "In Review", false) == queued);
    }
    SUBCASE("no catalog at all") {
        deps.Fields.clear();
        CHECK(PayloadAfterResolve(svc, "In Review", false) == queued);
    }
}

// The catalog and the builder come from an open view of the row's own site. An option of another site must not reach
// the row (#2979).
TEST_CASE("OfflineQueueServiceRuntime: a resolution never takes an id from another site" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    SUBCASE("a status") {
        RealShapeDeps deps("Plane@plane.example.com/acme");
        TrackerField status = MakeField("status", TrackerFieldFamily::Status);
        status.AllowedValueOptions = {MakeOption(kStateTodo, "Todo"), MakeOption(kStateReview, "In Review")};
        deps.Fields = {status};
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        const nlohmann::json queued = {{"state", kStateDone}};
        RecordScalarConflict(deps, svc, "status", queued, "Todo", "In Review");

        deps.CacheBackendKeyImpl = "Plane@plane.example.com/other";
        CHECK(PayloadAfterResolve(svc, "In Review", false) == queued);
        deps.CacheBackendKeyImpl = "Plane@plane.example.com/acme"; // back on the edit's own site
        CHECK(PayloadAfterResolve(svc, "In Review", true) == nlohmann::json{{"state", kStateReview}});
    }
    SUBCASE("a date, and a switch between the two reads") {
        RealShapeDeps deps("Jira@a.example.com");
        TrackerField due = MakeField("duedate", TrackerFieldFamily::Date);
        due.Type = "date";
        deps.Fields = {due};
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        const nlohmann::json queued = {{"duedate", "2026-12-20"}};
        RecordScalarConflict(deps, svc, "duedate", queued, "2026-12-01", "2026-12-25");

        deps.CacheBackendKeyImpl = "Jira@b.example.com";
        CHECK(PayloadAfterResolve(svc, "next friday", false) == queued);
        CHECK(PayloadAfterResolve(svc, "", false) == queued);
        CHECK(PayloadAfterResolve(svc, "2026-12-25", false) == queued);
        deps.CacheBackendKeyImpl = "Jira@a.example.com";
        deps.OnBackendKeyRead = [&deps] { ++deps.BackendGenerationImpl; };
        CHECK(PayloadAfterResolve(svc, "2026-12-25", false) == queued);
        deps.OnBackendKeyRead = nullptr;
        deps.Fields.clear(); // the edit's own site, but no catalog to check the date against
        CHECK(PayloadAfterResolve(svc, "next friday", false) == queued);
        deps.Fields = {due};
        CHECK(PayloadAfterResolve(svc, "2026-12-25", true) == nlohmann::json{{"duedate", "2026-12-25"}});
    }
    SUBCASE("a sprint") {
        StructuredFieldDeps deps;
        TrackerField sprint = MakeField("customfield_sprint", TrackerFieldFamily::Sprint);
        sprint.AllowedValueOptions = {MakeOption("43", "Sprint 43")};
        deps.Fields = {sprint};
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        std::string err;
        const nlohmann::json queued = {{"sprint_add", "42"}};
        const auto id = svc.QueueFieldEditOffline("PROJ-66", "customfield_sprint", queued.dump(), err, std::string(),
                                                  "Sprint 41", true);
        REQUIRE(id > 0);
        deps.CacheBackendKeyImpl = "Jira@other.example.com";
        CHECK_FALSE(svc.ResolveFieldEditConflict(id, "Sprint 43", std::string(), "scalar"));
        CHECK_FALSE(svc.ResolveFieldEditConflict(id, "7", std::string(), "scalar")); // may be a sprint's name there
        REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
        CHECK(nlohmann::json::parse(svc.GetPendingFieldEdits().front().FieldsPayloadJson) == queued);
    }
    SUBCASE("an estimate needs nothing from the site") {
        StructuredFieldDeps deps;
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        std::string err;
        const nlohmann::json queued = {{"timetracking", {{"originalEstimate", "1d"}}}};
        const auto id =
            svc.QueueFieldEditOffline("PROJ-67", "timeoriginalestimate", queued.dump(), err, std::string(), "2d", true);
        REQUIRE(id > 0);
        deps.CacheBackendKeyImpl = "Jira@other.example.com";
        CHECK(svc.ResolveFieldEditConflict(id, "3d", std::string(), "scalar"));
        REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
        CHECK(nlohmann::json::parse(svc.GetPendingFieldEdits().front().FieldsPayloadJson) ==
              nlohmann::json{{"timetracking", {{"originalEstimate", "3d"}}}});
    }
}

TEST_CASE("OfflineQueueServiceRuntime: a Plane assignee conflict shows and takes every person") {
    OfflineQueueTestEnvGuard guard;
    RealShapeDeps deps("Plane@plane.example.com/acme");
    TrackerField assignee = MakeField("assignee", TrackerFieldFamily::UserMulti);
    assignee.IsUserType = true;
    assignee.AllowedValueOptions = {MakeOption(kStateTodo, "Ann Lee"), MakeOption(kStateReview, "Bo Ito")};
    deps.Fields = {assignee};
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const std::string both = std::string(kStateTodo) + ", " + kStateReview;
    SUBCASE("both people taken from the tracker") {
        RecordScalarConflict(deps, svc, "assignee", nlohmann::json{{"assignee", kStateTodo}}, "", "Ann Lee, Bo Ito");
        CHECK(PayloadAfterResolve(svc, "Ann Lee, Bo Ito", true) == nlohmann::json{{"assignee", both}});
    }
    SUBCASE("an edit of a row read by 0.7.0, which kept the first assignee only, is asked about (#3608)") {
        RecordScalarConflict(deps, svc, "assignee", nlohmann::json{{"assignee", kStateReview}}, "Ann Lee",
                             "Ann Lee, Bo Ito");
    }
    SUBCASE("a cleared field taken from the tracker") {
        RecordScalarConflict(deps, svc, "assignee", nlohmann::json{{"assignee", both}}, "Ann Lee", "");
        const nlohmann::json ctx = nlohmann::json::parse(svc.GetPendingFieldEdits().front().ConflictContextJson);
        CHECK(ctx.value("mine", std::string()) == "Ann Lee, Bo Ito");
        CHECK(PayloadAfterResolve(svc, "", true) == nlohmann::json{{"assignee", ""}});
    }
}

TEST_CASE("OfflineQueueServiceRuntime: a create the tracker provably did not apply stays queued") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    TrackerError error = TrackerErrorTransport("Connection refused");
    SUBCASE("never sent (connect failure)") { error.RequestNotSent = true; }
    SUBCASE("refused unprocessed (429)") { error = TrackerErrorRateLimited("HTTP 429: slow down"); }
    deps.BackendImpl->EnqueueCreateIssueFailure(error);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    REQUIRE(svc.GetPendingCreateCount() == 1u);
    CHECK(svc.GetPendingCreates().front().Attempts == 1);
    CHECK(svc.GetDeadPendingCreateCount() == 0u);
}

// --- Why an enqueue is refused: each CacheEnqueueBlock names its own reason on every durable enqueue path -----------

TEST_CASE("a create and a field edit refused by an enqueue block say why, and write nothing") {
    using smatchet::persistence::CacheEnqueueBlock;
    struct Case {
        CacheEnqueueBlock Block;
        const char* Expect;
    };
    const Case cases[] = {{CacheEnqueueBlock::Opening, "still opening"},
                          {CacheEnqueueBlock::SessionOnly, "could not be opened"}};
    for (const Case& c : cases) {
        OfflineQueueTestEnvGuard guard;
        FakeOfflineQueueDeps deps;
        const auto svcOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& svc = *svcOwner;
        deps.EnqueueBlockImpl = c.Block; // the cache itself is present (session-only keeps a memory cache)

        std::string editErr;
        CHECK(svc.QueueFieldEditOffline("PROJ-1", "summary", "{\"summary\":\"v\"}", editErr, std::string()) == 0);
        CHECK(editErr.find(c.Expect) != std::string::npos);
        CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());

        std::string createErr;
        CHECK(svc.QueueCreateOffline(MakeBasicCreateDraft("blocked"), std::string(), &createErr) == 0);
        CHECK(createErr == editErr); // one wording per reason, on every path
        CHECK(deps.CacheImpl->LoadPendingCreates().empty());
    }
}

TEST_CASE("with no enqueue block a create and a field edit queue as before") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    CHECK(svc.QueueFieldEditOffline("PROJ-1", "summary", "{\"summary\":\"v\"}", err, std::string()) > 0);
    CHECK(svc.QueueCreateOffline(MakeBasicCreateDraft("blocked"), std::string(), &err) > 0);
    CHECK(err.empty());
}

// --- The startup legacy-project sweep against an explicit cache (it runs on the open worker, before publication) -----

TEST_CASE("RunLegacyProjectSweepOn recovers a queued create's project from its parent key, once") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    IssueDraft draft = MakeBasicCreateDraft("legacy row");
    draft.ProjectKey.clear();           // a row queued before the global project was removed
    draft.ExistingIssueKey = "PROJ-12"; // the parent key names the project
    const std::int64_t id = deps.CacheImpl->EnqueuePendingCreate("Jira@test#1", IssueDraftHelpers::ToJson(draft));
    REQUIRE(id > 0);

    const smatchet_tests::AuditEventWindow audit;
    CHECK(svc.RunLegacyProjectSweepOn(*deps.CacheImpl, "Jira")); // it changed a row
    CHECK(audit.Attributions("offline_legacy_project_sweep") ==
          std::vector<std::string>{"result startup_migration app"}); // nobody asked for it
    const std::vector<PendingCreate> after = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(after.size() == 1u);
    IssueDraft recovered;
    std::string err;
    REQUIRE(IssueDraftHelpers::FromJson(after[0].Payload, recovered, err));
    CHECK(recovered.ProjectKey == "PROJ");
    CHECK(deps.CacheImpl->HasCacheMetaFlag("legacy_project_swept_v1"));

    CHECK_FALSE(svc.RunLegacyProjectSweepOn(*deps.CacheImpl, "Jira")); // flagged: nothing to do the second time
}

TEST_CASE("BackendAuditTrail::WaitForPendingWrites returns once every posted line is on disk") {
    OfflineQueueTestEnvGuard env;
    AppendProbeEvents(40);
    REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5)));
    // No polling: the drain itself guarantees the lines are written.
    CHECK(CountProbeAuditLines() == 40u);
    // An idle writer answers at once.
    CHECK(BackendAuditTrail::WaitForPendingWrites(std::chrono::milliseconds(0)));
}

TEST_CASE("OfflineQueueTestEnvGuard removes its temp dir even with audit writes still queued") {
    std::string dir;
    const std::size_t cwdProbesBefore = CountProbeAuditLines(); // user-data dir is "" here: the cwd file
    {
        OfflineQueueTestEnvGuard env;
        dir = ConfigManager::GetUserDataDirectory();
        REQUIRE_FALSE(dir.empty());
        AppendProbeEvents(200); // still queued when the guard is destroyed
    }
    if (dir.back() == '/' || dir.back() == '\\')
        dir.pop_back();
    CHECK_FALSE(PathExists(dir));
    // The queued lines were written inside the temp dir, never redirected to the working directory.
    REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5)));
    CHECK(CountProbeAuditLines() == cwdProbesBefore);
}

// ---------------------------------------------------------------------------
// A queued create with attachments: every file is uploaded from a copy in the store.
// ---------------------------------------------------------------------------
namespace {

StagedAttachment StagedDraftFile(const std::string& id, const std::string& name) {
    StagedAttachment file;
    file.StagedId = id;
    file.AbsPath = "/somewhere/else/" + name; // stored with the draft, never trusted on replay
    file.FileName = name;
    file.Sha256 = std::string(64, '0');
    return file;
}

StagedAttachment StoredDraftFile(const std::string& path, const std::string& name) {
    StagedAttachment file;
    file.AbsPath = path;
    file.FileName = name;
    return file;
}

void ReplayDraftOnce(FakeOfflineQueueDeps& deps, const IssueDraft& draft) {
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
}

void ReplayDraft(FakeOfflineQueueDeps& deps, const IssueDraft& draft) {
    ReplayDraftOnce(deps, draft);
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
}

void ReplayCreateWithFile(FakeOfflineQueueDeps& deps, const StagedAttachment& file) {
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(file);
    ReplayDraftOnce(deps, draft);
}

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a replayed create uploads the checked staged copy, not the stored path") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    ReplayDraft(deps, draft);

    REQUIRE(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls()[0].Path == "/staged/a.png");
    CHECK(deps.LastStagedHold.expired());
    REQUIRE(deps.LeftoverCalls.size() == 1u);
    CHECK(deps.LeftoverCalls[0].IssueKey == "PROJ-42");
    CHECK(deps.LeftoverCalls[0].PendingCreatesThen == 1u); // leftovers get their rows before the create's goes
    CHECK(deps.RemovedStagedIds == std::vector<std::string>{id});
    CHECK(deps.AttachmentFailureNotices.empty());
}

// A draft queued twice names one staged copy in two rows: the first create keeps the copy for the second, and the
// second deletes it.
TEST_CASE("OfflineQueueServiceRuntime: two queued creates naming one staged copy both get the file") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-43");
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(deps.BackendImpl->CreateIssueCallCount() == 2u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().size() == 2u);
    CHECK(deps.RemovedStagedIds == std::vector<std::string>{id});
    CHECK(deps.AttachmentFailureNotices.empty());
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a staged copy that changed is reported, never uploaded") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, 'f')};
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    ReplayDraft(deps, draft);

    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    REQUIRE(deps.AttachmentFailureNotices.size() == 1u);
    CHECK(deps.AttachmentFailureNotices[0].first == "PROJ-42");
    CHECK(deps.AttachmentFailureNotices[0].second.find("somewhere") == std::string::npos);
}

namespace {

// A cache whose create row cannot be deleted.
class StuckCreateCache : public smatchet_tests::FakeSyncCache {
  public:
    bool DeletePendingCreate(std::int64_t) override { throw std::runtime_error("scripted delete failure"); }
};

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: the uploaded copies stay while the create row does") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.CacheImpl = std::make_unique<StuckCreateCache>();
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    CHECK(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    CHECK(deps.RemovedStagedIds.empty());
    CHECK(deps.Staged.count(id) == 1u);
}

namespace {

// Replays the queued creates once more, whatever the retry delay is.
void ReplayCreatesAgain(OfflineQueueService& svc) {
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
}

// A cache whose queue writes fail while a switch is on, as a locked database does.
class LockedCreateCache : public smatchet_tests::FakeSyncCache {
  public:
    bool BrokenOutcome = false; ///< delete, release and archive
    bool BrokenClaim = false;
    bool BrokenFieldEdit = false;
    bool BrokenLoad = false;
    bool OtherRunClaimsFirst = false;
    std::function<void()> OnClaim;
    std::int64_t AddPendingFieldEdit(const PendingFieldEditRecord& edit) override {
        ThrowIf(BrokenFieldEdit);
        return FakeSyncCache::AddPendingFieldEdit(edit);
    }
    void DiscardAllCreates() {
        for (const PendingCreate& row : LoadPendingCreates()) {
            FakeSyncCache::DeletePendingCreate(row.Id);
        }
    }
    std::vector<PendingCreate> LoadPendingCreates() override {
        ThrowIf(BrokenLoad);
        return FakeSyncCache::LoadPendingCreates();
    }
    bool DeletePendingCreate(std::int64_t id) override {
        ThrowIf(BrokenOutcome);
        return FakeSyncCache::DeletePendingCreate(id);
    }
    void ReleasePendingCreate(std::int64_t id, int attempts, const std::string& err) override {
        ThrowIf(BrokenOutcome);
        FakeSyncCache::ReleasePendingCreate(id, attempts, err);
    }
    void ArchivePendingCreate(std::int64_t id, const std::string& reason, const std::string& err) override {
        ThrowIf(BrokenOutcome);
        FakeSyncCache::ArchivePendingCreate(id, reason, err);
    }
    bool ClaimPendingCreate(std::int64_t id) override {
        ThrowIf(BrokenClaim);
        if (OnClaim) {
            OnClaim();
        }
        return !OtherRunClaimsFirst && FakeSyncCache::ClaimPendingCreate(id);
    }

  private:
    static void ThrowIf(bool broken) {
        if (broken) {
            throw std::runtime_error("database is locked");
        }
    }
};

// A deps fixture over a LockedCreateCache, with one create queued.
struct LockedCreateRig {
    OfflineQueueTestEnvGuard Env;
    FakeOfflineQueueDeps Deps;
    LockedCreateCache* Cache = nullptr;
    std::unique_ptr<OfflineQueueService> Svc;

    LockedCreateRig() {
        auto owned = std::make_unique<LockedCreateCache>();
        Cache = owned.get();
        Deps.CacheImpl = std::move(owned);
        PrimeCreatePipelineHappy(Deps);
        Svc = std::make_unique<OfflineQueueService>(Deps);
        REQUIRE(Svc->QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    }
    std::size_t Sends() const { return Deps.BackendImpl->CreateIssueCalls().size(); }
};

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a sent create whose row cannot be deleted is not sent again (#2892)" *
          doctest::test_suite("[high-risk]")) {
    LockedCreateRig rig;
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-43"); // what a second request would create
    rig.Cache->BrokenOutcome = true;
    ReplayCreatesAgain(*rig.Svc);
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 1u);
    CHECK(rig.Cache->LoadPendingCreates().size() == 1u);

    // The database is writable again: the row goes, still without a second request.
    rig.Cache->BrokenOutcome = false;
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 1u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
    CHECK(rig.Cache->LoadDeadPendingCreates().empty());
    CHECK(rig.Deps.LeftoverCalls.size() == 1u); // the files the issue did not get are queued once
}

TEST_CASE("OfflineQueueServiceRuntime: a create another Smatchet claimed first is left to it (#2892)" *
          doctest::test_suite("[high-risk]")) {
    LockedCreateRig rig;
    rig.Cache->OtherRunClaimsFirst = true; // after this pass read the row
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 0u);
    CHECK(rig.Cache->LoadPendingCreates().size() == 1u);
    CHECK(rig.Cache->LoadDeadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a file the locked database refused is queued once it is writable (#2892)" *
          doctest::test_suite("[high-risk]")) {
    LockedCreateRig rig;
    const std::string id(32, 'a');
    rig.Deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PendingActionQueueService actions(rig.Deps);
    rig.Deps.OnLeftovers = [&actions](const std::string& key, const std::string& issue, const IssueCreateResult& r) {
        return actions.QueueCreateLeftovers(key, issue, r);
    };
    rig.Deps.BackendImpl->SetSupportsAttachments(true);
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    rig.Deps.BackendImpl->EnqueueUploadAttachmentResult(TrackerErrorTransport("timeout"));
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    rig.Cache->DiscardAllCreates();
    REQUIRE(rig.Svc->QueueCreateOffline(draft) > 0);

    rig.Cache->EnqueuePendingActionThrows = true;
    SUBCASE("the create's row could not be deleted either") { rig.Cache->BrokenOutcome = true; }
    SUBCASE("only the file's row failed") {}
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Cache->LoadPendingCreates().size() == 1u); // the only record that names the copy
    REQUIRE(rig.Deps.AttachmentFailureNotices.size() == 1u);
    CHECK(rig.Deps.AttachmentFailureNotices[0].second.find("Could not be kept") == std::string::npos);

    rig.Cache->EnqueuePendingActionThrows = false;
    ReplayCreatesAgain(*rig.Svc); // the file gets its row now
    rig.Cache->BrokenOutcome = false;
    ReplayCreatesAgain(*rig.Svc); // and not a second one
    CHECK(rig.Sends() == 1u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
    CHECK(rig.Cache->LoadPendingActions().size() == 1u);
    CHECK(rig.Deps.Staged.count(id) == 1u);
}

// A replayed create whose status failed with `error` while the queue took no field edit. `rowStaysOnce`: the create's
// row cannot be deleted at the next pass either.
static void CheckStatusKeptAfterLock(const TrackerError& error, bool rowStaysOnce) {
    LockedCreateRig rig;
    rig.Cache->DiscardAllCreates();
    IssueDraft draft = MakeBasicCreateDraft();
    draft.FieldValues["status"] = "Done";
    REQUIRE(rig.Svc->QueueCreateOffline(draft) > 0);
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    rig.Deps.BackendImpl->EnqueueUpdateIssueFieldsError(error);
    rig.Cache->BrokenFieldEdit = true;
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Cache->LoadPendingCreates().size() == 1u); // the only record of the status
    REQUIRE(rig.Deps.AttachmentFailureNotices.size() == 1u);
    CHECK(rig.Deps.AttachmentFailureNotices[0].second.find("Waiting for the local database: 1.") != std::string::npos);

    rig.Cache->BrokenFieldEdit = false;
    rig.Cache->BrokenOutcome = rowStaysOnce;
    ReplayCreatesAgain(*rig.Svc); // the status gets its row now
    rig.Cache->BrokenOutcome = false;
    ReplayCreatesAgain(*rig.Svc); // and not a second one
    CHECK(rig.Sends() == 1u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
    CHECK(rig.Cache->LoadPendingFieldEdits().size() == (error.IsRetryable() ? 1u : 0u));
    CHECK(rig.Cache->LoadDeadPendingFieldEdits().size() == (error.IsRetryable() ? 0u : 1u));
}

TEST_CASE("OfflineQueueServiceRuntime: a status the locked database refused is kept once it is writable (#2939)" *
          doctest::test_suite("[high-risk]")) {
    SUBCASE("lost with the connection: queued") { CheckStatusKeptAfterLock(TrackerErrorTransport("timeout"), false); }
    SUBCASE("queued once, also when the create's row stays") {
        CheckStatusKeptAfterLock(TrackerErrorTransport("timeout"), true);
    }
    SUBCASE("refused by the tracker: in the failed list") {
        CheckStatusKeptAfterLock(TrackerErrorInvalidRequest("no such transition"), false);
    }
}

TEST_CASE("OfflineQueueServiceRuntime: an interrupted update of an issue is sent again as an update (#2892)" *
          doctest::test_suite("[high-risk]")) {
    LockedCreateRig rig;
    rig.Cache->DiscardAllCreates();
    rig.Deps.BackendImpl->SetBuildUpdatePayloadResult(true, nlohmann::json{{"summary", "X"}});
    IssueDraft draft = MakeBasicCreateDraft();
    SUBCASE("named by the draft") { draft.ExistingIssueKey = "PROJ-9"; }
    SUBCASE("named by the import's key column") { draft.FieldValues["key"] = "PROJ-9"; }
    const std::int64_t id = rig.Svc->QueueCreateOffline(draft);
    REQUIRE(id > 0);
    rig.Cache->SetForeignCreateClaim(id, kMaxSendingClaimLeaseSec + 60); // the run that was sending it is gone
    ReplayCreatesAgain(*rig.Svc);                                        // releases the row
    CHECK(rig.Cache->LoadDeadPendingCreates().empty());
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 0u); // never a new issue
    CHECK(rig.Deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
    CHECK(rig.Cache->LoadDeadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: an ambiguous create that cannot be archived is not sent again (#2892)") {
    LockedCreateRig rig;
    rig.Deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorTransport("timed out after the request was sent"));
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-43");
    rig.Cache->BrokenOutcome = true;
    ReplayCreatesAgain(*rig.Svc);
    rig.Cache->BrokenOutcome = false;
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 1u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
    REQUIRE(rig.Cache->LoadDeadPendingCreates().size() == 1u);
    CHECK(rig.Cache->LoadDeadPendingCreates()[0].TerminalReason == kAmbiguousCreateReason);
}

TEST_CASE("OfflineQueueServiceRuntime: a refused create whose attempt cannot be stored is retried later (#2892)") {
    LockedCreateRig rig;
    rig.Deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorRateLimited("slow down", 429));
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-7");
    rig.Cache->BrokenOutcome = true;
    ReplayCreatesAgain(*rig.Svc);
    rig.Cache->BrokenOutcome = false;
    ReplayCreatesAgain(*rig.Svc); // stores the first outcome: one attempt spent
    REQUIRE(rig.Cache->LoadPendingCreates().size() == 1u);
    CHECK(rig.Cache->LoadPendingCreates()[0].Attempts == 1);
    CHECK(rig.Sends() == 1u);
    ReplayCreatesAgain(*rig.Svc); // the tracker provably did not create it, so now it is sent
    CHECK(rig.Sends() == 2u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a create whose claim cannot be stored is not sent (#2892)") {
    LockedCreateRig rig;
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-7");
    rig.Cache->BrokenClaim = true;
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 0u);
    REQUIRE(rig.Cache->LoadPendingCreates().size() == 1u);
    CHECK(rig.Cache->LoadPendingCreates()[0].Attempts == 0);
    rig.Cache->BrokenClaim = false;
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 1u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a create claimed by another run is left alone, then goes to the failed list "
          "(#2892)") {
    LockedCreateRig rig;
    const std::int64_t id = rig.Cache->LoadPendingCreates()[0].Id;
    rig.Cache->SetForeignCreateClaim(id, 5); // sent a moment ago, maybe by a running copy
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Cache->LoadPendingCreates().size() == 1u);
    SUBCASE("each file it uploads gives that copy one more request's time") {
        rig.Cache->DiscardAllCreates();
        IssueDraft draft = MakeBasicCreateDraft();
        draft.StagedAttachments.push_back(StagedDraftFile(std::string(32, 'a'), "a.png"));
        const std::int64_t withFile = rig.Svc->QueueCreateOffline(draft);
        REQUIRE(withFile > 0);
        rig.Cache->SetForeignCreateClaim(withFile, kMaxSendingClaimLeaseSec + 60);
        ReplayCreatesAgain(*rig.Svc);
        CHECK(rig.Cache->LoadPendingCreates().size() == 1u);
        rig.Cache->DiscardAllCreates();
        rig.Cache->SetForeignCreateClaim(rig.Svc->QueueCreateOffline(MakeBasicCreateDraft()), 5);
    }
    SUBCASE("without files") {}
    rig.Cache->SetForeignCreateClaim(rig.Cache->LoadPendingCreates().at(0).Id, kMaxSendingClaimLeaseSec + 60); // gone
    ReplayCreatesAgain(*rig.Svc);
    CHECK(rig.Sends() == 0u);
    CHECK(rig.Cache->LoadPendingCreates().empty());
    REQUIRE(rig.Cache->LoadDeadPendingCreates().size() == 1u);
    CHECK(rig.Cache->LoadDeadPendingCreates()[0].TerminalReason == kAmbiguousCreateReason);
}

TEST_CASE("OfflineQueueServiceRuntime: the notice says a failed file is waiting, so it is not attached twice") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PendingActionQueueService actions(deps);
    deps.OnLeftovers = [&actions](const std::string& key, const std::string& issue, const IssueCreateResult& r) {
        return actions.QueueCreateLeftovers(key, issue, r);
    };
    deps.BackendImpl->EnqueueUploadAttachmentResult(TrackerErrorTransport("timeout"));
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    ReplayDraft(deps, draft);
    REQUIRE(deps.AttachmentFailureNotices.size() == 1u);
    CHECK(deps.AttachmentFailureNotices[0].second.find("offline queue") != std::string::npos);
    CHECK(deps.CacheImpl->LoadPendingActions().size() == 1u);
    CHECK(deps.Staged.count(id) == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: a site switch while the files are copied stops the create") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.NextStagedId = std::string(32, 'c');
    deps.OnOpenStaged = []() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.Domain = "new.example.com";
        ConfigManager::Save(cfg);
    };
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft draft = MakeBasicCreateDraft();
    StagedAttachment file;
    file.AbsPath = "/home/me/c.txt";
    file.FileName = "c.txt";
    draft.StagedAttachments.push_back(file);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    CHECK(deps.LeftoverCalls.empty()); // no issue was created
    CHECK(deps.RemovedStagedIds == std::vector<std::string>{deps.NextStagedId});
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("OfflineQueueServiceRuntime: a site switch stops the create even when every file was refused") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.OnStage = []() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.Domain = "new.example.com";
        ConfigManager::Save(cfg);
    };
    ReplayCreateWithFile(deps, StoredDraftFile("/home/me/c.txt", "c.txt"));
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("OfflineQueueServiceRuntime: a quit ends a pass of field edits after the one being sent (#3303)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", R"({"title":"x"})", err, std::string()) > 0);
    REQUIRE(svc.QueueFieldEditOffline("ENG-2", "summary", R"({"title":"y"})", err, std::string()) > 0);
    deps.BackendImpl->SetOnUpdateIssueFields([&deps]() { deps.ShuttingDownImpl = true; });
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    const std::vector<PendingFieldEditRecord> rows = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].IssueKey == "ENG-2");
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("OfflineQueueServiceRuntime: a quit while the files are copied keeps every queued create") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string copied(32, 'c');
    deps.NextStagedId = copied;
    int stageCalls = 0;
    deps.OnStage = [&]() {
        if (++stageCalls == 2) { // the second copy is cancelled
            deps.ShuttingDownImpl = true;
            deps.NextStagedId.clear();
        }
    };
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft withFiles = MakeBasicCreateDraft();
    withFiles.StagedAttachments.push_back(StoredDraftFile("/home/me/a.txt", "a.txt"));
    withFiles.StagedAttachments.push_back(StoredDraftFile("/home/me/b.txt", "b.txt"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(withFiles) > 0);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0); // not sent either: the pass ends
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();

    CHECK(stageCalls == 2);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    CHECK(deps.AttachmentFailureNotices.empty());
    CHECK(deps.RemovedStagedIds == std::vector<std::string>{copied});
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 2u);
    CHECK(rows[0].Attempts == 0);
    CHECK(rows[1].Attempts == 0);
    const std::string payloads = rows[0].Payload + rows[1].Payload;
    CHECK(payloads.find("/home/me/a.txt") != std::string::npos);
    CHECK(payloads.find("/home/me/b.txt") != std::string::npos);
}

TEST_CASE("OfflineQueueServiceRuntime: copies made for a replay go when its create fails") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.NextStagedId = std::string(32, 'c');
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    TrackerError refused = TrackerErrorTransport("no route");
    refused.RequestNotSent = true;
    deps.BackendImpl->EnqueueCreateIssueFailure(refused);
    IssueDraft draft = MakeBasicCreateDraft();
    StagedAttachment file;
    file.AbsPath = "/home/me/c.txt";
    file.FileName = "c.txt";
    draft.StagedAttachments.push_back(file);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    CHECK(deps.RemovedStagedIds == std::vector<std::string>{deps.NextStagedId});
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 1);
    CHECK(rows[0].Payload.find("/home/me/c.txt") != std::string::npos); // the next attempt copies it again
}

TEST_CASE("IssueCreatePipeline: files after a site switch are leftovers that were never sent") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft draft = MakeBasicCreateDraft();
    for (const char c : {'a', 'b'}) {
        StagedAttachment file = StagedDraftFile(std::string(32, c), "f.png");
        file.AbsPath = std::string("/staged/") + c + ".png";
        draft.StagedAttachments.push_back(file);
    }
    int asked = 0;
    const IssueCreateResult result =
        IssueCreatePipeline::Run(*deps.BackendImpl, nullptr, "Jira", draft, RequiredFieldSet(),
                                 std::vector<TrackerField>(), [&asked]() { return ++asked == 1; });
    REQUIRE(result.Ok);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    REQUIRE(result.AttachmentLeftovers.size() == 1u);
    CHECK(result.AttachmentLeftovers[0].Error.ProvablyNotApplied());
    CHECK(std::string(smatchet::pendingaction::StateAfterFailedSend(
              PendingActionKind::AttachmentAdd, result.AttachmentLeftovers[0].Error)) == PendingActionState::kPending);
}

TEST_CASE("OfflineQueueServiceRuntime: a file the store refuses is reported, not uploaded") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    IssueDraft draft = MakeBasicCreateDraft();
    StagedAttachment file;
    file.AbsPath = "relative/secret.txt";
    file.FileName = "secret.txt";
    draft.StagedAttachments.push_back(file);
    ReplayDraft(deps, draft);

    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    REQUIRE(deps.AttachmentFailureNotices.size() == 1u);
    CHECK(deps.AttachmentFailureNotices[0].second.find("secret.txt") != std::string::npos);
}

TEST_CASE("OfflineQueueServiceRuntime: a replayed create uploads a copy of its file, never the stored path") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.NextStagedId = std::string(32, 'c');
    ReplayCreateWithFile(deps, StoredDraftFile("/home/me/c.txt", "c.txt"));
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    REQUIRE(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls()[0].Path == "/staged/c.txt");
    CHECK(deps.RemovedStagedIds == std::vector<std::string>{deps.NextStagedId});
    CHECK(deps.AttachmentFailureNotices.empty());
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a replayed create leaves the queue when its file fails, and the failure is "
          "audited, handed on and shown") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.NextStagedId = std::string(32, 'c');
    deps.BackendImpl->EnqueueUploadAttachmentResult(TrackerErrorTransport("timeout"));
    ReplayCreateWithFile(deps, StoredDraftFile("/home/me/c.txt", "c.txt"));
    CHECK(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
    CHECK(deps.CacheImpl->LoadDeadPendingCreates().empty());
    CHECK(deps.LeftoverCalls.size() == 1u);
    CHECK(deps.AttachmentFailureNotices.size() == 1u);
    CHECK(WaitForAuditLines("attachment_failure_summary", 1) == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: a create with files queued for another Jira site waits") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "new.example.com";
    ConfigManager::Save(cfg);
    deps.CacheBackendKeyImpl = "Jira@old.example.com#0123456789ab"; // the pane has not synced since the switch
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    ReplayCreateWithFile(deps, StagedDraftFile(id, "a.png"));
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    CHECK(deps.LeftoverCalls.empty());
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 0);
    CHECK(deps.Staged.count(id) == 1u);
}

TEST_CASE(
    "OfflineQueueServiceRuntime: a create with files for another Jira site is looked at after a settings change") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "new.example.com";
    ConfigManager::Save(cfg);
    deps.CacheBackendKeyImpl = "Jira@old.example.com#0123456789ab";
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates(); // held
    int passes = 0;
    deps.BackgroundTaskRunner = [&passes](std::function<void()> task) {
        ++passes;
        task();
    };
    svc.TickOfflineCreates();
    CHECK(passes == 0);
    ConfigManager::Save(cfg);
    svc.TickOfflineCreates();
    CHECK(passes == 1);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
}

namespace {

// What a replay tick does with everything queued, run now.
void ReplayQueuedNow(OfflineQueueService& svc) {
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    svc.TickOfflineFieldEdits();
}

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a Linear create queued by team key waits when the API key changed" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::RememberTwoLinearUsers();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);

    cfg.LinearApiKey = "lin_api_second_user"; // another user of the workspace, whom the pane has not followed yet
    ConfigManager::Save(cfg);
    REQUIRE(smatchet::cache_keys::TrackerCacheBackendKey(cfg) != deps.CacheBackendKeyImpl);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 0);
    CHECK(rows[0].LastError.find("API key") != std::string::npos); // the queue says why it waits
    CHECK(rows[0].Payload.find("lin_api_") == std::string::npos);

    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);

    // A live create that failed after the switch keeps the account it was submitted with.
    IssueDraft failed = MakeBasicCreateDraft();
    failed.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(cfg, deps.CacheBackendKeyImpl);
    cfg.LinearApiKey = "lin_api_second_user";
    ConfigManager::Save(cfg);
    REQUIRE(svc.QueueCreateOffline(failed) > 0);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.CacheImpl->LoadPendingCreates().size() == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: a Linear field edit waits when the API key changed (#2922)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::RememberTwoLinearUsers();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    SUBCASE("a team known by its key") {}
    SUBCASE("a team id left as it was") { cfg.LinearTeamId = "3f2504e0-4f89-41d3-9a0c-0305e82c3301"; }
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const std::string payload = R"({"title":"x"})";
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", payload, err, std::string()) > 0);
    const std::string firstAccount = smatchet::cache_keys::QueuedAccountMark(cfg, deps.CacheBackendKeyImpl);

    cfg.LinearApiKey = "lin_api_second_user"; // another user of the workspace, whom the pane has not followed yet
    ConfigManager::Save(cfg);
    REQUIRE(smatchet::cache_keys::TrackerCacheBackendKey(cfg) != deps.CacheBackendKeyImpl);
    // An edit sent before the switch whose failure is queued after it.
    REQUIRE(svc.QueueFieldEditOffline("ENG-2", "summary", payload, err, std::string(), std::string(), false,
                                      deps.CacheBackendKeyImpl, firstAccount) > 0);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    CHECK(deps.SentFieldEdits.empty()); // held is not sent (#3497)
    const std::vector<PendingFieldEditRecord> rows = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 2u);
    for (const PendingFieldEditRecord& row : rows) {
        CHECK(row.Attempts == 0);
        CHECK(row.LastError.find("API key") != std::string::npos);
        CHECK(row.QueuedAccount == firstAccount);
    }

    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 2u);
    CHECK(deps.SentFieldEdits.size() == 2u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a GitHub edit waits only while the settings send it elsewhere" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("octo/one#1", "summary", R"({"title":"x"})", err, std::string()) > 0);
    REQUIRE(svc.QueueFieldEditOffline("octo/one#1", "pv2.sprint", R"({"pv2.sprint":"x"})", err, std::string()) > 0);
    const TrackerConfig first = cfg;
    std::size_t sent = 0;
    SUBCASE("another host: both wait") { cfg.GitHubBaseUrl = "https://github.example.com/api/v3"; }
    SUBCASE("another owner: only the field of the first owner's project waits") {
        cfg.GitHubOwner = "other";
        sent = 1;
    }
    SUBCASE("another default repo: both are sent, because the issue names its own") {
        cfg.GitHubRepo = "two";
        sent = 2;
    }
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == sent);
    const std::vector<PendingFieldEditRecord> rows = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 2 - sent);
    for (const PendingFieldEditRecord& row : rows) {
        CHECK(row.Attempts == 0);
        CHECK(row.LastError.find("another site") != std::string::npos);
        CHECK((sent == 0 || row.FieldId == "pv2.sprint"));
    }
    ConfigManager::Save(first);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 2u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: an update draft waits while its Projects field would go to another owner" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    deps.BackendImpl->SetBuildUpdatePayloadResult(true, nlohmann::json{{"summary", "New"}});
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    IssueDraft draft = MakeBasicCreateDraft("New");
    draft.ProjectKey = "octo/one";
    draft.FieldValues["pv2.sprint"] = "Next";
    SUBCASE("the issue named by the draft") { draft.ExistingIssueKey = "octo/one#1"; }
    SUBCASE("the issue named by the key field, as in old rows") { draft.FieldValues["key"] = "octo/one#1"; }
    REQUIRE(deps.CacheImpl->EnqueuePendingCreate(deps.CacheBackendKeyImpl, IssueDraftHelpers::ToJson(draft)) > 0);
    const auto replay = [&svc]() {
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        svc.TickOfflineCreates();
    };
    const TrackerConfig first = cfg;
    cfg.GitHubOwner = "other";
    ConfigManager::Save(cfg);
    replay();
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 0);
    CHECK(rows[0].LastError.find("another site") != std::string::npos);

    ConfigManager::Save(first);
    replay();
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: held rows are looked at again as soon as the settings change" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::RememberTwoLinearUsers();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("ENG-7");
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", R"({"title":"x"})", err, std::string()) > 0);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    cfg.LinearApiKey = "lin_api_second_user";
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);

    // No timer restart from here on.
    int passes = 0;
    deps.BackgroundTaskRunner = [&passes](std::function<void()> task) {
        ++passes;
        task();
    };
    svc.TickOfflineFieldEdits();
    svc.TickOfflineCreates();
    CHECK(passes == 0); // nothing changed: no pass in every frame
    const auto later = std::chrono::steady_clock::now() + std::chrono::minutes(4);
    CHECK(svc.NextFieldEditReplayAtForTest(deps.CacheBackendKey()) > later);
    CHECK(svc.NextCreateReplayAtForTest(deps.CacheBackendKey()) > later);

    SUBCASE("the wait of an outage replaces the long one of a pass that only held rows") {
        svc.PushReplayTimersForward(deps.CacheBackendKey(), std::chrono::steady_clock::now());
        svc.TickOfflineFieldEdits();
        svc.TickOfflineCreates();
        CHECK(passes == 2);
    }
    SUBCASE("a pass that cannot be started is not tried again in every frame") {
        const auto runner = deps.BackgroundTaskRunner;
        deps.BackgroundTaskRunner = [&passes](std::function<void()>) {
            ++passes;
            throw std::runtime_error("no thread");
        };
        ConfigManager::Save(cfg);
        for (int frame = 0; frame < 3; ++frame) {
            svc.TickOfflineFieldEdits();
            svc.TickOfflineCreates();
        }
        CHECK(passes == 2);
        deps.BackgroundTaskRunner = runner;
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    }
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    svc.TickOfflineFieldEdits();
    svc.TickOfflineCreates();
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: the pass after a sent row is due within seconds (#3303)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", R"({"title":"x"})", err, std::string()) > 0);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    ReplayQueuedNow(svc);
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    REQUIRE(deps.BackendImpl->CreateIssueCallCount() == 1u);
    const auto soon = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    CHECK(svc.NextFieldEditReplayAtForTest(deps.CacheBackendKey()) <= soon);
    CHECK(svc.NextCreateReplayAtForTest(deps.CacheBackendKey()) <= soon);
}

TEST_CASE("OfflineQueueServiceRuntime: a create that failed can be deleted (#3303)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueFailure("refused");
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const std::int64_t id = svc.QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);
    ReplayQueuedNow(svc);
    REQUIRE(deps.BackendImpl->CreateIssueCallCount() == 1u);
    REQUIRE(deps.CacheImpl->LoadPendingCreates().size() == 1u);
    CHECK(svc.DeletePendingCreates({id}).Deleted == 1);
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
}

TEST_CASE(
    "OfflineQueueServiceRuntime: an edit that changes key during a pass waits for the pass of its new key (#3303)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    std::string to;
    bool linear = false;
    SUBCASE("to another tracker") {
        deps.CacheBackendKeyImpl = "Jira@a.example";
        to = "Jira@b.example";
    }
    SUBCASE("to its own Linear account") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "Linear";
        cfg.LinearTeamKey = "ENG";
        cfg.LinearApiKey = "key";
        ConfigManager::Save(cfg);
        deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
        linear = true;
    }
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", R"({"title":"x"})", err, std::string()) > 0);
    const std::int64_t second = svc.QueueFieldEditOffline("ENG-2", "summary", R"({"title":"y"})", err, std::string());
    REQUIRE(second > 0);
    bool moved = false;
    deps.BackendImpl->SetOnUpdateIssueFields([&]() {
        if (moved) {
            return;
        }
        if (linear) {
            (void)ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1"));
            to = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
        }
        for (const PendingFieldEditRecord& row : deps.CacheImpl->LoadPendingFieldEdits()) {
            if (row.Id == second) {
                PendingRowAccount was;
                was.BackendKey = row.BackendKey;
                was.Account = row.QueuedAccount;
                was.Payload = row.FieldsPayloadJson;
                PendingRowAccount now = was;
                now.BackendKey = to;
                moved = now.BackendKey != was.BackendKey &&
                        deps.CacheImpl->ReassignPendingRow(SyncQueue::FieldEdits, second, was, now);
            }
        }
    });
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    CHECK(moved);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);

    deps.CacheBackendKeyImpl = to;
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 2u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: settings saved during an outage spend no attempts of other rows" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::RememberTwoLinearUsers();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", R"({"title":"held"})", err, std::string()) > 0);
    cfg.LinearApiKey = "lin_api_second_user";
    ConfigManager::Save(cfg);
    std::size_t sent = 0;
    SUBCASE("a send failed: its backoff stands") {
        deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
        REQUIRE(svc.QueueFieldEditOffline("ENG-2", "summary", R"({"title":"x"})", err, std::string()) > 0);
        deps.BackendImpl->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("connection reset"));
        ReplayQueuedNow(svc);
        sent = 1;
    }
    SUBCASE("the tracker is known to be down") {
        ReplayQueuedNow(svc); // only holds
        deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
        REQUIRE(svc.QueueFieldEditOffline("ENG-2", "summary", R"({"title":"x"})", err, std::string()) > 0);
        svc.PushReplayTimersForward(deps.CacheBackendKey(), std::chrono::steady_clock::now() + std::chrono::hours(1));
    }
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == sent);
    for (int save = 0; save < OfflineQueueReplayPolicy::kMaxReplayAttempts + 1; ++save) {
        cfg.ReadOnlyMode = false;
        ConfigManager::Save(cfg);
        svc.TickOfflineFieldEdits();
    }
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == sent);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().size() == 2u);
    CHECK(deps.CacheImpl->LoadDeadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: an edit is tried again after an unreadable lookup or a sign-in redirect, not "
          "after an unreadable answer to the send" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("PROJ-1", "summary", R"({"summary":"x"})", err, std::string()) > 0);
    TrackerError unread = TrackerErrorParse("the answer is not JSON");
    unread.RequestNotSent = true;
    deps.BackendImpl->EnqueueUpdateIssueFieldsError(unread);
    ReplayQueuedNow(svc);
    deps.BackendImpl->EnqueueUpdateIssueFieldsError(TrackerErrorFromHttpStatus(302, "sign-in page"));
    ReplayQueuedNow(svc);
    const std::vector<PendingFieldEditRecord> rows = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 2);
    CHECK(deps.CacheImpl->LoadDeadPendingFieldEdits().empty());

    unread.RequestNotSent = false; // the tracker may have applied it
    deps.BackendImpl->EnqueueUpdateIssueFieldsError(unread);
    ReplayQueuedNow(svc);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
    CHECK(deps.CacheImpl->LoadDeadPendingFieldEdits().size() == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: an edit whose project is not known yet waits and is never archived" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    TrackerError unknown = TrackerErrorInvalidRequest("no project yet");
    unknown.RequestNotSent = true;
    unknown.WaitsForSetup = true;
    std::string err;
    bool hasBase = false;
    SUBCASE("sent without a re-read") {}
    SUBCASE("an edit with a base value is re-read first") {
        hasBase = true;
        deps.BackendImpl->SetFetchIssuesForKeysError(unknown);
    }
    REQUIRE(svc.QueueFieldEditOffline("PROJ-1", "summary", R"({"summary":"v"})", err, std::string(), "old", hasBase) >
            0);
    for (int pass = 0; pass < OfflineQueueReplayPolicy::kMaxReplayAttempts + 1; ++pass) {
        if (!hasBase) {
            deps.BackendImpl->EnqueueUpdateIssueFieldsError(unknown);
        }
        ReplayQueuedNow(svc);
    }
    const std::vector<PendingFieldEditRecord> rows = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 0);
    CHECK(rows[0].LastError == "no project yet");
    CHECK_FALSE(rows[0].HasMergeConflict);
    CHECK(deps.CacheImpl->LoadDeadPendingFieldEdits().empty());

    CachedTicket fresh;
    fresh.id = "PROJ-1";
    fresh.fieldValues["summary"] = "old";
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    ReplayQueuedNow(svc);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE(
    "OfflineQueueServiceRuntime: a create or imported update that the client holds back waits and is never archived" *
    doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetBuildUpdatePayloadResult(true, nlohmann::json{{"summary", "new"}});
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    IssueDraft draft = MakeBasicCreateDraft();
    bool update = false;
    SUBCASE("a create (#3586)") {}
    SUBCASE("an import row for an issue that exists") {
        update = true;
        draft.ExistingIssueKey = "PROJ-1";
    }
    REQUIRE(svc.QueueCreateOffline(draft) > 0);
    TrackerError busy = TrackerErrorTransport("an earlier bulk edit is still running");
    busy.RequestNotSent = true;
    busy.WaitsForSetup = true;
    for (int pass = 0; pass < OfflineQueueReplayPolicy::kMaxReplayAttempts + 1; ++pass) {
        if (update) {
            deps.BackendImpl->EnqueueUpdateIssueFieldsError(busy);
        } else {
            deps.BackendImpl->EnqueueCreateIssueFailure(busy);
        }
        ReplayQueuedNow(svc);
    }
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Attempts == 0);
    CHECK(rows[0].ClaimedAtEpochSec == 0); // a claim left behind would count as a send that was cut off
    CHECK(rows[0].LastError == "an earlier bulk edit is still running");
    CHECK(deps.CacheImpl->LoadDeadPendingCreates().empty());

    const auto createCalls = deps.BackendImpl->CreateIssueCallCount();
    if (update) {
        CHECK(createCalls == 0u);
    }
    ReplayQueuedNow(svc); // the client takes it now
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
    CHECK(deps.CacheImpl->LoadDeadPendingCreates().empty());
    CHECK(deps.BackendImpl->CreateIssueCallCount() == createCalls + (update ? 0u : 1u));
}

TEST_CASE("OfflineQueueServiceRuntime: a Linear edit queued before accounts were stored waits, also with a team id") {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::RememberTwoLinearUsers();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_user";
    SUBCASE("a team known by its key") {}
    SUBCASE("a team id is configured") { cfg.LinearTeamId = "3f2504e0-4f89-41d3-9a0c-0305e82c3301"; }
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(deps.CacheImpl->EnqueuePendingFieldEdit(deps.CacheBackendKeyImpl, "ENG-1", "summary", R"({"title":"x"})") >
            0);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    REQUIRE(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits()[0].Attempts == 0);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits()[0].LastError.find("does not know") != std::string::npos);
    CHECK(deps.CacheImpl->LoadDeadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a Linear create for another team than the configured id waits for its API key" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    smatchet_tests::RememberTwoLinearUsers();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearTeamId = "3f2504e0-4f89-41d3-9a0c-0305e82c3301";
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    IssueDraft draft = MakeBasicCreateDraft();
    draft.ProjectKey = "OPS"; // looked up by key
    REQUIRE(svc.QueueCreateOffline(draft) > 0);

    cfg.LinearApiKey = "lin_api_second_user"; // another user of the workspace: the queue key is the same
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    REQUIRE(deps.CacheImpl->LoadPendingCreates().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingCreates()[0].Attempts == 0);

    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: nothing queued for a Plane workspace is sent while the settings name another" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "https://plane.example.com";
    cfg.PlaneWorkspaceSlug = "one";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.CacheBackendKeyImpl = "Plane@plane.example.com/two"; // the new client is in place, its settings not saved yet
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    REQUIRE(svc.QueueFieldEditOffline("SMT-1", "summary", R"({"name":"x"})", err, std::string()) > 0);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    REQUIRE(deps.CacheImpl->LoadPendingCreates().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingCreates()[0].Attempts == 0);
    REQUIRE(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits()[0].Attempts == 0);

    cfg.PlaneWorkspaceSlug = "two";
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);

    // A switch while an edit's issue is re-read for the conflict check.
    CachedTicket fresh;
    fresh.id = "SMT-2";
    fresh.fieldValues["priority"] = "Low";
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    REQUIRE(svc.QueueFieldEditOffline("SMT-2", "priority", R"({"priority":"high"})", err, std::string(), "Low", true) >
            0);
    deps.BackendImpl->OnRereadBySync = [&cfg] {
        cfg.PlaneWorkspaceSlug = "one";
        ConfigManager::Save(cfg);
    };
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    REQUIRE(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits()[0].Attempts == 0);

    // The same when the re-read value differs: the other site's value never becomes a conflict to resolve.
    fresh.fieldValues["priority"] = "Urgent";
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    cfg.PlaneWorkspaceSlug = "two";
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK_FALSE(deps.CacheImpl->LoadPendingFieldEdits()[0].HasMergeConflict);
}

TEST_CASE("OfflineQueueServiceRuntime: a replayed create never uploads the stored path of a file with a staged id") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    StagedAttachment file = StoredDraftFile("/somewhere/else/a.png", "a.png");
    file.StagedId = std::string(32, 'a'); // not in the store
    ReplayCreateWithFile(deps, file);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    CHECK(deps.AttachmentFailureNotices.size() == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: a replayed create skips a file with no path and no staged id") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    ReplayCreateWithFile(deps, StoredDraftFile("", "lost.txt"));
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
    REQUIRE(WaitForAuditLines("offline_replay_create", 1) >= 1u);
    CHECK(WaitForAuditLines("attachment_failure_summary", 1, 200) == 0u);
}

// ---- RunLiveCreate (S5): a live create's staged files ----

namespace {

IssueCreateResult RunLive(FakeOfflineQueueDeps& deps, OfflineQueueService& svc, const IssueDraft& draft) {
    return svc.RunLiveCreate(*deps.BackendImpl, deps.CacheImpl.get(), "Jira", draft, RequiredFieldSet(),
                             std::vector<TrackerField>());
}

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a live create uploads a staged file from its checked copy, then deletes it") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    // With the lease of the submit, which must not outlive the uploads: the copy would stay.
    const IssueCreateResult result =
        svc.RunLiveCreate(*deps.BackendImpl, deps.CacheImpl.get(), "Jira", draft, RequiredFieldSet(),
                          std::vector<TrackerField>(), deps.StagedLeases().AcquireWithoutWaiting({id}));

    REQUIRE(result.Ok);
    REQUIRE(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls()[0].Path == "/staged/a.png"); // never the stored path
    CHECK(deps.LastStagedHold.expired());                                        // released once the upload is over
    CHECK(deps.RemovedStagedIds == std::vector<std::string>{id});
    CHECK(deps.LeftoverCalls.empty());
    CHECK(draft.StagedAttachments[0].AbsPath == "/somewhere/else/a.png"); // the caller's draft is not changed
}

TEST_CASE("OfflineQueueServiceRuntime: a live create keeps a copy a queued create still names") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(draft) > 0); // "Open as draft" leaves the queued row in place
    const IssueCreateResult result = RunLive(deps, svc, draft);

    REQUIRE(result.Ok);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    CHECK(deps.RemovedStagedIds.empty());
    CHECK(deps.Staged.count(id) == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: a live create never uploads a changed copy, and queues what it left") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, 'f')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    deps.OnLeftovers = [](const std::string&, const std::string&, const IssueCreateResult&) {
        CreateLeftoverOutcome queued;
        queued.Queued = 1;
        return queued;
    };
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const IssueCreateResult result = RunLive(deps, svc, draft);

    REQUIRE(result.Ok);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    REQUIRE(result.AttachmentFailures.size() == 1u);
    CHECK(result.AttachmentFailures[0].first == "a.png"); // the name, never the staged id
    CHECK(result.AttachmentsQueued == 1u);
    CHECK(AttachmentFailureSummary(result).find("Waiting in the offline queue to be sent: 1.") != std::string::npos);
    REQUIRE(result.AttachmentLeftovers.size() == 1u);
    REQUIRE(deps.LeftoverCalls.size() == 1u);
    CHECK(deps.LeftoverCalls[0].IssueKey == "PROJ-42");
    CHECK(deps.LeftoverCalls[0].BackendKey == "Jira");
    CHECK(deps.RemovedStagedIds.empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a live create uploads a file without a staged id from its own path") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StoredDraftFile("/picked/b.txt", "b.txt"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const IssueCreateResult result = RunLive(deps, svc, draft);

    REQUIRE(result.Ok);
    REQUIRE(deps.BackendImpl->UploadAttachmentCalls().size() == 1u);
    CHECK(deps.BackendImpl->UploadAttachmentCalls()[0].Path == "/picked/b.txt");
    CHECK(deps.RemovedStagedIds.empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a live create that fails keeps every staged copy") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueFailure("Summary is required");
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const IssueCreateResult result = RunLive(deps, svc, draft);

    CHECK_FALSE(result.Ok);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    CHECK(deps.RemovedStagedIds.empty());
    CHECK(deps.LeftoverCalls.empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a live create that fails on the network keeps the copies for the queued draft") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorTransport("Connection refused"));
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const IssueCreateResult result = RunLive(deps, svc, draft);

    CHECK_FALSE(result.Ok);
    CHECK(deps.RemovedStagedIds.empty());
    REQUIRE(svc.QueueCreateOffline(draft) > 0); // what LaunchIssueCreate_ does next
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Payload.find(id) != std::string::npos); // the queued draft still names the staged copy
}

TEST_CASE("OfflineQueueServiceRuntime: a refused live create hands the lease of the submit back with its result") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    PendingCreate row;
    row.Id = 1;
    draft.ReplacesPending = std::make_shared<const smatchet::sync::PendingCreateHold>(
        std::make_shared<smatchet::sync::PendingCreateHolds>(), row);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    smatchet::staging::StagedCopyLeases::Lease submitted = deps.StagedLeases().AcquireWithoutWaiting({id});
    const auto* const held = submitted.get();
    // Without a cache the queued row this draft replaces cannot be deleted, so nothing is sent.
    const IssueCreateResult refused = svc.RunLiveCreate(*deps.BackendImpl, nullptr, "Jira", draft, RequiredFieldSet(),
                                                        std::vector<TrackerField>(), std::move(submitted));
    REQUIRE_FALSE(refused.Ok);
    CHECK(deps.BackendImpl->CreateIssueCalls().empty());
    CHECK(refused.StagedLease.get() == held);
}

TEST_CASE("OfflineQueueServiceRuntime: a live create that fails keeps its file from another row's replay until it is "
          "queued") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorTransport("connection refused"));
    // The queued row this draft was opened from is replayed meanwhile: it uploaded the file and its row is gone.
    const auto otherRowDone = [&]() {
        smatchet::sync::RemoveStagedCopiesNoLongerNamed(deps.CacheImpl.get(), deps, {id});
    };
    deps.OnOpenStaged = otherRowDone;
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    {
        const IssueCreateResult result = RunLive(deps, svc, draft);
        REQUIRE_FALSE(result.Ok);
        CHECK(deps.Staged.count(id) == 1u); // while the create was in flight
        otherRowDone();
        CHECK(deps.Staged.count(id) == 1u); // failed, not queued yet
        REQUIRE(svc.QueueCreateOffline(draft) > 0);
    }
    otherRowDone();
    CHECK(deps.Staged.count(id) == 1u); // the queued row names it now
    for (const PendingCreate& row : deps.CacheImpl->LoadPendingCreates()) {
        deps.CacheImpl->DeletePendingCreate(row.Id);
    }
    otherRowDone();
    CHECK(deps.Staged.count(id) == 0u); // nothing uses it any more: no lease was left behind
}

TEST_CASE("OfflineQueueServiceRuntime: a live create holds its files once the active Jira site changed") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    const std::string siteKey = smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load());
    deps.OnOpenStaged = []() { // the user switches sites while the create is under way
        TrackerConfig cfg = ConfigManager::Load();
        cfg.Domain = "new.example.com";
        ConfigManager::Save(cfg);
    };
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const IssueCreateResult result = svc.RunLiveCreate(*deps.BackendImpl, deps.CacheImpl.get(), siteKey, draft,
                                                       RequiredFieldSet(), std::vector<TrackerField>());

    REQUIRE(result.Ok);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
    REQUIRE(deps.LeftoverCalls.size() == 1u);
    CHECK(deps.LeftoverCalls[0].BackendKey == siteKey); // queued for the site the issue was made on
    CHECK(deps.RemovedStagedIds.empty());
}

namespace {

// One create whose status step fails with `error`, sent live or replayed from the queue.
void CheckLostStatus(const TrackerError& error, bool replayed, std::size_t expectedQueued) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    deps.BackendImpl->EnqueueUpdateIssueFieldsError(error);
    IssueDraft draft = MakeBasicCreateDraft();
    draft.FieldValues["status"] = "Done";
    draft.QueuedAccount = "0123456789ab";
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    if (replayed) {
        REQUIRE(svc.QueueCreateOffline(draft) > 0);
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        svc.TickOfflineCreates();
        CHECK(deps.CacheImpl->LoadPendingCreates().empty());
        REQUIRE(deps.AttachmentFailureNotices.size() == 1u);
        CHECK(deps.AttachmentFailureNotices[0].first == "PROJ-42");
        const std::string& notice = deps.AttachmentFailureNotices[0].second;
        CHECK(notice.find("1 field(s) not set") != std::string::npos);
        CHECK((notice.find("offline queue") != std::string::npos) == (expectedQueued > 0));
        CHECK((notice.find("In the failed list: 1.") != std::string::npos) == (expectedQueued == 0));
    } else {
        const IssueCreateResult result = RunLive(deps, svc, draft);
        REQUIRE(result.Ok);
        CHECK(result.FieldFailures.size() == 1u);
        CHECK(result.FieldsQueued == expectedQueued);
    }
    const std::vector<PendingFieldEditRecord> edits = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(edits.size() == expectedQueued);
    if (expectedQueued > 0) {
        CHECK(edits[0].IssueKey == "PROJ-42");
        CHECK(edits[0].FieldId == "status");
        CHECK(edits[0].BackendKey == "Jira");
        CHECK(edits[0].QueuedAccount == draft.QueuedAccount); // whose create it was, not whose key is set by now
        // The row does what the lost request should have done.
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        svc.TickOfflineFieldEdits();
        CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
        const auto& sent = deps.BackendImpl->UpdateIssueFieldsCalls();
        REQUIRE(sent.size() == 2u);
        CHECK(sent[1].IssueId == "PROJ-42");
        CHECK(sent[1].Fields == sent[0].Fields);
    }
    // Refused while nobody was there to read it: kept in the failed list. A live create says it in its window.
    const std::vector<DeadPendingFieldEdit> failed = deps.CacheImpl->LoadDeadPendingFieldEdits();
    REQUIRE(failed.size() == (replayed && expectedQueued == 0 ? 1u : 0u));
    if (!failed.empty()) {
        CHECK(failed[0].IssueKey == "PROJ-42");
        CHECK(failed[0].LastError.find(error.Detail) != std::string::npos);
        REQUIRE(deps.CacheImpl->RestoreDeadPendingFieldEdit(failed[0].OriginalId));
        const std::vector<PendingFieldEditRecord> restored = deps.CacheImpl->LoadPendingFieldEdits();
        REQUIRE(restored.size() == 1u);
        CHECK(restored[0].QueuedAccount == draft.QueuedAccount);
    }
}

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a status lost with the connection is queued for the created issue") {
    SUBCASE("live") { CheckLostStatus(TrackerErrorTransport("timeout"), false, 1); }
    SUBCASE("replayed") { CheckLostStatus(TrackerErrorTransport("timeout"), true, 1); }
}

TEST_CASE("OfflineQueueServiceRuntime: a field step the client held back waits in the queue") {
    // Nothing was sent: the client cannot tell the issue's project before a view or a sync names it.
    TrackerError held = TrackerErrorInvalidRequest("the project is not known yet");
    held.RequestNotSent = true;
    held.WaitsForSetup = true;
    SUBCASE("live") { CheckLostStatus(held, false, 1); }
    SUBCASE("replayed") { CheckLostStatus(held, true, 1); }
}

TEST_CASE("OfflineQueueServiceRuntime: a field step answered by a sign-in page, or never sent, is queued") {
    const TrackerError signIn = TrackerErrorFromHttpStatus(302, "moved to a sign-in page");
    TrackerError unsent = TrackerErrorParse("the lookup before the write could not be read");
    unsent.RequestNotSent = true;
    SUBCASE("sign-in page, live") { CheckLostStatus(signIn, false, 1); }
    SUBCASE("sign-in page, replayed") { CheckLostStatus(signIn, true, 1); }
    SUBCASE("not sent, live") { CheckLostStatus(unsent, false, 1); }
    SUBCASE("not sent, replayed") { CheckLostStatus(unsent, true, 1); }
}

TEST_CASE("OfflineQueueServiceRuntime: a field step whose own answer cannot be read is never sent again") {
    const TrackerError unreadable = TrackerErrorParse("the answer to the write could not be read");
    SUBCASE("live") { CheckLostStatus(unreadable, false, 0); }
    SUBCASE("replayed") { CheckLostStatus(unreadable, true, 0); }
}

TEST_CASE("OfflineQueueServiceRuntime: a status the tracker refused is reported, never queued") {
    SUBCASE("live") { CheckLostStatus(TrackerErrorInvalidRequest("no such transition"), false, 0); }
    SUBCASE("replayed") { CheckLostStatus(TrackerErrorInvalidRequest("no such transition"), true, 0); }
}

TEST_CASE("OfflineQueueServiceRuntime: a live create on a tracker without attachments opens no copy") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    int opened = 0;
    deps.OnOpenStaged = [&opened]() { ++opened; };
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(false);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const IssueCreateResult result = RunLive(deps, svc, draft);

    REQUIRE(result.Ok);
    CHECK(opened == 0);
    CHECK(deps.BackendImpl->UploadAttachmentCalls().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a live create with files is refused once the active Jira site changed") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const std::string id(32, 'a');
    deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/a.png", 0, std::string(64, '0')};
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->SetSupportsAttachments(true);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    const std::string siteKey = smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load());
    TrackerConfig cfg = ConfigManager::Load(); // switched before the grid loaded the new site
    cfg.Domain = "new.example.com";
    ConfigManager::Save(cfg);
    IssueDraft draft = MakeBasicCreateDraft();
    draft.StagedAttachments.push_back(StagedDraftFile(id, "a.png"));
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const IssueCreateResult result = svc.RunLiveCreate(*deps.BackendImpl, deps.CacheImpl.get(), siteKey, draft,
                                                       RequiredFieldSet(), std::vector<TrackerField>());

    CHECK_FALSE(result.Ok);
    CHECK_FALSE(IsOfflineQueueableFailure(result)); // the user creates it again; it is not queued for the old site
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(deps.RemovedStagedIds.empty());
}

namespace {

/// A queue table whose owner lets go of it in the middle of a read, as a cache rebuild does.
class RebuiltDuringReadCache : public smatchet_tests::FakeSyncCache {
  public:
    std::function<void()> Rebuild;
    bool* Destroyed = nullptr;
    bool* FreedDuringRead = nullptr;
    ~RebuiltDuringReadCache() override { *Destroyed = true; }

    std::vector<PendingCreate> LoadPendingCreates() override { return Rebuilding<std::vector<PendingCreate>>(); }
    std::vector<DeadPendingCreate> LoadDeadPendingCreates() override {
        return Rebuilding<std::vector<DeadPendingCreate>>();
    }
    std::size_t GetDeadPendingCreateCount() override { return Rebuilding<std::size_t>(); }
    std::vector<PendingFieldEditRecord> LoadPendingFieldEdits() override {
        return Rebuilding<std::vector<PendingFieldEditRecord>>();
    }
    std::vector<DeadPendingFieldEdit> LoadDeadPendingFieldEdits() override {
        return Rebuilding<std::vector<DeadPendingFieldEdit>>();
    }

  private:
    template <typename Rows> Rows Rebuilding() {
        const std::function<void()> rebuild = Rebuild; // copies: this object may be gone after the call
        const bool* const destroyed = Destroyed;
        bool* const freed = FreedDuringRead;
        rebuild();
        *freed = *destroyed;
        return Rows();
    }
};

struct SharedCacheDeps : FakeOfflineQueueDeps {
    std::shared_ptr<ISyncCache> Live;
    ISyncCache* Cache() override { return Live.get(); }
    std::shared_ptr<ISyncCache> CacheShared() override { return Live; }
};

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a cache rebuild during a queue read does not free the cache under it") {
    OfflineQueueTestEnvGuard guard;
    SharedCacheDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    const OfflineQueueService& svc = *svcOwner;
    std::function<void()> read;
    SUBCASE("pending creates") {
        read = [&svc]() { svc.GetPendingCreates(); };
    }
    SUBCASE("pending create count") {
        read = [&svc]() { svc.GetPendingCreateCount(); };
    }
    SUBCASE("dead creates") {
        read = [&svc]() { svc.GetDeadPendingCreates(); };
    }
    SUBCASE("dead create count") {
        read = [&svc]() { svc.GetDeadPendingCreateCount(); };
    }
    SUBCASE("field edits") {
        read = [&svc]() { svc.GetPendingFieldEdits(); };
    }
    SUBCASE("dead field edits") {
        read = [&svc]() { svc.GetDeadPendingFieldEdits(); };
    }
    bool destroyed = false;
    bool freedDuringRead = false;
    auto cache = std::make_shared<RebuiltDuringReadCache>();
    cache->Destroyed = &destroyed;
    cache->FreedDuringRead = &freedDuringRead;
    cache->Rebuild = [&deps]() { deps.Live.reset(); };
    deps.Live = std::move(cache);
    read();
    CHECK(destroyed); // the read was the last to hold it
    CHECK_FALSE(freedDuringRead);
}

TEST_CASE("OfflineQueueServiceRuntime: queued Linear writes go out with a new key of the same user and workspace" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("old_key", "org-1", "user-1")));
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "old_key";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", R"({"title":"x"})", err, std::string()) > 0);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);

    cfg.LinearApiKey = "new_key"; // Linear was not asked yet whose it is
    ConfigManager::Save(cfg);
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    REQUIRE(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits()[0].Attempts == 0);

    std::size_t sent = 0;
    const char* workspace = "org-1";
    const char* user = "user-1";
    SUBCASE("the same") { sent = 1; }
    SUBCASE("another user") { user = "user-2"; }
    SUBCASE("another workspace") { workspace = "org-2"; }
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("new_key", workspace, user)));
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == sent);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == sent);
}

TEST_CASE("OfflineQueueServiceRuntime: a write of an API key that became known waits until its pane has moved") {
    OfflineQueueTestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load()); // "#k<key hash>"
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    REQUIRE(svc.QueueFieldEditOffline("ENG-1", "summary", R"({"title":"x"})", err, std::string()) > 0);
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    // The connection check names the account; the pane's client is still the one of the unknown key and would refuse.
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    REQUIRE(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits()[0].Attempts == 0);
    REQUIRE(deps.CacheImpl->LoadPendingCreates().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingCreates()[0].Attempts == 0);
}

// The row and the draft name one user by two marks: the API key's before Linear was asked, the account's after it.
TEST_CASE("OfflineQueueServiceRuntime: a draft replaces its queued Linear create once the API key's user is known" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    const std::string unknownKey = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    deps.CacheBackendKeyImpl = unknownKey;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft("First text")) > 0);
    IssueDraft opened = MakeBasicCreateDraft("Corrected");
    opened.ReplacesPending = svc.HoldPendingCreate(svc.GetPendingCreates().at(0));
    REQUIRE(opened.ReplacesPending);

    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("other", "org-1", "user-2")));
    std::size_t left = 0;
    SUBCASE("the same user files the draft") {}
    SUBCASE("another user files the draft") {
        cfg = ConfigManager::Load();
        cfg.LinearApiKey = "other";
        ConfigManager::Save(cfg);
        left = 1;
    }
    cfg = ConfigManager::Load();
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    REQUIRE(key != unknownKey);
    opened.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(cfg, key);
    deps.BackendImpl->EnqueueCreateIssueSuccess("ENG-1");
    CHECK(svc.RunLiveCreate(*deps.BackendImpl, deps.CacheImpl.get(), key, opened, RequiredFieldSet(),
                            std::vector<TrackerField>())
              .Ok);
    CHECK(deps.CacheImpl->LoadPendingCreates().size() == left);
}

TEST_CASE("OfflineQueueServiceRuntime: a draft queued by a pane that still has the API key's cache key replaces the "
          "row that moved on") {
    OfflineQueueTestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key";
    ConfigManager::Save(cfg);
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    const std::string unknownKey = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")));
    const std::string knownKey = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    REQUIRE(knownKey != unknownKey);
    deps.CacheBackendKeyImpl = knownKey; // the row's key by now
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft("First text")) > 0);
    IssueDraft opened = MakeBasicCreateDraft("Corrected");
    opened.ReplacesPending = svc.HoldPendingCreate(svc.GetPendingCreates().at(0));
    REQUIRE(opened.ReplacesPending);
    std::string why;
    REQUIRE(svc.QueueCreateOffline(opened, unknownKey, &why) > 0);
    const std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].BackendKey == unknownKey);
}

// A queued create opened as a draft (#3256): the row waits while the draft is open, and is replaced by it or replayed.
TEST_CASE("OfflineQueueServiceRuntime: a queued create open as a draft is not replayed, and is again once it closes") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const std::int64_t id = svc.QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);
    const PendingCreate row = svc.GetPendingCreates().at(0);
    IssueDraft opened = MakeBasicCreateDraft("Corrected");
    opened.ReplacesPending = svc.HoldPendingCreate(row);
    REQUIRE(opened.ReplacesPending);

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(svc.GetPendingCreateCount() == 1u);

    opened = IssueDraft(); // closed without creating anything
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(svc.GetPendingCreateCount() == 0u);
    CHECK_FALSE(svc.HoldPendingCreate(row)); // sent: a list that still shows it cannot open it as a second issue
}

TEST_CASE("OfflineQueueServiceRuntime: a create left to its open draft is looked at again soon, not in 5 minutes") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft("First")) > 0);
    std::shared_ptr<const smatchet::sync::PendingCreateHold> draft;
    std::function<void()> pass;
    deps.BackgroundTaskRunner = [&pass](std::function<void()> task) { pass = std::move(task); };
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineCreates(); // the pass is on its way when the user opens the row
    REQUIRE(pass);
    deps.BackgroundTaskRunner = nullptr;
    draft = svc.HoldPendingCreate(svc.GetPendingCreates().at(0));
    REQUIRE(draft);
    pass();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
    CHECK(svc.NextCreateReplayAtForTest(deps.CacheBackendKey()) <=
          std::chrono::steady_clock::now() + std::chrono::seconds(30));

    draft.reset(); // the next pass takes the row
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    deps.BackgroundTaskRunner = [](std::function<void()> task) { task(); };
    svc.TickOfflineCreates();
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
}

// The draft would file an issue that exists already, or that another Smatchet is creating (#3256, #2892).
TEST_CASE("OfflineQueueServiceRuntime: a queued create that was sent, or is being sent, cannot be opened as a draft" *
          doctest::test_suite("[high-risk]")) {
    LockedCreateRig rig;
    const PendingCreate shown = rig.Svc->GetPendingCreates().at(0); // what an open list still shows
    SUBCASE("sent, but the database is locked and its outcome is not stored") {
        rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
        rig.Cache->BrokenOutcome = true;
        ReplayCreatesAgain(*rig.Svc);
        REQUIRE(rig.Sends() == 1u);
        CHECK_FALSE(rig.Svc->HoldPendingCreate(shown));
        rig.Cache->BrokenOutcome = false;
        ReplayCreatesAgain(*rig.Svc);
        CHECK(rig.Sends() == 1u);
        CHECK(rig.Cache->LoadPendingCreates().empty());
    }
    SUBCASE("claimed by a run that is still sending it, or was cut off") {
        REQUIRE(rig.Cache->ClaimPendingCreate(shown.Id));
        const auto nextStartOwner = smatchet_tests::NewQueueService(rig.Deps);
        OfflineQueueService& nextStart = *nextStartOwner;
        nextStart.TickOfflineFieldEdits();               // loads the queue view, and has no edit to send
        CHECK_FALSE(nextStart.HoldPendingCreate(shown)); // the panel's copy of the row has no claim in it
    }
    SUBCASE("opened as a draft that must not be filed now") {
        IssueDraft opened = MakeBasicCreateDraft("Corrected");
        opened.ReplacesPending = rig.Svc->HoldPendingCreate(shown);
        REQUIRE(opened.ReplacesPending);
        SUBCASE("another Smatchet claimed the row meanwhile") { REQUIRE(rig.Cache->ClaimPendingCreate(shown.Id)); }
        SUBCASE("the queue cannot be read") { rig.Cache->BrokenLoad = true; }
        const IssueCreateResult refused =
            rig.Svc->RunLiveCreate(*rig.Deps.BackendImpl, rig.Cache, rig.Deps.CacheBackendKeyImpl, opened,
                                   RequiredFieldSet(), std::vector<TrackerField>());
        CHECK_FALSE(refused.Ok);
        CHECK_FALSE(IsOfflineQueueableFailure(refused));
        CHECK(rig.Sends() == 0u);
        rig.Cache->BrokenLoad = false;
        CHECK(rig.Cache->LoadPendingCreates().size() == 1u);
    }
    SUBCASE("refused without a trace on the tracker: it can be opened again") {
        rig.Deps.BackendImpl->EnqueueCreateIssueFailure("Field 'x' is required.");
        ReplayCreatesAgain(*rig.Svc);
        REQUIRE(rig.Sends() == 1u);
        CHECK(rig.Svc->HoldPendingCreate(shown));
    }
}

TEST_CASE("OfflineQueueServiceRuntime: the draft of a queued create replaces the row when it is filed") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    const std::int64_t id = svc.QueueCreateOffline(MakeBasicCreateDraft("First text"));
    REQUIRE(id > 0);
    const std::string key = deps.CacheBackendKeyImpl;
    const PendingCreate row = svc.GetPendingCreates().at(0);
    IssueDraft opened = MakeBasicCreateDraft("Corrected");
    opened.ReplacesPending = svc.HoldPendingCreate(row);
    REQUIRE(opened.ReplacesPending);
    const auto create = [&](const std::string& backendKey) {
        return svc.RunLiveCreate(*deps.BackendImpl, deps.CacheImpl.get(), backendKey, opened, RequiredFieldSet(),
                                 std::vector<TrackerField>());
    };

    SUBCASE("created") {
        deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
        CHECK(create(key).Ok);
        CHECK(svc.GetPendingCreateCount() == 0u);
    }
    SUBCASE("queued: the corrected text is the one that waits") {
        const std::int64_t queued = svc.QueueCreateOffline(opened);
        CHECK(queued > id);
        const std::vector<PendingCreate> rows = svc.GetPendingCreates();
        REQUIRE(rows.size() == 1u);
        CHECK(rows[0].Id == queued);
        CHECK(rows[0].Payload.find("Corrected") != std::string::npos);
    }
    SUBCASE("created after the cache was repaired while the draft was open") {
        auto repaired = std::make_unique<smatchet_tests::FakeSyncCache>();
        repaired->CopyPendingCreatesFrom(*deps.CacheImpl);
        deps.CacheImpl = std::move(repaired);
        deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
        CHECK(create(key).Ok);
        CHECK(svc.GetPendingCreateCount() == 0u);
    }
    SUBCASE("while the cache is withdrawn for a repair: nothing is sent, so the row cannot become a second issue") {
        const IssueCreateResult refused =
            svc.RunLiveCreate(*deps.BackendImpl, nullptr, key, opened, RequiredFieldSet(), std::vector<TrackerField>());
        CHECK_FALSE(refused.Ok);
        CHECK_FALSE(IsOfflineQueueableFailure(refused)); // the user creates it again from the open draft
        CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
        CHECK(svc.GetPendingCreateCount() == 1u);
    }
    SUBCASE("created on another site: the row stays queued for its own") {
        deps.BackendImpl->EnqueueCreateIssueSuccess("OTHER-1");
        CHECK(create("Jira@another-site.example").Ok);
        CHECK(svc.GetPendingCreateCount() == 1u);
    }
    SUBCASE("created with another account that shares the cache key: the row stays queued for its own") {
        std::vector<PendingCreate> rows = deps.CacheImpl->LoadPendingCreates();
        REQUIRE(rows.size() == 1u);
        deps.CacheImpl->DeletePendingCreate(rows[0].Id);
        IssueDraft marked = MakeBasicCreateDraft("First text");
        marked.QueuedAccount = "aaaaaaaaaaaa";
        REQUIRE(svc.QueueCreateOffline(marked) > 0);
        opened.ReplacesPending = svc.HoldPendingCreate(svc.GetPendingCreates().at(0));
        REQUIRE(opened.ReplacesPending);
        opened.QueuedAccount = "bbbbbbbbbbbb";
        deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
        CHECK(create(key).Ok);
        CHECK(svc.GetPendingCreateCount() == 1u);
        deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorServer("HTTP 500: internal error", 500));
        CHECK_FALSE(create(key).Ok); // the response was lost
        CHECK(svc.GetPendingCreateCount() == 1u);
        CHECK(svc.GetDeadPendingCreateCount() == 0u);
        const std::int64_t other = svc.QueueCreateOffline(opened);
        CHECK(svc.GetPendingCreateCount() == 2u);
        deps.CacheImpl->DeletePendingCreate(other);
        deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-43");
        opened.QueuedAccount = "aaaaaaaaaaaa";
        CHECK(create(key).Ok);
        CHECK(svc.GetPendingCreateCount() == 0u);
    }
    SUBCASE("refused: the row stays") {
        deps.BackendImpl->EnqueueCreateIssueFailure("Field 'x' is required.");
        CHECK_FALSE(create(key).Ok);
        CHECK(svc.GetPendingCreateCount() == 1u);
    }
    SUBCASE("the response was lost: the row is not sent as well, it waits in the failed list") {
        deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorServer("HTTP 500: internal error", 500));
        CHECK_FALSE(create(key).Ok);
        CHECK(svc.GetPendingCreateCount() == 0u);
        CHECK(svc.GetDeadPendingCreateCount() == 1u);
    }
}

// "Queue offline" is a click: reading the queue and deleting the replaced row belongs on a worker (#3256).
TEST_CASE("OfflineQueueServiceRuntime: queueing the draft of a queued create deletes the old row on a worker") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft("First text")) > 0);
    IssueDraft opened = MakeBasicCreateDraft("Corrected");
    opened.ReplacesPending = svc.HoldPendingCreate(svc.GetPendingCreates().at(0));
    REQUIRE(opened.ReplacesPending);
    const auto queuedRows = [&deps]() { return deps.CacheImpl->LoadPendingCreates(); };

    // Keeps the first task, the delete; the others (the queue views' reread) run at once.
    std::vector<std::function<void()>> tasks;
    deps.BackgroundTaskRunner = [&tasks](std::function<void()> task) {
        if (tasks.empty()) {
            tasks.push_back(std::move(task));
        } else {
            task();
        }
    };

    SUBCASE("the row waits for the worker, held although the draft is closed") {
        const std::int64_t queued = svc.QueueCreateOffline(opened);
        REQUIRE(queued > 0);
        opened = IssueDraft();
        CHECK(queuedRows().size() == 2u); // nothing was deleted on the calling thread

        deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        svc.TickOfflineCreates();
        CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u); // the corrected one only
        REQUIRE(queuedRows().size() == 1u);
        CHECK(queuedRows()[0].Payload.find("First text") != std::string::npos);

        tasks.front()();
        CHECK(queuedRows().empty());
    }
    SUBCASE("a task the shutdown skips still deletes the row") {
        const std::int64_t queued = svc.QueueCreateOffline(opened);
        CHECK(queuedRows().size() == 2u);
        tasks.clear(); // destroyed without having run
        REQUIRE(queuedRows().size() == 1u);
        CHECK(queuedRows()[0].Id == queued);
    }
    SUBCASE("no worker could be started") {
        deps.BackgroundTaskRunner = [](std::function<void()>) { throw std::runtime_error("no thread"); };
        const std::int64_t queued = svc.QueueCreateOffline(opened);
        REQUIRE(queuedRows().size() == 1u);
        CHECK(queuedRows()[0].Id == queued);
    }
}

TEST_CASE("PendingCreateHolds (#3256): a pass never takes a row whose draft went after the pass began") {
    const auto holds = std::make_shared<smatchet::sync::PendingCreateHolds>();
    const std::string lane = "Jira@one.example";
    PendingCreate row;
    row.Id = 7;
    row.BackendKey = lane;
    row.CreatedAtEpochSec = 1000;
    std::shared_ptr<const smatchet::sync::PendingCreateHold> draft = holds->TryHold(row);
    REQUIRE(draft);
    CHECK(draft->IsRow(row));
    row.CreatedAtEpochSec = 2000; // a recreated cache gave the id to a new row
    CHECK_FALSE(draft->IsRow(row));
    holds->BeginPass(lane); // the pass loads the queue now, with row 7 still in it
    draft.reset();          // the draft was filed, its row deleted, and the draft closed
    CHECK_FALSE(holds->TryTake(lane, 7));
    holds->BeginPass(lane); // the next load tells whether the row is still there
    CHECK(holds->TryTake(lane, 7));

    holds->HoldForGood(8); // filed, but the row could not be deleted
    holds->BeginPass(lane);
    CHECK_FALSE(holds->TryTake(lane, 8));
}

// Passes of different trackers run at the same time: one that starts must not free the rows another is sending.
TEST_CASE("PendingCreateHolds: a pass of one tracker leaves the rows of another's alone (#3303)") {
    const auto holds = std::make_shared<smatchet::sync::PendingCreateHolds>();
    const std::string jira = "Jira@one.example";
    const std::string gitHub = "GitHub@api.github.com/owner/repo";
    PendingCreate row;
    row.Id = 7;
    row.BackendKey = jira;
    holds->BeginPass(jira);
    REQUIRE(holds->TryTake(jira, 7));
    holds->BeginPass(gitHub);
    CHECK_FALSE(holds->TryHold(row)); // it is being sent: a draft of it would file the issue again
    holds->GiveBack(gitHub, 7);
    CHECK_FALSE(holds->TryHold(row));
    holds->GiveBack(jira, 7);

    std::shared_ptr<const smatchet::sync::PendingCreateHold> draft = holds->TryHold(row);
    REQUIRE(draft);
    draft.reset(); // the draft may have filed the issue
    holds->BeginPass(gitHub);
    CHECK_FALSE(holds->TryTake(jira, 7)); // the pass still has its old copy of the queue

    holds->BeginPass(jira);
    REQUIRE(holds->TryTake(jira, 7));
    row.BackendKey = gitHub; // a recreated cache gave the id to a row of the other tracker
    CHECK(holds->TryHold(row));
}

// #2979 — an option id belongs to one site: a queued edit is resolved with the options of the tracker in its own
// backend key, whatever tracker the focused pane shows.
namespace {

TrackerField PriorityWithHighAs(const std::string& id) {
    TrackerField field = MakeField("priority", TrackerFieldFamily::SelectSingle);
    TrackerFieldOption high;
    high.Id = id;
    high.Value = "High";
    field.AllowedValueOptions.push_back(high);
    return field;
}

/// A priority edit queued on tracker "Jira" and suspended on a conflict, while the focused pane is on "Jira@other".
struct OtherTrackerFocused {
    FakeOfflineQueueDeps Deps;
    std::unique_ptr<OfflineQueueService> Svc;
    std::int64_t Id = 0;
    std::string Stored;

    explicit OtherTrackerFocused(const std::string& storedPayload) : Stored(storedPayload) {
        Svc = std::make_unique<OfflineQueueService>(Deps);
        std::string err;
        Id = Svc->QueueFieldEditOffline("PROJ-1", "priority", Stored, err, std::string(), "Low", true);
        REQUIRE(Id > 0);
        Deps.CacheImpl->MarkFieldEditConflict(Id, nlohmann::json{{"kind", "scalar"}}.dump());
        Deps.CacheBackendKeyImpl = "Jira@other";
        Deps.Fields = {PriorityWithHighAs("90")};
    }
    PendingFieldEditRecord Row() const {
        const std::vector<PendingFieldEditRecord> rows = Deps.CacheImpl->LoadPendingFieldEdits();
        REQUIRE(rows.size() == 1u);
        return rows.front();
    }
};

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a conflict is resolved with the row's own tracker, not the focused one (#2979)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    OtherTrackerFocused rig(nlohmann::json{{"priority", {{"id", "3"}}}}.dump());
    const std::shared_ptr<smatchet_tests::FakeTrackerClient> own =
        std::make_shared<smatchet_tests::FakeTrackerClient>();
    QueuedRowTracker tracker;
    tracker.Fields = std::make_shared<std::vector<TrackerField>>(1u, PriorityWithHighAs("2"));
    tracker.Mutations = own;
    rig.Deps.OtherOpenTrackers["Jira"] = tracker;

    REQUIRE(rig.Svc->ResolveFieldEditConflict(rig.Id, "High", std::string(), "scalar"));
    CHECK_FALSE(rig.Row().HasMergeConflict);
    CHECK(nlohmann::json::parse(rig.Row().FieldsPayloadJson) == nlohmann::json{{"values", {"2"}}});
    CHECK(own->BuildFieldPayloadCallCount() == 1u);
    CHECK(rig.Deps.BackendImpl->BuildFieldPayloadCallCount() == 0u);
}

TEST_CASE("OfflineQueueServiceRuntime: with no pane on the row's tracker the conflict stays (#2979)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    std::string stored;
    SUBCASE("a structured value") { stored = nlohmann::json{{"priority", {{"id", "3"}}}}.dump(); }
    SUBCASE("a plain text is not overwritten with the bare label either") {
        stored = nlohmann::json{{"priority", "3"}}.dump();
    }
    OtherTrackerFocused rig(stored);
    CHECK_FALSE(rig.Svc->ResolveFieldEditConflict(rig.Id, "High", std::string(), "scalar"));
    CHECK(rig.Row().HasMergeConflict);
    CHECK(rig.Row().FieldsPayloadJson == stored);
    // Keeping one's own edit needs no options, so it still works.
    CHECK(rig.Svc->ResolveFieldEditConflict(rig.Id, std::string(), std::string(), "scalar_mine"));
    CHECK(rig.Row().FieldsPayloadJson == stored);
}

TEST_CASE("OfflineQueueServiceRuntime: a replayed create hands the new issue to the pane it ran for (#2982)") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("PROJ-42");
    ReplayDraft(deps, MakeBasicCreateDraft());
    CHECK(deps.ShownCreatedIssues == std::vector<std::string>{"PROJ-42"});
    CHECK(deps.RefreshLocalDataCalls == 1);
}

TEST_CASE("OfflineQueueServiceRuntime: a queued Linear create is not sent once the account changed (#2882)" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearTeamId.clear();
    cfg.LinearApiKey = "first-user";
    ConfigManager::Save(cfg);
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("first-user", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second-user", "org-1", "user-2")));
    cfg = ConfigManager::Load();
    FakeOfflineQueueDeps deps;
    PrimeCreatePipelineHappy(deps);
    deps.BackendImpl->EnqueueCreateIssueSuccess("ENG-1");
    deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0);
    const std::string payload = deps.CacheImpl->LoadPendingCreates().at(0).Payload;
    CHECK(payload.find("first-user") == std::string::npos);

    SUBCASE("the same account: sent") {}
    SUBCASE("the API key was taken out for a moment: it waits") {
        TrackerConfig without = cfg;
        without.LinearApiKey.clear();
        ConfigManager::Save(without);
        ReplayCreatesAgain(svc);
        CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
        CHECK(deps.CacheImpl->LoadPendingCreates().size() == 1u);
        ConfigManager::Save(cfg);
    }
    SUBCASE("the mark taken when the create was submitted wins over the key in use now") {
        IssueDraft submitted = MakeBasicCreateDraft();
        submitted.QueuedAccount = "0123456789ab";
        REQUIRE(svc.QueueCreateOffline(submitted) > 0);
        IssueDraft stored;
        std::string err;
        REQUIRE(IssueDraftHelpers::FromJson(deps.CacheImpl->LoadPendingCreates().at(1).Payload, stored, err));
        CHECK(stored.QueuedAccount == "0123456789ab");
        deps.CacheImpl->DeletePendingCreate(deps.CacheImpl->LoadPendingCreates().at(1).Id);
    }
    SUBCASE("an update of an issue waits for its own account") {
        deps.CacheImpl->DeletePendingCreate(deps.CacheImpl->LoadPendingCreates().at(0).Id);
        IssueDraft update = MakeBasicCreateDraft();
        update.ExistingIssueKey = "ENG-12";
        deps.BackendImpl->SetBuildUpdatePayloadResult(true, nlohmann::json{{"summary", "X"}});
        REQUIRE(svc.QueueCreateOffline(update) > 0);
        TrackerConfig other = cfg;
        other.LinearApiKey = "second-user";
        ConfigManager::Save(other);
        ReplayCreatesAgain(svc);
        CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
        REQUIRE(deps.CacheImpl->LoadPendingCreates().size() == 1u);
        CHECK(deps.CacheImpl->LoadPendingCreates()[0].LastError.find("API key") != std::string::npos);
        CHECK(deps.CacheImpl->LoadPendingCreates()[0].Attempts == 0);
        ConfigManager::Save(cfg);
        ReplayCreatesAgain(svc);
        CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
        CHECK(deps.CacheImpl->LoadPendingCreates().empty());
        CHECK(deps.ShownCreatedIssues.empty());                      // it is not new to the pane, which may not show it
        REQUIRE(svc.QueueCreateOffline(MakeBasicCreateDraft()) > 0); // for the common check below
    }
    SUBCASE("another account: it waits in the queue, also after a restore, until its own key is back") {
        TrackerConfig other = cfg;
        other.LinearApiKey = "second-user";
        ConfigManager::Save(other);
        bool followed = false;
        SUBCASE("the pane has followed it") {
            followed = true;
            deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(other);
        }
        SUBCASE("the pane has not followed it yet") {}
        ReplayCreatesAgain(svc);
        REQUIRE(deps.CacheImpl->LoadPendingCreates().size() == 1u);
        const PendingCreate waiting = deps.CacheImpl->LoadPendingCreates()[0];
        // A pass only looks at the rows of its pane's cache key; the queue window works out the reason itself.
        CHECK((waiting.LastError.find("API key") != std::string::npos) == !followed);
        CHECK(smatchet::cache_keys::ClassifyQueuedWrite(
                  other, waiting.BackendKey, smatchet::cache_keys::QueuedAccountMark(cfg, waiting.BackendKey)) ==
              smatchet::cache_keys::QueuedHold::OtherUser);
        CHECK(waiting.Attempts == 0);
        CHECK(waiting.ClaimedAtEpochSec == 0); // never claimed: no later pass takes it for a send that was cut off
        deps.CacheImpl->ArchivePendingCreate(waiting.Id, "max_attempts", "x");
        REQUIRE(svc.RestoreDeadPendingCreates({waiting.Id}).Restored == 1);
        ReplayCreatesAgain(svc);
        CHECK(deps.BackendImpl->CreateIssueCallCount() == 0u);
        CHECK(deps.CacheImpl->LoadPendingCreates().size() == 1u);
        ConfigManager::Save(cfg);
        deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    }
    ReplayCreatesAgain(svc);
    CHECK(deps.BackendImpl->CreateIssueCallCount() == 1u);
    CHECK(deps.CacheImpl->LoadPendingCreates().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a create whose account changes around its claim is not sent (#2882)" *
          doctest::test_suite("[high-risk]")) {
    LockedCreateRig rig;
    rig.Cache->DiscardAllCreates();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearTeamId.clear();
    cfg.LinearApiKey = "first-user";
    ConfigManager::Save(cfg);
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("first-user", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("second-user", "org-1", "user-2")));
    cfg = ConfigManager::Load();
    TrackerConfig other = cfg;
    other.LinearApiKey = "second-user";
    rig.Deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    rig.Deps.BackendImpl->EnqueueCreateIssueSuccess("ENG-1");
    const std::int64_t id = rig.Svc->QueueCreateOffline(MakeBasicCreateDraft());
    REQUIRE(id > 0);
    SUBCASE("during the claim: the row waits, unclaimed, and goes out with its own key") {
        rig.Cache->OnClaim = [&]() { ConfigManager::Save(other); };
        SUBCASE("the claim is given back at once") {
            ReplayCreatesAgain(*rig.Svc);
            REQUIRE(rig.Cache->LoadPendingCreates().size() == 1u);
            const PendingCreate row = rig.Cache->LoadPendingCreates()[0];
            CHECK(row.ClaimedAtEpochSec == 0);
            CHECK(row.Attempts == 0);
            CHECK(row.LastError.find("API key") != std::string::npos);
        }
        SUBCASE("the database is locked then: a later pass still knows that nothing was sent") {
            rig.Cache->BrokenOutcome = true;
            ReplayCreatesAgain(*rig.Svc);
            rig.Cache->BrokenOutcome = false;
            ReplayCreatesAgain(*rig.Svc);
        }
        CHECK(rig.Sends() == 0u);
        CHECK(rig.Cache->LoadDeadPendingCreates().empty());
        rig.Cache->OnClaim = nullptr;
        ConfigManager::Save(cfg);
        ReplayCreatesAgain(*rig.Svc);
        CHECK(rig.Sends() == 1u);
        CHECK(rig.Cache->LoadPendingCreates().empty());
    }
    SUBCASE("after a send that was cut off: the row is settled, not held and not sent") {
        REQUIRE(rig.Cache->ClaimPendingCreate(id));
        ConfigManager::Save(other);
        ReplayCreatesAgain(*rig.Svc);
        CHECK(rig.Sends() == 0u);
        CHECK(rig.Cache->LoadPendingCreates().empty());
        CHECK(rig.Cache->LoadDeadPendingCreates().size() == 1u);
    }
}

// ---------------------------------------------------------------------------
// Edits kept in case the app is killed (ADR-0016, amended 2026-12-31): the row of an edit that was being sent names
// the value the tracker shows once it has arrived.
// ---------------------------------------------------------------------------
namespace {

struct KeptEditCase {
    TrackerField Field;
    nlohmann::json Payload;
    std::string Base;
    std::string Sent;
    std::string Theirs; // what the tracker shows after the restart
    std::string BaseRich = std::string();
    std::string TheirsRich = std::string();
};

PendingFieldEditRecord KeptRow(const std::string& issue, const std::string& fieldId, const nlohmann::json& payload,
                               const std::string& base, const std::string& sent) {
    PendingFieldEditRecord row;
    row.BackendKey = "Jira";
    row.IssueKey = issue;
    row.FieldId = fieldId;
    row.FieldsPayloadJson = payload.dump();
    row.OriginalValue = base;
    row.HasOriginalValue = true;
    row.HasSentDisplayValue = true;
    row.SentDisplayValue = sent;
    return row;
}

void SetServerValue(FakeOfflineQueueDeps& deps, const std::string& issue, const std::string& fieldId,
                    const std::string& value, const std::string& rich = std::string()) {
    CachedTicket fresh;
    fresh.id = issue;
    fresh.fieldValues[fieldId] = value;
    if (!rich.empty()) {
        fresh.fieldRichValues[fieldId] = rich;
    }
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
}

enum class KeptEditEnd { Dropped, Sent, Asked };

// Writes the row as a save before suspend does, lets the process "die" (a new service knows no hold) and replays.
KeptEditEnd ReplayKeptEdit(const KeptEditCase& c) {
    FakeOfflineQueueDeps deps;
    deps.Fields = {c.Field};
    SetServerValue(deps, "PROJ-90", c.Field.Id, c.Theirs, c.TheirsRich);
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    {
        const auto killedOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& killed = *killedOwner;
        PendingFieldEditRecord row = KeptRow("PROJ-90", c.Field.Id, c.Payload, c.Base, c.Sent);
        row.OriginalRichValue = c.BaseRich;
        std::string err;
        REQUIRE(killed.KeepFieldEditRow(row, err) > 0);
    }
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetDeadPendingFieldEdits().empty());
    const std::size_t writes =
        deps.BackendImpl->UpdateIssueFieldsCallCount() + deps.BackendImpl->AddIssueToSprintCallCount();
    const auto rows = svc.GetPendingFieldEdits();
    if (!rows.empty()) {
        CHECK(rows.front().HasMergeConflict);
        CHECK(writes == 0u);
        return KeptEditEnd::Asked;
    }
    REQUIRE(writes <= 1u);
    return writes == 0u ? KeptEditEnd::Dropped : KeptEditEnd::Sent;
}

} // namespace

TEST_CASE("OfflineQueueServiceRuntime: a kept edit that reached the tracker is not written again" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    KeptEditCase c;
    SUBCASE("a status") {
        c = {MakeField("status", TrackerFieldFamily::Status), {{"status", {{"id", "3"}}}}, "To Do", "Done", "Done"};
    }
    SUBCASE("a person") {
        c = {MakeTypedField("assignee", TrackerFieldFamily::UserSingle, "user"),
             {{"assignee", {{"accountId", "acc-1"}}}},
             "Bo Ito",
             "Ann Lee",
             "Ann Lee"};
    }
    SUBCASE("a priority") {
        c = {MakeTypedField("priority", TrackerFieldFamily::SelectSingle, "priority"),
             {{"priority", {{"id", "5"}}}},
             "Major",
             "Trivial",
             "Trivial"};
    }
    SUBCASE("a sprint") {
        c = {MakeField("customfield_10020", TrackerFieldFamily::Sprint),
             {{"sprint_add", "42"}},
             "Sprint 41",
             "Sprint 42",
             "Sprint 42"};
    }
    SUBCASE("a title") { c = {MakeField("summary"), {{"summary", "New"}}, "Old", "New", "New"}; }
    SUBCASE("a cleared date") {
        c = {MakeTypedField("duedate", TrackerFieldFamily::Date, "date"), {{"duedate", nullptr}}, "2026-12-01", "", ""};
    }
    SUBCASE("labels the tracker lists in another order") {
        c = {MakeField("labels", TrackerFieldFamily::Labels), {{"labels", {"b", "a"}}}, "a", "b, a", "a, b"};
    }
    SUBCASE("a formatted text") {
        c = {MakeField("description"),
             {{"description", MarkdownConvert::MarkdownToAdf("**new** text")}},
             "old text",
             "**new** text",
             "new text",
             MarkdownConvert::MarkdownToAdf("old text").dump(),
             MarkdownConvert::MarkdownToAdf("**new** text").dump()};
    }
    SUBCASE("a formatted text where there was none") {
        c = {MakeField("description"),
             {{"description", MarkdownConvert::MarkdownToAdf("**new** text")}},
             "",
             "**new** text",
             "new text",
             "",
             MarkdownConvert::MarkdownToAdf("**new** text").dump()};
    }
    CHECK(ReplayKeptEdit(c) == KeptEditEnd::Dropped);
}

TEST_CASE("OfflineQueueServiceRuntime: a kept edit that never arrived is sent once, and one overtaken asks" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    KeptEditCase c = {
        MakeField("status", TrackerFieldFamily::Status), {{"status", {{"id", "3"}}}}, "To Do", "Done", ""};
    KeptEditEnd expected = KeptEditEnd::Sent;
    SUBCASE("the tracker still has the old value") { c.Theirs = "To Do"; }
    SUBCASE("somebody else changed it") {
        c.Theirs = "Blocked";
        expected = KeptEditEnd::Asked;
    }
    SUBCASE("another formatted text than the sent one") {
        c = {MakeField("description"),
             {{"description", MarkdownConvert::MarkdownToAdf("**new** text")}},
             "",
             "**new** text",
             "their text",
             "",
             MarkdownConvert::MarkdownToAdf("their text").dump()};
        expected = KeptEditEnd::Asked;
    }
    SUBCASE("the old labels in another order") {
        c = {MakeField("labels", TrackerFieldFamily::Labels), {{"labels", {"c"}}}, "b, a", "c", "a, b"};
    }
    SUBCASE("a list too long to compare in any order") {
        const std::string tail(64 * 1024, 'x');
        c = {
            MakeField("labels", TrackerFieldFamily::Labels), {{"labels", {"b", "a"}}}, "a", "b, " + tail, tail + ", b"};
        expected = KeptEditEnd::Asked;
    }
    SUBCASE("other labels than the sent ones") {
        c = {MakeField("labels", TrackerFieldFamily::Labels), {{"labels", {"b", "a"}}}, "a", "b, a", "a, c"};
        expected = KeptEditEnd::Asked;
    }
    CHECK(ReplayKeptEdit(c) == expected);
}

TEST_CASE("OfflineQueueServiceRuntime: a cleared text has arrived only when the tracker shows the field empty" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("description")};
    CachedTicket fresh;
    fresh.id = "PROJ-92";
    std::size_t expectedWrites = 1u;
    SUBCASE("the answer leaves the field out") {}
    SUBCASE("the field is there and empty") {
        fresh.fieldValues["description"] = "";
        expectedWrites = 0u;
    }
    deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    {
        const auto killedOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& killed = *killedOwner;
        PendingFieldEditRecord row = KeptRow("PROJ-92", "description", {{"description", nullptr}}, "old text", "");
        row.OriginalRichValue = MarkdownConvert::MarkdownToAdf("old text").dump();
        std::string err;
        REQUIRE(killed.KeepFieldEditRow(row, err) > 0);
    }
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == expectedWrites);
    CHECK(svc.GetPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a kept edit moved to another account during the reread is not dropped" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("summary")};
    SetServerValue(deps, "PROJ-93", "summary", "New");
    std::int64_t id = 0;
    const nlohmann::json payload = {{"summary", "New"}};
    {
        const auto killedOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& killed = *killedOwner;
        std::string err;
        REQUIRE(killed.KeepFieldEditRow(KeptRow("PROJ-93", "summary", payload, "Old", "New"), err) > 0);
        id = deps.CacheImpl->LoadPendingFieldEdits().front().Id;
    }
    bool moved = false;
    deps.BackendImpl->OnFetchIssuesForKeys = [&]() {
        moved = deps.CacheImpl->ReassignPendingRow(SyncQueue::FieldEdits, id, {"Jira", "", payload.dump()},
                                                   {"Jira", "mark-2", payload.dump()}) ||
                moved;
    };
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();
    REQUIRE(moved);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    REQUIRE(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().front().QueuedAccount == "mark-2");
}

TEST_CASE("OfflineQueueServiceRuntime: the newer edit of a kept edit's cell follows it without a question" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("summary")};
    SetServerValue(deps, "PROJ-91", "summary", "First"); // the first edit arrived before the kill
    deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    {
        const auto killedOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& killed = *killedOwner;
        std::string err;
        REQUIRE(killed.KeepFieldEditRow(KeptRow("PROJ-91", "summary", {{"summary", "First"}}, "Old", "First"), err) >
                0);
        PendingFieldEditRecord newer = KeptRow("PROJ-91", "summary", {{"summary", "Second"}}, "First", "");
        newer.HasSentDisplayValue = false;
        REQUIRE(killed.KeepFieldEditRow(newer, err) > 0);
    }
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(svc.GetPendingFieldEdits().empty());
    REQUIRE(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCalls().front().Fields == nlohmann::json{{"summary", "Second"}});
}

TEST_CASE("OfflineQueueServiceRuntime: a kept row is neither sent, listed nor counted while the app lives" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("summary")};
    SetServerValue(deps, "PROJ-92", "summary", "Old");
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto ticket = svc.KeepFieldEditRow(KeptRow("PROJ-92", "summary", {{"summary", "New"}}, "Old", "New"), err);
    REQUIRE(ticket > 0);
    REQUIRE(err.empty());
    REQUIRE(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
    const std::int64_t id = deps.CacheImpl->LoadPendingFieldEdits().front().Id;

    svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    svc.TickOfflineFieldEdits();

    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 0u);
    CHECK(svc.GetPendingFieldEdits().empty());
    CHECK_FALSE(svc.MayHaveQueuedFieldEdit("Jira", "PROJ-92", "summary"));
    REQUIRE(svc.Snapshot() != nullptr); // what the panel, the status bar and the grid draw from
    CHECK(svc.Snapshot()->PendingEdits.empty());
    CHECK(svc.IsFieldEditRowHeld(*deps.CacheImpl, id));
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u); // on disk all the same

    svc.SettleFieldEditRow(ticket);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
    CHECK_FALSE(svc.IsFieldEditRowHeld(*deps.CacheImpl, id));
    svc.SettleFieldEditRow(ticket); // a second time is harmless
}

TEST_CASE("OfflineQueueServiceRuntime: a settled row that could not be deleted is deleted later" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto first = svc.KeepFieldEditRow(KeptRow("PROJ-97", "summary", {{"summary", "New"}}, "Old", "New"), err);
    const auto second = svc.KeepFieldEditRow(KeptRow("PROJ-98", "summary", {{"summary", "New"}}, "Old", "New"), err);
    REQUIRE(first > 0);
    REQUIRE(second > 0);
    SUBCASE("the delete failed; the next settled edit tries again") {
        deps.CacheImpl->DeletePendingFieldEditThrows = true;
        svc.SettleFieldEditRow(first);
        deps.CacheImpl->DeletePendingFieldEditThrows = false;
        CHECK(deps.CacheImpl->LoadPendingFieldEdits().size() == 2u);
        CHECK(svc.GetPendingFieldEdits().empty()); // still held
        svc.SettleFieldEditRow(second);
    }
    SUBCASE("there was no cache; the next load of the view tries again") {
        std::unique_ptr<smatchet_tests::FakeSyncCache> away = std::move(deps.CacheImpl);
        svc.SettleFieldEditRow(first);
        svc.SettleFieldEditRow(second);
        deps.CacheImpl = std::move(away);
        CHECK(deps.CacheImpl->LoadPendingFieldEdits().size() == 2u);
        svc.PublishSnapshot(*deps.CacheImpl);
    }
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: an edit that ended in the queue keeps its place before the newer one" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("summary")};
    SetServerValue(deps, "PROJ-99", "summary", "Old"); // the first request never arrived
    {
        const auto killedOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& killed = *killedOwner;
        std::string err;
        const auto sent =
            killed.KeepFieldEditRow(KeptRow("PROJ-99", "summary", {{"summary", "First"}}, "Old", "First"), err);
        REQUIRE(sent > 0);
        PendingFieldEditRecord newer = KeptRow("PROJ-99", "summary", {{"summary", "Second"}}, "First", "");
        newer.HasSentDisplayValue = false;
        REQUIRE(killed.KeepFieldEditRow(newer, err) > 0);
        const auto queued = killed.QueueFieldEditOffline("PROJ-99", "summary", R"({"summary":"First"})", err,
                                                         std::string(), "Old", true);
        REQUIRE(queued > 0);
        killed.QueueKeptFieldEditRow(sent, queued);
        const auto shown = killed.GetPendingFieldEdits();
        REQUIRE(shown.size() == 1u); // the user sees one queued edit
        CHECK(shown.front().Id < queued);
        CHECK(shown.front().SentDisplayValue == "First");
    }
    const auto left = deps.CacheImpl->LoadPendingFieldEdits();
    REQUIRE(left.size() == 2u);
    CHECK(nlohmann::json::parse(left[0].FieldsPayloadJson) == nlohmann::json{{"summary", "First"}});
    CHECK(nlohmann::json::parse(left[1].FieldsPayloadJson) == nlohmann::json{{"summary", "Second"}});
}

TEST_CASE("OfflineQueueServiceRuntime: the kept row goes when the queued one cannot be replaced") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto kept = svc.KeepFieldEditRow(KeptRow("PROJ-89", "summary", {{"summary", "New"}}, "Old", "New"), err);
    REQUIRE(kept > 0);
    svc.QueueKeptFieldEditRow(kept, 4711); // sent or deleted by the user already
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: a queued row that is being sent is not replaced by the kept one" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    deps.Fields = {MakeField("summary")};
    SetServerValue(deps, "PROJ-88", "summary", "Old");
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto kept = svc.KeepFieldEditRow(KeptRow("PROJ-88", "summary", {{"summary", "New"}}, "Old", "New"), err);
    REQUIRE(kept > 0);
    const auto queued =
        svc.QueueFieldEditOffline("PROJ-88", "summary", R"({"summary":"New"})", err, std::string(), "Old", true);
    REQUIRE(queued > 0);
    std::vector<std::int64_t> whileSending;
    deps.BackendImpl->SetOnUpdateIssueFields([&]() {
        svc.QueueKeptFieldEditRow(kept, queued);
        for (const PendingFieldEditRecord& row : deps.CacheImpl->LoadPendingFieldEdits()) {
            whileSending.push_back(row.Id);
        }
    });
    ReplayQueuedNow(svc);
    CHECK(whileSending == std::vector<std::int64_t>{queued}); // the kept row went, not the one on its way
    ReplayQueuedNow(svc);
    CHECK(deps.BackendImpl->UpdateIssueFieldsCallCount() == 1u);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: settling a kept row never deletes a row of a newer cache") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    const auto kept = svc.KeepFieldEditRow(KeptRow("PROJ-93", "summary", {{"summary", "New"}}, "Old", "New"), err);
    REQUIRE(kept > 0);
    const std::unique_ptr<smatchet_tests::FakeSyncCache> before = std::move(deps.CacheImpl);
    deps.CacheImpl = std::make_unique<smatchet_tests::FakeSyncCache>();
    const auto other = svc.QueueFieldEditOffline("PROJ-94", "summary", R"({"summary":"Mine"})", err, std::string());
    REQUIRE(other == kept); // a new cache counts from the start again

    CHECK(svc.GetPendingFieldEdits().size() == 1u); // the hold is on the other cache's row
    svc.SettleFieldEditRow(kept);
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().size() == 1u);
}

TEST_CASE("OfflineQueueServiceRuntime: a kept row is refused like any queued edit") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    std::string err;
    PendingFieldEditRecord row = KeptRow("PROJ-95", "summary", {{"summary", "New"}}, "Old", "New");
    row.FieldsPayloadJson.clear();
    CHECK(svc.KeepFieldEditRow(row, err) == 0);
    CHECK_FALSE(err.empty());
    CHECK(deps.CacheImpl->LoadPendingFieldEdits().empty());
}

TEST_CASE("OfflineQueueServiceRuntime: resolving a kept edit's conflict forgets the value that was sent") {
    OfflineQueueTestEnvGuard guard;
    FakeOfflineQueueDeps deps;
    {
        const auto killedOwner = smatchet_tests::NewQueueService(deps);
        OfflineQueueService& killed = *killedOwner;
        std::string err;
        REQUIRE(killed.KeepFieldEditRow(KeptRow("PROJ-96", "summary", {{"summary", "New"}}, "Old", "New"), err) > 0);
    }
    const auto svcOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& svc = *svcOwner;
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    svc.ResolveFieldEditConflict(svc.GetPendingFieldEdits().front().Id, "Merged", std::string(), "scalar");
    REQUIRE(svc.GetPendingFieldEdits().size() == 1u);
    CHECK_FALSE(svc.GetPendingFieldEdits().front().HasSentDisplayValue);
    CHECK(svc.GetPendingFieldEdits().front().SentDisplayValue.empty());
}
