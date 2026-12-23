// AppController::PruneEditMetaCacheToActiveTickets also bounds the live transitions map (#2537). The callee's own
// rules are covered in IssueTransitionsCacheService.test.cpp; this pins the call site, which only the real (headless)
// AppController from the posix-core-check archive has.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"
#include "../support/ScopedLimits.h"

#include "AppController.h"
#include "GridLiveContext.h"
#include "ITrackerBackendFactory.h"
#include "PendingActionTypes.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Types/TransitionsTypes.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

const int kLiveCap = 16; // the lowest value the limit accepts
const int kIssues = kLiveCap + 2;

std::string IssueId(int n) { return "PROJ-" + std::to_string(n); }

/// Hands out Jira-like fakes that offer one move for each of PROJ-1..PROJ-kIssues.
class TransitionsBackendFactory : public ITrackerBackendFactory {
  public:
    std::unique_ptr<ITrackerBackend> Create(const std::string& trackerType, const TrackerConfig& /*cfg*/) override {
        auto fake = std::make_unique<smatchet_tests::FakeTrackerClient>(trackerType);
        fake->SetSupportsIssueTransitions(true);
        TrackerFieldOption move;
        move.Id = "2";
        move.Value = "In Progress";
        for (int i = 1; i <= kIssues; ++i) {
            fake->SetIssueTransitions(IssueId(i), {move});
        }
        return fake;
    }
};

TransitionsQuery Query(const std::string& issueId) {
    TransitionsQuery q;
    q.IssueId = issueId;
    q.ProjectKey = "PROJ";
    q.IssueTypeKey = "bug";
    q.FromStatusKey = "1";
    return q;
}

/// The issue has a live (fetched this session) set for `source`'s tracker.
bool IsLive(const AppController& app, const PendingActionTarget& source, const std::string& issueId) {
    return app.GetAvailableTransitionsForIssue(Query(issueId), source).fromLive;
}

bool WaitUntilLive(const AppController& app, const PendingActionTarget& source, const std::string& issueId) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!IsLive(app, source, issueId)) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

} // namespace

TEST_CASE("AppController::PruneEditMetaCacheToActiveTickets drops the live transitions of issues no pane lists") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    app.SetBackendFactory(std::make_unique<TransitionsBackendFactory>());
    app.Initialize(":memory:", "Jira");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(30)));
    // Another pane lists PROJ-1: the map is process-wide, so every pane's rows count, not the focused one's. (The
    // default pane's own rows are still being restored from the cache here, so they are not a stable roster.)
    GridLiveContext* const pane = app.EnsurePaneContextLive("prune-pane", "Jira");
    REQUIRE(pane != nullptr);
    {
        std::lock_guard<std::mutex> lock(pane->activeTicketsMutex_);
        CachedTicket row;
        row.id = IssueId(1);
        pane->ActiveTickets.assign(1, row);
        pane->activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(pane->ActiveTickets);
    }
    const PendingActionTarget source = app.LatchPendingActionTarget();
    REQUIRE(source.Backend != nullptr);
    for (int i = 1; i <= kIssues; ++i) {
        app.EnsureIssueTransitionsLoaded(Query(IssueId(i)), source);
        REQUIRE(WaitUntilLive(app, source, IssueId(i)));
    }

    // Only now: the startup refresh prunes on its own worker, and under the low cap it could drop a set this test
    // still waits for.
    smatchet_tests::ScopedLimits limits(
        [](smatchet::limits::LimitsConfig& l) { l.TransitionsLiveCacheMax = kLiveCap; });

    app.PruneEditMetaCacheToActiveTickets();

    CHECK(IsLive(app, source, IssueId(1)));
    for (int i = 2; i <= kIssues; ++i) {
        INFO(IssueId(i));
        CHECK_FALSE(IsLive(app, source, IssueId(i)));
    }
}
