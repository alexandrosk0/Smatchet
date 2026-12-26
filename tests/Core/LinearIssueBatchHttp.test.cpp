// One value for many Linear issues with one issueBatchUpdate (docs/plans/bulk-edit-one-request.md), against an
// in-process loopback server over real cpr HTTP. The cfg-less client path runs under TestEnvGuard.

#include "FieldEditBulkPure.h"
#include "HttpRequestCapture.h"
#include "ITrackerIssueMutations.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "LinearIssueBatchMutation.h"
#include "TestEnvGuard.h"
#include "Tracker/LinearBatchPure.h"
#include "Tracker/TrackerBulkEditWait.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace {

using smatchet::linear::RunIssueBatchUpdate;
using smatchet_tests::HttpRequestCapture;

const std::string kPath = "/graphql";
const std::vector<long> kShortDelays = {1, 1, 1};

std::string UuidOf(const std::string& identifier) { return "uuid-" + identifier; }

std::vector<std::string> Keys(int count) {
    std::vector<std::string> keys;
    for (int i = 1; i <= count; ++i) {
        keys.push_back("ENG-" + std::to_string(i));
    }
    return keys;
}

nlohmann::json LookupAnswer(const std::vector<std::string>& identifiers) {
    nlohmann::json nodes = nlohmann::json::array();
    for (const std::string& identifier : identifiers) {
        nodes.push_back(nlohmann::json{{"id", UuidOf(identifier)}, {"identifier", identifier}});
    }
    nlohmann::json answer;
    answer["data"]["issues"]["nodes"] = nodes;
    return answer;
}

nlohmann::json UpdateAnswer(const std::vector<std::string>& identifiers, bool success = true) {
    nlohmann::json issues = nlohmann::json::array();
    for (const std::string& identifier : identifiers) {
        issues.push_back(nlohmann::json{{"id", UuidOf(identifier)}});
    }
    nlohmann::json answer;
    answer["data"]["issueBatchUpdate"]["success"] = success;
    answer["data"]["issueBatchUpdate"]["issues"] = issues;
    return answer;
}

nlohmann::json ErrorAnswer(const std::string& message, const std::string& code) {
    nlohmann::json error;
    error["message"] = message;
    error["extensions"]["code"] = code;
    nlohmann::json answer;
    answer["errors"] = nlohmann::json::array({error});
    return answer;
}

// The issues as read back, each with this assignee.
nlohmann::json AssigneeAnswer(const std::vector<std::string>& identifiers, const std::string& assignee) {
    nlohmann::json nodes = nlohmann::json::array();
    for (const std::string& identifier : identifiers) {
        nlohmann::json node;
        node["id"] = UuidOf(identifier);
        node["assignee"]["id"] = assignee;
        nodes.push_back(node);
    }
    nlohmann::json answer;
    answer["data"]["issues"]["nodes"] = nodes;
    return answer;
}

// Answers the lookup, the write and the read-back separately and counts each.
struct BatchScript {
    HttpRequestCapture Writes;
    std::atomic<int> Lookups{0};
    std::atomic<int> ReadBacks{0};
    nlohmann::json Lookup;
    nlohmann::json Update;
    nlohmann::json ReadBack;
    std::function<void()> OnLookup;

    void Install(JiraCatalogHttpFixture& fx) {
        fx.ScriptHandler(
            kPath,
            [this](const httplib::Request& req) {
                if (req.body.find("issueBatchUpdate") != std::string::npos) {
                    Writes.Push(req.body);
                    return Update;
                }
                if (req.body.find("identifier") != std::string::npos) {
                    ++Lookups;
                    if (OnLookup) {
                        OnLookup();
                    }
                    return Lookup;
                }
                ++ReadBacks;
                return ReadBack;
            },
            "POST");
    }
};

smatchet::linear::LinearRequestAuth AuthFor(const JiraCatalogHttpFixture& fx) {
    smatchet::linear::LinearRequestAuth auth;
    auth.ApiUrl = "http://127.0.0.1:" + std::to_string(fx.Port()) + kPath;
    auth.ApiKey = "fixture-key";
    return auth;
}

std::size_t CountState(const std::vector<TrackerBulkRowResult>& rows, TrackerBulkRowState state) {
    std::size_t count = 0;
    for (const TrackerBulkRowResult& row : rows) {
        count += row.State == state ? 1u : 0u;
    }
    return count;
}

const nlohmann::json kInput = {{"assigneeId", "user-alice"}};

} // namespace

TEST_CASE("Linear batch: 50 issues take one lookup and one write") {
    JiraCatalogHttpFixture fx;
    BatchScript script;
    const std::vector<std::string> keys = Keys(50);
    script.Lookup = LookupAnswer(keys);
    script.Update = UpdateAnswer(keys);
    script.Install(fx);

    const std::vector<TrackerBulkRowResult> rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, nullptr, {});

    REQUIRE(rows.size() == 50);
    CHECK(CountState(rows, TrackerBulkRowState::Applied) == 50);
    CHECK(rows[7].IssueId == "ENG-8");
    CHECK(rows[7].Error.IsOk());
    CHECK(fx.RequestCount(kPath) == 2);
    const std::vector<std::string> writes = script.Writes.Snapshot();
    REQUIRE(writes.size() == 1);
    const nlohmann::json variables = nlohmann::json::parse(writes[0])["variables"];
    CHECK(variables["ids"].size() == 50);
    CHECK(variables["ids"][0] == UuidOf("ENG-1"));
    CHECK(variables["input"] == kInput);
}

TEST_CASE("Linear batch: a row counts as saved only when Linear's answer lists it") {
    JiraCatalogHttpFixture fx;
    BatchScript script;
    const std::vector<std::string> keys = Keys(3);
    script.Lookup = LookupAnswer(keys);
    script.Update = UpdateAnswer({"ENG-1", "ENG-3"});

    SUBCASE("the read-back shows the value: saved") {
        script.ReadBack = AssigneeAnswer(keys, "user-alice");
        script.Install(fx);
        const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, nullptr, kShortDelays);
        CHECK(CountState(rows, TrackerBulkRowState::Applied) == 3);
        CHECK(script.ReadBacks == 1);
    }
    SUBCASE("the read-back shows another value: not confirmed, and never written again") {
        script.ReadBack = AssigneeAnswer(keys, "user-bob");
        script.Install(fx);
        const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, nullptr, kShortDelays);
        CHECK(rows[0].State == TrackerBulkRowState::Applied);
        CHECK(rows[1].State == TrackerBulkRowState::Unknown);
        CHECK_FALSE(rows[1].Error.IsOk());
        CHECK(rows[2].State == TrackerBulkRowState::Applied);
        CHECK(script.ReadBacks == 3);
        CHECK(script.Writes.Snapshot().size() == 1);
    }
}

TEST_CASE("Linear batch: an answer that does not say what happened is settled by reading back") {
    JiraCatalogHttpFixture fx;
    BatchScript script;
    const std::vector<std::string> keys = Keys(2);
    script.Lookup = LookupAnswer(keys);
    script.ReadBack = AssigneeAnswer(keys, "user-alice");
    SUBCASE("internal error, after which the write may have run") {
        script.Update = ErrorAnswer("boom", "INTERNAL_SERVER_ERROR");
    }
    SUBCASE("no payload") { script.Update = nlohmann::json{{"data", nlohmann::json::object()}}; }
    SUBCASE("an error below the mutation: the write ran, reading one issue back failed") {
        script.Update = ErrorAnswer("no access to this issue", "FORBIDDEN");
        script.Update["errors"][0]["extensions"]["userError"] = true;
        script.Update["errors"][0]["path"] = nlohmann::json::array({"issueBatchUpdate", "issues", 1});
        script.Update["data"] = nullptr;
    }
    SUBCASE("an error that does not blame the input") {
        script.Update = ErrorAnswer("no such state", "INVALID_INPUT");
        script.Update["data"] = nullptr;
    }
    SUBCASE("an error next to the mutation's payload") {
        script.Update = UpdateAnswer({"ENG-1"});
        script.Update["errors"] = ErrorAnswer("partly", "INVALID_INPUT")["errors"];
    }
    script.Install(fx);
    const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, nullptr, kShortDelays);
    CHECK(CountState(rows, TrackerBulkRowState::Applied) == 2);
    CHECK(script.Writes.Snapshot().size() == 1);
}

TEST_CASE("Linear batch: a refused write is NotApplied, keeps its kind and is not read back") {
    JiraCatalogHttpFixture fx;
    BatchScript script;
    const std::vector<std::string> keys = Keys(2);
    script.Lookup = LookupAnswer(keys);
    TrackerErrorKind expected = TrackerErrorKind::None;
    SUBCASE("bad input") {
        script.Update = ErrorAnswer("no such state", "INVALID_INPUT");
        expected = TrackerErrorKind::InvalidRequest;
    }
    SUBCASE("bad input, with the path of the mutation itself") {
        script.Update = ErrorAnswer("no such state", "INVALID_INPUT");
        script.Update["errors"][0]["path"] = nlohmann::json::array({"issueBatchUpdate"});
        script.Update["errors"][0]["extensions"]["userError"] = true;
        script.Update["data"] = nullptr;
        expected = TrackerErrorKind::InvalidRequest;
    }
    SUBCASE("no access to one of the tickets: no refused sign-in, so each row is tried by itself") {
        script.Update = ErrorAnswer("no access", "FORBIDDEN");
        script.Update["errors"][0]["path"] = nlohmann::json::array({"issueBatchUpdate"});
        script.Update["data"] = nullptr;
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("rate limit") {
        script.Update = ErrorAnswer("slow down", "RATELIMITED");
        expected = TrackerErrorKind::RateLimited;
    }
    SUBCASE("success=false") {
        script.Update = UpdateAnswer({}, false);
        expected = TrackerErrorKind::InvalidRequest;
    }
    script.Install(fx);
    const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, nullptr, kShortDelays);
    REQUIRE(rows.size() == 2);
    CHECK(CountState(rows, TrackerBulkRowState::NotApplied) == 2);
    CHECK(rows[0].Error.Kind == expected);
    CHECK_FALSE(smatchet::fieldedit::IsSignInRefusal(rows[0].Error));
    CHECK(script.ReadBacks == 0);
}

TEST_CASE("Linear batch: an issue the lookup misses is left for a single save") {
    JiraCatalogHttpFixture fx;
    BatchScript script;
    script.Lookup = LookupAnswer({"ENG-1", "ENG-3"});
    script.Update = UpdateAnswer({"ENG-1", "ENG-3"});
    script.Install(fx);
    const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, {"ENG-1", "not a key", "ENG-2", "ENG-3"}, nullptr, {});
    REQUIRE(rows.size() == 4);
    CHECK(rows[0].State == TrackerBulkRowState::Applied);
    CHECK(rows[1].State == TrackerBulkRowState::NotApplied);
    CHECK(rows[2].State == TrackerBulkRowState::NotApplied);
    CHECK(rows[2].Error.Kind == TrackerErrorKind::NotFound);
    CHECK(rows[3].State == TrackerBulkRowState::Applied);
}

TEST_CASE("Linear batch: a failed lookup writes nothing and keeps the kind of the failure") {
    JiraCatalogHttpFixture fx;
    const std::vector<std::string> keys = Keys(2);
    SUBCASE("a revoked key is a sign-in failure, not one to retry later") {
        fx.ScriptStatus(kPath, 401, "POST");
        const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, nullptr, kShortDelays);
        CHECK(CountState(rows, TrackerBulkRowState::NotApplied) == 2);
        CHECK(rows[0].Error.Kind == TrackerErrorKind::Auth);
        CHECK_FALSE(rows[0].Error.IsRetryable());
        CHECK(smatchet::fieldedit::IsSignInRefusal(rows[0].Error));
        CHECK(fx.RequestCount(kPath) == 1);
    }
    SUBCASE("a server error can be retried") {
        fx.ScriptStatus(kPath, 503, "POST");
        const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, nullptr, kShortDelays);
        CHECK(CountState(rows, TrackerBulkRowState::NotApplied) == 2);
        CHECK(rows[1].Error.IsRetryable());
        CHECK(rows[1].Error.RequestNotSent);
        CHECK(fx.RequestCount(kPath) == 1);
    }
}

TEST_CASE("Linear batch: stopping") {
    JiraCatalogHttpFixture fx;
    BatchScript script;
    const std::vector<std::string> keys = Keys(2);
    script.Lookup = LookupAnswer(keys);
    script.Update = ErrorAnswer("boom", "INTERNAL_SERVER_ERROR");
    std::atomic<bool> stop{false};
    const auto shouldStop = [&stop]() { return stop.load(); };

    SUBCASE("before the lookup: no request") {
        script.Install(fx);
        stop = true;
        const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, shouldStop, kShortDelays);
        CHECK(CountState(rows, TrackerBulkRowState::NotApplied) == 2);
        CHECK(rows[0].Error.Kind == TrackerErrorKind::Cancelled);
        CHECK(fx.RequestCount(kPath) == 0);
    }
    SUBCASE("directly before the write: nothing sent, so nothing is in doubt") {
        script.OnLookup = [&stop]() { stop = true; };
        script.Install(fx);
        const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, shouldStop, kShortDelays);
        CHECK(CountState(rows, TrackerBulkRowState::NotApplied) == 2);
        CHECK(rows[0].Error.Kind == TrackerErrorKind::Cancelled);
        CHECK(script.Writes.Snapshot().empty());
    }
    SUBCASE("while waiting to read back: the rows stay unknown") {
        std::atomic<int> asked{0};
        script.Install(fx);
        const auto afterTheWrite = [&asked]() { return ++asked > 3; };
        const auto rows = RunIssueBatchUpdate(AuthFor(fx), kInput, keys, afterTheWrite, {60000});
        CHECK(CountState(rows, TrackerBulkRowState::Unknown) == 2);
        CHECK(script.ReadBacks == 0);
    }
}

TEST_CASE("Linear batch: more than 50 issues, or no value, sends nothing") {
    JiraCatalogHttpFixture fx;
    CHECK(CountState(RunIssueBatchUpdate(AuthFor(fx), kInput, Keys(51), nullptr, {}),
                     TrackerBulkRowState::NotApplied) == 51);
    CHECK(CountState(RunIssueBatchUpdate(AuthFor(fx), nlohmann::json::object(), Keys(2), nullptr, {}),
                     TrackerBulkRowState::NotApplied) == 2);
    CHECK(fx.RequestCount(kPath) == 0);
}

TEST_CASE("LinearClient: bulk limits per field, and the write goes to the configured account") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    LinearClient client(AuthFor(fx).ApiUrl, "fixture-key");
    TrackerField field;

    field.Id = "assignee";
    CHECK(client.BulkFieldEditLimits(field, {"user-alice"}).MinRows == 2);
    CHECK(client.BulkFieldEditLimits(field, {"user-alice"}).MaxRows == 50);
    field.Id = "description";
    CHECK(client.BulkFieldEditLimits(field, {"text"}).MaxRows == 0);
    field.Id = "priority";
    CHECK(client.BulkFieldEditLimits(field, {"nonsense"}).MaxRows == 0);
    field.Id = "resolution";
    CHECK(client.BulkFieldEditLimits(field, {"Done"}).MaxRows == 0);

    const nlohmann::json payload = {{"summary", "renamed"}};
    field.Id = "summary";
    const auto withoutKey = client.BulkUpdateField(field, {"renamed"}, payload, Keys(2), nullptr);
    CHECK(CountState(withoutKey, TrackerBulkRowState::NotApplied) == 2);
    CHECK(withoutKey[0].Error.Kind == TrackerErrorKind::Auth);
    CHECK(fx.RequestCount(kPath) == 0);

    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = AuthFor(fx).ApiUrl;
    cfg.LinearApiKey = "fixture-key";
    ConfigManager::Save(cfg);
    BatchScript script;
    script.Lookup = LookupAnswer(Keys(2));
    script.Update = UpdateAnswer(Keys(2));
    script.Install(fx);
    const auto rows = client.BulkUpdateField(field, {"renamed"}, payload, Keys(2), nullptr);
    CHECK(CountState(rows, TrackerBulkRowState::Applied) == 2);
    const std::vector<std::string> writes = script.Writes.Snapshot();
    REQUIRE(writes.size() == 1);
    CHECK(nlohmann::json::parse(writes[0])["variables"]["input"] == nlohmann::json{{"title", "renamed"}});
}

TEST_CASE("LinearClient: a batch keeps the account it began with when the user signs in to another one") {
    JiraCatalogHttpFixture fx;
    JiraCatalogHttpFixture other;
    smatchet_tests::TestEnvGuard env;
    LinearClient client(AuthFor(fx).ApiUrl, "fixture-key");
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = AuthFor(fx).ApiUrl;
    cfg.LinearApiKey = "fixture-key";
    ConfigManager::Save(cfg);
    BatchScript script;
    script.Lookup = LookupAnswer(Keys(2));
    script.Update = UpdateAnswer({"ENG-1"}); // ENG-2 has to be read back
    script.ReadBack["data"]["issues"]["nodes"] =
        nlohmann::json::array({nlohmann::json{{"id", UuidOf("ENG-2")}, {"title", "renamed"}}});
    script.OnLookup = [&cfg, &other]() {
        TrackerConfig switched = cfg;
        switched.LinearBaseUrl = AuthFor(other).ApiUrl;
        switched.LinearApiKey = "other-key";
        ConfigManager::Save(switched);
    };
    script.Install(fx);
    TrackerField field;
    field.Id = "summary";
    const auto rows = client.BulkUpdateField(field, {"renamed"}, {{"summary", "renamed"}}, Keys(2), nullptr);
    CHECK(CountState(rows, TrackerBulkRowState::Applied) == 2);
    CHECK(script.Writes.Snapshot().size() == 1);
    CHECK(script.ReadBacks == 1);
    CHECK(other.RequestCount(kPath) == 0);
}

TEST_CASE("LinearClient: a batch is not sent to a team configured after the client was made") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = AuthFor(fx).ApiUrl;
    cfg.LinearApiKey = "fixture-key";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearTeamId = "team-eng";
    ConfigManager::Save(cfg);
    LinearClient client(cfg);
    BatchScript script;
    script.Lookup = LookupAnswer(Keys(2));
    script.Update = UpdateAnswer(Keys(2));
    script.Install(fx);
    TrackerField field;
    field.Id = "summary";
    const nlohmann::json payload = {{"summary", "renamed"}};
    CHECK(CountState(client.BulkUpdateField(field, {"renamed"}, payload, Keys(2), nullptr),
                     TrackerBulkRowState::Applied) == 2);
    const auto sentBefore = fx.RequestCount(kPath);

    cfg.LinearTeamKey = "OPS";
    cfg.LinearTeamId = "team-ops";
    ConfigManager::Save(cfg);
    const auto rows = client.BulkUpdateField(field, {"renamed"}, payload, Keys(2), nullptr);
    REQUIRE(rows.size() == 2);
    CHECK(CountState(rows, TrackerBulkRowState::NotApplied) == 2);
    CHECK(rows[1].Error.Kind == TrackerErrorKind::Transport); // retryable, so the edit waits for its own team
    CHECK(rows[1].Error.RequestNotSent);
    CHECK(fx.RequestCount(kPath) == sentBefore);
}

TEST_CASE("Linear batch: comparing an issue with the value that was written") {
    using smatchet::linear::IssueBatchValuesDocument;
    using smatchet::linear::IssueNodeHoldsInput;
    const nlohmann::json labels = nlohmann::json::parse(R"({"labels":{"nodes":[{"id":"b"},{"id":"a"}]}})");
    CHECK(IssueNodeHoldsInput(labels, nlohmann::json::parse(R"({"labelIds":["a","b"]})")));
    CHECK_FALSE(IssueNodeHoldsInput(labels, nlohmann::json::parse(R"({"labelIds":["a"]})")));
    CHECK_FALSE(IssueNodeHoldsInput(nlohmann::json::object(), nlohmann::json::parse(R"({"labelIds":[]})")));

    const nlohmann::json cleared = nlohmann::json::parse(R"({"assigneeId":null})");
    CHECK(IssueNodeHoldsInput(nlohmann::json::parse(R"({"assignee":null})"), cleared));
    CHECK_FALSE(IssueNodeHoldsInput(nlohmann::json::parse(R"({"assignee":{"id":"x"}})"), cleared));
    CHECK_FALSE(IssueNodeHoldsInput(nlohmann::json::object(), cleared));

    CHECK(IssueNodeHoldsInput(nlohmann::json::parse(R"({"priority":2})"), nlohmann::json{{"priority", 2}}));
    CHECK_FALSE(IssueNodeHoldsInput(nlohmann::json::parse(R"({"other":1})"), nlohmann::json{{"other", 1}}));
    CHECK_FALSE(IssueNodeHoldsInput(nlohmann::json::array(), nlohmann::json::object()));

    CHECK(IssueBatchValuesDocument(kInput).find("assignee{ id }") != std::string::npos);
    CHECK(IssueBatchValuesDocument(kInput).find("labels") == std::string::npos);
    CHECK(IssueBatchValuesDocument(nlohmann::json{{"other", 1}}).empty());
    CHECK(smatchet::linear::FindIssueNodes(nlohmann::json()) == nullptr);
    CHECK(smatchet::linear::FindIssueNodes(nlohmann::json{{"nodes", "none"}}) == nullptr);
}

TEST_CASE("WaitUnlessStopped ends early, and only then returns false") {
    using smatchet::tracker::WaitUnlessStopped;
    CHECK(WaitUnlessStopped(1, nullptr));
    CHECK(WaitUnlessStopped(0, []() { return false; }));
    CHECK_FALSE(WaitUnlessStopped(0, []() { return true; }));
    int asked = 0;
    CHECK_FALSE(WaitUnlessStopped(60000, [&asked]() { return ++asked == 2; }));
    CHECK(asked == 2);
}
