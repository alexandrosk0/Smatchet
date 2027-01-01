// PendingActionQueueService bucket-A tests — the pending-action queue (Quality Pillar 6) on the
// in-memory fakes: FakeOfflineQueueDeps (FakeSyncCache + FakeTrackerClient, tasks run inline).
// Routing (offline queues with no request; online sends; a failure the tracker may still accept is
// queued), replay (sent once, the `sending` marker persisted first, a pass stops at a transport
// failure), the exactly-once checks for an interrupted comment, worklogs held for review instead of
// resent, watches retried freely, archiving, and the queue-panel actions. A per-case OfflineQueueTestEnvGuard sets
// read_only_mode=false in a temp config.

#include "../support/FakeOfflineQueueDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"
#include "../support/ScopedTempDir.h"

#include "BackendAuditTrail.h"
#include "CommentDraftKeys.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/ConfigManager.h"
#include "DraftStore.h"
#include "OfflineQueueReplayPolicy.h"
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h"
#include "Persistence/FieldEditAuditSource.h"
#include "Sync/PendingActionQueueService.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using smatchet_tests::FakeOfflineQueueDeps;
using smatchet_tests::OfflineQueueTestEnvGuard;

namespace {

const std::int64_t kQueuedAt = 1700000000;

struct Rig {
    FakeOfflineQueueDeps deps;
    PendingActionQueueService svc{deps};

    Rig() { deps.BackendImpl->EnableCollaboration(true); }

    smatchet_tests::FakeSyncCache& Cache() { return *deps.CacheImpl; }
    smatchet_tests::FakeTrackerClient& Tracker() { return *deps.BackendImpl; }

    // The target a UI click latches: the fake pane's backend and its key.
    PendingActionTarget Target(TrackerConnectivityState connectivity) const {
        PendingActionTarget target;
        target.Backend = deps.BackendImpl;
        target.BackendKey = deps.CacheBackendKey();
        target.Connectivity = connectivity;
        return target;
    }

    std::int64_t QueueComment(const std::string& body, const char* state, const std::string& backendKey = "Jira") {
        return Cache().EnqueuePendingAction(backendKey, PendingActionKindWire(PendingActionKind::CommentAdd), "ABC-1",
                                            smatchet::pendingaction::BuildCommentActionPayload(body, kQueuedAt), state);
    }

    // One replay pass now: the first tick of a fresh service also loads the snapshot.
    void ReplayNow() {
        svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
        svc.RequestSnapshotRefresh();
        svc.Tick();
    }
};

TrackerIssueComment ServerComment(const std::string& body, std::int64_t createdAtSec) {
    TrackerIssueComment c;
    c.Id = "srv";
    c.Author = "Ana";
    c.Body = body;
    c.CreatedAtSec = createdAtSec;
    c.UpdatedAtSec = createdAtSec;
    return c;
}

std::string CommentPayload(const std::string& body) {
    return smatchet::pendingaction::BuildCommentActionPayload(body, kQueuedAt);
}

} // namespace

TEST_CASE("PendingActionQueueService::SubmitOrQueue offline saves the comment with no request") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", CommentPayload("hi"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(r.QueueId > 0);
    CHECK_FALSE(r.QueuedAfterNetworkFailure);
    CHECK(rig.Tracker().AddCommentCalls().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kPending);
    CHECK(rows[0].BackendKey == "Jira");
    CHECK(rows[0].IssueKey == "ABC-1");
    // The UI's view is published by the enqueue itself.
    CHECK(rig.svc.Snapshot()->Pending.size() == 1);
}

TEST_CASE("PendingActionQueueService: the pass after a sent row is due within seconds, after a failure in 30 (#3303)") {
    OfflineQueueTestEnvGuard guard;
    Rig rig;
    REQUIRE(rig.QueueComment("hello", "pending") > 0);
    bool sent = false;
    SUBCASE("sent") { sent = true; }
    SUBCASE("not taken") { rig.Tracker().EnqueueAddCommentResult(TrackerErrorRateLimited("slow down")); }
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().empty() == sent);
    const auto due = rig.svc.NextReplayAtForTest("Jira");
    const auto now = std::chrono::steady_clock::now();
    CHECK(due <= now + std::chrono::seconds(sent ? 6 : 31));
    CHECK(due > now + std::chrono::seconds(sent ? 0 : 20));
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue audits a queued comment under the one who sent it") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    {
        const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
        REQUIRE(rig.svc
                    .SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                                   "ABC-1", CommentPayload("hi"))
                    .K == PendingActionSubmitResult::Kind::Queued);
    }
    REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(10)));
    const std::vector<nlohmann::json> events = BackendAuditTrail::ReadRecentEvents(50).value_or({});
    int rows = 0;
    for (const nlohmann::json& event : events) {
        if (event.value("action", std::string()) == "offline_queue_action") {
            ++rows;
            CHECK(event.value("source", std::string()) == "mcp");
        }
    }
    CHECK(rows == 1);
}

TEST_CASE("PendingActionQueueService sends a comment as the one who wrote it, and a queued one as the replay") {
    class SenderTracker : public smatchet_tests::FakeTrackerClient {
      public:
        std::vector<std::string> Senders;
        TrackerError AddIssueCommentPlain(const TrackerConfig& cfg, const std::string& issueKey,
                                          const std::string& plainText) override {
            Senders.emplace_back(FieldEditAuditSource::Current());
            return FakeTrackerClient::AddIssueCommentPlain(cfg, issueKey, plainText);
        }
    };
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const auto tracker = std::make_shared<SenderTracker>();
    tracker->EnableCollaboration(true);
    rig.deps.BackendImpl = tracker;
    {
        const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
        CHECK(rig.svc
                  .SubmitOrQueue(PendingActionKind::CommentAdd,
                                 rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
                                 CommentPayload("live"))
                  .K == PendingActionSubmitResult::Kind::Sent);
        rig.QueueComment("queued", PendingActionState::kPending);
        rig.ReplayNow();
    }
    CHECK(tracker->Senders == std::vector<std::string>{"mcp", "replay"});
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue online sends once and queues nothing") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        CommentPayload("hello"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Sent);
    REQUIRE(rig.Tracker().AddCommentCalls().size() == 1);
    CHECK(rig.Tracker().AddCommentCalls()[0].Body == "hello");
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.deps.DeferredLiveNotifyCalls == 1);
}

TEST_CASE("PendingActionQueueService: a live send credits the tracker it went to, not the focused one (#3303)") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const PendingActionTarget target = rig.Target(TrackerConnectivityState::AuthenticatedReachable);
    rig.deps.CacheBackendKeyImpl = "Jira@focused-now"; // the focus moved after the click
    REQUIRE(rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, target, "ABC-1", CommentPayload("hello")).K ==
            PendingActionSubmitResult::Kind::Sent);
    CHECK(rig.deps.AnsweredTrackers == std::vector<std::string>{target.BackendKey});
}

TEST_CASE("PendingActionQueueService: a quit ends a pass after the row being sent (#3303)") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    REQUIRE(rig.QueueComment("first", "pending") > 0);
    REQUIRE(rig.QueueComment("second", "pending") > 0);
    rig.Tracker().OnAddComment = [&rig]() { rig.deps.ShuttingDownImpl = true; };
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1u);
    const std::vector<PendingActionRecord> left = rig.Cache().LoadPendingActions();
    REQUIRE(left.size() == 1u);
    CHECK(left[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue queues a send that may have landed as ambiguous") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorTransport("operation timed out"));
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        CommentPayload("maybe"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(r.QueuedAfterNetworkFailure);
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kAmbiguous);
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue flags a worklog that may have landed for review") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().EnqueueAddWorklogResult(TrackerErrorTransport("operation timed out"));
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::WorklogAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        "{\"timeSpent\":\"2h\"}");
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(r.NeedsReview); // replay never resends it, so the caller must not promise it will be logged
    // A comment in the same state is checked against the tracker and resent if missing: no review.
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorTransport("operation timed out"));
    const PendingActionSubmitResult c = rig.svc.SubmitOrQueue(
        PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        CommentPayload("maybe"));
    CHECK(c.K == PendingActionSubmitResult::Kind::Queued);
    CHECK_FALSE(c.NeedsReview);
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue queues a rate-limited send as pending") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorRateLimited("slow down"));
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        CommentPayload("later"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kPending);
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue reports a rejection and queues nothing") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorInvalidRequest("Comment body is too long", 400));
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        CommentPayload("x"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
    CHECK(r.Error == "Comment body is too long");
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue offline never queues for a backend without collaboration") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().EnableCollaboration(false); // replay could never send it, so it must not wait in the queue
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::WatchAdd, rig.Target(TrackerConnectivityState::TransportDown), "ABC-1",
                              smatchet::pendingaction::kWatchActionPayload);
    CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
    CHECK_FALSE(r.Error.empty());
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue refuses a worklog or a watch the tracker cannot take (#2886)") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().SetSupportsWorklog(false);
    rig.Tracker().SetSupportsWatch(false);
    PendingActionKind kind = PendingActionKind::WorklogAdd;
    std::string payload = R"({"timeSpent":"1h"})";
    std::string named = "worklog";
    SUBCASE("worklog") {}
    SUBCASE("watch") {
        kind = PendingActionKind::WatchAdd;
        payload = smatchet::pendingaction::kWatchActionPayload;
        named = "watch";
    }
    for (const TrackerConnectivityState state :
         {TrackerConnectivityState::TransportDown, TrackerConnectivityState::AuthenticatedReachable}) {
        const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(kind, rig.Target(state), "ABC-1", payload);
        CHECK(r.K == PendingActionSubmitResult::Kind::Failed); // never "saved": no replay could send it
        CHECK(r.Error.find(named) != std::string::npos);
    }
    CHECK(rig.Cache().LoadPendingActions().empty());
    // A comment has its own support flag: the tracker still takes it.
    CHECK(rig.svc
              .SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                             "ABC-1", CommentPayload("x"))
              .K == PendingActionSubmitResult::Kind::Queued);
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue uses the latched target, not the focused pane") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    // The user acted on another pane's tracker; focus (the deps) has since moved to "Jira".
    const std::shared_ptr<smatchet_tests::FakeTrackerClient> other =
        std::make_shared<smatchet_tests::FakeTrackerClient>();
    other->EnableCollaboration(true);
    PendingActionTarget target;
    target.Backend = other;
    target.BackendKey = "Plane";
    target.Connectivity = TrackerConnectivityState::AuthenticatedReachable;
    const PendingActionSubmitResult sent =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, target, "PL-1", CommentPayload("to plane"));
    CHECK(sent.K == PendingActionSubmitResult::Kind::Sent);
    CHECK(other->AddCommentCalls().size() == 1);
    CHECK(rig.Tracker().AddCommentCalls().empty());

    target.Connectivity = TrackerConnectivityState::TransportDown;
    const PendingActionSubmitResult queued = rig.svc.SubmitOrQueue(PendingActionKind::WatchAdd, target, "PL-1",
                                                                   smatchet::pendingaction::kWatchActionPayload);
    CHECK(queued.K == PendingActionSubmitResult::Kind::Queued);
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].BackendKey == "Plane"); // replays only when that backend's pane is the one ticking
    CHECK(rig.Tracker().AddWatcherCalls().empty());
    CHECK(other->AddWatcherCalls().empty());
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue never queues a row with no backend namespace") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    PendingActionTarget target = rig.Target(TrackerConnectivityState::TransportDown);
    target.BackendKey.clear(); // replay could never pick it up
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, target, "ABC-1", CommentPayload("x"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
    CHECK_FALSE(r.Error.empty());
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue honours the Read-only preference") {
    OfflineQueueTestEnvGuard env;
    {
        std::ofstream f(ConfigManager::GetUserDataDirectory() + "smatchet_config.json",
                        std::ios::binary | std::ios::trunc);
        f << "{\"read_only_mode\":true}";
    }
    ConfigManager::InvalidateCache();
    Rig rig;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", CommentPayload("x"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.Tracker().AddCommentCalls().empty());
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue reports a local database failure") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Cache().EnqueuePendingActionThrows = true;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", CommentPayload("x"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
    CHECK_FALSE(r.Error.empty());
}

TEST_CASE("PendingActionQueueService replay sends a queued comment once, marking it sending first") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("queued offline", PendingActionState::kPending);
    rig.ReplayNow();
    REQUIRE(rig.Tracker().AddCommentCalls().size() == 1);
    CHECK(rig.Tracker().AddCommentCalls()[0].Body == "queued offline");
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.svc.Snapshot()->Pending.empty());
    const auto history = rig.Cache().PendingActionStateHistory();
    REQUIRE_FALSE(history.empty());
    CHECK(history.front().first == id);
    CHECK(history.front().second == PendingActionState::kSending);
    // Nothing left: further ticks send nothing.
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
}

TEST_CASE("PendingActionQueueService replay (#2871): a tracker switch during the tick never sends the old tracker's "
          "comment to the new one") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("for the old tracker", PendingActionState::kPending);
    rig.svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    rig.svc.RequestSnapshotRefresh();

    const std::shared_ptr<smatchet_tests::FakeTrackerClient> oldTracker = rig.deps.BackendImpl;
    const std::shared_ptr<smatchet_tests::FakeTrackerClient> newTracker =
        std::make_shared<smatchet_tests::FakeTrackerClient>();
    newTracker->EnableCollaboration(true);
    rig.deps.OnBackendKeyRead = [&rig, newTracker]() { rig.deps.BackendImpl = newTracker; };
    rig.svc.Tick();

    CHECK(oldTracker->AddCommentCalls().size() == 1u);
    CHECK(newTracker->AddCommentCalls().empty());
}

TEST_CASE("PendingActionQueueService replay retires an ambiguous comment already on the tracker, with no POST") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("Fixed in *v2*", PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("Fixed in _v2_", kQueuedAt + 2)});
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 1);
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.Cache().LoadDeadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService replay posts an ambiguous comment the tracker does not have, exactly once") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("not there yet", PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("something else", kQueuedAt + 2)});
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService replay treats a row left `sending` as possibly sent") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("interrupted", PendingActionState::kSending);
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("interrupted", kQueuedAt)});
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService replay archives a rejected comment") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("rejected", PendingActionState::kPending);
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorInvalidRequest("Issue is closed", 400));
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().empty());
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].Row.Id == id);
    CHECK(dead[0].TerminalReason == "replay_rejected");
    CHECK(dead[0].Row.LastError == "Issue is closed");
    CHECK(rig.svc.Snapshot()->Dead.size() == 1);
}

TEST_CASE("PendingActionQueueService a comment whose lookup was unreadable is queued and tried again up to the cap") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    TrackerError unread = TrackerErrorParse("the answer is not JSON");
    unread.RequestNotSent = true;
    rig.Tracker().EnqueueAddCommentResult(unread);
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        CommentPayload("x"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    for (int attempt = 1; attempt < OfflineQueueReplayPolicy::kMaxReplayAttempts; ++attempt) {
        rig.Tracker().EnqueueAddCommentResult(unread);
        rig.ReplayNow();
        const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].State == PendingActionState::kPending);
        CHECK(rows[0].Attempts == attempt);
    }
    rig.Tracker().EnqueueAddCommentResult(unread);
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.Cache().LoadDeadPendingActions().size() == 1);
}

TEST_CASE("PendingActionQueueService replay keeps an ambiguous comment ambiguous when the check fails") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("maybe posted", PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueCommentsError(TrackerErrorServer("Service Unavailable", 503));
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty()); // never resent blind
    CHECK(rig.Cache().LoadDeadPendingActions().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].Id == id);
    CHECK(rows[0].State == PendingActionState::kAmbiguous);
    CHECK(rows[0].Attempts == 1);
}

TEST_CASE("PendingActionQueueService a comment whose project is not known yet: refused live, kept by replay") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    TrackerError unknown = TrackerErrorInvalidRequest("Open a view that names it");
    unknown.RequestNotSent = true;
    unknown.WaitsForSetup = true;
    SUBCASE("live: the user reads why, nothing is queued") {
        rig.Tracker().EnqueueAddCommentResult(unknown);
        const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
            PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
            CommentPayload("x"));
        CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
        CHECK(r.Error == "Open a view that names it");
        CHECK(rig.Cache().LoadPendingActions().empty());
    }
    SUBCASE("replay: no pass spends an attempt or archives it") {
        const char* state = PendingActionState::kPending;
        SUBCASE("pending") {}
        SUBCASE("ambiguous") {
            state = PendingActionState::kAmbiguous;
            rig.Tracker().SetIssueCommentsError(unknown);
        }
        rig.QueueComment("x", state);
        for (int pass = 0; pass < OfflineQueueReplayPolicy::kMaxReplayAttempts + 1; ++pass) {
            rig.Tracker().EnqueueAddCommentResult(unknown);
            rig.ReplayNow();
        }
        CHECK(rig.Cache().LoadDeadPendingActions().empty());
        const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].State == state);
        CHECK(rows[0].Attempts == 0);
        CHECK(rows[0].LastError == "Open a view that names it");
        BackendAuditTrail::AppendResult("audit_probe", "test", "ABC-1", "probe", true, std::string());
        REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(10)));
        std::ifstream in(BackendAuditTrail::GetAuditFilePath(), std::ios::binary);
        const std::string audit((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        REQUIRE(audit.find("audit_probe") != std::string::npos);
        CHECK(audit.find("offline_replay_action") == std::string::npos);
    }
}

TEST_CASE("PendingActionQueueService replay archives an ambiguous comment whose issue is gone") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("orphaned", PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueCommentsError(TrackerErrorNotFound("Issue does not exist"));
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    CHECK(rig.Cache().LoadPendingActions().empty());
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].TerminalReason == "replay_rejected");
    CHECK(dead[0].Row.State == PendingActionState::kAmbiguous); // still unknown whether it landed
}

TEST_CASE("PendingActionQueueService replay archives a rejected send in its pre-send state, not `sending`") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id =
        rig.Cache().EnqueuePendingAction("Jira", PendingActionKindWire(PendingActionKind::WorklogAdd), "ABC-1",
                                         "{\"timeSpent\":\"1h\"}", PendingActionState::kPending);
    rig.Tracker().EnqueueAddWorklogResult(TrackerErrorInvalidRequest("Issue is closed", 400));
    rig.ReplayNow();
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].Row.Id == id);
    // A Retry restores from this state: `sending` would turn a refused worklog into "Sent, but the
    // response was lost".
    CHECK(dead[0].Row.State == PendingActionState::kPending);
}

TEST_CASE("PendingActionQueueService keeps a rejected send live when its claim cannot be released") {
    // Archiving the row while it still reads `sending` would make a restore treat a refused worklog as
    // possibly sent. If the release fails, the row stays in the queue for the next pass instead.
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id =
        rig.Cache().EnqueuePendingAction("Jira", PendingActionKindWire(PendingActionKind::WorklogAdd), "ABC-1",
                                         "{\"timeSpent\":\"1h\"}", PendingActionState::kPending);
    rig.Tracker().EnqueueAddWorklogResult(TrackerErrorInvalidRequest("Issue is closed", 400));
    rig.Cache().UpdatePendingActionThrowsForState = PendingActionState::kPending;
    rig.ReplayNow();
    CHECK(rig.Cache().LoadDeadPendingActions().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].Id == id);
}

TEST_CASE("PendingActionQueueService replay archives a comment at the attempt cap") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("flaky", PendingActionState::kPending);
    rig.Cache().UpdatePendingAction(id, PendingActionState::kPending, OfflineQueueReplayPolicy::kMaxReplayAttempts - 1,
                                    "earlier failure");
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorRateLimited("slow down"));
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().empty());
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].TerminalReason == "max_attempts");
    CHECK(dead[0].Row.Attempts == OfflineQueueReplayPolicy::kMaxReplayAttempts);
}

TEST_CASE("PendingActionQueueService replay stops at the first transport failure") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t first = rig.QueueComment("first", PendingActionState::kPending);
    const std::int64_t second = rig.QueueComment("second", PendingActionState::kPending);
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorTransport("connection refused"));
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].Id == first);
    CHECK(rows[0].State == PendingActionState::kAmbiguous);
    CHECK(rows[0].Attempts == 1);
    CHECK(rows[1].Id == second);
    CHECK(rows[1].State == PendingActionState::kPending);
    CHECK(rows[1].Attempts == 0); // untouched: the tracker was unreachable
}

TEST_CASE("PendingActionQueueService replay archives a cancelled comment and ends the pass") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t first = rig.QueueComment("first", PendingActionState::kPending);
    const std::int64_t second = rig.QueueComment("second", PendingActionState::kPending);
    TrackerError cancelled;
    cancelled.Kind = TrackerErrorKind::Cancelled;
    cancelled.Detail = "Cancelled.";
    rig.Tracker().EnqueueAddCommentResult(cancelled);
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].Id == second);
    CHECK(rows[0].Attempts == 0);
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].Row.Id == first);
    CHECK(dead[0].TerminalReason == "replay_rejected");
}

TEST_CASE("PendingActionQueueService replay spends no attempt on a cancelled check and ends the pass") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t first = rig.QueueComment("maybe posted", PendingActionState::kAmbiguous);
    rig.QueueComment("second", PendingActionState::kPending);
    TrackerError cancelled;
    cancelled.Kind = TrackerErrorKind::Cancelled;
    cancelled.Detail = "Cancelled.";
    rig.Tracker().SetIssueCommentsError(cancelled);
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].Id == first);
    CHECK(rows[0].State == PendingActionState::kAmbiguous);
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService replay keeps a comment and archives an unknown kind when the tracker has no "
          "collaboration support") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.deps.BackendImpl->EnableCollaboration(false);
    rig.QueueComment("waiting", PendingActionState::kPending);
    rig.Cache().EnqueuePendingAction("Jira", "made_up_kind", "ABC-1", "{}", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().size() == 1);
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].TerminalReason == "unknown_kind");
}

TEST_CASE("PendingActionQueueService replay archives a worklog and a watch the tracker can never take (#2886)") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().SetSupportsWorklog(false);
    rig.Tracker().SetSupportsWatch(false);
    for (const PendingActionKind kind : {PendingActionKind::WorklogAdd, PendingActionKind::WatchAdd}) {
        rig.Cache().EnqueuePendingAction("Jira", PendingActionKindWire(kind), "ABC-1", "{}",
                                         PendingActionState::kPending); // queued before the check existed
    }
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().empty());
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 2u);
    CHECK(dead[0].TerminalReason == "unsupported_action");
    CHECK(dead[1].TerminalReason == "unsupported_action");
}

TEST_CASE("PendingActionQueueService replay never resends an interrupted worklog; it asks for review") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id =
        rig.Cache().EnqueuePendingAction("Jira", PendingActionKindWire(PendingActionKind::WorklogAdd), "ABC-1",
                                         "{\"timeSpent\":\"1h\"}", PendingActionState::kAmbiguous);
    rig.ReplayNow();
    std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kNeedsReview);
    CHECK_FALSE(rows[0].LastError.empty());
    // Needs-review rows are not replayed; "Send again" re-queues it as pending with attempts reset.
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kNeedsReview);
    rig.svc.SendAgain(id);
    rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kPending);
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService replay never sends a comment discarded after the pass loaded it") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("keep", PendingActionState::kPending);
    const std::int64_t drop = rig.QueueComment("drop", PendingActionState::kPending);
    // Load the snapshot with replay held back, so the next load is the replay pass's own.
    rig.svc.PushReplayTimersForward("Jira", std::chrono::steady_clock::now() + std::chrono::hours(1));
    rig.svc.RequestSnapshotRefresh();
    rig.svc.Tick();
    REQUIRE(rig.Tracker().AddCommentCalls().empty());
    // The user discards `drop` after the pass copied the rows and before it reaches that row.
    rig.Cache().RunAfterNextLoadPendingActions([&rig, drop]() { rig.svc.Discard({drop}); });
    rig.svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    rig.svc.Tick();
    REQUIRE(rig.Tracker().AddCommentCalls().size() == 1);
    CHECK(rig.Tracker().AddCommentCalls()[0].Body == "keep");
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.svc.Snapshot()->Pending.empty());
}

TEST_CASE("PendingActionQueueService::SendAgain leaves a row that does not need review on its own path") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("maybe landed", PendingActionState::kAmbiguous);
    rig.Cache().UpdatePendingAction(id, PendingActionState::kAmbiguous, 2, "response lost");
    rig.svc.SendAgain(id);
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kAmbiguous);
    CHECK(rows[0].Attempts == 2);
    // Replay still checks the tracker first, so a comment that did land is not posted twice.
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("maybe landed", kQueuedAt + 1)});
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 1);
    CHECK(rig.Cache().LoadPendingActions().empty());
}

smatchet::pendingaction::WorklogActionPayload SampleWorklog() {
    smatchet::pendingaction::WorklogActionPayload w;
    w.TimeSpent = "1h 30m";
    w.TimeRemaining = "2h";
    w.AdjustEstimate = "new";
    w.Description = "Pairing on the \"offline\" fix";
    w.Started = "2026-09-27T10:00:00.000+0200";
    return w;
}

TEST_CASE("PendingActionQueueService::SubmitOrQueue sends a worklog online with every field") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::WorklogAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        smatchet::pendingaction::BuildWorklogActionPayload(SampleWorklog()));
    CHECK(r.K == PendingActionSubmitResult::Kind::Sent);
    REQUIRE(rig.Tracker().AddWorklogCalls().size() == 1);
    const smatchet_tests::FakeTrackerClient::AddWorklogCall& call = rig.Tracker().AddWorklogCalls()[0];
    CHECK(call.IssueKey == "ABC-1");
    CHECK(call.TimeSpent == "1h 30m");
    CHECK(call.TimeRemaining == "2h");
    CHECK(call.AdjustEstimate == "new");
    CHECK(call.Description == "Pairing on the \"offline\" fix");
    CHECK(call.Started == "2026-09-27T10:00:00.000+0200");
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService a worklog queued offline is logged once on replay") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::WorklogAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", smatchet::pendingaction::BuildWorklogActionPayload(SampleWorklog()));
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(rig.Tracker().AddWorklogCalls().empty());
    rig.ReplayNow();
    REQUIRE(rig.Tracker().AddWorklogCalls().size() == 1);
    CHECK(rig.Tracker().AddWorklogCalls()[0].TimeSpent == "1h 30m");
    CHECK(rig.Cache().LoadPendingActions().empty());
    rig.ReplayNow();
    CHECK(rig.Tracker().AddWorklogCalls().size() == 1);
}

TEST_CASE("PendingActionQueueService a worklog send that may have landed is held for review, never resent") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().EnqueueAddWorklogResult(TrackerErrorTransport("operation timed out"));
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::WorklogAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        smatchet::pendingaction::BuildWorklogActionPayload(SampleWorklog()));
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kAmbiguous);
    rig.ReplayNow();
    rig.ReplayNow();
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kNeedsReview);
    CHECK(rig.Tracker().AddWorklogCalls().size() == 1); // only the original attempt
}

TEST_CASE("PendingActionQueueService a watch queued offline is applied on replay") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::WatchAdd, rig.Target(TrackerConnectivityState::TransportDown), "ABC-1",
                              smatchet::pendingaction::kWatchActionPayload);
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(rig.Tracker().AddWatcherCalls().empty());
    rig.ReplayNow();
    REQUIRE(rig.Tracker().AddWatcherCalls().size() == 1);
    CHECK(rig.Tracker().AddWatcherCalls()[0] == "ABC-1");
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService a failed watch is retried as pending — watching twice is harmless") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.Tracker().EnqueueAddWatcherResult(TrackerErrorTransport("operation timed out"));
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::WatchAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable),
                              "ABC-1", smatchet::pendingaction::kWatchActionPayload);
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().AddWatcherCalls().size() == 2); // resent without a check
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService a Linear comment queued by team key waits when the API key changed" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    smatchet_tests::RememberTwoLinearUsers();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    Rig rig;
    rig.deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    PendingActionTarget target = rig.Target(TrackerConnectivityState::TransportDown);
    target.BackendKey = rig.deps.CacheBackendKeyImpl;
    REQUIRE(rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, target, "ENG-1", CommentPayload("hello")).K ==
            PendingActionSubmitResult::Kind::Queued);

    cfg.LinearApiKey = "lin_api_second_user";
    ConfigManager::Save(cfg);
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1u);
    const PendingActionRecord held = rig.Cache().LoadPendingActions()[0];
    CHECK(held.State == PendingActionState::kPending);
    CHECK(held.Attempts == 0);
    CHECK(held.LastError.find("API key") != std::string::npos);

    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1u);
    CHECK(rig.Cache().LoadPendingActions().empty());
}

namespace {

// A tracker on which the user switches to another Linear account while a comment is being sent.
void SwitchLinearKey(const std::string& apiKey) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = apiKey;
    ConfigManager::Save(cfg);
}

} // namespace

TEST_CASE("PendingActionQueueService a comment queued after a failed send belongs to the account it was sent with" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    smatchet_tests::RememberTwoLinearUsers();
    SwitchLinearKey("lin_api_first_user");
    Rig rig;
    rig.deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    rig.Tracker().OnAddComment = [] { SwitchLinearKey("lin_api_second_user"); };
    TrackerError lost = TrackerErrorTransport("timeout");
    lost.RequestNotSent = true;
    rig.Tracker().EnqueueAddCommentResult(lost);
    REQUIRE(rig.svc
                .SubmitOrQueue(PendingActionKind::CommentAdd,
                               rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ENG-1",
                               CommentPayload("hello"))
                .K == PendingActionSubmitResult::Kind::Queued);
    rig.Tracker().OnAddComment = nullptr;
    rig.ReplayNow(); // now on the second account
    CHECK(rig.Tracker().AddCommentCalls().size() == 1u);
    SwitchLinearKey("lin_api_first_user");
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 2u);
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService a comment written for another account is kept for it, not sent" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    smatchet_tests::RememberTwoLinearUsers();
    SwitchLinearKey("lin_api_first_user");
    Rig rig;
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    rig.deps.CacheBackendKeyImpl = key;
    PendingActionTarget target = rig.Target(TrackerConnectivityState::AuthenticatedReachable);
    target.BackendKey = key;
    target.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), key);
    SwitchLinearKey("lin_api_second_user"); // before the worker starts
    const PendingActionSubmitResult held =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, target, "ENG-1", CommentPayload("hello"));
    CHECK(held.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(held.HeldForAccount); // the toast names the reason
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    SwitchLinearKey("lin_api_first_user");
    rig.ReplayNow();
    REQUIRE(rig.Tracker().AddCommentCalls().size() == 1u);
    CHECK(rig.Tracker().AddCommentCalls()[0].LinearApiKey == "lin_api_first_user");

    SwitchLinearKey("lin_api_second_user"); // a comment that waits for its file says so too
    PendingAttachmentRef file;
    file.StagedId = "staged-1";
    file.FileName = "log.txt";
    const PendingActionSubmitResult withFile =
        rig.svc.SubmitOrQueueCommentWithAttachments(target, "ENG-2", "see the log", {file}, nullptr);
    CHECK(withFile.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(withFile.HeldForAccount);
}

TEST_CASE("PendingActionQueueService a GitHub action while the settings name another place" *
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
    useGitHub("https://git.example.com/api/v3", "one");
    Rig rig;
    PendingActionTarget target = rig.Target(TrackerConnectivityState::AuthenticatedReachable);
    target.BackendKey = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    rig.deps.CacheBackendKeyImpl = target.BackendKey;
    const auto comment = [&]() {
        return rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, target, "octo/one#7", CommentPayload("hello"));
    };
    const auto watch = [&]() {
        return rig.svc.SubmitOrQueue(PendingActionKind::WatchAdd, target, "octo/one#7",
                                     smatchet::pendingaction::kWatchActionPayload);
    };

    SUBCASE("another repository of the same server: sent, because the key names the repository") {
        useGitHub("https://git.example.com/api/v3", "two");
        CHECK(comment().K == PendingActionSubmitResult::Kind::Sent);
        CHECK(watch().K == PendingActionSubmitResult::Kind::Sent);
        CHECK(rig.Cache().LoadPendingActions().empty());
    }
    SUBCASE("another server: kept for the one it was made for") {
        useGitHub("https://api.github.com", "one");
        for (const PendingActionSubmitResult& held : {comment(), watch()}) {
            CHECK(held.K == PendingActionSubmitResult::Kind::Queued);
            CHECK(held.HeldForSite);
            CHECK_FALSE(held.HeldForAccount);
        }
        PendingAttachmentRef file; // a comment that waits for its file says so too
        file.StagedId = "staged-1";
        file.FileName = "log.txt";
        CHECK(rig.svc.SubmitOrQueueCommentWithAttachments(target, "octo/one#7", "see the log", {file}, nullptr)
                  .HeldForSite);
        rig.ReplayNow();
        CHECK(rig.Tracker().AddCommentCalls().empty());
        CHECK(rig.Tracker().AddWatcherCalls().empty());
        useGitHub("https://git.example.com/api/v3", "one");
        rig.ReplayNow();
        CHECK(rig.Tracker().AddWatcherCalls().size() == 1u);
        CHECK_FALSE(rig.Tracker().AddCommentCalls().empty());
    }
}

TEST_CASE("PendingActionQueueService an account switch during the already-posted check sends nothing" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    smatchet_tests::RememberTwoLinearUsers();
    SwitchLinearKey("lin_api_first_user");
    Rig rig;
    const TrackerConfig cfg = ConfigManager::Load();
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    rig.deps.CacheBackendKeyImpl = key;
    rig.Cache().EnqueuePendingAction(key, PendingActionKindWire(PendingActionKind::CommentAdd), "ENG-1",
                                     smatchet::pendingaction::WithQueuedAccount(
                                         CommentPayload("hello"), smatchet::cache_keys::QueuedAccountMark(cfg, key)),
                                     PendingActionState::kAmbiguous);
    rig.Tracker().OnRereadBySync = [] { SwitchLinearKey("lin_api_second_user"); };
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1u);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kAmbiguous);
    CHECK(rig.Cache().LoadPendingActions()[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService replay checks the account for each row and sends with the one it checked" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard env;
    smatchet_tests::RememberTwoLinearUsers();
    SwitchLinearKey("lin_api_first_user");
    Rig rig;
    rig.deps.CacheBackendKeyImpl = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    const auto queue = [&rig](const char* body) {
        REQUIRE(rig.svc
                    .SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                                   "ENG-1", CommentPayload(body))
                    .K == PendingActionSubmitResult::Kind::Queued);
    };
    REQUIRE(ConfigManager::RememberLinearAccount(
        smatchet_tests::KnownLinearAccount("lin_api_first_user_renewed", "org-1", "user-1")));
    queue("first");
    queue("second");
    // The switch lands while the first row is being sent.
    SUBCASE("a new API key of the same user sends the rest") {
        rig.Tracker().OnAddComment = [] { SwitchLinearKey("lin_api_first_user_renewed"); };
        rig.ReplayNow();
        REQUIRE(rig.Tracker().AddCommentCalls().size() == 2u);
        CHECK(rig.Tracker().AddCommentCalls()[1].Body == "second");
        CHECK(rig.Tracker().AddCommentCalls()[1].LinearApiKey == "lin_api_first_user_renewed");
    }
    SUBCASE("another user sends none of it") {
        rig.Tracker().OnAddComment = [] { SwitchLinearKey("lin_api_second_user"); };
        rig.ReplayNow();
        REQUIRE(rig.Tracker().AddCommentCalls().size() == 1u);
        REQUIRE(rig.Cache().LoadPendingActions().size() == 1u);
        CHECK(rig.Cache().LoadPendingActions()[0].Attempts == 0);
    }
    CHECK(rig.Tracker().AddCommentCalls()[0].Body == "first");
    CHECK(rig.Tracker().AddCommentCalls()[0].LinearApiKey == "lin_api_first_user");
}

TEST_CASE("PendingActionQueueService replay leaves another backend's rows queued") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("for plane", PendingActionState::kPending, "Plane");
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    CHECK(rig.Cache().LoadPendingActions().size() == 1);
}

TEST_CASE("PendingActionQueueService replay recovers after a failed launch") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("after launch failure", PendingActionState::kPending);
    rig.ReplayNow(); // loads the snapshot and sends — reset to test a failing launch on a fresh row
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
    rig.QueueComment("second", PendingActionState::kPending);
    rig.svc.RequestSnapshotRefresh();
    rig.svc.Tick(); // reload the snapshot so the new row is visible
    const std::function<void(std::function<void()>)> inlineRunner = rig.deps.BackgroundTaskRunner;
    rig.deps.BackgroundTaskRunner = [](std::function<void()>) { throw std::runtime_error("no threads"); };
    rig.svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    CHECK_NOTHROW(rig.svc.Tick());
    rig.deps.BackgroundTaskRunner = inlineRunner;
    rig.svc.RestartReplayTimersNow(std::chrono::steady_clock::now());
    rig.svc.Tick(); // the in-flight latch was released: this pass runs
    CHECK(rig.Tracker().AddCommentCalls().size() == 2);
}

TEST_CASE("PendingActionQueueService queue-panel actions: discard, restore and delete") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t keep = rig.QueueComment("keep", PendingActionState::kPending);
    const std::int64_t drop = rig.QueueComment("drop", PendingActionState::kPending);
    rig.svc.Discard({drop});
    std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].Id == keep);
    CHECK(rig.svc.Snapshot()->Pending.size() == 1);

    rig.Cache().UpdatePendingAction(keep, PendingActionState::kAmbiguous, 3, "timeout");
    rig.Cache().ArchivePendingAction(keep, "max_attempts", std::string());
    rig.svc.RestoreDead({keep});
    rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kAmbiguous); // still checked before it is resent
    CHECK(rows[0].Attempts == 0);
    CHECK(rig.Cache().LoadDeadPendingActions().empty());

    rig.Cache().ArchivePendingAction(rows[0].Id, "replay_rejected", "closed");
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    rig.svc.DeleteDead({dead[0].DeadId});
    CHECK(rig.Cache().LoadDeadPendingActions().empty());
    CHECK(rig.svc.Snapshot()->Dead.empty());
}

// --- cache.recreate gate: an enqueue in the withdraw window fails loudly, with a message that says why ---------------

TEST_CASE("an action queued while the cache is being recreated fails with a 'being recreated' message") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.deps.CacheImpl.reset(); // the withdraw: no cache until the fresh one is published
    rig.deps.CacheRecreatingImpl = true;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", CommentPayload("hi"));
    CHECK(r.K != PendingActionSubmitResult::Kind::Queued);
    CHECK(r.QueueId == 0);
    CHECK(r.Error.find("being recreated") != std::string::npos);
    CHECK(r.Error.find("Retry in a moment") != std::string::npos);
}

TEST_CASE("an action queued with no cache and no recreate in progress keeps the 'unavailable' message") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.deps.CacheImpl.reset();
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", CommentPayload("hi"));
    CHECK(r.QueueId == 0);
    CHECK(r.Error.find("unavailable") != std::string::npos);
    CHECK(r.Error.find("being recreated") == std::string::npos);
}

TEST_CASE("an action queued during the early recreate window (cache still present) fails and writes nothing") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.deps.CacheRecreatingImpl = true; // the gate is up before the cache is withdrawn; the cache is still there
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", CommentPayload("hi"));
    CHECK(r.K != PendingActionSubmitResult::Kind::Queued);
    CHECK(r.QueueId == 0);
    CHECK(r.Error.find("being recreated") != std::string::npos);
    CHECK(r.Error.find("Retry in a moment") != std::string::npos);
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("an action refused by an enqueue block names the reason and writes nothing") {
    using smatchet::persistence::CacheEnqueueBlock;
    struct Case {
        CacheEnqueueBlock Block;
        const char* Expect;
    };
    const Case cases[] = {{CacheEnqueueBlock::Opening, "still opening"},
                          {CacheEnqueueBlock::SessionOnly, "could not be opened"}};
    for (const Case& c : cases) {
        OfflineQueueTestEnvGuard env;
        Rig rig;
        rig.deps.EnqueueBlockImpl = c.Block;
        const PendingActionSubmitResult r =
            rig.svc.SubmitOrQueue(PendingActionKind::CommentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                                  "ABC-1", CommentPayload("hi"));
        CHECK(r.K != PendingActionSubmitResult::Kind::Queued);
        CHECK(r.QueueId == 0);
        CHECK(r.Error.find(c.Expect) != std::string::npos);
        CHECK(rig.Cache().LoadPendingActions().empty());
    }
}

TEST_CASE("PendingActionQueueService replay leaves a row another process is sending right now alone") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("being sent elsewhere", PendingActionState::kPending);
    rig.Cache().InjectForeignClaim(id, 10); // claimed 10 s ago: well inside the lease
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 0); // not even checked: it is not ours to touch
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kSending);
}

TEST_CASE("PendingActionQueueService replay takes over a foreign claim once its lease ran out, checking the tracker") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("sender died", PendingActionState::kPending);
    rig.Cache().InjectForeignClaim(id, 100000); // far older than any lease
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("something else", kQueuedAt + 2)});
    rig.ReplayNow();
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 1); // possibly sent: checked before any resend
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);  // and not found on the tracker, so sent exactly once
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService replay: of two passes that read the same expired claim, only the winner checks or "
          "sends") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("raced", PendingActionState::kPending);
    rig.Cache().InjectForeignClaim(id, 100000); // expired
    const std::int64_t staleClaim = rig.Cache().LoadPendingActions()[0].ClaimedAtEpochSec;
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("something else", kQueuedAt + 2)});
    // The other process wins the take-over between this pass's load and its own take-over.
    // (The first load after the hook is armed is the snapshot refresh; the replay pass's own load is the second.)
    rig.Cache().RunAfterNextLoadPendingActions([&]() {
        rig.Cache().RunAfterNextLoadPendingActions(
            [&]() { REQUIRE(rig.Cache().TakeOverPendingActionClaim(id, staleClaim, 1, "winner")); });
    });
    rig.ReplayNow();
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 0); // this pass lost: no tracker check, no write
    CHECK(rig.Tracker().AddCommentCalls().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kSending); // the winner's live claim stands, untouched
    CHECK(rows[0].LastError == "winner");
}

TEST_CASE("PendingActionQueueService replay: an ambiguous comment another process claims first is neither checked nor "
          "written") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("raced", PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueCommentsError(TrackerErrorTransport("connection reset")); // a check would fail and write
    // The other process claims the row between this pass's load (the second one) and its own claim.
    rig.Cache().RunAfterNextLoadPendingActions(
        [&]() { rig.Cache().RunAfterNextLoadPendingActions([&]() { rig.Cache().InjectForeignClaim(id, 10); }); });
    rig.ReplayNow();
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 0);
    CHECK(rig.Tracker().AddCommentCalls().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kSending); // the other process's live claim stands
    CHECK_FALSE(rows[0].ClaimIsOwn);
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService replay holds the claim while it checks an ambiguous comment") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("maybe posted", PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueCommentsError(TrackerErrorServer("Service Unavailable", 503));
    rig.ReplayNow();
    const std::vector<std::pair<std::int64_t, std::string>> history = rig.Cache().PendingActionStateHistory();
    REQUIRE(history.size() >= 2);
    CHECK(history.front() == std::make_pair(id, std::string(PendingActionState::kSending)));
    CHECK(history.back() == std::make_pair(id, std::string(PendingActionState::kAmbiguous))); // released again
}

TEST_CASE("PendingActionQueueService replay: a row lost during its tracker check is not sent or written") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("slow check", PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("something else", kQueuedAt + 2)});
    std::function<void()> lose;
    bool discarded = false;
    SUBCASE("taken over by another process") {
        lose = [&]() { rig.Cache().InjectForeignClaim(id, 10); };
    }
    SUBCASE("discarded by the user") {
        discarded = true;
        lose = [&]() { rig.Cache().DeletePendingAction(id); };
    }
    // Loads: the snapshot refresh, the pass, then the claim renewal after the check.
    rig.Cache().RunAfterNextLoadPendingActions([&]() {
        rig.Cache().RunAfterNextLoadPendingActions([&]() { rig.Cache().RunAfterNextLoadPendingActions(lose); });
    });
    rig.ReplayNow();
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 1);
    CHECK(rig.Tracker().AddCommentCalls().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == (discarded ? 0U : 1U));
    if (!discarded) {
        CHECK(rows[0].State == PendingActionState::kSending);
        CHECK_FALSE(rows[0].ClaimIsOwn);
    }
}

TEST_CASE("PendingActionQueueService replay: an unreachable tracker ends the pass even when the checked row was lost") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("slow check", PendingActionState::kAmbiguous);
    rig.QueueComment("next in line", PendingActionState::kPending);
    rig.Tracker().SetIssueCommentsError(TrackerErrorTransport("timeout"));
    const std::function<void()> discard = [&]() { rig.Cache().DeletePendingAction(id); };
    rig.Cache().RunAfterNextLoadPendingActions([&]() {
        rig.Cache().RunAfterNextLoadPendingActions([&]() { rig.Cache().RunAfterNextLoadPendingActions(discard); });
    });
    rig.ReplayNow();
    CHECK(rig.Tracker().FetchIssueCommentsCalls() == 1);
    CHECK(rig.Tracker().AddCommentCalls().empty()); // the second row waits for a pass with a connection
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kPending);
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService replay: a worklog another process claims first is left to it") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id =
        rig.Cache().EnqueuePendingAction("Jira", PendingActionKindWire(PendingActionKind::WorklogAdd), "ABC-1",
                                         "{\"timeSpent\":\"2h\"}", PendingActionState::kAmbiguous);
    rig.Cache().RunAfterNextLoadPendingActions(
        [&]() { rig.Cache().RunAfterNextLoadPendingActions([&]() { rig.Cache().InjectForeignClaim(id, 10); }); });
    rig.ReplayNow();
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kSending); // not moved to review under the other's live claim
    CHECK_FALSE(rows[0].ClaimIsOwn);
}

TEST_CASE("PendingActionQueueService replay archives a refused resend of an interrupted comment as ambiguous") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.QueueComment("interrupted, then refused", PendingActionState::kSending);
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("something else", kQueuedAt + 2)});
    rig.Tracker().EnqueueAddCommentResult(TrackerErrorInvalidRequest("Issue is closed", 400));
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().empty());
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].Row.State == PendingActionState::kAmbiguous); // a restore checks the tracker, holding no claim
}

namespace {

const std::string kIdA(32, 'a');
const std::string kIdB(32, 'b');
const std::string kSha(64, '0');
const char* const kAttachmentWire = "attachment_add";

// A tracker that accepts attachments, with two files staged.
struct AttachmentRig : Rig {
    AttachmentRig() {
        Tracker().SetSupportsAttachments(true);
        Tracker().SetUploadCreatedAtSec(kQueuedAt);
        Stage(kIdA, "a.png");
        Stage(kIdB, "b.png");
    }
    void Stage(const std::string& id, const std::string& name) {
        deps.Staged[id] = FakeOfflineQueueDeps::StagedFile{"/staged/" + id + "/" + name, 0, kSha};
    }
    static std::string Payload(const std::string& id, const std::string& name) {
        smatchet::pendingaction::AttachmentActionPayload p;
        p.StagedId = id;
        p.FileName = name;
        p.Sha256 = kSha;
        p.CreatedAtSec = kQueuedAt;
        return smatchet::pendingaction::BuildAttachmentActionPayload(p);
    }
    static std::vector<PendingAttachmentRef> TwoFiles() {
        PendingAttachmentRef a;
        a.StagedId = kIdA;
        a.FileName = "a.png";
        a.Sha256 = kSha;
        PendingAttachmentRef b = a;
        b.StagedId = kIdB;
        b.FileName = "b.png";
        return {a, b};
    }
    std::int64_t QueueFile(const std::string& id, const std::string& name, const char* state) {
        return Cache().EnqueuePendingAction("Jira", kAttachmentWire, "ABC-1", Payload(id, name), state);
    }
};

TrackerError Rejected() { return TrackerErrorInvalidRequest("too large"); }

} // namespace

// Two queued uploads naming one staged copy: the first keeps the copy for the second, and the second deletes it.
TEST_CASE("PendingActionQueueService attachments: two queued uploads naming one staged copy are both sent") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 2);
    CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{kIdA});
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.Cache().LoadDeadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService comment with attachments: a file's copy is kept until its comment is sent") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.Cache().EnqueuePendingAction("Jira", "comment_add", "ABC-1",
                                     smatchet::pendingaction::BuildCommentActionPayload("hi", kQueuedAt, {kIdA}),
                                     PendingActionState::kPending);
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1);
    CHECK(rig.deps.RemovedStagedIds.empty()); // the waiting comment still names it
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
    CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{kIdA});
}

TEST_CASE("PendingActionQueueService comment with attachments: a comment found already posted lets its files go") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.Cache().EnqueuePendingAction("Jira", "comment_add", "ABC-1",
                                     smatchet::pendingaction::BuildCommentActionPayload("hi", kQueuedAt, {kIdA}),
                                     PendingActionState::kAmbiguous);
    rig.Tracker().SetIssueComments("ABC-1", {ServerComment("hi", kQueuedAt + 2)});
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().empty());
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{kIdA});
}

TEST_CASE("PendingActionQueueService attachments: a copy is kept when the queues cannot be read") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    smatchet::sync::RemoveStagedCopiesNoLongerNamed(nullptr, rig.deps, {kIdA});
    CHECK(rig.deps.RemovedStagedIds.empty());
    smatchet::sync::RemoveStagedCopiesNoLongerNamed(&rig.Cache(), rig.deps, {kIdA, kIdB});
    CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{kIdA, kIdB});
}

TEST_CASE("PendingActionQueueService attachments: a row written by a lease holder during the check keeps its copy") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    smatchet::staging::StagedCopyLeases::Lease lease = rig.deps.StagedLeases().Acquire({kIdA, kIdA});
    // The queues are read, then the holder's row lands and its lease goes, then the copies are deleted.
    rig.Cache().RunAfterNextLoadPendingActions([&]() {
        rig.Cache().RunAfterNextLoadPendingActions([&]() {
            rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
            lease.reset();
        });
    });
    smatchet::sync::RemoveStagedCopiesNoLongerNamed(&rig.Cache(), rig.deps, {kIdA, kIdB});
    CHECK_FALSE(lease);
    CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{kIdB});
}

TEST_CASE("PendingActionQueueService attachments: a lease asked for during a deletion waits until it is over") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    std::future<std::size_t> removedWhenLeased;
    rig.Cache().RunAfterNextLoadPendingActions([&]() {
        rig.Cache().RunAfterNextLoadPendingActions([&]() { // the queues are read; the delete comes next
            removedWhenLeased = std::async(std::launch::async, [&]() {
                const smatchet::staging::StagedCopyLeases::Lease lease = rig.deps.StagedLeases().Acquire({kIdA});
                return rig.deps.RemovedStagedIds.size();
            });
            // Long enough for a lease that does not wait to be seen; a slow machine only makes the check weaker.
            removedWhenLeased.wait_for(std::chrono::milliseconds(200));
        });
    });
    smatchet::sync::RemoveStagedCopiesNoLongerNamed(&rig.Cache(), rig.deps, {kIdA});
    REQUIRE(removedWhenLeased.valid());
    CHECK(removedWhenLeased.get() == 1);
    CHECK(rig.deps.StagedLeases().Acquire({}) == nullptr);
}

TEST_CASE("StagedCopyLeases: a lease taken without waiting during a deletion still keeps its copy") {
    smatchet::staging::StagedCopyLeases leases;
    smatchet::staging::StagedCopyLeases::Lease lease;
    std::vector<std::string> removed;
    const auto deleteBoth = [&](bool leaseMeanwhile) {
        removed.clear();
        return leases.DeleteUnused(
            {kIdA, kIdB},
            [&](std::set<std::string>&) { // the leases were read before this
                if (leaseMeanwhile) {
                    lease = leases.AcquireWithoutWaiting({kIdA});
                }
                return true;
            },
            [&removed](const std::string& id) { removed.push_back(id); });
    };
    REQUIRE(deleteBoth(true));
    CHECK(removed == std::vector<std::string>{kIdB});
    lease.reset();
    REQUIRE(deleteBoth(false));
    CHECK(removed == std::vector<std::string>{kIdA, kIdB});
    CHECK(leases.AcquireWithoutWaiting({}) == nullptr);
}

TEST_CASE("StagedCopyLeases: a holder lets one copy go and keeps the others") {
    smatchet::staging::StagedCopyLeases leases;
    const auto leased = [&leases] {
        std::set<std::string> out;
        leases.AddLeased(out);
        return out;
    };
    smatchet::staging::StagedCopyLeases::Lease one = leases.Acquire({kIdA, kIdB, kIdA});
    const smatchet::staging::StagedCopyLeases::Lease two = leases.Acquire({kIdB});
    one->LetGo(kIdA);
    CHECK(leased() == std::set<std::string>{kIdB});
    one->LetGo(kIdB); // the other holder still uses it
    one->LetGo(kIdB);
    one.reset();
    CHECK(leased() == std::set<std::string>{kIdB});
}

TEST_CASE("PendingActionQueueService attachments: a live upload removes its staged copy, an offline one keeps it") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    const PendingActionSubmitResult sent = rig.svc.SubmitOrQueue(
        PendingActionKind::AttachmentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        AttachmentRig::Payload(kIdA, "a.png"));
    CHECK(sent.K == PendingActionSubmitResult::Kind::Sent);
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1);
    CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{kIdA});
    CHECK(rig.deps.LastStagedHold.expired());

    const PendingActionSubmitResult queued =
        rig.svc.SubmitOrQueue(PendingActionKind::AttachmentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", AttachmentRig::Payload(kIdB, "b.png"));
    CHECK(queued.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1);
    CHECK(rig.deps.Staged.count(kIdB) == 1);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 2);
    CHECK(rig.Cache().LoadPendingActions().empty());
    CHECK(rig.deps.Staged.empty());
}

TEST_CASE("PendingActionQueueService attachments: a backend without support is refused, never queued") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.Tracker().SetSupportsAttachments(false);
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueue(PendingActionKind::AttachmentAdd, rig.Target(TrackerConnectivityState::TransportDown),
                              "ABC-1", AttachmentRig::Payload(kIdA, "a.png"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
    CHECK(rig.Cache().LoadPendingActions().empty());
    // A row that is already there is left alone, with no attempt spent.
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.ReplayNow();
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService attachments: a changed or missing staged copy is never uploaded") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.deps.Staged[kIdA].Sha256 = std::string(64, 'f');
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    CHECK(rig.Cache().LoadPendingActions().empty());
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].TerminalReason == "replay_rejected");
}

TEST_CASE("PendingActionQueueService attachments: an ambiguous upload is looked up before it is sent again") {
    OfflineQueueTestEnvGuard env;
    SUBCASE("it landed: retired, not resent") {
        AttachmentRig rig;
        TrackerIssueAttachment landed;
        landed.FileName = "a.png";
        landed.CreatedAtSec = kQueuedAt;
        rig.Tracker().ListedAttachments("ABC-1").push_back(landed);
        rig.QueueFile(kIdA, "a.png", PendingActionState::kAmbiguous);
        rig.ReplayNow();
        CHECK(rig.Tracker().UploadAttachmentCalls().empty());
        CHECK(rig.Cache().LoadPendingActions().empty());
        CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{kIdA});
    }
    SUBCASE("it did not land: sent once") {
        AttachmentRig rig;
        rig.QueueFile(kIdA, "a.png", PendingActionState::kAmbiguous);
        rig.ReplayNow();
        CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1);
        CHECK(rig.Cache().LoadPendingActions().empty());
    }
    SUBCASE("the tracker cannot list: review, never a blind resend") {
        AttachmentRig rig;
        rig.Tracker().EnqueueListAttachmentsResult(TrackerErrorInvalidRequest("not supported"));
        rig.QueueFile(kIdA, "a.png", PendingActionState::kAmbiguous);
        rig.ReplayNow();
        CHECK(rig.Tracker().UploadAttachmentCalls().empty());
        REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
        CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kNeedsReview);
        CHECK(rig.deps.Staged.count(kIdA) == 1);
    }
    SUBCASE("the check fails: still ambiguous, not resent") {
        AttachmentRig rig;
        rig.Tracker().EnqueueListAttachmentsResult(TrackerErrorTransport("timeout"));
        rig.QueueFile(kIdA, "a.png", PendingActionState::kAmbiguous);
        rig.ReplayNow();
        CHECK(rig.Tracker().UploadAttachmentCalls().empty());
        REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
        CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kAmbiguous);
    }
}

TEST_CASE("PendingActionQueueService comment with attachments: online sends the files, then the comment") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    std::vector<AttachmentSubmitOutcome> perFile;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueueCommentWithAttachments(rig.Target(TrackerConnectivityState::AuthenticatedReachable),
                                                    "ABC-1", "see files", AttachmentRig::TwoFiles(), &perFile);
    CHECK(r.K == PendingActionSubmitResult::Kind::Sent);
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 2);
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
    REQUIRE(perFile.size() == 2);
    CHECK(perFile[0].K == PendingActionSubmitResult::Kind::Sent);
    CHECK(perFile[1].StagedId == kIdB);
}

TEST_CASE("PendingActionQueueService comment with attachments: a queued file makes the comment wait for it") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.Tracker().EnqueueUploadAttachmentResult(TrackerErrorTransport("timeout")); // a.png: reply lost, it landed
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueueCommentWithAttachments(rig.Target(TrackerConnectivityState::AuthenticatedReachable),
                                                    "ABC-1", "see files", AttachmentRig::TwoFiles(), nullptr);
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(r.QueuedAfterNetworkFailure);
    CHECK(rig.Tracker().AddCommentCalls().empty());
    // Both files and the comment: after the first failure the second file is queued without waiting for a timeout.
    CHECK(rig.Cache().LoadPendingActions().size() == 3);
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1);

    // A file parked for review does not hold the comment.
    const std::vector<PendingActionRecord> before = rig.Cache().LoadPendingActions();
    for (const PendingActionRecord& row : before) {
        if (row.Kind == kAttachmentWire) {
            rig.Cache().UpdatePendingAction(row.Id, PendingActionState::kNeedsReview, 0, "");
        }
    }
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
}

TEST_CASE("PendingActionQueueService comment with attachments: the comment is sent in the pass after its file") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    // The comment's row comes first, so the pass meets it while its file is still waiting.
    rig.Cache().EnqueuePendingAction("Jira", "comment_add", "ABC-1",
                                     smatchet::pendingaction::BuildCommentActionPayload("hi", kQueuedAt, {kIdA}),
                                     PendingActionState::kPending);
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1);
    CHECK(rig.Tracker().AddCommentCalls().empty());
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].Attempts == 0);
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
    CHECK(rig.Cache().LoadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService comment with attachments: a discarded file no longer holds its comment") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    const std::int64_t file = rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.Cache().EnqueuePendingAction("Jira", "comment_add", "ABC-1",
                                     smatchet::pendingaction::BuildCommentActionPayload("hi", kQueuedAt, {kIdA}),
                                     PendingActionState::kPending);
    rig.svc.Discard({file});
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    CHECK(rig.Tracker().AddCommentCalls().size() == 1);
}

TEST_CASE("PendingActionQueueService comment with attachments: a refused file stops the comment") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.Tracker().EnqueueUploadAttachmentResult(TrackerError::Ok());
    rig.Tracker().EnqueueUploadAttachmentResult(Rejected());
    std::vector<AttachmentSubmitOutcome> perFile;
    const PendingActionSubmitResult r =
        rig.svc.SubmitOrQueueCommentWithAttachments(rig.Target(TrackerConnectivityState::AuthenticatedReachable),
                                                    "ABC-1", "see files", AttachmentRig::TwoFiles(), &perFile);
    CHECK(r.K == PendingActionSubmitResult::Kind::Failed);
    CHECK(r.Error.find("b.png") != std::string::npos);
    CHECK(rig.Tracker().AddCommentCalls().empty());
    REQUIRE(perFile.size() == 2);
    CHECK(perFile[0].K == PendingActionSubmitResult::Kind::Sent);
    CHECK(perFile[1].K == PendingActionSubmitResult::Kind::Failed);
    CHECK(rig.deps.Staged.count(kIdB) == 1); // the composer still owns it
}

TEST_CASE("PendingActionQueueService attachments: another process's long upload is not taken over") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    // Claimed 200 s ago: past a comment's lease (120 s), inside an upload's (420 s).
    const std::int64_t id = rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.Cache().InjectForeignClaim(id, 200);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    CHECK(rig.Tracker().ListAttachmentsCallCount() == 0);
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kSending);
}

TEST_CASE("PendingActionQueueService::QueueCreateLeftovers queues, archives or names every file") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    IssueCreateResult result;
    result.Ok = true;
    AttachmentUploadLeftover retry;
    retry.Attachment.StagedId = kIdB;
    retry.Attachment.FileName = "b.png";
    retry.Attachment.Sha256 = kSha;
    retry.Error = TrackerErrorTransport("timeout");
    retry.StartedAtSec = kQueuedAt; // long before it is queued: the duplicate check must look from here
    AttachmentUploadLeftover refused = retry;
    refused.Error = Rejected();
    result.AttachmentLeftovers = {retry, refused};
    AttachmentUploadLeftover fromPath;
    fromPath.Attachment.FileName = "c.txt";
    fromPath.Attachment.AbsPath = "/home/me/c.txt"; // not staged, and the fake refuses to stage it
    fromPath.Error = TrackerErrorTransport("timeout");
    result.AttachmentLeftovers.push_back(fromPath);

    const CreateLeftoverOutcome outcome = rig.svc.QueueCreateLeftovers("Jira", "ABC-9", result);
    CHECK(outcome.Queued == 1);
    CHECK(outcome.Rejected == 1);
    CHECK(outcome.Lost == std::vector<std::string>{"c.txt"});
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kAmbiguous);
    CHECK(rows[0].IssueKey == "ABC-9");
    smatchet::pendingaction::AttachmentActionPayload queued;
    REQUIRE(smatchet::pendingaction::ParseAttachmentActionPayload(rows[0].PayloadJson, queued));
    CHECK(queued.CreatedAtSec == kQueuedAt);
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].TerminalReason == "upload_rejected");
    CHECK(dead[0].Row.State == PendingActionState::kPending); // a restore may send it: it never landed

    // A file that cannot be queued is named, not dropped in silence.
    rig.Cache().EnqueuePendingActionThrows = true;
    IssueCreateResult one;
    one.AttachmentLeftovers = {retry};
    const CreateLeftoverOutcome locked = rig.svc.QueueCreateLeftovers("Jira", "ABC-9", one);
    CHECK(locked.Unsaved == std::vector<std::size_t>{0u}); // its copy is still there: the caller can queue it again
    CHECK(locked.Queued + locked.Rejected + locked.NeedsReview + locked.Lost.size() == 0u);
}

TEST_CASE("PendingActionQueueService attachments: a quit between uploads keeps every file queued") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    TrackerError cancelled;
    cancelled.Kind = TrackerErrorKind::Cancelled;
    cancelled.Detail = "Cancelled.";
    rig.Tracker().EnqueueUploadAttachmentResult(cancelled);
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.QueueFile(kIdB, "b.png", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1); // the pass stopped
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].State == PendingActionState::kPending);
    CHECK(rows[0].Attempts == 0);
    CHECK(rig.Cache().LoadDeadPendingActions().empty());
}

TEST_CASE("PendingActionQueueService attachments: a row lost while the issue's files are listed is not sent") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    const std::int64_t id = rig.QueueFile(kIdA, "a.png", PendingActionState::kAmbiguous);
    std::function<void()> lose;
    std::size_t rowsLeft = 1;
    SUBCASE("taken over by another process") {
        lose = [&]() { rig.Cache().InjectForeignClaim(id, 10); };
    }
    SUBCASE("discarded by the user") {
        rowsLeft = 0;
        lose = [&]() { rig.Cache().DeletePendingAction(id); };
    }
    rig.Cache().RunAfterNextLoadPendingActions([&]() {
        rig.Cache().RunAfterNextLoadPendingActions([&]() { rig.Cache().RunAfterNextLoadPendingActions(lose); });
    });
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == rowsLeft);
    if (!rows.empty()) {
        CHECK(rows[0].State == PendingActionState::kSending);
        CHECK_FALSE(rows[0].ClaimIsOwn);
    }
}

TEST_CASE("PendingActionQueueService attachments: a site switch while the issue's files are listed releases the row") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.QueueFile(kIdA, "a.png", PendingActionState::kAmbiguous);
    const std::function<void()> switchSite = []() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.Domain = "new.example.com";
        ConfigManager::Save(cfg);
    };
    rig.Cache().RunAfterNextLoadPendingActions([&]() {
        rig.Cache().RunAfterNextLoadPendingActions([&]() { rig.Cache().RunAfterNextLoadPendingActions(switchSite); });
    });
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].State == PendingActionState::kAmbiguous); // no claim is held over it
    CHECK(rows[0].Attempts == 0);
}

TEST_CASE("PendingActionQueueService attachments: a file queued for another Jira site is not sent to this one") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    const std::string otherSite = "Jira@old.example.com#0123456789ab"; // the pane has not synced since the switch
    rig.deps.CacheBackendKeyImpl = otherSite;
    rig.Cache().EnqueuePendingAction(otherSite, kAttachmentWire, "ABC-1", AttachmentRig::Payload(kIdA, "a.png"),
                                     PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].Attempts == 0);
    // A live submit is saved instead of sent.
    const PendingActionSubmitResult r = rig.svc.SubmitOrQueue(
        PendingActionKind::AttachmentAdd, rig.Target(TrackerConnectivityState::AuthenticatedReachable), "ABC-1",
        AttachmentRig::Payload(kIdB, "b.png"));
    CHECK(r.K == PendingActionSubmitResult::Kind::Queued);
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
}

namespace {

// A cache whose action rows cannot be deleted, or whose failed creates cannot be read.
class BrokenCache : public smatchet_tests::FakeSyncCache {
  public:
    bool DeleteThrows = false;
    bool LoadThrows = false;
    void DeletePendingAction(std::int64_t id) override {
        if (DeleteThrows) {
            throw std::runtime_error("scripted delete failure");
        }
        FakeSyncCache::DeletePendingAction(id);
    }
    std::vector<DeadPendingCreate> LoadDeadPendingCreates() override {
        if (LoadThrows) {
            throw std::runtime_error("scripted load failure");
        }
        return FakeSyncCache::LoadDeadPendingCreates();
    }
};

} // namespace

TEST_CASE("PendingActionQueueService attachments: the copy stays while its row could not be deleted") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    std::unique_ptr<BrokenCache> cache(new BrokenCache());
    cache->DeleteThrows = true;
    rig.deps.CacheImpl = std::move(cache);
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().size() == 1);
    CHECK(rig.deps.RemovedStagedIds.empty());
}

TEST_CASE("PendingActionQueueService attachments: a site switch while the copy is checked stops the upload") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    rig.deps.OnOpenStaged = []() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.Domain = "new.example.com";
        ConfigManager::Save(cfg);
    };
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kPending);
}

TEST_CASE("PendingActionQueueService attachments: a possibly sent file with no start time goes to review") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    smatchet::pendingaction::AttachmentActionPayload p;
    p.StagedId = kIdA;
    p.FileName = "a.png";
    p.Sha256 = kSha;
    rig.Cache().EnqueuePendingAction("Jira", kAttachmentWire, "ABC-1",
                                     smatchet::pendingaction::BuildAttachmentActionPayload(p),
                                     PendingActionState::kAmbiguous);
    rig.ReplayNow();
    CHECK(rig.Tracker().UploadAttachmentCalls().empty());
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kNeedsReview);
}

TEST_CASE("PendingActionQueueService::QueueCreateLeftovers archives a refusal that may have landed as ambiguous") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    AttachmentUploadLeftover leftover;
    leftover.Attachment.StagedId = kIdA;
    leftover.Attachment.FileName = "a.png";
    leftover.Attachment.Sha256 = kSha;
    leftover.Error.Kind = TrackerErrorKind::Parse; // a success status whose body could not be read
    leftover.Error.Detail = "bad body";
    IssueCreateResult result;
    result.AttachmentLeftovers = {leftover};
    CHECK(rig.svc.QueueCreateLeftovers("Jira", "ABC-9", result).Rejected == 1);
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].Row.State == PendingActionState::kAmbiguous);
}

TEST_CASE(
    "PendingActionQueueService::QueueCreateLeftovers reports a refused file it could not archive as needing review") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    AttachmentUploadLeftover leftover;
    leftover.Attachment.StagedId = kIdA;
    leftover.Attachment.FileName = "a.png";
    leftover.Attachment.Sha256 = kSha;
    leftover.Error = Rejected();
    IssueCreateResult result;
    result.AttachmentLeftovers = {leftover};
    rig.deps.CacheImpl->UpdatePendingActionThrowsForState = PendingActionState::kPending;
    const CreateLeftoverOutcome outcome = rig.svc.QueueCreateLeftovers("Jira", "ABC-9", result);
    CHECK(outcome.NeedsReview == 1);
    CHECK(outcome.Queued == 0);
    CHECK(outcome.Rejected == 0);
    REQUIRE(rig.Cache().LoadPendingActions().size() == 1);
    CHECK(rig.Cache().LoadPendingActions()[0].State == PendingActionState::kNeedsReview);
}

TEST_CASE("CollectStagedReferences reports a table it could not read") {
    OfflineQueueTestEnvGuard env;
    BrokenCache cache;
    cache.LoadThrows = true;
    std::set<std::string> ids;
    CHECK_FALSE(smatchet::sync::CollectStagedReferences(cache, ids));
}

TEST_CASE("CollectStagedReferences finds ids in queued and failed actions and creates") {
    OfflineQueueTestEnvGuard env;
    AttachmentRig rig;
    const std::string idC(32, 'c');
    const std::string idD(32, 'd');
    rig.QueueFile(kIdA, "a.png", PendingActionState::kPending);
    const std::int64_t failed = rig.QueueFile(kIdB, "b.png", PendingActionState::kPending);
    rig.Cache().ArchivePendingAction(failed, "replay_rejected", "no");
    rig.Cache().EnqueuePendingAction("Jira", "comment_add", "ABC-1",
                                     smatchet::pendingaction::BuildCommentActionPayload("hi", kQueuedAt, {idC}),
                                     PendingActionState::kPending);
    IssueDraft draft;
    StagedAttachment file;
    file.StagedId = idD;
    draft.StagedAttachments.push_back(file);
    rig.Cache().EnqueuePendingCreate("Jira", IssueDraftHelpers::ToJson(draft));
    const std::string idE(32, 'e');
    draft.StagedAttachments[0].StagedId = idE;
    const std::int64_t deadCreate = rig.Cache().EnqueuePendingCreate("Jira", IssueDraftHelpers::ToJson(draft));
    rig.Cache().ArchivePendingCreate(deadCreate, "max_attempts", "no");
    std::set<std::string> ids;
    REQUIRE(smatchet::sync::CollectStagedReferences(rig.Cache(), ids));
    CHECK(ids == std::set<std::string>{kIdA, kIdB, idC, idD, idE});
}

TEST_CASE("CollectStagedReferencesInDrafts finds the files of kept comments once the drafts are known") {
    namespace drafts = smatchet::drafts;
    OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedTempDir dir("staged_drafts_");
    drafts::Stop();
    drafts::ResetForTests();
    IssueDraft files;
    files.StagedAttachments.resize(2);
    files.StagedAttachments[0].StagedId = kIdA;
    files.StagedAttachments[1].StagedId = "../not-an-id";
    REQUIRE(drafts::Put(drafts::kCommentsAttachmentsSurface, "Jira@x|ABC-1", IssueDraftHelpers::ToJson(files)));
    REQUIRE(drafts::Put(drafts::kCommentsAttachmentsSurface, "Jira@x|ABC-2", "{\"attachments\":[{"));
    files.StagedAttachments[0].StagedId = kIdB;
    REQUIRE(drafts::Put("comments", "Jira@x|ABC-1", IssueDraftHelpers::ToJson(files))); // a text, whatever it says
    std::set<std::string> ids;
    CHECK_FALSE(smatchet::sync::CollectStagedReferencesInDrafts(ids)); // the file may hold more
    drafts::Start(dir.File("drafts.json"));
    for (int i = 0; i < 1000 && !drafts::IsLoaded(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(smatchet::sync::CollectStagedReferencesInDrafts(ids));
    CHECK(ids == std::set<std::string>{kIdA});
    drafts::Stop();
    drafts::ResetForTests();
}
