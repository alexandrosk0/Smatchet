// The people side of the Linear client as it is before it can search people: no search, no mentions, and a mention
// token (`[@Name](mention:<id>)`) goes out as it was typed. A real `LinearClient` is driven at an in-process loopback
// over real HTTP.

#include "ConfigManager.h"
#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "TestEnvGuard.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace {

const char* const kGraphQl = "/graphql";
const std::string kJoAddress = "https://linear.app/acme/profiles/jdoe";
const std::string kJoToken = "[@jdoe](mention:11111111-aaaa-bbbb-cccc-000000000001)";

// Saved to the redirected config folder, because updates read the settings themselves.
TrackerConfig SaveLoopbackConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port()) + kGraphQl;
    cfg.LinearApiKey = "loopback-key";
    ConfigManager::Save(cfg);
    return cfg;
}

} // namespace

TEST_CASE("Linear people — there is no user search, and no mention is offered") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = SaveLoopbackConfig(fx);
    LinearClient client(cfg.LinearBaseUrl, "ctor-key");
    CHECK_FALSE(client.SupportsMentions());
    const auto found = client.SearchUsersByQuery(cfg, "jd");
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(fx.RequestCount(kGraphQl) == 0);
}

TEST_CASE("Linear people — a mention token is sent and shown as it was typed") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = SaveLoopbackConfig(fx);
    LinearClient client(cfg.LinearBaseUrl, "ctor-key");
    smatchet_tests::HttpRequestCapture inputs;
    fx.ScriptHandler(
        kGraphQl,
        [&inputs](const httplib::Request& req) {
            const nlohmann::json body = nlohmann::json::parse(req.body);
            const std::string document = body.value("query", std::string());
            for (const char* const write : {"issueUpdate", "commentCreate"}) {
                if (document.find(write) != std::string::npos) {
                    inputs.Push(body["variables"]["input"].dump());
                    return nlohmann::json{{"data", {{write, {{"success", true}}}}}};
                }
            }
            return nlohmann::json{{"data", {{"issue", {{"id", "issue-uuid"}}}}}};
        },
        "POST");
    std::string key;
    SUBCASE("comment") {
        key = "body";
        CHECK(client.AddIssueCommentPlain(cfg, "ENG-1", kJoToken).IsOk());
    }
    SUBCASE("description") {
        key = "description";
        CHECK(client.UpdateIssueFields("ENG-1", nlohmann::json{{"description", kJoToken}}).IsOk());
    }
    const std::vector<std::string> sent = inputs.Snapshot();
    REQUIRE(sent.size() == 1);
    CHECK(nlohmann::json::parse(sent[0])[key] == kJoToken);
    CHECK(fx.RequestCount(kGraphQl) == 2); // the issue id, then the write
    CHECK(client.ResolveDisplayValue("description", nullptr, kJoToken) == kJoToken);
}

TEST_CASE("Linear people — a profile address in a comment is read as it is stored") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = SaveLoopbackConfig(fx);
    LinearClient client(cfg.LinearBaseUrl, "ctor-key");
    nlohmann::json comment = {{"id", "c1"}, {"body", "hi " + kJoAddress}, {"createdAt", "2026-01-01T00:00:00.000Z"}};
    nlohmann::json answer;
    answer["data"]["issue"]["comments"]["nodes"].push_back(comment);
    fx.ScriptJson(kGraphQl, answer, "POST");
    const auto comments = client.FetchIssueComments("ENG-1");
    REQUIRE(comments.has_value());
    REQUIRE(comments.value().size() == 1);
    CHECK(comments.value()[0].Body == "hi " + kJoAddress);
}
