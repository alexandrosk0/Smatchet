// AppController::FetchPaneUserActivity for the User Info window. A scan that ended because the window closed proves
// nothing about the tracker: it must not count as a live answer (which would clear an offline state) and is no failure
// to log. Linked into SmatchetCommandsTests: it needs the real (headless) AppController, which only the
// posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "GridLiveContext.h"
#include "ITrackerBackendFactory.h"
#include "Logger.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

/// A tracker whose activity scan ends with a scripted error; none means success with no entries.
class ActivityBackend : public smatchet_tests::FakeTrackerClient {
  public:
    explicit ActivityBackend(TrackerError error) : error_(std::move(error)) { EnableActivity(true); }

    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& /*cfg*/, const std::string& /*accountId*/, const std::string& /*dayFrom*/,
                      const std::string& /*dayTo*/, const std::string& /*projectScope*/,
                      TrackerActivityProgress& /*progress*/) override {
        using FeedResult = Result<std::vector<TrackerActivityEntry>, TrackerError>;
        return error_.IsOk() ? FeedResult::Ok({}) : FeedResult::Err(error_);
    }

  private:
    TrackerError error_;
};

class FakeFactory : public ITrackerBackendFactory {
  public:
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        return std::unique_ptr<ITrackerBackend>(std::make_unique<smatchet_tests::FakeTrackerClient>());
    }
};

struct Outcome {
    bool Ok = false;
    bool CountedAsLiveAnswer = false;
    bool Logged = false;
};

Outcome Fetch(TrackerError error) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    // Without this the connectivity service does not exist, and no answer would ever count.
    app.SetBackendFactory(std::make_unique<FakeFactory>());
    app.SetLegacyCacheImportEnabled(false);
    app.Initialize(":memory:", "Jira");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    GridLiveContext* const pane = app.EnsurePaneContextLive("jira", "Jira");
    REQUIRE(pane != nullptr);
    std::atomic_store(&pane->Backend,
                      std::shared_ptr<ITrackerBackend>(std::make_shared<ActivityBackend>(std::move(error))));
    app.SetFocusedPane("jira");
    (void)app.ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny(); // whatever the setup left
    Logger::Instance().Clear();

    TrackerActivityProgress progress;
    Outcome outcome;
    outcome.Ok = app.FetchPaneUserActivity("jira", "acc-1", "2026-06-01", "2026-06-07", "", progress).has_value();
    outcome.CountedAsLiveAnswer = app.ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny();
    const std::vector<LogEntry> log = Logger::Instance().GetEntriesSnapshot();
    outcome.Logged = std::any_of(log.begin(), log.end(), [](const LogEntry& entry) {
        return entry.message.find("FetchPaneUserActivity failed") != std::string::npos;
    });
    return outcome;
}

} // namespace

TEST_CASE("Pane user activity: an answer counts as a sign of the tracker, a failure is logged") {
    const Outcome answered = Fetch(TrackerError::Ok());
    CHECK(answered.Ok);
    CHECK(answered.CountedAsLiveAnswer);
    CHECK_FALSE(answered.Logged);

    const Outcome failed = Fetch(TrackerErrorTransport("no connection"));
    CHECK_FALSE(failed.Ok);
    CHECK_FALSE(failed.CountedAsLiveAnswer);
    CHECK(failed.Logged);
}

TEST_CASE("Pane user activity: a cancelled scan is neither a live answer nor a logged failure") {
    const Outcome cancelled = Fetch(TrackerErrorCancelled());
    CHECK_FALSE(cancelled.Ok);
    CHECK_FALSE(cancelled.CountedAsLiveAnswer);
    CHECK_FALSE(cancelled.Logged);
}
