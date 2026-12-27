// Parents and sub-issues on Linear: what the client asks for, what it makes of the answer, and which failures it
// reports. A scripted server on the loopback address stands in for Linear.

#include "Sync/RefusalIsolatingFetchPure.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "LinearIssueMappingPure.h"
#include "LinearMutationPure.h"
#include "Config/ConfigManager.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <functional>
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

// `next` is the cursor of the following page; empty on the last one.
nlohmann::json Page(const nlohmann::json& nodes, const std::string& next = std::string()) {
    nlohmann::json page = nlohmann::json::object();
    page["data"]["issues"]["nodes"] = nodes;
    page["data"]["issues"]["pageInfo"]["hasNextPage"] = !next.empty();
    page["data"]["issues"]["pageInfo"]["endCursor"] = next;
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

std::vector<std::string> Ids(const std::vector<CachedTicket>& rows) {
    std::vector<std::string> ids;
    for (const CachedTicket& row : rows) {
        ids.push_back(row.id);
    }
    return ids;
}

Result<std::vector<CachedTicket>, TrackerError> FetchChildren(LinearClient& client, const TrackerConfig& cfg) {
    bool truncated = false;
    return client.FetchChildrenOfKeysReportingTruncation(
        cfg, {"ENG-1"}, ViewsStore(), []() { return false; }, truncated);
}

// A server that answers each request with `Answer(variables, request number)`, and a client for it.
struct ScriptedPages {
    // Declared before the fixture, whose server thread uses them until it stops.
    std::function<nlohmann::json(const nlohmann::json&, int)> Answer;
    smatchet_tests::HttpRequestCapture Capture;
    JiraCatalogHttpFixture Fixture;
    LinearClient Client{"http://bogus.invalid", "ctor-key"};
    bool Truncated = true;

    ScriptedPages() {
        Fixture.ScriptHandler(
            kPath,
            [this](const httplib::Request& req) {
                Capture.Push(req.body);
                return Answer(nlohmann::json::parse(req.body)["variables"],
                              static_cast<int>(Capture.Snapshot().size()));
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

    Result<std::vector<CachedTicket>, TrackerError> Children(const std::vector<std::string>& parentKeys) {
        return Client.FetchChildrenOfKeysReportingTruncation(
            ConfigFor(Fixture), parentKeys, ViewsStore(), []() { return false; }, Truncated);
    }
};

} // namespace

TEST_CASE("Linear parents: the parent is read as its key and title") {
    const auto parentOf = [](const nlohmann::json& parent) {
        nlohmann::json node = Node("ENG-2");
        node["parent"] = parent;
        return smatchet::linear::MapLinearIssueNodeToCachedTicket(node).GetFieldValue("parent");
    };
    CHECK(parentOf(Node("OPS-1")) == "OPS-1 - Title of OPS-1");
    CHECK(parentOf(nlohmann::json{{"identifier", "OPS-1"}}) == "OPS-1");
    CHECK(parentOf(nlohmann::json{{"title", "no key"}}).empty());
    CHECK(parentOf(nlohmann::json{{"identifier", "OPS-1\nx"}, {"title", "not a key"}}).empty());
    CHECK(parentOf(nullptr).empty());
    CHECK(parentOf("OPS-1").empty());
}

TEST_CASE("Linear parents: a new issue is created under its parent") {
    IssueDraft draft;
    draft.FieldValues["summary"] = "Child";
    const auto parentIdFor = [&draft](const std::string& parentKey) {
        draft.ParentKey = parentKey;
        const auto input = smatchet::linear::BuildIssueCreateInput(draft, {}, "team-uuid", "");
        REQUIRE(input.has_value());
        return input.value().value("parentId", std::string("none"));
    };
    CHECK(parentIdFor("ENG-1") == "ENG-1");
    CHECK(parentIdFor(" ENG-1 - The epic ") == "ENG-1");
    CHECK(parentIdFor("") == "none");
    CHECK(parentIdFor("  ") == "none");

    draft.ParentKey = "o/r#1";
    const auto refused = smatchet::linear::BuildIssueCreateInput(draft, {}, "team-uuid", "");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(refused.error().Detail.find("o/r#1") != std::string::npos);
}

TEST_CASE("Linear parents: sub-issues are read page by page, 50 parents at a time") {
    ScriptedPages server;
    server.Answer = [](const nlohmann::json& variables, int /*request*/) {
        if (variables["filter"]["parent"]["or"].size() < 50) {
            return Page(nlohmann::json::array({Node("OPS-9")}));
        }
        return variables["after"].is_null() ? Page(nlohmann::json::array({Node("ENG-201")}), "c2")
                                            : Page(nlohmann::json::array({Node("ENG-202")}));
    };
    const auto children = server.Children(Keys(51));
    REQUIRE(children.has_value());
    CHECK(Ids(children.value()) == std::vector<std::string>{"ENG-201", "ENG-202", "OPS-9"});
    CHECK_FALSE(server.Truncated);

    const std::vector<nlohmann::json> sent = server.Sent();
    REQUIRE(sent.size() == 3);
    CHECK(sent[0]["query"].get<std::string>().find("parent { identifier title }") != std::string::npos);
    const nlohmann::json& filter = sent[0]["variables"]["filter"];
    CHECK(filter.size() == 1); // no team: a sub-issue can be in another one
    CHECK(filter["parent"]["or"][0] == nlohmann::json::parse(R"({"team":{"key":{"eq":"ENG"}},"number":{"eq":1}})"));
    CHECK(sent[1]["variables"]["after"] == "c2");
    CHECK(sent[1]["variables"]["filter"] == filter);
    CHECK(sent[2]["variables"]["filter"]["parent"]["or"][0]["number"]["eq"] == 51);
}

TEST_CASE("Linear parents: sub-issues that were not all read are reported") {
    ScriptedPages server;
    int expectedRequests = 0;
    SUBCASE("no cursor to the next page") {
        server.Answer = [](const nlohmann::json&, int) {
            nlohmann::json page = Page(nlohmann::json::array({Node("ENG-2")}), "x");
            page["data"]["issues"]["pageInfo"]["endCursor"] = nullptr;
            return page;
        };
        expectedRequests = 1;
    }
    SUBCASE("the same cursor again") {
        server.Answer = [](const nlohmann::json&, int) { return Page(nlohmann::json::array({Node("ENG-2")}), "same"); };
        expectedRequests = 2;
    }
    SUBCASE("a server that always has more") {
        server.Answer = [](const nlohmann::json&, int request) {
            return Page(nlohmann::json::array({Node("ENG-2")}), "c" + std::to_string(request));
        };
        expectedRequests = 50;
    }
    const auto children = server.Children({"ENG-1"});
    REQUIRE(children.has_value());
    CHECK(server.Truncated);
    CHECK(server.Sent().size() == static_cast<std::size_t>(expectedRequests));
    CHECK(children.value().size() == static_cast<std::size_t>(expectedRequests));
}

TEST_CASE("Linear parents: a long key list is asked for 50 keys at a time") {
    ScriptedPages server;
    server.Answer = [](const nlohmann::json& variables, int) {
        nlohmann::json nodes = nlohmann::json::array();
        for (const nlohmann::json& clause : variables["filter"]["or"]) {
            nodes.push_back(Node("ENG-" + std::to_string(clause["number"]["eq"].get<int>())));
        }
        return Page(nodes);
    };
    const auto rows = server.Client.FetchIssuesForKeys(ConfigFor(server.Fixture), Keys(260), ViewsStore());
    REQUIRE(rows.has_value());
    CHECK(Ids(rows.value()) == Keys(260));
    const std::vector<nlohmann::json> sent = server.Sent();
    REQUIRE(sent.size() == 6);
    CHECK(sent[0]["variables"]["filter"]["or"].size() == 50);
    CHECK(sent[5]["variables"]["filter"]["or"].size() == 10);
}

TEST_CASE("Linear parents: a failed fetch keeps its kind and gives no rows") {
    JiraCatalogHttpFixture fx;
    TrackerErrorKind expected = TrackerErrorKind::None;
    SUBCASE("an unauthorised key") {
        fx.ScriptStatus(kPath, 401, "POST");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("the request limit, which Linear sends as 400, is not a refusal of the keys") {
        fx.ScriptRaw(kPath, 400, R"({"errors":[{"message":"Slow down","extensions":{"code":"RATELIMITED"}}]})",
                     "application/json", "POST");
        expected = TrackerErrorKind::RateLimited;
    }
    SUBCASE("an answer without a list of issues is not an empty one") {
        fx.ScriptJson(kPath, Page(nullptr), "POST");
        expected = TrackerErrorKind::Parse;
    }
    const TrackerConfig cfg = ConfigFor(fx);
    LinearClient client("http://bogus.invalid", "ctor-key");
    const auto rows = client.FetchIssuesForKeys(cfg, {"ENG-1"}, ViewsStore());
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == expected);
    const auto children = FetchChildren(client, cfg);
    REQUIRE_FALSE(children.has_value());
    CHECK(children.error().Kind == expected);
}

TEST_CASE("Linear parents: a rejected request does not count as a refusal of its keys") {
    JiraCatalogHttpFixture fx;
    SUBCASE("200 with errors") {
        fx.ScriptJson(kPath, nlohmann::json::parse(R"({"errors":[{"message":"Query too complex"}]})"), "POST");
    }
    SUBCASE("400") { fx.ScriptStatus(kPath, 400, "POST"); }
    SUBCASE("404") { fx.ScriptStatus(kPath, 404, "POST"); }
    const TrackerConfig cfg = ConfigFor(fx);
    LinearClient client("http://bogus.invalid", "ctor-key");
    const auto notCancelled = []() { return false; };
    for (const bool childrenOfKeys : {false, true}) {
        for (const std::size_t count : {std::size_t{1}, std::size_t{5}}) {
            CAPTURE(childrenOfKeys);
            CAPTURE(count);
            const smatchet::sync::KeyBatchFetch fetch = [&](const std::vector<std::string>& keys) {
                bool truncated = false;
                return childrenOfKeys ? client.FetchChildrenOfKeysReportingTruncation(cfg, keys, ViewsStore(),
                                                                                      notCancelled, truncated)
                                      : client.FetchIssuesForKeysCancellable(cfg, keys, ViewsStore(), notCancelled);
            };
            int budget = smatchet::sync::RefusalSplitBudget(count);
            std::vector<std::string> refused;
            const auto rows = smatchet::sync::FetchKeysIsolatingRefusals(
                fetch, notCancelled, Keys(static_cast<int>(count)), budget, refused);
            CHECK_FALSE(rows.has_value()); // the walk keeps the cached rows
            CHECK(refused.empty());
        }
    }
}

TEST_CASE("Linear parents: an answer that may not be complete is not taken for one") {
    ScriptedPages server;
    nlohmann::json page = Page(nlohmann::json::array({Node("ENG-1")}));
    bool childrenAreRead = false;
    SUBCASE("it does not say whether more follows") { page["data"]["issues"].erase("pageInfo"); }
    SUBCASE("more rows than a page holds") {
        for (int i = 0; i < 50; ++i) {
            page["data"]["issues"]["nodes"].push_back(Node("ENG-1"));
        }
    }
    SUBCASE("a row without a key") {
        page["data"]["issues"]["nodes"].push_back({{"title", "no key"}});
        childrenAreRead = true; // but reported as cut short
    }
    SUBCASE("a row with a broken key") {
        page["data"]["issues"]["nodes"].push_back(Node("ENG-2\nx"));
        childrenAreRead = true;
    }
    server.Answer = [&page](const nlohmann::json&, int) { return page; };
    const auto rows = server.Client.FetchIssuesForKeys(ConfigFor(server.Fixture), {"ENG-1"}, ViewsStore());
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == TrackerErrorKind::Parse);
    const auto children = server.Children({"ENG-9"});
    REQUIRE(children.has_value() == childrenAreRead);
    CHECK((!children.has_value() || server.Truncated));
}

TEST_CASE("Linear parents: a lookup by key whose answer has more pages is an error") {
    ScriptedPages server;
    server.Answer = [](const nlohmann::json&, int) { return Page(nlohmann::json::array({Node("ENG-1")}), "c2"); };
    const auto rows = server.Client.FetchIssuesForKeys(ConfigFor(server.Fixture), {"ENG-1"}, ViewsStore());
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == TrackerErrorKind::Parse);
}

TEST_CASE("Linear parents: a lookup by key gives only the issues that were asked for") {
    ScriptedPages server;
    server.Answer = [](const nlohmann::json&, int) {
        return Page(nlohmann::json::array({Node("OPS-7"), Node("ENG-1"), Node("ENG-1"), Node("ENG-3")}));
    };
    const auto rows =
        server.Client.FetchIssuesForKeys(ConfigFor(server.Fixture), {"ENG-1", "ENG-2", "eng-3"}, ViewsStore());
    REQUIRE(rows.has_value());
    CHECK(Ids(rows.value()) == std::vector<std::string>{"ENG-1", "ENG-3"});
    CHECK(server.Sent()[0]["variables"]["filter"]["or"][2]["team"]["key"]["eq"] == "ENG");
}

TEST_CASE("Linear parents: an unreachable Linear is a transport error") {
    TrackerConfig cfg;
    {
        const JiraCatalogHttpFixture closed;
        cfg = ConfigFor(closed);
    }
    LinearClient client("http://bogus.invalid", "ctor-key");
    const auto children = FetchChildren(client, cfg);
    REQUIRE_FALSE(children.has_value());
    CHECK(children.error().Kind == TrackerErrorKind::Transport);
}

TEST_CASE("Linear parents: what needs no request makes none") {
    ScriptedPages server;
    server.Answer = [](const nlohmann::json&, int) { return Page(nlohmann::json::array()); };
    TrackerConfig cfg = ConfigFor(server.Fixture);
    bool truncated = true;
    SUBCASE("no keys") {
        const auto none = server.Children({});
        REQUIRE(none.has_value());
        CHECK(none.value().empty());
    }
    SUBCASE("a key of another tracker") {
        const auto refused = server.Children({"ENG-1", "o/r#1"});
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().Kind == TrackerErrorKind::InvalidRequest);
    }
    SUBCASE("cancelled before the first request") {
        const auto cancelled = [] { return true; };
        const auto rows = server.Client.FetchIssuesForKeysCancellable(cfg, {"ENG-1"}, ViewsStore(), cancelled);
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == TrackerErrorKind::Cancelled);
        const auto children =
            server.Client.FetchChildrenOfKeysReportingTruncation(cfg, {"ENG-1"}, ViewsStore(), cancelled, truncated);
        REQUIRE_FALSE(children.has_value());
        CHECK(children.error().Kind == TrackerErrorKind::Cancelled);
    }
    SUBCASE("a client of another team") {
        cfg.LinearTeamKey = "ENG";
        LinearClient engClient(cfg);
        cfg.LinearTeamKey = "OPS";
        const auto children = FetchChildren(engClient, cfg);
        REQUIRE_FALSE(children.has_value());
        CHECK(children.error().Kind == TrackerErrorKind::Transport); // the walk keeps the cached rows
        CHECK(children.error().RequestNotSent);
    }
    SUBCASE("no API key") {
        cfg.LinearApiKey.clear();
        const auto children = FetchChildren(server.Client, cfg);
        REQUIRE_FALSE(children.has_value());
        CHECK(children.error().Kind == TrackerErrorKind::Auth);
    }
    CHECK(server.Sent().empty());
}

TEST_CASE("Linear parents: a cancel between two pages ends the fetch") {
    ScriptedPages server;
    bool stop = false;
    server.Answer = [&stop](const nlohmann::json&, int) {
        stop = true;
        return Page(nlohmann::json::array({Node("ENG-2")}), "c2");
    };
    bool truncated = false;
    const auto children = server.Client.FetchChildrenOfKeysReportingTruncation(
        ConfigFor(server.Fixture), {"ENG-1"}, ViewsStore(), [&stop] { return stop; }, truncated);
    REQUIRE_FALSE(children.has_value());
    CHECK(children.error().Kind == TrackerErrorKind::Cancelled);
    CHECK(server.Sent().size() == 1);
}

TEST_CASE("Linear parents: a cancel during a failing request ends the fetch as cancelled") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kPath, 503, "POST");
    const TrackerConfig cfg = ConfigFor(fx);
    LinearClient client("http://bogus.invalid", "ctor-key");
    const auto cancelled = [&fx]() { return fx.RequestCount(kPath) > 0; };
    SUBCASE("by key") {
        const auto rows = client.FetchIssuesForKeysCancellable(cfg, {"ENG-1"}, ViewsStore(), cancelled);
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == TrackerErrorKind::Cancelled);
    }
    SUBCASE("sub-issues") {
        bool truncated = false;
        const auto rows =
            client.FetchChildrenOfKeysReportingTruncation(cfg, {"ENG-1"}, ViewsStore(), cancelled, truncated);
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == TrackerErrorKind::Cancelled);
    }
    CHECK(fx.RequestCount(kPath) == 1);
}
