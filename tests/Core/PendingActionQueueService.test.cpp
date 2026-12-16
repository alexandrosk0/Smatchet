// PendingActionQueueService bucket-A tests — the pending-action queue (Quality Pillar 6) on the
// in-memory fakes: FakeOfflineQueueDeps (FakeSyncCache + FakeTrackerClient, tasks run inline).
// Routing (offline queues with no request; online sends; a failure the tracker may still accept is
// queued), replay (sent once, the `sending` marker persisted first, a pass stops at a transport
// failure), the exactly-once checks for an interrupted comment, worklogs held for review instead of
// resent, watches retried freely, archiving, and the queue-panel actions. A per-case OfflineQueueTestEnvGuard sets
// read_only_mode=false in a temp config.

#include "../support/FakeOfflineQueueDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "Config/ConfigManager.h"
#include "OfflineQueueReplayPolicy.h"
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h"
#include "Sync/PendingActionQueueService.h"

#include <doctest/doctest.h>

#include <chrono>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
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

TEST_CASE("PendingActionQueueService replay archives a cancelled comment and sends the next one") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t first = rig.QueueComment("first", PendingActionState::kPending);
    rig.QueueComment("second", PendingActionState::kPending);
    TrackerError cancelled;
    cancelled.Kind = TrackerErrorKind::Cancelled;
    cancelled.Detail = "Cancelled.";
    rig.Tracker().EnqueueAddCommentResult(cancelled);
    rig.ReplayNow();
    CHECK(rig.Tracker().AddCommentCalls().size() == 2);
    CHECK(rig.Cache().LoadPendingActions().empty());
    const std::vector<DeadPendingAction> dead = rig.Cache().LoadDeadPendingActions();
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].Row.Id == first);
    CHECK(dead[0].TerminalReason == "replay_rejected");
}

TEST_CASE("PendingActionQueueService replay spends an attempt on a cancelled check and sends the next comment") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t first = rig.QueueComment("maybe posted", PendingActionState::kAmbiguous);
    rig.QueueComment("second", PendingActionState::kPending);
    TrackerError cancelled;
    cancelled.Kind = TrackerErrorKind::Cancelled;
    cancelled.Detail = "Cancelled.";
    rig.Tracker().SetIssueCommentsError(cancelled);
    rig.ReplayNow();
    REQUIRE(rig.Tracker().AddCommentCalls().size() == 1);
    CHECK(rig.Tracker().AddCommentCalls()[0].Body == "second");
    const std::vector<PendingActionRecord> rows = rig.Cache().LoadPendingActions();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].Id == first);
    CHECK(rows[0].State == PendingActionState::kAmbiguous);
    CHECK(rows[0].Attempts == 1);
}

TEST_CASE("PendingActionQueueService replay leaves every row alone when the tracker has no collaboration support") {
    OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.deps.BackendImpl->EnableCollaboration(false);
    rig.QueueComment("waiting", PendingActionState::kPending);
    rig.Cache().EnqueuePendingAction("Jira", "made_up_kind", "ABC-1", "{}", PendingActionState::kPending);
    rig.ReplayNow();
    CHECK(rig.Cache().LoadPendingActions().size() == 2);
    CHECK(rig.Cache().LoadDeadPendingActions().empty());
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
    rig.svc.PushReplayTimersForward(std::chrono::steady_clock::now() + std::chrono::hours(1));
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
