// The conflict check of an offline edit reads the issue again before it sends the edit. On Jira that read returns only
// the fields it asks for, so the edited field must be among them whatever columns the active view shows (#3384).
// These cases run OfflineQueueService against a tracker that applies Jira's own field list and mapping code to one
// scripted issue. The view is the default one: it has no due date, no estimate and no custom field.

#include "../support/FakeOfflineQueueDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "ConfigManager.h"
#include "MarkdownConvert.h"
#include "OfflineQueueService.h"
#include "Tracker/JiraIssueMappingPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace {

using smatchet_tests::FakeOfflineQueueDeps;
using smatchet_tests::OfflineQueueTestEnvGuard;

const char* const kKey = "PROJ-1";

// Answers a keyed read as JiraClient does: only the fields the views ask for are in the answer.
class JiraFieldListTracker : public smatchet_tests::FakeTrackerClient {
  public:
    nlohmann::json ServerFields = nlohmann::json::object();

    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& /*cfg*/,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override {
        using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
        std::vector<std::string> requested;
        std::vector<std::string> selected;
        smatchet::jira::BuildFetchFieldListsFromView(views, requested, selected);
        nlohmann::json issue = {{"key", kKey}, {"fields", nlohmann::json::object()}};
        for (const std::string& field : requested) {
            if (ServerFields.contains(field)) {
                issue["fields"][field] = ServerFields[field];
            }
        }
        std::vector<CachedTicket> out;
        REQUIRE(issueKeys == std::vector<std::string>{kKey});
        REQUIRE(smatchet::jira::AppendCachedTicketFromJiraSearchIssue(
            issue, selected, [](const std::string&, nlohmann::json&) { return false; }, out));
        return FetchResult::Ok(std::move(out));
    }
};

struct Replay {
    FakeOfflineQueueDeps Deps;
    std::shared_ptr<JiraFieldListTracker> Tracker = std::make_shared<JiraFieldListTracker>();
    std::unique_ptr<OfflineQueueService> Service;

    explicit Replay(const nlohmann::json& serverFields) {
        Tracker->ServerFields = serverFields;
        Deps.BackendImpl = Tracker;
        Service.reset(new OfflineQueueService(Deps));
    }

    void Queue(const std::string& field, const nlohmann::json& payload, const std::string& richBase,
               const std::string& base) {
        std::string err;
        REQUIRE(Service->QueueFieldEditOffline(kKey, field, payload.dump(), err, richBase, base, true) > 0);
    }

    void Tick() {
        Tracker->EnqueueUpdateIssueFieldsSuccess();
        Service->RestartReplayTimersNow(std::chrono::steady_clock::now());
        Service->TickOfflineFieldEdits();
    }

    // The conflict the edit waits for; null when it has none.
    nlohmann::json Conflict() const {
        const auto rows = Service->GetPendingFieldEdits();
        return rows.empty() || !rows.front().HasMergeConflict ? nlohmann::json()
                                                              : nlohmann::json::parse(rows.front().ConflictContextJson);
    }

    // What the tracker was sent; null when nothing was.
    nlohmann::json Sent() const {
        const auto& calls = Tracker->UpdateIssueFieldsCalls();
        return calls.empty() ? nlohmann::json() : calls.back().Fields;
    }
};

} // namespace

TEST_CASE("Offline replay on Jira: a due date nobody else changed is sent, also when the view has no such column" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    Replay replay({{"summary", "S"}, {"duedate", "2026-12-01"}});
    const nlohmann::json payload = {{"duedate", "2026-12-20"}};
    replay.Queue("duedate", payload, std::string(), "2026-12-01");
    replay.Tick();
    CHECK(replay.Conflict() == nlohmann::json());
    CHECK(replay.Sent() == payload);
}

TEST_CASE("Offline replay on Jira: a changed due date asks with the server's value, not a blank" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    Replay replay({{"summary", "S"}, {"duedate", "2026-12-24"}});
    replay.Queue("duedate", {{"duedate", "2026-12-20"}}, std::string(), "2026-12-01");
    replay.Tick();
    REQUIRE(replay.Conflict().is_object());
    CHECK(replay.Conflict()["theirs"] == "2026-12-24");
    CHECK(replay.Sent() == nlohmann::json());
}

TEST_CASE("Offline replay on Jira: a due date somebody else cleared still asks" * doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    Replay replay({{"summary", "S"}, {"duedate", nullptr}});
    replay.Queue("duedate", {{"duedate", "2026-12-20"}}, std::string(), "2026-12-01");
    replay.Tick();
    REQUIRE(replay.Conflict().is_object());
    CHECK(replay.Conflict()["theirs"] == "");
    CHECK(replay.Sent() == nlohmann::json());
}

TEST_CASE("Offline replay on Jira: a line added to a formatted field keeps the text that was there" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    const nlohmann::json before = MarkdownConvert::MarkdownToAdf("First\n\nSecond");
    const nlohmann::json after = MarkdownConvert::MarkdownToAdf("First\n\nSecond\n\nThird");
    Replay replay({{"summary", "S"}, {"customfield_10200", before}});
    replay.Queue("customfield_10200", {{"customfield_10200", after}}, before.dump(), std::string());
    replay.Tick();
    CHECK(replay.Conflict() == nlohmann::json());
    CHECK(replay.Sent() == nlohmann::json{{"customfield_10200", after}});
}

TEST_CASE("Offline replay on Jira: a remaining estimate is sent with the original estimate the server has" *
          doctest::test_suite("[high-risk]")) {
    OfflineQueueTestEnvGuard guard;
    Replay replay({{"summary", "S"}, {"timeoriginalestimate", 14400}, {"timeestimate", 7200}});
    const nlohmann::json payload = {{"timetracking", {{"originalEstimate", "4h"}, {"remainingEstimate", "1h"}}}};
    replay.Queue("timeestimate", payload, std::string(), "2h");
    replay.Tick();
    CHECK(replay.Conflict() == nlohmann::json());
    CHECK(replay.Sent() == payload);
}
