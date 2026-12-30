// GitHubClient on a view that names its issues: only those are asked for, and only from the place the view names.

#include "ScriptedGitHub.h"
#include "Tracker/NamedIssueView.h"
#include "TrackerWebAddressPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace smatchet_tests::github;

namespace {

struct Answered {
    std::vector<std::string> Ids;
    TrackerIssueFetchSummary Summary;
};

Answered Sync(GitHubSite& github) {
    Answered answered;
    answered.Summary = github.Client.FetchIssuesStreamed(
        [&answered](std::vector<CachedTicket>&& batch) {
            for (const CachedTicket& row : batch) {
                answered.Ids.push_back(row.id);
            }
        },
        []() { return false; }, &github.Config, nullptr);
    return answered;
}

std::string PlaceOf(const GitHubSite& github) {
    return smatchet::web_address::GitHubPlaceId(github.Config.GitHubBaseUrl, "o", "r");
}

void Name(GitHubSite& github, const std::vector<std::string>& keys) {
    github.Config.JqlQuery = smatchet::named_view::BuildNamedQuery("GitHub", keys, PlaceOf(github));
    REQUIRE(smatchet::named_view::ReadNamedView("GitHub", github.Config.JqlQuery).Kind ==
            smatchet::named_view::NamedViewKind::Named);
}

nlohmann::json RestIssue(int number, const char* title) {
    return nlohmann::json{{"number", number}, {"title", title}, {"state", "open"}};
}

int RequestsSent(GitHubSite& github) {
    return github.Fixture.RequestCount(kGraphQlPath) + github.Fixture.RequestCount("/repos/o/r/issues/1") +
           github.Fixture.RequestCount("/repos/o/r/issues/2");
}

} // namespace

TEST_CASE("GitHub named view: the issues are read together, and nothing is searched for (#3518)") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request, [](int number) { return Node("r", number, "Issue " + std::to_string(number)); });
    };
    Name(github, {"o/r#1", "o/r#2"});
    const Answered answered = Sync(github);
    CHECK(answered.Ids == std::vector<std::string>{"o/r#1", "o/r#2"});
    CHECK(answered.Summary.FetchError.empty());
    CHECK(answered.Summary.Warning.empty());
    CHECK(answered.Summary.UnansweredKeys.empty());
    CHECK_FALSE(answered.Summary.FullSyncCompleted);
    const std::vector<std::string> sent = github.Capture.Snapshot();
    REQUIRE(sent.size() == 1);
    CHECK_FALSE(Asks(nlohmann::json::parse(sent[0]), "search("));

    // The read that is not streamed gives the same rows.
    std::string error;
    bool complete = true;
    CHECK(github.View(error, complete).size() == 2);
    CHECK(error.empty());
    CHECK_FALSE(complete);
}

TEST_CASE("GitHub named view: GitHub's spelling of a name is not another issue (#3518)") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request, [](int number) {
            nlohmann::json node = Node("R", number, "Issue");
            node["repository"]["owner"]["login"] = "O";
            return node;
        });
    };
    Name(github, {"o/r#1", "o/r#2"});
    CHECK(Sync(github).Ids == std::vector<std::string>{"O/R#1", "O/R#2"});
    CHECK(github.Fixture.RequestCount("/repos/o/r/issues/1") == 0); // read once, not again by its own address
}

TEST_CASE("GitHub named view: an issue without an answer is told apart from one that is gone (#3518)") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request,
                        [](int number) { return number == 1 ? Node("r", 1, "One") : nlohmann::json(nullptr); });
    };
    Name(github, {"o/r#1", "o/r#2"});
    SUBCASE("moved: no answer") {
        const std::string elsewhere = github.Config.GitHubBaseUrl + "/repositories/1/issues/2";
        github.Fixture.ScriptRaw("/repos/o/r/issues/2", 301, R"({"message":"Moved Permanently"})", "application/json",
                                 "GET", {{"Location", elsewhere}});
        const Answered answered = Sync(github);
        CHECK(answered.Ids == std::vector<std::string>{"o/r#1"});
        CHECK(answered.Summary.UnansweredKeys == std::vector<std::string>{"o/r#2"});
        CHECK_FALSE(answered.Summary.Warning.empty());
        CHECK(github.Fixture.RequestCount("/repositories/1/issues/2") == 0); // a redirect is never followed
    }
    SUBCASE("moved, by the other two redirects that say so") {
        for (const int status : {307, 308}) {
            CAPTURE(status);
            github.Fixture.ScriptRaw("/repos/o/r/issues/2", status, "{}", "application/json");
            const Answered answered = Sync(github);
            CHECK(answered.Summary.FetchError.empty());
            CHECK(answered.Summary.UnansweredKeys == std::vector<std::string>{"o/r#2"});
        }
    }
    SUBCASE("a sign-in page in between is a failed read") {
        for (const int status : {302, 303}) {
            CAPTURE(status);
            github.Fixture.ScriptRaw("/repos/o/r/issues/2", status, "<html></html>", "text/html", "GET",
                                     {{"Location", github.Config.GitHubBaseUrl + "/login"}});
            const Answered answered = Sync(github);
            CHECK(answered.Ids.empty());
            CHECK_FALSE(answered.Summary.FetchError.empty());
            CHECK(answered.Summary.Error.IsTemporaryRedirect());
            CHECK(answered.Summary.UnansweredKeys.empty());
            CHECK(github.Fixture.RequestCount("/login") == 0);
        }
    }
    SUBCASE("gone") {
        github.Fixture.ScriptRaw("/repos/o/r/issues/2", 404, R"({"message":"Not Found"})", "application/json");
        const Answered answered = Sync(github);
        CHECK(answered.Ids == std::vector<std::string>{"o/r#1"});
        CHECK(answered.Summary.UnansweredKeys.empty());
        CHECK(answered.Summary.FetchError.empty());
    }
    SUBCASE("a server error fails the read") {
        github.Fixture.ScriptRaw("/repos/o/r/issues/2", 500, R"({"message":"oops"})", "application/json");
        const Answered answered = Sync(github);
        CHECK(answered.Ids.empty());
        CHECK_FALSE(answered.Summary.FetchError.empty());
    }
}

TEST_CASE("GitHub named view: one issue (#3518)") {
    GitHubSite github;
    Name(github, {"o/r#1"});
    SUBCASE("is read by its own address") {
        github.Fixture.ScriptJson("/repos/o/r/issues/1", RestIssue(1, "One"));
        github.Answer = [](const nlohmann::json& request) { return PerIssue(request, [](int) { return nullptr; }); };
        CHECK(Sync(github).Ids == std::vector<std::string>{"o/r#1"});
    }
    SUBCASE("that is gone is an answer, with a note") {
        github.Fixture.ScriptRaw("/repos/o/r/issues/1", 404, R"({"message":"Not Found"})", "application/json");
        const Answered answered = Sync(github);
        CHECK(answered.Ids.empty());
        CHECK(answered.Summary.FetchError.empty());
        CHECK_FALSE(answered.Summary.Warning.empty());
        CHECK(answered.Summary.UnansweredKeys.empty());
    }
    SUBCASE("of another repository in the answer is refused") {
        nlohmann::json other = RestIssue(1, "One");
        other["repository_url"] = "https://api.github.com/repos/New/Name";
        github.Fixture.ScriptJson("/repos/o/r/issues/1", other);
        const Answered answered = Sync(github);
        CHECK(answered.Ids.empty());
        CHECK(answered.Summary.Error.Kind == TrackerErrorKind::Parse);
    }
}

TEST_CASE("GitHub named view: a view of another place, or a changed one, sends nothing (#3518)") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return SearchPage({Node("r", 1, "One")}); };
    SUBCASE("another repository in the settings") {
        Name(github, {"o/r#1", "o/r#2"});
        github.Config.GitHubRepo = "another";
    }
    SUBCASE("another server in the view") {
        github.Config.JqlQuery = smatchet::named_view::BuildNamedQuery("GitHub", {"o/r#1"}, "github.com/o/r");
    }
    SUBCASE("a further condition") {
        Name(github, {"o/r#1", "o/r#2"});
        github.Config.JqlQuery += " AND is:open";
    }
    const Answered answered = Sync(github);
    CHECK(answered.Ids.empty());
    CHECK_FALSE(answered.Summary.FetchError.empty());
    CHECK(answered.Summary.Error.RequestNotSent);
    std::string error;
    bool complete = true;
    CHECK(github.View(error, complete).empty());
    CHECK_FALSE(error.empty());
    CHECK_FALSE(complete);
    CHECK_FALSE(
        github.Client.FetchIssuesChangedSince(github.Config, ViewsStore(), std::chrono::minutes(5), {}).has_value());
    CHECK_FALSE(github.Client.FetchIssueKeysForView(github.Config, ViewsStore()).has_value());
    CHECK(RequestsSent(github) == 0);
}

TEST_CASE("GitHub named view: the token goes to no server but the client's own (#3518)") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return SearchPage({}); };
    TrackerConfig first = github.Config;
    first.GitHubBaseUrl = "https://github.acme.com/api/v3";
    GitHubClient client(first);
    Name(github, {"o/r#1", "o/r#2"});
    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(
        [](std::vector<CachedTicket>&&) { FAIL("no rows"); }, []() { return false; }, &github.Config, nullptr);
    CHECK(summary.Error.RequestNotSent);
    CHECK(RequestsSent(github) == 0);
}

TEST_CASE("GitHub named view: the ticket monitor (#3518)") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request,
                        [](int number) { return number == 1 ? Node("r", 1, "One") : nlohmann::json(nullptr); });
    };
    github.Fixture.ScriptRaw("/repos/o/r/issues/1", 301, "{}", "application/json");
    github.Fixture.ScriptRaw("/repos/o/r/issues/2", 301, "{}", "application/json");
    const auto changed = [&github]() {
        return github.Client.FetchIssuesChangedSince(github.Config, ViewsStore(), std::chrono::minutes(5), {});
    };
    SUBCASE("gets the issues that were answered") {
        Name(github, {"o/r#1", "o/r#2"});
        const auto rows = changed();
        REQUIRE(rows.has_value());
        REQUIRE(rows.value().size() == 1);
        CHECK(rows.value()[0].id == "o/r#1");
    }
    SUBCASE("gets an error when none was") {
        Name(github, {"o/r#1"});
        CHECK_FALSE(changed().has_value());
    }
    SUBCASE("asks for no list of keys") {
        Name(github, {"o/r#1", "o/r#2"});
        const auto keys = github.Client.FetchIssueKeysForView(github.Config, ViewsStore());
        REQUIRE_FALSE(keys.has_value());
        CHECK(keys.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(keys.error().RequestNotSent);
        CHECK(RequestsSent(github) == 0);
    }
}

TEST_CASE("GitHub named view: the page to open in a browser (#3518)") {
    GitHubSite github;
    github.Config.GitHubBaseUrl = "https://api.github.com";
    Name(github, {"o/r#1"});
    CHECK(github.Client.BuildQueryBrowseUrl(github.Config, github.Config.JqlQuery) ==
          github.Client.BuildBrowseUrl(github.Config, "o/r#1"));
    TrackerConfig other = github.Config;
    other.GitHubBaseUrl = "https://ghe.corp/api/v3";
    CHECK(other.GitHubBaseUrl != github.Config.GitHubBaseUrl);
    CHECK(github.Client.BuildQueryBrowseUrl(other, other.JqlQuery).empty()); // o/r#1 is another issue there
    Name(github, {"o/r#1", "o/r#2"});
    CHECK(github.Client.BuildQueryBrowseUrl(github.Config, github.Config.JqlQuery).empty());
    CHECK(github.Client.BuildQueryBrowseUrl(github.Config, github.Config.JqlQuery + " AND is:open").empty());
}
