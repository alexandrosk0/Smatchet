// One value for many Jira issues with one bulk edit and its background task (docs/plans/bulk-edit-one-request.md),
// against an in-process loopback server over real cpr HTTP.

#include "AuditEventWindow.h"
#include "FieldEditBulkPure.h"
#include "HttpRequestCapture.h"
#include "ITrackerIssueMutations.h"
#include "JiraBulkTaskMemory.h"
#include "JiraCatalogHttpFixture.h"
#include "JiraClient.h"
#include "JiraIssueBulkMutation.h"
#include "TestEnvGuard.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using smatchet::jira::CheckNoBulkEditRunning;
using smatchet::jira::JiraBulkOutcome;
using smatchet::jira::JiraBulkSite;
using smatchet::jira::JiraBulkTaskMemory;
using smatchet::jira::JiraBulkTiming;
using smatchet::jira::MakeJiraBulkSite;
using smatchet::jira::RunJiraBulkEdit;
using smatchet_tests::HttpRequestCapture;

const std::string kSubmitPath = "/rest/api/3/bulk/issues/fields";
const std::string kTaskPath = "/rest/api/3/bulk/queue/77";
const std::string kFetchPath = "/rest/api/3/issue/bulkfetch";

const nlohmann::json kPayload = {{"assignee", {{"accountId", "alice"}}}};

TrackerField Assignee() {
    TrackerField field;
    field.Id = "assignee";
    field.Type = "user";
    field.IsUserType = true;
    field.Family = TrackerFieldFamily::UserSingle;
    return field;
}

// SMT-1 has the id 10001, and so on.
std::vector<std::string> Keys(int count) {
    std::vector<std::string> keys;
    for (int i = 1; i <= count; ++i) {
        keys.push_back("SMT-" + std::to_string(i));
    }
    return keys;
}
long long IdOf(int number) { return 10000 + number; }

JiraBulkTiming ShortTiming() {
    JiraBulkTiming timing;
    timing.PollDelaysMs = {1};
    timing.StallLimitMs = 10000; // long enough for a slow machine; a test whose task never ends shortens it
    timing.FollowLimitMs = 20000;
    timing.RereadDelaysMs = {1, 1, 1};
    return timing;
}

nlohmann::json TaskAnswer(const std::string& status, const std::vector<int>& processed = {},
                          const nlohmann::json& failed = nlohmann::json::object()) {
    nlohmann::json answer;
    answer["taskId"] = "77";
    answer["status"] = status;
    answer["processedAccessibleIssues"] = nlohmann::json::array();
    for (const int number : processed) {
        answer["processedAccessibleIssues"].push_back(IdOf(number));
    }
    answer["failedAccessibleIssues"] = failed;
    return answer;
}

// Answers like a Jira site with the issues SMT-1..SMT-999; `Holder` says who an issue is assigned to.
struct JiraScript {
    HttpRequestCapture Submits;
    HttpRequestCapture Fetches;
    std::atomic<int> TaskReads{0};
    std::function<nlohmann::json(int)> Task = [](int) { return TaskAnswer("COMPLETE"); }; // by number of the request
    std::function<std::string(int)> Holder = [](int) { return std::string("nobody"); };
    std::vector<std::string> Missing; ///< keys the site does not return
    std::function<void()> OnSubmit;
    std::function<void()> OnFetch;

    void Install(JiraCatalogHttpFixture& fx) {
        fx.ScriptHandler(
            kSubmitPath,
            [this](const httplib::Request& req) {
                Submits.Push(req.body);
                if (OnSubmit) {
                    OnSubmit();
                }
                return nlohmann::json{{"taskId", "77"}};
            },
            "POST");
        fx.ScriptHandler(kTaskPath, [this](const httplib::Request&) { return Task(++TaskReads); });
        fx.ScriptHandler(
            kFetchPath,
            [this](const httplib::Request& req) {
                Fetches.Push(req.body);
                if (OnFetch) {
                    OnFetch();
                }
                nlohmann::json issues = nlohmann::json::array();
                const nlohmann::json body = nlohmann::json::parse(req.body);
                for (const nlohmann::json& wanted : body["issueIdsOrKeys"]) {
                    const std::string text = wanted.get<std::string>();
                    bool missing = false;
                    for (const std::string& key : Missing) {
                        missing = missing || key == text;
                    }
                    if (missing) {
                        continue;
                    }
                    const int number =
                        text.compare(0, 4, "SMT-") == 0 ? std::stoi(text.substr(4)) : std::stoi(text) - 10000;
                    nlohmann::json issue;
                    issue["id"] = std::to_string(IdOf(number));
                    issue["key"] = "SMT-" + std::to_string(number);
                    issue["fields"]["assignee"]["accountId"] = Holder(number);
                    issues.push_back(issue);
                }
                return nlohmann::json{{"issues", issues}};
            },
            "POST");
    }
};

std::size_t CountState(const std::vector<TrackerBulkRowResult>& rows, TrackerBulkRowState state) {
    std::size_t count = 0;
    for (const TrackerBulkRowResult& row : rows) {
        count += row.State == state ? 1u : 0u;
    }
    return count;
}

// The memory is process-wide: every test starts and ends with an empty one for its site.
struct Rig {
    JiraCatalogHttpFixture Fx;
    JiraScript Script;
    JiraBulkSite Site;
    JiraBulkTiming Timing = ShortTiming();
    Rig() : Site(MakeJiraBulkSite(Fx.Config())) {
        Script.Install(Fx);
        JiraBulkTaskMemory::Instance().Forget(Site.TaskKey, "77");
    }
    ~Rig() { JiraBulkTaskMemory::Instance().Forget(Site.TaskKey, "77"); }
    JiraBulkOutcome Run(const std::vector<std::string>& keys, const std::function<bool()>& shouldStop = nullptr) {
        return RunJiraBulkEdit(Site, Assignee(), kPayload, keys, shouldStop, Timing);
    }
};

// A moment at which a task's status is asked for again.
JiraBulkTaskMemory::Clock::time_point Later() {
    return JiraBulkTaskMemory::Clock::now() + JiraBulkTaskMemory::AskAgainAfter();
}

void SaveLoopbackJiraConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig loopback = fx.Config();
    cfg.TrackerType = loopback.TrackerType;
    cfg.Domain = loopback.Domain;
    cfg.Email = loopback.Email;
    cfg.ApiToken = loopback.ApiToken;
    ConfigManager::Save(cfg);
}

} // namespace

TEST_CASE("Jira bulk edit: 200 issues take two reads of the ids and one write") {
    Rig rig;
    std::vector<int> all;
    for (int i = 1; i <= 200; ++i) {
        all.push_back(i);
    }
    rig.Script.Task = [&](int request) { return request < 3 ? TaskAnswer("RUNNING") : TaskAnswer("COMPLETE", all); };
    const JiraBulkOutcome outcome = rig.Run(Keys(200));

    REQUIRE(outcome.Rows.size() == 200);
    CHECK(CountState(outcome.Rows, TrackerBulkRowState::Applied) == 200);
    CHECK(outcome.Rows[199].IssueId == "SMT-200");
    CHECK(rig.Script.Fetches.Snapshot().size() == 2);
    CHECK(rig.Script.TaskReads == 3);
    const std::vector<std::string> submits = rig.Script.Submits.Snapshot();
    REQUIRE(submits.size() == 1);
    const nlohmann::json body = nlohmann::json::parse(submits[0]);
    CHECK(body["selectedIssueIdsOrKeys"].size() == 200);
    CHECK(body["selectedIssueIdsOrKeys"][0] == "10001");
    CHECK(body["selectedActions"] == nlohmann::json::array({"assignee"}));
    CHECK(body["editedFieldsInput"]["singleSelectClearableUserPickerFields"][0]["user"]["accountId"] == "alice");
    CHECK(JiraBulkTaskMemory::Instance().TasksFor(rig.Site.TaskKey, "assignee", "SMT-1").empty());
}

TEST_CASE("Jira bulk edit: each issue gets the result that the task names") {
    Rig rig;
    rig.Script.Missing = {"SMT-5"};
    // SMT-3 is in neither list and still has its old value; SMT-4 is in neither list and has the new one.
    rig.Script.Task = [](int) {
        return TaskAnswer("COMPLETE", {1}, {{"10002", nlohmann::json::array({"Field is not on the edit screen"})}});
    };
    rig.Script.Holder = [](int number) { return number == 4 ? "alice" : "bob"; };
    const JiraBulkOutcome outcome = rig.Run(Keys(5));

    REQUIRE(outcome.Rows.size() == 5);
    CHECK(outcome.Rows[0].State == TrackerBulkRowState::Applied);
    CHECK(outcome.Rows[1].State == TrackerBulkRowState::Rejected);
    CHECK(outcome.Rows[1].Error.Detail.find("Field is not on the edit screen") != std::string::npos);
    CHECK(outcome.Rows[2].State == TrackerBulkRowState::Rejected);
    CHECK(outcome.Rows[3].State == TrackerBulkRowState::Applied);
    // Not returned by the site: never part of the write, sent alone afterwards.
    CHECK(outcome.Rows[4].State == TrackerBulkRowState::NotApplied);
    CHECK(smatchet::fieldedit::RouteBulkRow(outcome.Rows[4], false) == smatchet::fieldedit::BulkRowRoute::SendAlone);
    CHECK(rig.Script.Submits.Snapshot()[0].find("10005") == std::string::npos);
}

TEST_CASE("Jira bulk edit: a failed or cancelled task keeps what it did") {
    for (const char* status : {"FAILED", "CANCELLED", "DEAD"}) {
        CAPTURE(status);
        Rig rig;
        rig.Script.Task = [status](int) { return TaskAnswer(status, {1}); };
        const JiraBulkOutcome outcome = rig.Run(Keys(2));
        CHECK(outcome.Rows[0].State == TrackerBulkRowState::Applied);
        CHECK(outcome.Rows[1].State == TrackerBulkRowState::Rejected);
    }
}

TEST_CASE("Jira bulk edit: a refused request writes nothing and says how to go on") {
    using smatchet::fieldedit::BulkRowRoute;
    struct Case {
        int Status;
        BulkRowRoute Route;
        bool Refused;
    };
    for (const Case& one : {Case{400, BulkRowRoute::SendAlone, false}, Case{401, BulkRowRoute::ProbeSignIn, false},
                            Case{403, BulkRowRoute::SendAlone, true}, Case{404, BulkRowRoute::SendAlone, true},
                            Case{429, BulkRowRoute::Queue, false}}) {
        CAPTURE(one.Status);
        Rig rig;
        rig.Fx.ScriptStatus(kSubmitPath, one.Status, "POST");
        rig.Script.Holder = [](int) { return "alice"; }; // reading back would call the rows saved
        const std::size_t remembered = JiraBulkTaskMemory::Instance().Size();
        const JiraBulkOutcome outcome = rig.Run(Keys(2));
        CHECK(JiraBulkTaskMemory::Instance().Size() == remembered); // nothing runs, so no cell is held back
        CHECK(outcome.BulkRefused == one.Refused);
        CHECK(rig.Fx.RequestCount(kSubmitPath) == 1);
        for (const TrackerBulkRowResult& row : outcome.Rows) {
            CHECK(row.State == TrackerBulkRowState::NotApplied);
            CHECK(smatchet::fieldedit::RouteBulkRow(row, false) == one.Route);
        }
    }
}

TEST_CASE("Jira bulk edit: a lost answer to the write is read back, never sent again, and holds its cells back") {
    Rig rig;
    SUBCASE("no answer") { rig.Fx.ScriptStatus(kSubmitPath, 502, "POST"); }
    SUBCASE("an answer that names no task") { rig.Fx.ScriptRaw(kSubmitPath, 201, "{}", "application/json", "POST"); }
    rig.Script.Holder = [](int number) { return number == 1 ? "alice" : "bob"; };
    const JiraBulkOutcome outcome = rig.Run(Keys(2));
    CHECK(rig.Fx.RequestCount(kSubmitPath) == 1);
    CHECK(outcome.Rows[0].State == TrackerBulkRowState::Applied);
    CHECK(outcome.Rows[1].State == TrackerBulkRowState::Unknown); // Jira may still be about to write it

    // SMT-1 too: it may have been alice's before, and then Jira still writes it.
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr).WaitsForSetup);
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-2", nullptr).WaitsForSetup);
    CHECK(rig.Script.TaskReads == 0); // there is no task to ask about
    // Only for a while, since nothing can tell when Jira is done. This also drops the entry.
    const auto after = JiraBulkTaskMemory::Clock::now() + std::chrono::milliseconds(ShortTiming().LostAnswerHoldMs);
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-2", nullptr, after).IsOk());
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr, after).IsOk());
}

TEST_CASE("Jira bulk edit: after a lost answer the cells are held back even when all show the new value") {
    Rig rig;
    rig.Fx.ScriptStatus(kSubmitPath, 502, "POST");
    rig.Script.Holder = [](int) { return "alice"; };
    CHECK(CountState(rig.Run(Keys(2)).Rows, TrackerBulkRowState::Applied) == 2);
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr).WaitsForSetup);
    const auto after = JiraBulkTaskMemory::Clock::now() + std::chrono::milliseconds(ShortTiming().LostAnswerHoldMs);
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr, after).IsOk()); // drops the entry
}

TEST_CASE("Jira bulk edit: of two bulk edits of the same cells only the first is sent") {
    Rig rig;
    rig.Script.Task = [](int) { return TaskAnswer("COMPLETE", {1, 2}); };
    std::mutex mutex;
    JiraBulkOutcome second;
    rig.Script.OnSubmit = [&]() {
        const JiraBulkOutcome outcome = rig.Run(Keys(2));
        const std::lock_guard<std::mutex> lock(mutex);
        second = outcome;
    };
    CHECK(CountState(rig.Run(Keys(2)).Rows, TrackerBulkRowState::Applied) == 2);
    CHECK(rig.Fx.RequestCount(kSubmitPath) == 1);
    const std::lock_guard<std::mutex> lock(mutex);
    REQUIRE(second.Rows.size() == 2);
    for (const TrackerBulkRowResult& row : second.Rows) {
        CHECK(row.State == TrackerBulkRowState::NotApplied);
        CHECK(smatchet::fieldedit::RouteBulkRow(row, false) == smatchet::fieldedit::BulkRowRoute::Queue);
    }
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr).IsOk());
}

TEST_CASE("Jira bulk edit: a value that cannot be sent holds no cell back") {
    Rig rig;
    const nlohmann::json payload = {{"assignee", {{"accountId", "not UTF-8: \xff"}}}};
    CHECK_THROWS_AS(RunJiraBulkEdit(rig.Site, Assignee(), payload, Keys(2), nullptr, ShortTiming()),
                    nlohmann::json::exception);
    CHECK(rig.Fx.RequestCount(kSubmitPath) == 0);
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr).IsOk());
}

TEST_CASE("Jira bulk edit: a server that asks for long waits does not stretch the limits") {
    Rig rig;
    rig.Fx.ScriptRaw(kTaskPath, 503, "{}", "application/json", "GET", {{"Retry-After", "30"}});
    JiraBulkTiming timing = ShortTiming();
    timing.StallLimitMs = 40;
    timing.ReadBackLimitMs = 200;
    const auto started = std::chrono::steady_clock::now();
    const JiraBulkOutcome outcome = RunJiraBulkEdit(rig.Site, Assignee(), kPayload, Keys(2), nullptr, timing);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(20));
    CHECK(CountState(outcome.Rows, TrackerBulkRowState::Unknown) == 2);
}

TEST_CASE("Jira bulk edit: another account of the site waits for the task too") {
    Rig rig;
    JiraBulkTaskMemory::Instance().Remember(rig.Site.TaskKey, "77", "assignee", {"10001", "SMT-1"});
    TrackerConfig cfg = rig.Fx.Config();
    cfg.Email = "someone-else@example.com";
    rig.Script.Task = [](int) { return TaskAnswer("RUNNING"); };
    CHECK(CheckNoBulkEditRunning(MakeJiraBulkSite(cfg), {"assignee"}, "SMT-1", nullptr).IsRetryable());
}

TEST_CASE("Jira bulk edit: nothing is written when the ids cannot be read") {
    Rig rig;
    SUBCASE("unreachable: the rows can wait in the queue") {
        rig.Fx.ScriptStatus(kFetchPath, 503, "POST");
        for (const TrackerBulkRowResult& row : rig.Run(Keys(3)).Rows) {
            CHECK(row.State == TrackerBulkRowState::NotApplied);
            CHECK(smatchet::fieldedit::RouteBulkRow(row, false) == smatchet::fieldedit::BulkRowRoute::Queue);
        }
    }
    SUBCASE("not JSON") {
        rig.Fx.ScriptRaw(kFetchPath, 200, "<html>", "text/html", "POST");
        CHECK(CountState(rig.Run(Keys(3)).Rows, TrackerBulkRowState::NotApplied) == 3);
    }
    CHECK(rig.Fx.RequestCount(kSubmitPath) == 0);
}

TEST_CASE("Jira bulk edit: stopping") {
    Rig rig;
    std::atomic<bool> stop{false};
    const std::function<bool()> shouldStop = [&stop]() { return stop.load(); };
    SUBCASE("before anything is sent") {
        stop.store(true);
        const JiraBulkOutcome outcome = rig.Run(Keys(2), shouldStop);
        CHECK(CountState(outcome.Rows, TrackerBulkRowState::NotApplied) == 2);
        CHECK(rig.Fx.RequestCount(kFetchPath) == 0);
    }
    SUBCASE("while the ids are read") {
        rig.Script.OnFetch = [&stop]() { stop.store(true); };
        const std::size_t remembered = JiraBulkTaskMemory::Instance().Size();
        const JiraBulkOutcome outcome = rig.Run(Keys(2), shouldStop);
        CHECK(CountState(outcome.Rows, TrackerBulkRowState::NotApplied) == 2);
        CHECK(rig.Fx.RequestCount(kSubmitPath) == 0);
        CHECK(JiraBulkTaskMemory::Instance().Size() == remembered);
    }
    SUBCASE("right before the send, while an earlier bulk edit is asked about") {
        JiraBulkTaskMemory::Instance().Remember(rig.Site.TaskKey, "77", "assignee", {"10001", "SMT-1"});
        rig.Script.Task = [&stop](int) {
            stop.store(true);
            return TaskAnswer("RUNNING");
        };
        const JiraBulkOutcome outcome = rig.Run(Keys(2), shouldStop);
        CHECK(rig.Script.TaskReads == 1);
        CHECK(CountState(outcome.Rows, TrackerBulkRowState::NotApplied) == 2);
        CHECK(rig.Fx.RequestCount(kSubmitPath) == 0);
    }
    SUBCASE("while Jira works: unknown, and the task is remembered") {
        rig.Script.Task = [](int) { return TaskAnswer("RUNNING"); };
        rig.Script.OnSubmit = [&stop]() { stop.store(true); };
        const JiraBulkOutcome outcome = rig.Run(Keys(2), shouldStop);
        CHECK(CountState(outcome.Rows, TrackerBulkRowState::Unknown) == 2);
        CHECK(JiraBulkTaskMemory::Instance().TasksFor(rig.Site.TaskKey, "assignee", "SMT-1").size() == 1);
    }
}

TEST_CASE("Jira bulk edit: a task that does not end leaves rows open and holds later edits of those cells back") {
    Rig rig;
    std::atomic<bool> finished{false};
    rig.Script.Task = [&finished](int) { return TaskAnswer(finished ? "COMPLETE" : "RUNNING", {1, 2}); };
    rig.Timing.StallLimitMs = 40;
    const JiraBulkOutcome outcome = rig.Run(Keys(2));
    rig.Timing = ShortTiming();
    CHECK(CountState(outcome.Rows, TrackerBulkRowState::Unknown) == 2);

    const TrackerError waits = CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr);
    CHECK(waits.IsRetryable());
    CHECK(waits.RequestNotSent);
    CHECK(waits.WaitsForSetup);
    CHECK(CheckNoBulkEditRunning(rig.Site, {"labels"}, "SMT-1", nullptr).IsOk());
    CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-3", nullptr).IsOk());

    SUBCASE("a second bulk edit leaves those rows out, with no new question right after the last one") {
        const int before = rig.Script.TaskReads;
        rig.Script.Task = [](int) { return TaskAnswer("COMPLETE", {3}); };
        const JiraBulkOutcome second = rig.Run(Keys(3));
        CHECK(second.Rows[0].State == TrackerBulkRowState::NotApplied);
        CHECK(second.Rows[1].State == TrackerBulkRowState::NotApplied);
        CHECK(smatchet::fieldedit::RouteBulkRow(second.Rows[1], false) == smatchet::fieldedit::BulkRowRoute::Queue);
        CHECK(second.Rows[2].State == TrackerBulkRowState::Applied);
        CHECK(rig.Script.TaskReads == before + 1); // for its own task
    }
    SUBCASE("the edit goes through once the task has ended, and later edits ask no more") {
        finished = true;
        const int before = rig.Script.TaskReads;
        CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-2", nullptr).WaitsForSetup);
        CHECK(rig.Script.TaskReads == before); // the last answer is used again for a moment
        CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr, Later()).IsOk());
        CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-2", nullptr, Later()).IsOk());
        CHECK(rig.Script.TaskReads == before + 1);
    }
    SUBCASE("a status that cannot be read is no permission to write") {
        rig.Fx.ScriptStatus(kTaskPath, 401);
        CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr, Later()).Kind == TrackerErrorKind::Auth);
        rig.Fx.ScriptStatus(kTaskPath, 403);
        CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr, Later()).WaitsForSetup);
    }
    SUBCASE("a slow refusal of the status is not asked for again at once") {
        rig.Fx.ScriptRaw(kTaskPath, 503, "{}", "application/json", "GET", {{"Retry-After", "1"}});
        JiraBulkTaskMemory::Instance().Forget(rig.Site.TaskKey, "77"); // a new entry has no answer yet
        JiraBulkTaskMemory::Instance().Remember(rig.Site.TaskKey, "77", "assignee", {"SMT-1", "SMT-2"});
        CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr).WaitsForSetup);
        const int requests = rig.Fx.RequestCount(kTaskPath);
        CHECK(CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-2", nullptr).WaitsForSetup);
        CHECK(rig.Fx.RequestCount(kTaskPath) == requests);
    }
    SUBCASE("a site that cannot be reached is reported as such") {
        rig.Fx.ScriptCutOff(kTaskPath, 200, "{");
        const TrackerError unreachable = CheckNoBulkEditRunning(rig.Site, {"assignee"}, "SMT-1", nullptr, Later());
        CHECK(unreachable.IsTransport());
        CHECK(unreachable.RequestNotSent);
        CHECK_FALSE(unreachable.WaitsForSetup);
    }
}

TEST_CASE("Jira bulk edit: an edit of the same cell is held back from the moment the bulk edit is sent") {
    Rig rig;
    const auto isHeld = [&rig](const std::string& issue) {
        return !CheckNoBulkEditRunning(rig.Site, {"assignee"}, issue, nullptr).IsOk();
    };
    std::atomic<bool> heldWhileSending{false};
    rig.Script.OnSubmit = [&]() { heldWhileSending = isHeld("SMT-1") && !isHeld("SMT-3"); };
    rig.Script.Task = [](int request) { return TaskAnswer(request <= 3 ? "RUNNING" : "COMPLETE", {1, 2}); };
    // Runs on the thread of the bulk edit, between its status requests.
    bool asked = false;
    bool heldWhileRunning = false;
    const std::function<bool()> askOnce = [&]() {
        if (!asked && rig.Script.TaskReads > 0) {
            asked = true;
            heldWhileRunning = isHeld("10001") && !isHeld("SMT-3");
        }
        return false;
    };
    CHECK(CountState(rig.Run(Keys(2), askOnce).Rows, TrackerBulkRowState::Applied) == 2);
    CHECK(heldWhileSending);
    CHECK(heldWhileRunning);
    CHECK_FALSE(isHeld("SMT-1"));
    CHECK(JiraBulkTaskMemory::Instance().TasksFor(rig.Site.TaskKey, "assignee", "SMT-1").empty());
}

TEST_CASE("Jira bulk edit: a task that ends during the read-back settles its rows") {
    Rig rig;
    JiraBulkTiming timing = ShortTiming();
    timing.FollowLimitMs = 0; // give up following at once
    rig.Script.Task = [](int request) {
        return request == 1 ? TaskAnswer("RUNNING")
                            : TaskAnswer("COMPLETE", {1}, {{"10002", nlohmann::json::array({"No permission"})}});
    };
    const JiraBulkOutcome outcome = RunJiraBulkEdit(rig.Site, Assignee(), kPayload, Keys(2), nullptr, timing);
    CHECK(outcome.Rows[0].State == TrackerBulkRowState::Applied);
    CHECK(outcome.Rows[1].State == TrackerBulkRowState::Rejected);
    CHECK(JiraBulkTaskMemory::Instance().TasksFor(rig.Site.TaskKey, "assignee", "SMT-1").empty());
}

TEST_CASE("JiraClient: which sites and values it takes for many issues") {
    smatchet_tests::TestEnvGuard guard;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Email = "me@example.com";
    cfg.ApiToken = "token";
    const auto limitsOn = [&cfg](const std::string& domain, const TrackerField& field,
                                 const std::vector<std::string>& values) {
        cfg.Domain = domain;
        ConfigManager::Save(cfg);
        return JiraClient().BulkFieldEditLimits(field, values);
    };
    TrackerField summary;
    summary.Id = "summary";
    summary.Type = "string";
    CHECK(limitsOn("https://acme.atlassian.net", Assignee(), {"alice"}).MinRows == 10);
    CHECK(limitsOn("acme.atlassian.net", Assignee(), {"alice"}).MaxRows == 200);
    CHECK(limitsOn("https://acme.atlassian.net", Assignee(), {}).MaxRows == 0); // a cleared value
    CHECK(limitsOn("https://acme.atlassian.net", summary, {"text"}).MaxRows == 0);
    CHECK(limitsOn("https://jira.example.com", Assignee(), {"alice"}).MaxRows == 0); // Server / Data Center
}

TEST_CASE("JiraClient: a refused bulk edit is remembered for that account only") {
    smatchet_tests::TestEnvGuard guard;
    Rig rig;
    SaveLoopbackJiraConfig(rig.Fx);
    JiraClient client;
    rig.Fx.ScriptStatus(kSubmitPath, 403, "POST");
    const auto run = [&client]() {
        return CountState(client.BulkUpdateField(Assignee(), {"alice"}, kPayload, Keys(2), nullptr),
                          TrackerBulkRowState::NotApplied);
    };
    CHECK(run() == 2);
    CHECK(run() == 2);
    CHECK(rig.Fx.RequestCount(kSubmitPath) == 1); // the second part of the job did not ask again

    TrackerConfig cfg = ConfigManager::Load();
    cfg.Email = "someone-else@example.com";
    ConfigManager::Save(cfg);
    CHECK(run() == 2);
    CHECK(rig.Fx.RequestCount(kSubmitPath) == 2);
}

TEST_CASE("JiraClient: a single save waits for the bulk edit that may still write its cell") {
    smatchet_tests::TestEnvGuard guard;
    Rig rig;
    SaveLoopbackJiraConfig(rig.Fx);
    rig.Fx.ScriptJson("/rest/api/3/issue/SMT-1", nlohmann::json::object(), "PUT");
    std::atomic<bool> finished{false};
    rig.Script.Task = [&finished](int) { return TaskAnswer(finished ? "COMPLETE" : "RUNNING", {1}); };
    JiraClient client;
    JiraBulkTaskMemory::Instance().Remember(MakeJiraBulkSite(ConfigManager::Load()).TaskKey, "77", "assignee",
                                            {"10001", "SMT-1"});

    const nlohmann::json bob = {{"assignee", {{"accountId", "bob"}}}};
    {
        const smatchet_tests::AuditEventWindow audit; // the queue asks again on every pass, so no entries
        const TrackerError held = client.UpdateIssueFields("SMT-1", bob);
        CHECK(held.IsRetryable());
        CHECK(held.WaitsForSetup);
        bool read = false;
        CHECK(audit.FailedResults("issue_update_fields", read).empty());
        CHECK(read);
    }
    CHECK(rig.Fx.RequestCount("/rest/api/3/issue/SMT-1") == 0);
    CHECK(client.UpdateIssueFields("SMT-1", {{"summary", "free"}}).IsOk()); // another field is not held

    const std::string taskKey = MakeJiraBulkSite(ConfigManager::Load()).TaskKey;
    const auto askAgain = [&taskKey]() { // as if the last answer were older
        JiraBulkTaskMemory::Instance().Forget(taskKey, "77");
        JiraBulkTaskMemory::Instance().Remember(taskKey, "77", "assignee", {"10001", "SMT-1"});
    };
    askAgain();
    rig.Fx.ScriptStatus(kTaskPath, 401);
    {
        const smatchet_tests::AuditEventWindow audit; // the sign-in is refused: an edit that failed, once
        CHECK(client.UpdateIssueFields("SMT-1", bob).Kind == TrackerErrorKind::Auth);
        bool read = false;
        CHECK(audit.FailedResults("issue_update_fields", read).size() == 1);
        CHECK(read);
    }
    CHECK(rig.Fx.RequestCount("/rest/api/3/issue/SMT-1") == 1);

    rig.Fx.ScriptStatus(kTaskPath, 0);
    finished = true;
    CHECK(client.UpdateIssueFields("SMT-1", bob).IsOk());
    CHECK(rig.Fx.RequestCount("/rest/api/3/issue/SMT-1") == 2);
}
