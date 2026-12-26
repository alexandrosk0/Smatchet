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

TEST_CASE("GitHub people — the user search asks the configured repository for the people it can assign") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg = SaveLoopbackConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    CHECK(client.SupportsMentions());

    HttpRequestCapture capture;
    const auto answer = [&fx, &capture](const nlohmann::json& nodes) {
        fx.ScriptHandler(
            "/graphql",
            [&capture, nodes](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"data", {{"repository", {{"assignableUsers", {{"nodes", nodes}}}}}}}};
            },
            "POST");
    };

    SUBCASE("logins become the id and the name shown") {
        answer(nlohmann::json::array({{{"login", "jdoe"}}, {{"login", "ann-lee_acme"}}}));
        const auto found = client.SearchUsersByQuery(cfg, " jd ");
        REQUIRE(found.has_value());
        REQUIRE(found.value().size() == 2);
        CHECK(found.value()[0].AccountId == "jdoe");
        CHECK(found.value()[0].DisplayName == "jdoe");
        CHECK(found.value()[1].AccountId == "ann-lee_acme");
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        const nlohmann::json body = nlohmann::json::parse(bodies[0]);
        CHECK(body["variables"] == nlohmann::json{{"owner", "o"}, {"repo", "r"}, {"query", "jd"}});
        CHECK(body["query"].get<std::string>().find("assignableUsers") != std::string::npos);
    }
    SUBCASE("entries that are no person, or whose login could not be mentioned, are left out") {
        answer(nlohmann::json::array(
            {nullptr, 7, nlohmann::json::object(), {{"login", 7}}, {{"login", "a b"}}, {{"login", "ok"}}}));
        const auto found = client.SearchUsersByQuery(cfg, "jd");
        REQUIRE(found.has_value());
        REQUIRE(found.value().size() == 1);
        CHECK(found.value()[0].AccountId == "ok");
    }
    SUBCASE("nothing typed: nobody, and no request") {
        const auto found = client.SearchUsersByQuery(cfg, "  ");
        REQUIRE(found.has_value());
        CHECK(found.value().empty());
        CHECK(fx.RequestCount("/graphql") == 0);
    }
}

TEST_CASE("GitHub people — a failed user search keeps its kind") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg = SaveLoopbackConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    TrackerErrorKind expected = TrackerErrorKind::Parse;

    SUBCASE("no token") {
        cfg.GitHubPat.clear();
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("no repository configured") {
        cfg.GitHubRepo.clear();
        expected = TrackerErrorKind::InvalidRequest;
    }
    SUBCASE("unreachable") {
        cfg.GitHubBaseUrl = "http://127.0.0.1:1";
        expected = TrackerErrorKind::Transport;
    }
    SUBCASE("token refused") {
        fx.ScriptRaw("/graphql", 401, R"({"message":"Bad credentials"})", "application/json", "POST");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("a GraphQL error in a 200 answer") {
        fx.ScriptJson(
            "/graphql",
            nlohmann::json{{"data", {{"repository", nullptr}}},
                           {"errors", nlohmann::json::array({{{"message", "Could not resolve to a Repository"}}})}},
            "POST");
        expected = TrackerErrorKind::InvalidRequest;
    }
    SUBCASE("a null repository") {
        fx.ScriptJson("/graphql", nlohmann::json{{"data", {{"repository", nullptr}}}}, "POST");
    }
    SUBCASE("lists where objects belong") {
        fx.ScriptJson("/graphql", nlohmann::json{{"data", nlohmann::json::array({1, 2})}}, "POST");
    }
    SUBCASE("no JSON") { fx.ScriptRaw("/graphql", 200, "<html>", "text/html", "POST"); }

    const auto found = client.SearchUsersByQuery(cfg, "jd");
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().Kind == expected);
    CHECK_FALSE(found.error().Detail.empty());
}

TEST_CASE("GitHub people — a mention token is sent as @login") {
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
    CHECK(bodies[0] == "hi @jdoe, look");
}

TEST_CASE("GitHub people — an edited description shows and queues the text that is sent") {
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    TrackerField description;
    description.Id = "description";
    CHECK(client.ResolveDisplayValue("description", &description, kTokenText) == "hi @jdoe, look");
    const auto payload = client.BuildFieldPayload(description, {kTokenText});
    REQUIRE(payload.has_value());
    CHECK(payload.value()["description"].get<std::string>() == "hi @jdoe, look");
    TrackerField summary;
    summary.Id = "summary"; // GitHub reads no Markdown in a title
    CHECK(client.ResolveDisplayValue("summary", &summary, kTokenText) == kTokenText);
}
