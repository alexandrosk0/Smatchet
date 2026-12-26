// Parents and sub-issues on Linear: what the client asks for, what it makes of the answer, and which failures it
// reports. A scripted server on the loopback address stands in for Linear.

#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "LinearIssueMappingPure.h"
#include "LinearMutationPure.h"
#include "Config/ConfigManager.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace {

const char* const kPath = "/graphql";

nlohmann::json Node(const std::string& key) {
    nlohmann::json node = nlohmann::json::object();
    node["identifier"] = key;
    node["title"] = "Title of " + key;
    return node;
}

nlohmann::json Page(const nlohmann::json& nodes) {
    nlohmann::json page = nlohmann::json::object();
    page["data"]["issues"]["nodes"] = nodes;
    page["data"]["issues"]["pageInfo"]["hasNextPage"] = false;
    page["data"]["issues"]["pageInfo"]["endCursor"] = nullptr;
    return page;
}

TrackerConfig ConfigFor(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port()) + kPath;
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamKey = "ENG";
    return cfg;
}

std::vector<std::string> Keys(int count) {
    std::vector<std::string> keys;
    for (int i = 1; i <= count; ++i) {
        keys.push_back("ENG-" + std::to_string(i));
    }
    return keys;
}

} // namespace

TEST_CASE("Linear parents: a parent in the answer is not read") {
    nlohmann::json node = Node("ENG-2");
    node["parent"] = Node("ENG-1");
    const CachedTicket ticket = smatchet::linear::MapLinearIssueNodeToCachedTicket(node);
    CHECK(ticket.id == "ENG-2");
    CHECK(ticket.fieldValues.count("parent") == 0);
}

TEST_CASE("Linear parents: a new issue is created without its parent") {
    IssueDraft draft;
    draft.ParentKey = "ENG-1";
    draft.FieldValues["summary"] = "Child";
    const auto input = smatchet::linear::BuildIssueCreateInput(draft, {}, "team-uuid", "");
    REQUIRE(input.has_value());
    CHECK(input.value() == nlohmann::json::parse(R"({"teamId":"team-uuid","title":"Child"})"));
}

TEST_CASE("Linear parents: sub-issues are not asked for") {
    JiraCatalogHttpFixture fx;
    LinearClient client("http://bogus.invalid", "ctor-key");
    bool truncated = true;
    const auto children = client.FetchChildrenOfKeysReportingTruncation(
        ConfigFor(fx), {"ENG-1"}, ViewsStore(), []() { return false; }, truncated);
    REQUIRE(children.has_value());
    CHECK(children.value().empty());
    CHECK_FALSE(truncated);
    CHECK(fx.RequestCount(kPath) == 0);
}

TEST_CASE("Linear parents: a long key list is one request for the first 250") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::HttpRequestCapture capture;
    fx.ScriptHandler(
        kPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return Page(nlohmann::json::array({Node("ENG-1")}));
        },
        "POST");
    LinearClient client("http://bogus.invalid", "ctor-key");
    const auto rows = client.FetchIssuesForKeys(ConfigFor(fx), Keys(260), ViewsStore());
    REQUIRE(rows.has_value());
    CHECK(rows.value().size() == 1);
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    const nlohmann::json variables = nlohmann::json::parse(bodies[0])["variables"];
    CHECK(variables["filter"]["or"].size() == 260);
    CHECK(variables["first"] == 250);
}

TEST_CASE("Linear parents: failures of a fetch by key") {
    JiraCatalogHttpFixture fx;
    LinearClient client("http://bogus.invalid", "ctor-key");
    TrackerErrorKind expected = TrackerErrorKind::None;
    SUBCASE("an unauthorised key") {
        fx.ScriptStatus(kPath, 401, "POST");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("the request limit, which Linear sends as 400") {
        fx.ScriptRaw(kPath, 400, R"({"errors":[{"message":"Slow down","extensions":{"code":"RATELIMITED"}}]})",
                     "application/json", "POST");
        expected = TrackerErrorKind::RateLimited;
    }
    const auto rows = client.FetchIssuesForKeys(ConfigFor(fx), {"ENG-1"}, ViewsStore());
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == expected);
}
