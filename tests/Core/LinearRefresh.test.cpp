// The ticket monitor on Linear: what changed, what left the view, whether an issue still exists, and why it left. A
// scripted server on the loopback address stands in for Linear.

#include "../support/LinearTestAccounts.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/ConfigManager.h"
#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "ScopedLimits.h"
#include "Sync/RemoteVersionPure.h"
#include "TimeNowPure.h"
#include "Tracker/NamedIssueView.h"
#include "TunableLimits.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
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

TEST_CASE("Linear refresh: a view with a list of keys is the whole team") {
    MonitoredLinear linear;
    linear.Config.JqlQuery = "key in (\"ENG-1\")";
    linear.Answer = [](const nlohmann::json&) {
        return IssueList(nlohmann::json::array({Issue("ENG-1"), Issue("ENG-2")}));
    };
    const auto rows = linear.Changed();
    REQUIRE(rows.has_value());
    CHECK(rows.value().size() == 2);
    const auto keys = linear.KeysOfView();
    REQUIRE(keys.has_value());
    CHECK(keys.value().size() == 2);
    const std::vector<nlohmann::json> sent = linear.Sent();
    REQUIRE(sent.size() == 2);
    CHECK(sent[1]["variables"]["filter"] == nlohmann::json::parse(R"({"team":{"key":{"eq":"ENG"}}})"));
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

TEST_CASE("Linear refresh: a check asks for the issues updated since the last one, then for keys only") {
    MonitoredLinear linear;
    linear.Answer = [](const nlohmann::json&) { return IssueList(nlohmann::json::array({Issue("ENG-1")})); };
    // The repeated field already fills the filter's `and` list, and Linear ignores the sort order.
    linear.Config.JqlQuery = "labels = \"ui\" AND labels = \"bug\" ORDER BY updated DESC";
    REQUIRE(linear.Changed().has_value());
    REQUIRE(linear.KeysOfView().has_value());

    const std::vector<nlohmann::json> sent = linear.Sent();
    REQUIRE(sent.size() == 2);
    const nlohmann::json& changed = sent[0]["variables"];
    REQUIRE(changed["filter"]["and"].size() == 2);
    CHECK(changed["filter"]["and"][0].contains("labels"));
    const std::string since = changed["filter"]["and"].back()["updatedAt"]["gte"].get<std::string>();
    std::int64_t sinceMs = 0;
    REQUIRE(smatchet::sync::ParseRemoteUpdatedMs(since, sinceMs));
    const std::int64_t age = TimeNowPure::NowUnixSeconds() - sinceMs / 1000;
    CHECK(age >= 300);
    CHECK(age < 360);

    const nlohmann::json& keys = sent[1]["variables"];
    CHECK(keys["first"] == 250);
    CHECK(keys["filter"]["team"]["key"]["eq"] == "ENG");
    CHECK(keys["filter"]["and"].size() == 1); // the view's own condition, no date
    CHECK(sent[1]["query"].get<std::string>().find("title") == std::string::npos);
}

TEST_CASE("Linear refresh: only an issue in the trash is reported as gone") {
    MonitoredLinear linear;
    nlohmann::json reply = nlohmann::json::object();
    SUBCASE("in the trash") {
        reply["data"]["issue"]["identifier"] = "ENG-1";
        reply["data"]["issue"]["trashed"] = true;
        linear.Answer = [reply](const nlohmann::json&) { return reply; };
        const auto exists = linear.Client.ProbeIssueExists(linear.Config, "ENG-1");
        REQUIRE(exists.has_value());
        CHECK_FALSE(exists.value());
        CHECK(linear.Sent()[0]["variables"]["id"] == "ENG-1");
    }
    SUBCASE("still there, perhaps under a new key") {
        reply["data"]["issue"]["identifier"] = "OPS-7";
        reply["data"]["issue"]["trashed"] = nullptr;
        linear.Answer = [reply](const nlohmann::json&) { return reply; };
        const auto exists = linear.Client.ProbeIssueExists(linear.Config, "ENG-1");
        REQUIRE(exists.has_value());
        CHECK(exists.value());
    }
    SUBCASE("another issue is in the trash") {
        reply["data"]["issue"]["trashed"] = true;
        reply["data"]["issue"]["identifier"] = "OPS-7";
        linear.Answer = [reply](const nlohmann::json&) { return reply; };
        const auto exists = linear.Client.ProbeIssueExists(linear.Config, "ENG-1");
        REQUIRE(exists.has_value());
        CHECK(exists.value());
    }
    SUBCASE("not found, or not visible to this user") {
        reply["errors"][0]["message"] = "Entity not found: Issue";
        reply["data"] = nullptr;
        linear.Answer = [reply](const nlohmann::json&) { return reply; };
        CHECK_FALSE(linear.Client.ProbeIssueExists(linear.Config, "ENG-1").has_value());
    }
    SUBCASE("no issue in the answer") {
        reply["data"]["issue"] = nullptr;
        linear.Answer = [reply](const nlohmann::json&) { return reply; };
        CHECK_FALSE(linear.Client.ProbeIssueExists(linear.Config, "ENG-1").has_value());
    }
    SUBCASE("no issue key") {
        const auto exists = linear.Client.ProbeIssueExists(linear.Config, "not a key");
        REQUIRE_FALSE(exists.has_value());
        CHECK(exists.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(linear.Sent().empty());
    }
}

TEST_CASE("Linear refresh: histories are read ten issues at a time") {
    MonitoredLinear linear;
    linear.Answer = [](const nlohmann::json& request) {
        nlohmann::json nodes = nlohmann::json::array();
        for (const nlohmann::json& clause : request["variables"]["filter"]["or"]) {
            nlohmann::json issue = Issue("ENG-" + std::to_string(clause["number"]["eq"].get<int>()));
            issue["history"]["nodes"][0]["toTitle"] = "New";
            issue["history"]["nodes"][0]["createdAt"] = "2026-01-02T03:04:05.000Z";
            nodes.push_back(issue);
        }
        nlohmann::json reply = nlohmann::json::object();
        reply["data"]["issues"]["nodes"] = nodes;
        return reply;
    };
    std::vector<std::string> keys;
    for (int i = 1; i <= 12; ++i) {
        keys.push_back("ENG-" + std::to_string(i));
    }
    const auto changes = linear.History(keys);
    REQUIRE(changes.has_value());
    REQUIRE(changes.value().size() == 12);
    CHECK(changes.value()[11].issueKey == "ENG-12");
    CHECK(changes.value()[11].toValue == "New");
    const std::vector<nlohmann::json> sent = linear.Sent();
    REQUIRE(sent.size() == 2);
    CHECK(sent[0]["variables"]["filter"]["or"].size() == 10);
    CHECK(sent[0]["variables"]["first"] == 10);
    CHECK(sent[0]["variables"]["entries"] == 25);
    CHECK(sent[0]["query"].get<std::string>().find("includeArchived: true") != std::string::npos);
    CHECK(sent[1]["variables"]["filter"]["or"].size() == 2);
}

TEST_CASE("Linear refresh: a history that cannot be read is an error, and no refusal of the issue") {
    MonitoredLinear linear;
    TrackerErrorKind expected = TrackerErrorKind::None;
    std::function<bool()> cancelled = []() { return false; };
    SUBCASE("a rejected request") {
        linear.Fixture.ScriptRaw(kPath, 200, R"({"errors":[{"message":"Query too complex"}]})", "application/json",
                                 "POST");
        expected = TrackerErrorKind::Unknown;
    }
    SUBCASE("an answer without a list") {
        linear.Fixture.ScriptRaw(kPath, 200, R"({"data":{"issues":{}}})", "application/json", "POST");
        expected = TrackerErrorKind::Parse;
    }
    SUBCASE("an answer whose list is no list") {
        linear.Fixture.ScriptRaw(kPath, 200, R"({"data":{"issues":{"nodes":{}}}})", "application/json", "POST");
        expected = TrackerErrorKind::Parse;
    }
    SUBCASE("a cancel before the request") {
        cancelled = []() { return true; };
        expected = TrackerErrorKind::Cancelled;
    }
    SUBCASE("a cancel while the request fails") {
        linear.Fixture.ScriptStatus(kPath, 503, "POST");
        cancelled = [&linear]() { return linear.Fixture.RequestCount(kPath) > 0; };
        expected = TrackerErrorKind::Cancelled;
    }
    const auto changes = linear.Client.FetchIssueFieldChanges(linear.Config, {"ENG-1"}, cancelled);
    REQUIRE_FALSE(changes.has_value());
    CHECK(changes.error().Kind == expected);
    CHECK(linear.Fixture.RequestCount(kPath) <= 1);
}

TEST_CASE("Linear refresh: a client of another team sends nothing") {
    MonitoredLinear linear;
    TrackerConfig other = linear.Config;
    other.LinearTeamKey = "OPS";
    LinearClient client(other);
    const ViewsStore views;
    const auto changed = client.FetchIssuesChangedSince(linear.Config, views, std::chrono::minutes(5), {});
    const auto keys = client.FetchIssueKeysForView(linear.Config, views);
    const auto exists = client.ProbeIssueExists(linear.Config, "ENG-1");
    const auto history = client.FetchIssueFieldChanges(linear.Config, {"ENG-1"}, nullptr);
    REQUIRE_FALSE(changed.has_value());
    REQUIRE_FALSE(keys.has_value());
    REQUIRE_FALSE(exists.has_value());
    REQUIRE_FALSE(history.has_value());
    CHECK(changed.error().RequestNotSent);
    CHECK(keys.error().RequestNotSent);
    CHECK(exists.error().RequestNotSent);
    CHECK(history.error().RequestNotSent);
    CHECK(linear.Fixture.RequestCount(kPath) == 0);
}

TEST_CASE("Linear refresh: an unreachable Linear says nothing about the issues") {
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = "http://127.0.0.1:1/graphql"; // nothing listens there
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamKey = "ENG";
    LinearClient client(cfg);
    const auto changed = client.FetchIssuesChangedSince(cfg, ViewsStore(), std::chrono::minutes(5), {});
    REQUIRE_FALSE(changed.has_value());
    CHECK(changed.error().Kind == TrackerErrorKind::Transport);
    const auto keys = client.FetchIssueKeysForView(cfg, ViewsStore());
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().Kind == TrackerErrorKind::Transport);
    const auto exists = client.ProbeIssueExists(cfg, "ENG-1");
    REQUIRE_FALSE(exists.has_value());
    CHECK(exists.error().Kind == TrackerErrorKind::Transport);
    const auto history = client.FetchIssueFieldChanges(cfg, {"ENG-1"}, nullptr);
    REQUIRE_FALSE(history.has_value());
    CHECK(history.error().Kind == TrackerErrorKind::Transport);
}

TEST_CASE("Linear refresh: a list of keys longer than the grid's own fetch is refused") {
    // The grid reads pages of 50. Against the keys of a larger view, sub-issues loaded beside it look gone.
    int gridPages = 20;
    int more = 0;
    SUBCASE("as many as the grid can hold") {}
    SUBCASE("one more") { more = 1; }
    SUBCASE("a limit that is no whole number of key pages") { gridPages = 1; }
    SUBCASE("one more than such a limit") {
        gridPages = 1;
        more = 1;
    }
    const smatchet_tests::ScopedLimits limits(
        [gridPages](smatchet::limits::LimitsConfig& l) { l.LinearMaxPages = gridPages; });
    const int inGrid = gridPages * 50;
    const int inView = inGrid + more;
    MonitoredLinear linear;
    linear.Answer = [inView](const nlohmann::json& request) {
        const nlohmann::json& after = request["variables"]["after"];
        const int first = after.is_null() ? 0 : std::stoi(after.get<std::string>());
        const int last = (std::min)(first + request["variables"]["first"].get<int>(), inView);
        nlohmann::json nodes = nlohmann::json::array();
        for (int i = first; i < last; ++i) {
            nodes.push_back(Issue("ENG-" + std::to_string(i + 1)));
        }
        return IssueList(nodes, last < inView ? std::to_string(last) : std::string());
    };
    const auto keys = linear.KeysOfView();
    CHECK(keys.has_value() == (more == 0));
    if (keys.has_value()) {
        CHECK(keys.value().size() == static_cast<std::size_t>(inGrid));
    }
}

TEST_CASE("Linear refresh: histories of issues that were not asked for are left out") {
    MonitoredLinear linear;
    nlohmann::json nodes = nlohmann::json::array();
    for (const char* key : {"OPS-7", "ENG-1", "ENG-1"}) {
        nlohmann::json issue = Issue(key);
        issue["history"]["nodes"][0]["toTitle"] = "New";
        nodes.push_back(issue);
    }
    linear.Answer = [&nodes](const nlohmann::json&) { return IssueList(nodes); };
    SUBCASE("another issue and a repeated one") {
        const auto changes = linear.History({"ENG-1"});
        REQUIRE(changes.has_value());
        REQUIRE(changes.value().size() == 1);
        CHECK(changes.value()[0].issueKey == "ENG-1");
    }
    SUBCASE("more issues than one request asks for") {
        while (nodes.size() < 11) {
            nodes.push_back(nodes[0]);
        }
        const auto changes = linear.History({"ENG-1"});
        REQUIRE_FALSE(changes.has_value());
        CHECK(changes.error().Kind == TrackerErrorKind::Parse);
    }
}

namespace {

// A Linear whose API key is known to be of the workspace "acme".
struct NamedLinear : MonitoredLinear {
    NamedLinear() {
        smatchet::linear_account::LinearAccount account =
            smatchet_tests::KnownLinearAccount(Config.LinearApiKey, "org-1", "user-1");
        account.Host = smatchet::cache_keys::LinearApiHost(Config);
        account.WorkspaceUrlName = "acme";
        Config.LinearAccounts.push_back(account);
        Name({"ENG-7", "ENG-1", "ENG-9"});
        Answer = [](const nlohmann::json&) {
            return IssueList(nlohmann::json::array({Issue("ENG-1"), Issue("OPS-7"), Issue("ENG-7")}));
        };
    }

    void Name(const std::vector<std::string>& keys) {
        Config.JqlQuery = smatchet::named_view::BuildNamedQuery("Linear", keys, "linear.app/acme/eng");
        REQUIRE(smatchet::named_view::ReadNamedView("Linear", Config.JqlQuery).Kind ==
                smatchet::named_view::NamedViewKind::Named);
    }

    std::vector<std::string> Sync(TrackerIssueFetchSummary& summary, const ViewsStore* views = nullptr) {
        std::vector<std::string> ids;
        summary = Client.FetchIssuesStreamed(
            [&ids](std::vector<CachedTicket>&& batch) {
                for (const CachedTicket& row : batch) {
                    ids.push_back(row.id);
                }
            },
            []() { return false; }, &Config, views);
        return ids;
    }
};

ViewsStore StoreWith(const std::string& query) {
    ViewsStore views;
    ViewDefinition view;
    view.Id = "v";
    view.Jql = query;
    views.Views.push_back(view);
    views.ActiveViewId = "v";
    return views;
}

} // namespace

TEST_CASE("Linear named view: the issues are read by key, and nothing else is listed (#3518)") {
    NamedLinear linear;
    TrackerIssueFetchSummary summary;
    CHECK(linear.Sync(summary) == std::vector<std::string>{"ENG-7", "ENG-1"}); // the order of the query
    CHECK(summary.FetchError.empty());
    CHECK(summary.UnansweredKeys.empty()); // ENG-9 is an answer: Linear does not have it
    CHECK_FALSE(summary.FullSyncCompleted);
    bool complete = true;
    CHECK(linear.Client.FetchIssues(&complete, &linear.Config, nullptr, nullptr, nullptr, nullptr).size() == 2);
    CHECK_FALSE(complete);
    const auto changed = linear.Changed();
    REQUIRE(changed.has_value());
    CHECK(changed.value().size() == 2);
    const std::vector<nlohmann::json> sent = linear.Sent();
    REQUIRE(sent.size() == 3);
    for (const nlohmann::json& request : sent) {
        const std::string filter = request["variables"]["filter"].dump();
        CHECK(filter.find("number") != std::string::npos);
        CHECK(filter.find("updatedAt") == std::string::npos);
    }
    const auto keys = linear.KeysOfView();
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().RequestNotSent);
    CHECK(linear.Sent().size() == 3);
}

TEST_CASE("Linear named view: a view of another place, or a changed one, sends nothing (#3518)") {
    NamedLinear linear;
    bool passes = false; // whether trying again later can help
    SUBCASE("another workspace") { linear.Config.LinearAccounts.back().WorkspaceUrlName = "other"; }
    SUBCASE("another team in the settings") { linear.Config.LinearTeamKey = "OPS"; }
    SUBCASE("a team known by its id only") {
        linear.Config.LinearTeamKey.clear();
        linear.Config.LinearTeamId = "team-id";
    }
    SUBCASE("a changed query") { linear.Config.JqlQuery += " AND status = Todo"; }
    SUBCASE("the workspace of the API key is not known yet") {
        linear.Config.LinearAccounts.clear();
        linear.Config.LinearWorkspaceUrl = "https://linear.app/acme";
        passes = true;
    }
    TrackerIssueFetchSummary summary;
    CHECK(linear.Sync(summary).empty());
    CHECK_FALSE(summary.FetchError.empty());
    CHECK(summary.Error.RequestNotSent);
    CHECK(summary.Error.IsRetryable() == passes);
    std::string error;
    CHECK(linear.Client.FetchIssues(nullptr, &linear.Config, nullptr, &error, nullptr, nullptr).empty());
    CHECK_FALSE(error.empty());
    CHECK_FALSE(linear.Changed().has_value());
    CHECK_FALSE(linear.KeysOfView().has_value());
    CHECK(linear.Sent().empty());
}

TEST_CASE("Linear named view: a failed read is an error, and says nothing about the issues (#3518)") {
    NamedLinear linear;
    linear.Fixture.ScriptStatus(kPath, 503, "POST");
    TrackerIssueFetchSummary summary;
    CHECK(linear.Sync(summary).empty());
    CHECK(summary.Error.IsRetryable());
    CHECK(summary.UnansweredKeys.empty());
    CHECK_FALSE(linear.Changed().has_value());
}

TEST_CASE("Linear named view: the query of the settings decides, not the text the view was saved with (#3518)") {
    NamedLinear linear;
    TrackerIssueFetchSummary summary;
    SUBCASE("named now, ordinary when it was saved") {
        const ViewsStore views = StoreWith("status = Todo");
        CHECK(linear.Sync(summary, &views).size() == 2);
        CHECK(linear.Sent()[0]["variables"]["filter"].dump().find("Todo") == std::string::npos);
    }
    SUBCASE("ordinary now, named when it was saved") {
        const ViewsStore views = StoreWith(linear.Config.JqlQuery);
        linear.Config.JqlQuery = "status = \"Todo\"";
        CHECK(linear.Sync(summary, &views).size() == 3);
        CHECK(linear.Sent()[0]["variables"]["filter"].dump().find("Todo") != std::string::npos);
        CHECK(summary.Warning.empty());
    }
}

namespace {

// Linear's own rules: an archived issue is listed only on request, one in the trash is archived too, and nothing says
// that it is in the trash unless the field is asked for.
nlohmann::json ListWithArchived(const nlohmann::json& request) {
    const std::string query = request["query"].get<std::string>();
    nlohmann::json nodes = nlohmann::json::array({Issue("ENG-1")});
    if (query.find("includeArchived: true") != std::string::npos) {
        nodes.push_back(Issue("ENG-7"));
        nodes.push_back(Issue("ENG-9"));
        if (query.find("trashed") != std::string::npos) {
            nodes[1]["trashed"] = nullptr;
            nodes[2]["trashed"] = true;
        }
    }
    return IssueList(nodes);
}

std::vector<std::string> IdsOf(const Result<std::vector<CachedTicket>, TrackerError>& rows) {
    std::vector<std::string> ids;
    REQUIRE(rows.has_value());
    for (const CachedTicket& row : rows.value()) {
        ids.push_back(row.id);
    }
    return ids;
}

} // namespace

TEST_CASE("Linear archived issues: a list of issues leaves them out") {
    MonitoredLinear linear;
    linear.Answer = ListWithArchived;
    const std::vector<std::string> active{"ENG-1"};
    CHECK(IdsOf(linear.Changed()) == active);
    const auto keys = linear.KeysOfView();
    REQUIRE(keys.has_value());
    CHECK(keys.value() == active);
    bool truncated = true;
    const auto children = linear.Client.FetchChildrenOfKeysReportingTruncation(
        linear.Config, {"ENG-5"}, ViewsStore(), []() { return false; }, truncated);
    CHECK(IdsOf(children) == active);
    CHECK(linear.Client.FetchIssues(nullptr, &linear.Config, nullptr, nullptr, nullptr, nullptr).size() == 1);
}

TEST_CASE("Linear archived issues: a read by key") {
    MonitoredLinear linear;
    linear.Answer = ListWithArchived;
    CHECK(IdsOf(linear.Client.FetchIssuesForKeys(linear.Config, {"ENG-1", "ENG-7", "ENG-9"}, ViewsStore())) ==
          std::vector<std::string>{"ENG-1", "ENG-7"}); // archived; ENG-9 is in the trash
}

TEST_CASE("Linear archived issues: a view that names its issues (#3518)") {
    NamedLinear linear;
    linear.Answer = ListWithArchived;
    TrackerIssueFetchSummary summary;
    CHECK(linear.Sync(summary) == std::vector<std::string>{"ENG-7", "ENG-1"});
    CHECK(summary.UnansweredKeys.empty());
    CHECK(IdsOf(linear.Changed()) == std::vector<std::string>{"ENG-1", "ENG-7"}); // the pane keeps it
}
