// The lookups of AppController for the User Info window. One that ended because the window closed proves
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
#include <functional>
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

    Result<std::vector<std::string>, TrackerError> FetchUserGroupNames(const TrackerConfig& /*cfg*/,
                                                                       const std::string& /*accountId*/) override {
        using NamesResult = Result<std::vector<std::string>, TrackerError>;
        return error_.IsOk() ? NamesResult::Ok({}) : NamesResult::Err(error_);
    }

    Result<std::vector<TrackerUser>, TrackerError> FetchGroupMembers(const TrackerConfig& /*cfg*/,
                                                                     const std::string& /*groupName*/) override {
        using MembersResult = Result<std::vector<TrackerUser>, TrackerError>;
        return error_.IsOk() ? MembersResult::Ok({}) : MembersResult::Err(error_);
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

using Lookup = std::function<bool(AppController&)>; ///< one lookup of the pane "jira"; true when it succeeded

/// The three lookups of the User Info window.
std::vector<Lookup> Lookups() {
    return {[](AppController& app) {
                TrackerActivityProgress progress;
                return app.FetchPaneUserActivity("jira", "acc-1", "2026-06-01", "2026-06-07", "", progress).has_value();
            },
            [](AppController& app) { return app.FetchPaneUserGroupNames("jira", "acc-1").has_value(); },
            [](AppController& app) { return app.FetchPaneGroupMembers("jira", "team").has_value(); }};
}

Outcome Fetch(const Lookup& lookup, TrackerError error) {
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

    Outcome outcome;
    outcome.Ok = lookup(app);
    outcome.CountedAsLiveAnswer = app.ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny();
    const std::vector<LogEntry> log = Logger::Instance().GetEntriesSnapshot();
    outcome.Logged = std::any_of(log.begin(), log.end(), [](const LogEntry& entry) {
        return entry.message.find(" failed pane=") != std::string::npos;
    });
    return outcome;
}

} // namespace

TEST_CASE("User Info lookups: an answer counts as a sign of the tracker, a failure is logged") {
    for (const Lookup& lookup : Lookups()) {
        const Outcome answered = Fetch(lookup, TrackerError::Ok());
        CHECK(answered.Ok);
        CHECK(answered.CountedAsLiveAnswer);
        CHECK_FALSE(answered.Logged);

        const Outcome failed = Fetch(lookup, TrackerErrorTransport("no connection"));
        CHECK_FALSE(failed.Ok);
        CHECK_FALSE(failed.CountedAsLiveAnswer);
        CHECK(failed.Logged);
    }
}

TEST_CASE("User Info lookups: a cancelled one is no live answer") {
    const std::vector<Lookup> lookups = Lookups();
    for (std::size_t i = 0; i < lookups.size(); ++i) {
        const Outcome cancelled = Fetch(lookups[i], TrackerErrorCancelled());
        CHECK_FALSE(cancelled.Ok);
        CHECK_FALSE(cancelled.CountedAsLiveAnswer);
        CHECK(cancelled.Logged == (i != 0)); // only the activity lookup knows a cancel from a failure
    }
}
