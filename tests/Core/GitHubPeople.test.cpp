// The people side of the GitHub client: the user search, and what a mention token (`[@Name](mention:<id>)`) in a
// comment, a description or a new issue looks like when it reaches GitHub. A real `GitHubClient` is driven at an
// in-process loopback over real HTTP.

#include "ConfigManager.h"
#include "GitHubClient.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

const char* const kTokenText = "hi [@jdoe](mention:jdoe), look";

// Saved to the redirected config folder, because creates and updates read the settings themselves.
TrackerConfig SaveLoopbackConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "github";
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.GitHubPat = "loopback-pat";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    ConfigManager::Save(cfg);
    return cfg;
}

// Answers `method path` with an issue and keeps each request's `body` text.
void CaptureBodies(JiraCatalogHttpFixture& fx, HttpRequestCapture& capture, const std::string& path,
                   const char* method) {
    fx.ScriptHandler(
        path,
        [&capture](const httplib::Request& req) {
            capture.Push(nlohmann::json::parse(req.body).value("body", std::string()));
            return nlohmann::json{{"number", 7}};
        },
        method);
}

} // namespace

TEST_CASE("GitHub people — the user search is refused without a request") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = SaveLoopbackConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");

    CHECK_FALSE(client.SupportsMentions());
    const auto found = client.SearchUsersByQuery(cfg, "jd");
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(fx.RequestCount("/graphql") == 0);
}

TEST_CASE("GitHub people — a mention token is sent as it was written") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = SaveLoopbackConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    HttpRequestCapture capture;

    SUBCASE("comment") {
        CaptureBodies(fx, capture, "/repos/o/r/issues/7/comments", "POST");
        CHECK(client.AddIssueCommentPlain(cfg, "o/r#7", kTokenText).IsOk());
    }
    SUBCASE("description") {
        CaptureBodies(fx, capture, "/repos/o/r/issues/7", "PATCH");
        CHECK(client.UpdateIssueFields("o/r#7", nlohmann::json{{"description", kTokenText}}).IsOk());
    }
    SUBCASE("new issue") {
        CaptureBodies(fx, capture, "/repos/o/r/issues", "POST");
        IssueDraft draft;
        draft.ProjectKey = "o/r";
        draft.FieldValues["summary"] = "t";
        draft.FieldValues["description"] = kTokenText;
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        CHECK(client.CreateIssue(payload.value()).has_value());
    }
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    CHECK(bodies[0] == kTokenText);
}
