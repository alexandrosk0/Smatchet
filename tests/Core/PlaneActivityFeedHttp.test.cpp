// PlaneClient::FetchUserActivity over the loopback HTTP fixture: a failure that every request would meet ends the feed
// with its error, a problem of one issue skips that issue only.

#include "JiraCatalogHttpFixture.h"
#include "PlaneClient.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace {

const char* const kProject = "11111111-aaaa-bbbb-cccc-000000000001";
const std::string kItems = std::string("/api/v1/workspaces/ws/projects/") + kProject + "/work-items/";
const std::string kFirst = kItems + "item-1/activities/";
const std::string kSecond = kItems + "item-2/activities/";

TrackerConfig FeedConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.PlaneApiKey = "fixture-key";
    return cfg;
}

nlohmann::json Item(int number) {
    return nlohmann::json{{"id", "item-" + std::to_string(number)},
                          {"sequence_id", number},
                          {"name", "Item"},
                          {"updated_at", "2026-01-20T10:00:00Z"}};
}

nlohmann::json OneActivity() {
    return nlohmann::json{{"results",
                           {{{"actor", "user-1"},
                             {"created_at", "2026-01-20T10:00:00Z"},
                             {"field", "state"},
                             {"old_value", "Todo"},
                             {"new_value", "Done"}}}}};
}

void ScriptTwoItems(JiraCatalogHttpFixture& fx) {
    fx.ScriptJson("/api/v1/workspaces/ws/projects/",
                  nlohmann::json{{"results", {{{"id", kProject}, {"identifier", "SMT"}, {"name", "Smatchet"}}}}});
    fx.ScriptJson(kItems, nlohmann::json{{"results", {Item(1), Item(2)}}});
    fx.ScriptJson(kSecond, OneActivity());
}

} // namespace

TEST_CASE("Plane activity feed — a failure every request would meet ends the feed with its error") {
    JiraCatalogHttpFixture fx;
    ScriptTwoItems(fx);
    PlaneClient client;
    TrackerActivityProgress progress;
    const auto fetch = [&]() {
        return client.FetchUserActivity(FeedConfig(fx), "user-1", "2026-01-01", "2026-01-31", kProject, progress);
    };
    SUBCASE("the key may not read activities") {
        fx.ScriptStatus(kFirst, 403);
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount(kSecond) == 0);
    }
    SUBCASE("Plane limits the rate") {
        fx.ScriptStatus(kFirst, 429);
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::RateLimited);
        CHECK(fx.RequestCount(kSecond) == 0);
    }
    SUBCASE("the connection drops") {
        fx.ScriptCutOff(kFirst, 200, "{\"results\":[");
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Transport);
        CHECK(fx.RequestCount(kSecond) == 0);
    }
}

TEST_CASE("Plane activity feed — a problem of one issue skips that issue only") {
    JiraCatalogHttpFixture fx;
    ScriptTwoItems(fx);
    SUBCASE("the issue is gone") { fx.ScriptStatus(kFirst, 404); }
    SUBCASE("its reply is not JSON") { fx.ScriptRaw(kFirst, 200, "<html>", "text/html"); }
    SUBCASE("its reply is not an object") { fx.ScriptJson(kFirst, nlohmann::json::array()); }
    PlaneClient client;
    TrackerActivityProgress progress;
    const auto r = client.FetchUserActivity(FeedConfig(fx), "user-1", "2026-01-01", "2026-01-31", kProject, progress);
    REQUIRE(r.has_value());
    REQUIRE(r.value().size() == 1);
    CHECK(r.value()[0].IssueKey == "SMT-2");
}

TEST_CASE("Plane activity feed — a cancel ends the running request") {
    // Declared before the fixture: its server thread uses them until it is joined.
    std::atomic<bool> asked{false};
    std::atomic<bool> release{false};
    JiraCatalogHttpFixture fx;
    ScriptTwoItems(fx);
    fx.ScriptHandler(kFirst, [&](const httplib::Request&) {
        asked.store(true);
        for (int i = 0; i < 400 && !release.load(); ++i) { // a server that is silent for up to 20 s
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return OneActivity();
    });
    PlaneClient client;
    TrackerActivityProgress progress;
    std::thread closer([&]() {
        while (!asked.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        client.ClearUserActivity();
    });
    const auto start = std::chrono::steady_clock::now();
    const auto r = client.FetchUserActivity(FeedConfig(fx), "user-1", "2026-01-01", "2026-01-31", kProject, progress);
    const auto took = std::chrono::steady_clock::now() - start;
    release.store(true);
    closer.join();
    REQUIRE_FALSE(r.has_value()); // never a success: the tracker did not answer
    CHECK(r.error().Kind == TrackerErrorKind::Cancelled);
    CHECK(took < std::chrono::seconds(5));
    CHECK(fx.RequestCount(kSecond) == 0);
}

TEST_CASE("Plane activity feed — server errors") {
    JiraCatalogHttpFixture fx;
    ScriptTwoItems(fx);
    const std::string third = kItems + "item-3/activities/";
    const std::string fourth = kItems + "item-4/activities/";
    fx.ScriptJson(kItems, nlohmann::json{{"results", {Item(1), Item(2), Item(3), Item(4)}}});
    fx.ScriptStatus(kFirst, 500);
    fx.ScriptJson(third, OneActivity());
    fx.ScriptJson(fourth, OneActivity());
    PlaneClient client;
    TrackerActivityProgress progress;
    const auto fetch = [&]() {
        return client.FetchUserActivity(FeedConfig(fx), "user-1", "2026-01-01", "2026-01-31", kProject, progress);
    };
    SUBCASE("for one issue skip that issue") {
        const auto r = fetch();
        REQUIRE(r.has_value());
        CHECK(r.value().size() == 3);
    }
    SUBCASE("for three issues in a row end the feed") {
        fx.ScriptStatus(kSecond, 503);
        fx.ScriptStatus(third, 500);
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::ServerError);
        CHECK(fx.RequestCount(fourth) == 0);
    }
}

TEST_CASE("Plane activity feed — a server error on the only issue in the window is not an empty feed") {
    JiraCatalogHttpFixture fx;
    ScriptTwoItems(fx);
    fx.ScriptJson(kItems, nlohmann::json{{"results", {Item(1)}}});
    fx.ScriptStatus(kFirst, 500);
    PlaneClient client;
    TrackerActivityProgress progress;
    const auto r = client.FetchUserActivity(FeedConfig(fx), "user-1", "2026-01-01", "2026-01-31", kProject, progress);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().Kind == TrackerErrorKind::ServerError);
}

TEST_CASE("Plane activity feed — a cancel ends the project lookup") {
    // Declared before the fixture: its server thread uses them until it is joined.
    std::atomic<bool> asked{false};
    std::atomic<bool> release{false};
    JiraCatalogHttpFixture fx;
    ScriptTwoItems(fx);
    fx.ScriptHandler("/api/v1/workspaces/ws/projects/", [&](const httplib::Request&) {
        asked.store(true);
        for (int i = 0; i < 400 && !release.load(); ++i) { // a server that is silent for up to 20 s
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return nlohmann::json{{"results", nlohmann::json::array()}};
    });
    PlaneClient client;
    TrackerActivityProgress progress;
    std::thread closer([&]() {
        while (!asked.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        client.ClearUserActivity();
    });
    const auto start = std::chrono::steady_clock::now();
    const auto r = client.FetchUserActivity(FeedConfig(fx), "user-1", "2026-01-01", "2026-01-31", kProject, progress);
    const auto took = std::chrono::steady_clock::now() - start;
    release.store(true);
    closer.join();
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().Kind == TrackerErrorKind::Cancelled);
    CHECK(took < std::chrono::seconds(5));
    CHECK(fx.RequestCount(kItems) == 0);
}
