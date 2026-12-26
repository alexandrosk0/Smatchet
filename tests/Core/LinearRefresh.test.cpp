// The ticket monitor on Linear: what changed, what left the view, whether an issue still exists, and why it left. A
// scripted server on the loopback address stands in for Linear.

#include "Config/ConfigManager.h"
#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace {

const char* const kPath = "/graphql";

nlohmann::json Issue(const std::string& key) {
    nlohmann::json node = nlohmann::json::object();
    node["identifier"] = key;
    node["title"] = "Title of " + key;
    return node;
}

// `next` is the cursor of the following page; empty on the last one.
nlohmann::json IssueList(const nlohmann::json& nodes, const std::string& next = std::string()) {
    nlohmann::json page = nlohmann::json::object();
    page["data"]["issues"]["nodes"] = nodes;
    page["data"]["issues"]["pageInfo"]["hasNextPage"] = !next.empty();
    page["data"]["issues"]["pageInfo"]["endCursor"] = next;
    return page;
}

// A server that gives each request the answer of `Answer(request)`, and a client for it.
struct MonitoredLinear {
    // Declared before the fixture, whose server thread uses them until it stops.
    std::function<nlohmann::json(const nlohmann::json&)> Answer;
    smatchet_tests::HttpRequestCapture Capture;
    JiraCatalogHttpFixture Fixture;
    LinearClient Client{"http://bogus.invalid", "ctor-key"};
    TrackerConfig Config;

    MonitoredLinear() {
        Config.TrackerType = "Linear";
        Config.LinearBaseUrl = "http://127.0.0.1:" + std::to_string(Fixture.Port()) + kPath;
        Config.LinearApiKey = "live-key";
        Config.LinearTeamKey = "ENG";
        Config.JqlQuery = "status = \"Todo\"";
        Fixture.ScriptHandler(
            kPath,
            [this](const httplib::Request& req) {
                Capture.Push(req.body);
                return Answer(nlohmann::json::parse(req.body));
            },
            "POST");
    }

    std::vector<nlohmann::json> Sent() {
        std::vector<nlohmann::json> bodies;
        for (const std::string& body : Capture.Snapshot()) {
            bodies.push_back(nlohmann::json::parse(body));
        }
        return bodies;
    }

    Result<std::vector<CachedTicket>, TrackerError> Changed() {
        return Client.FetchIssuesChangedSince(Config, ViewsStore(), std::chrono::minutes(5), {"status"});
    }
    Result<std::vector<std::string>, TrackerError> KeysOfView() {
        return Client.FetchIssueKeysForView(Config, ViewsStore());
    }
    Result<std::vector<TrackerFieldChange>, TrackerError> History(const std::vector<std::string>& keys) {
        return Client.FetchIssueFieldChanges(Config, keys, []() { return false; });
    }
};

} // namespace

TEST_CASE("Linear refresh: the changed issues and the keys of the view come from every page") {
    MonitoredLinear linear;
    linear.Answer = [](const nlohmann::json& request) {
        return request["variables"]["after"].is_null() ? IssueList(nlohmann::json::array({Issue("ENG-1")}), "c1")
                                                       : IssueList(nlohmann::json::array({Issue("ENG-2")}));
    };
    SUBCASE("changed issues") {
        const auto rows = linear.Changed();
        REQUIRE(rows.has_value());
        REQUIRE(rows.value().size() == 2);
        CHECK(rows.value()[0].id == "ENG-1");
        CHECK(rows.value()[1].fieldValues.at("summary") == "Title of ENG-2");
    }
    SUBCASE("keys") {
        const auto keys = linear.KeysOfView();
        REQUIRE(keys.has_value());
        CHECK(keys.value() == std::vector<std::string>{"ENG-1", "ENG-2"});
    }
    const std::vector<nlohmann::json> sent = linear.Sent();
    REQUIRE(sent.size() == 2);
    CHECK(sent[0]["variables"]["filter"]["team"]["key"]["eq"] == "ENG");
    CHECK(sent[0]["variables"]["filter"].contains("state"));
    CHECK(sent[1]["variables"]["after"] == "c1");
}

TEST_CASE("Linear refresh: a list that may be incomplete is an error") {
    MonitoredLinear linear;
    SUBCASE("no cursor to the next page") {
        linear.Answer = [](const nlohmann::json&) {
            nlohmann::json page = IssueList(nlohmann::json::array({Issue("ENG-1")}), "c1");
            page["data"]["issues"]["pageInfo"]["endCursor"] = nullptr;
            return page;
        };
    }
    SUBCASE("a row without a key") {
        linear.Answer = [](const nlohmann::json&) {
            return IssueList(nlohmann::json::array({Issue("ENG-1"), nlohmann::json::object()}));
        };
    }
    SUBCASE("more pages than are read") {
        int page = 0;
        linear.Answer = [page](const nlohmann::json&) mutable {
            return IssueList(nlohmann::json::array({Issue("ENG-1")}), "c" + std::to_string(++page));
        };
    }
    CHECK_FALSE(linear.Changed().has_value());
    CHECK_FALSE(linear.KeysOfView().has_value());
}

TEST_CASE("Linear refresh: a failed check keeps the kind of the failure") {
    MonitoredLinear linear;
    TrackerErrorKind expected = TrackerErrorKind::None;
    SUBCASE("an unauthorised key") {
        linear.Fixture.ScriptStatus(kPath, 401, "POST");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("no API key") {
        linear.Config.LinearApiKey.clear();
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("a server that is down") {
        linear.Fixture.ScriptStatus(kPath, 500, "POST");
        expected = TrackerErrorKind::ServerError;
    }
    const auto rows = linear.Changed();
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == expected);
    const auto keys = linear.KeysOfView();
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().Kind == expected);
}

TEST_CASE("Linear refresh: today a check loads the whole view, and no lookup or history is asked for") {
    MonitoredLinear linear;
    linear.Answer = [](const nlohmann::json&) { return IssueList(nlohmann::json::array({Issue("ENG-1")})); };
    REQUIRE(linear.Changed().has_value());
    REQUIRE(linear.KeysOfView().has_value());
    const std::vector<nlohmann::json> sent = linear.Sent();
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == sent[1]);
    CHECK_FALSE(sent[0]["variables"]["filter"].contains("and"));

    linear.Config.JqlQuery = "status = \"Todo\" ORDER BY updated DESC";
    CHECK_FALSE(linear.Changed().has_value()); // the ignored sort order counts as an incomplete list
    CHECK_FALSE(linear.KeysOfView().has_value());
    CHECK(linear.Sent().size() == 4);

    const auto exists = linear.Client.ProbeIssueExists(linear.Config, "ENG-1");
    REQUIRE(exists.has_value());
    CHECK(exists.value());
    const auto history = linear.History({"ENG-1"});
    REQUIRE(history.has_value());
    CHECK(history.value().empty());
    CHECK(linear.Sent().size() == 4);
}
