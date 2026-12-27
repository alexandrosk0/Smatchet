// What the User Info window can show about a person on Linear: their recent changes, their teams and who is in them.
// A scripted server on the loopback address stands in for Linear.

#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "LinearIssueSearch.h"
#include "ScopedLimits.h"
#include "TunableLimits.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

const char* const kPath = "/graphql";
const std::string kAda = "11111111-aaaa-bbbb-cccc-000000000001";
const std::string kBo = "22222222-aaaa-bbbb-cccc-000000000002";

nlohmann::json Entry(const std::string& actorId, const std::string& at, const std::string& newTitle) {
    nlohmann::json entry = nlohmann::json::object();
    entry["createdAt"] = at;
    entry["actorId"] = actorId;
    entry["actor"]["displayName"] = "ada"; // both people are called this
    entry["fromTitle"] = "Old";
    entry["toTitle"] = newTitle;
    return entry;
}

// Lists as vectors: {x} of one json value is a copy of x to some compilers, not a list.
using Rows = std::vector<nlohmann::json>;

nlohmann::json Issue(const std::string& key, const Rows& entries) {
    nlohmann::json issue = nlohmann::json::object();
    issue["identifier"] = key;
    issue["title"] = "Title of " + key;
    issue["url"] = "https://linear.app/acme/issue/" + key;
    issue["history"]["nodes"] = entries;
    return issue;
}

nlohmann::json Page(const Rows& issues, const std::string& next = std::string()) {
    nlohmann::json page = nlohmann::json::object();
    page["data"]["issues"]["nodes"] = issues;
    page["data"]["issues"]["pageInfo"]["hasNextPage"] = !next.empty();
    page["data"]["issues"]["pageInfo"]["endCursor"] = next;
    return page;
}

struct ActivitySite {
    // Declared before the fixture, whose server thread uses them until it stops.
    std::function<nlohmann::json(const nlohmann::json&)> Answer;
    smatchet_tests::HttpRequestCapture Capture;
    JiraCatalogHttpFixture Fixture;
    LinearClient Client{"http://bogus.invalid", "ctor-key"};
    TrackerConfig Config;
    TrackerActivityProgress Progress;

    ActivitySite() {
        Config.TrackerType = "Linear";
        Config.LinearBaseUrl = "http://127.0.0.1:" + std::to_string(Fixture.Port()) + kPath;
        Config.LinearApiKey = "live-key";
        Config.LinearTeamKey = "ENG";
        Fixture.ScriptHandler(
            kPath,
            [this](const httplib::Request& req) {
                Capture.Push(req.body);
                return Answer(nlohmann::json::parse(req.body));
            },
            "POST");
    }

    nlohmann::json Sent(std::size_t i) { return nlohmann::json::parse(Capture.Snapshot().at(i)); }

    Result<std::vector<TrackerActivityEntry>, TrackerError> Feed(const std::string& person = kAda) {
        return Client.FetchUserActivity(Config, person, "2026-01-02", "2026-01-31", "", Progress);
    }
};

} // namespace

TEST_CASE("Linear activity: one person's changes in the chosen days, newest first, from every page") {
    ActivitySite linear;
    linear.Answer = [](const nlohmann::json& request) {
        if (request["variables"]["after"].is_null()) {
            return Page({Issue("ENG-1", {Entry(kAda, "2026-01-01T23:59:59.000Z", "too early"),
                                         Entry(kAda, "2026-01-02T00:00:00.000Z", "first"),
                                         Entry(kBo, "2026-01-03T00:00:00.000Z", "somebody else")})},
                        "c1");
        }
        return Page({Issue("ENG-2", {Entry(kAda, "2026-02-01T00:00:00.000Z", "too late"),
                                     Entry(kAda, "2026-01-31T12:00:00.000Z", "last")})});
    };
    REQUIRE(linear.Client.Activity() == &linear.Client);
    const auto feed = linear.Feed();
    REQUIRE(feed.has_value());
    REQUIRE(feed.value().size() == 2);
    CHECK(feed.value()[0].IssueKey == "ENG-2");
    CHECK(feed.value()[0].Details == "Old -> last");
    CHECK(feed.value()[0].ActionLabel == "Title");
    CHECK(feed.value()[0].Summary == "Title of ENG-2");
    CHECK(feed.value()[0].IssueUrl == "https://linear.app/acme/issue/ENG-2");
    CHECK(feed.value()[1].Timestamp == "2026-01-02T00:00:00.000Z");
    CHECK(linear.Progress.Current.load() == 2);
    CHECK(linear.Progress.Total.load() == 2);

    const nlohmann::json sent = linear.Sent(0);
    CHECK(sent["variables"]["filter"]["team"]["key"]["eq"] == "ENG");
    CHECK(sent["variables"]["filter"]["updatedAt"]["gte"] == "2026-01-02T00:00:00.000Z");
    CHECK(sent["variables"]["first"] == 10);
    CHECK(sent["variables"]["entries"] == 25);
    const std::string query = sent["query"].get<std::string>();
    CHECK(query.find("sort: [{ updatedAt: { order: Descending } }]") != std::string::npos);
    CHECK(query.find("includeArchived: true") != std::string::npos);
    CHECK(query.find("actorId") != std::string::npos);
    CHECK(linear.Sent(1)["variables"]["after"] == "c1");
}

TEST_CASE("Linear activity: the number of pages is limited") {
    const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.LinearActivityMaxPages = 3; });
    ActivitySite linear;
    std::atomic<int> page{0};
    linear.Answer = [&page](const nlohmann::json&) {
        const std::string n = std::to_string(++page);
        return Page({Issue("ENG-" + n, {Entry(kAda, "2026-01-05T00:00:00.000Z", n)})}, "c" + n);
    };
    const auto feed = linear.Feed();
    REQUIRE(feed.has_value());
    CHECK(feed.value().size() == 3);
    CHECK(linear.Fixture.RequestCount(kPath) == 3);
}

TEST_CASE("Linear activity: a feed that could not be read is an error, never an empty one") {
    ActivitySite linear;
    TrackerErrorKind expected = TrackerErrorKind::Parse;
    const nlohmann::json first = Page({Issue("ENG-1", {Entry(kAda, "2026-01-05T00:00:00.000Z", "x")})}, "c1");
    nlohmann::json second = Page(Rows());
    SUBCASE("no list") { second["data"]["issues"]["nodes"] = nullptr; }
    SUBCASE("not said whether more follow") { second["data"]["issues"].erase("pageInfo"); }
    SUBCASE("more to come, but no new page named") { second = first; }
    SUBCASE("more issues than asked for") {
        for (int i = 0; i < 11; ++i) {
            second["data"]["issues"]["nodes"].push_back(Issue("ENG-9", Rows()));
        }
    }
    SUBCASE("a refused request") {
        second = nlohmann::json::object();
        second["errors"][0]["message"] = "Query too complex";
        expected = TrackerErrorKind::InvalidRequest;
    }
    linear.Answer = [&](const nlohmann::json& request) {
        return request["variables"]["after"].is_null() ? first : second;
    };
    const auto feed = linear.Feed();
    REQUIRE_FALSE(feed.has_value());
    CHECK(feed.error().Kind == expected);
    CHECK(linear.Fixture.RequestCount(kPath) == 2);
}

TEST_CASE("Linear activity: a cancel ends the running request") {
    std::atomic<bool> asked{false};
    std::atomic<bool> release{false};
    ActivitySite linear;
    linear.Answer = [&](const nlohmann::json&) {
        asked.store(true);
        for (int i = 0; i < 400 && !release.load(); ++i) { // silent for up to 20 s
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return Page(Rows());
    };
    std::thread closer([&]() {
        while (!asked.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        linear.Client.ClearUserActivity();
    });
    const auto start = std::chrono::steady_clock::now();
    const auto feed = linear.Feed();
    const auto took = std::chrono::steady_clock::now() - start;
    release.store(true);
    closer.join();
    REQUIRE_FALSE(feed.has_value());
    CHECK(feed.error().Kind == TrackerErrorKind::Cancelled);
    CHECK(took < std::chrono::seconds(5));
    CHECK(linear.Feed().has_value()); // the cancel was for that run only
}

TEST_CASE("Linear activity: a cancel between two requests is no complete feed") {
    ActivitySite linear;
    smatchet::linear::LinearRequestAuth auth;
    auth.ApiUrl = linear.Config.LinearBaseUrl;
    auth.ApiKey = linear.Config.LinearApiKey;
    smatchet::linear::ActivityQuery wanted;
    wanted.TeamKey = "ENG";
    wanted.AccountId = kAda;
    const auto feed = smatchet::linear::FetchActivityViaGraphQl(auth, wanted, linear.Progress, []() { return true; });
    REQUIRE_FALSE(feed.has_value());
    CHECK(feed.error().Kind == TrackerErrorKind::Cancelled);
    CHECK(linear.Fixture.RequestCount(kPath) == 0);
}

TEST_CASE("Linear activity: more teams or members than were asked for are left out") {
    ActivitySite linear;
    linear.Answer = [](const nlohmann::json& request) {
        Rows rows;
        for (int i = 0; i < 300; ++i) {
            nlohmann::json row = nlohmann::json::object();
            row["id"] = row["name"] = row["key"] = "N" + std::to_string(i);
            rows.push_back(row);
        }
        nlohmann::json reply = nlohmann::json::object();
        if (request["variables"].contains("filter")) {
            nlohmann::json team = nlohmann::json::object();
            team["key"] = "ENG";
            team["members"]["nodes"] = rows;
            reply["data"]["teams"]["nodes"] = Rows(1, team);
        } else {
            reply["data"]["user"]["teams"]["nodes"] = rows;
        }
        return reply;
    };
    const auto teams = linear.Client.FetchUserGroupNames(linear.Config, kAda);
    const auto members = linear.Client.FetchGroupMembers(linear.Config, "Engine (ENG)");
    REQUIRE(teams.has_value());
    REQUIRE(members.has_value());
    CHECK(teams.value().size() == 50);
    CHECK(members.value().size() == 250);
}

TEST_CASE("Linear activity: without the person's id, or for another team, nothing is asked") {
    ActivitySite linear;
    SUBCASE("a name in the place of the id") {
        const auto feed = linear.Feed("ada");
        const auto teams = linear.Client.FetchUserGroupNames(linear.Config, "ada");
        REQUIRE_FALSE(feed.has_value());
        REQUIRE_FALSE(teams.has_value());
        CHECK(feed.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(teams.error().Kind == TrackerErrorKind::InvalidRequest);
    }
    SUBCASE("a group that is no team") {
        CHECK_FALSE(linear.Client.FetchGroupMembers(linear.Config, "Engine").has_value());
        CHECK_FALSE(linear.Client.FetchGroupMembers(linear.Config, "").has_value());
    }
    SUBCASE("a client of another team") {
        TrackerConfig other = linear.Config;
        other.LinearTeamKey = "OPS";
        LinearClient client(other);
        const auto feed = client.FetchUserActivity(linear.Config, kAda, "", "", "", linear.Progress);
        const auto teams = client.FetchUserGroupNames(linear.Config, kAda);
        const auto members = client.FetchGroupMembers(linear.Config, "Engine (ENG)");
        REQUIRE_FALSE(feed.has_value());
        REQUIRE_FALSE(teams.has_value());
        REQUIRE_FALSE(members.has_value());
        CHECK(feed.error().RequestNotSent);
        CHECK(teams.error().RequestNotSent);
        CHECK(members.error().RequestNotSent);
    }
    CHECK(linear.Fixture.RequestCount(kPath) == 0);
}

TEST_CASE("Linear activity: an unreachable Linear") {
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = "http://127.0.0.1:1/graphql"; // nothing listens there
    cfg.LinearApiKey = "live-key";
    LinearClient client(cfg);
    TrackerActivityProgress progress;
    const auto feed = client.FetchUserActivity(cfg, kAda, "", "", "", progress);
    const auto teams = client.FetchUserGroupNames(cfg, kAda);
    const auto members = client.FetchGroupMembers(cfg, "Engine (ENG)");
    REQUIRE_FALSE(feed.has_value());
    REQUIRE_FALSE(teams.has_value());
    REQUIRE_FALSE(members.has_value());
    CHECK(feed.error().Kind == TrackerErrorKind::Transport);
    CHECK(teams.error().Kind == TrackerErrorKind::Transport);
    CHECK(members.error().Kind == TrackerErrorKind::Transport);
}

TEST_CASE("Linear activity: a person's teams") {
    ActivitySite linear;
    linear.Answer = [](const nlohmann::json&) {
        return nlohmann::json::parse(R"({"data":{"user":{"teams":{"nodes":[
            {"name":"Engine","key":"ENG"},{"name":"Engine","key":"OLD"},{"name":"no key"}]}}}})");
    };
    SUBCASE("each with its key") {
        const auto teams = linear.Client.FetchUserGroupNames(linear.Config, kAda);
        REQUIRE(teams.has_value());
        CHECK(teams.value() == std::vector<std::string>{"Engine (ENG)", "Engine (OLD)"});
        CHECK(linear.Sent(0)["variables"]["id"] == kAda);
    }
    SUBCASE("an answer without the list is an error") {
        linear.Answer = [](const nlohmann::json&) { return nlohmann::json::parse(R"({"data":{"user":{}}})"); };
        const auto teams = linear.Client.FetchUserGroupNames(linear.Config, kAda);
        REQUIRE_FALSE(teams.has_value());
        CHECK(teams.error().Kind == TrackerErrorKind::Parse);
    }
}

TEST_CASE("Linear activity: the members of a team") {
    ActivitySite linear;
    nlohmann::json reply = nlohmann::json::parse(R"({"data":{"teams":{"nodes":[{"key":"ENG","members":{"nodes":[
        {"id":"u1","name":"Ada Lovelace","displayName":"ada","email":"ada@example.com"},
        {"id":"u2","name":"Bo"},{"name":"no id"}]}}]}}})");
    linear.Answer = [&reply](const nlohmann::json&) { return reply; };
    SUBCASE("found by the key") {
        const auto members = linear.Client.FetchGroupMembers(linear.Config, "Engine (core) (ENG)");
        REQUIRE(members.has_value());
        REQUIRE(members.value().size() == 2);
        CHECK(members.value()[0].DisplayName == "ada");
        CHECK(members.value()[0].EmailAddress == "ada@example.com");
        CHECK(members.value()[1].DisplayName == "Bo");
        CHECK(linear.Sent(0)["variables"]["filter"]["key"]["eq"] == "ENG");
    }
    SUBCASE("no such team") {
        reply["data"]["teams"]["nodes"] = nlohmann::json::array();
        CHECK_FALSE(linear.Client.FetchGroupMembers(linear.Config, "Engine (ENG)").has_value());
    }
    SUBCASE("another team") { CHECK_FALSE(linear.Client.FetchGroupMembers(linear.Config, "Ops (OPS)").has_value()); }
    SUBCASE("a team without its members") {
        reply["data"]["teams"]["nodes"][0].erase("members");
        CHECK_FALSE(linear.Client.FetchGroupMembers(linear.Config, "Engine (ENG)").has_value());
    }
}
