// Pins what GitHub and Jira reads do today with an HTTP 200 answer whose body cannot be read: many take it for "no
// data". The valid empty answers beside them must keep giving an empty success. Real GitHubClient / JiraClient over
// cpr HTTP at the in-process loopback (JiraCatalogHttpFixture).

#include "FieldCatalogCache.h"
#include "GitHubClient.h"
#include "GitHubIssueSearch.h"
#include "GitHubProjectsV2.h"
#include "JiraCatalogHttpFixture.h"
#include "TestEnvGuard.h"
#include "Tracker/JiraClient.h"
#include "Vcs/GitHubCommits.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

namespace {

const char* const kCutOff = "[{\"id\": 1, \"na";
const char* const kHtml = "<html>proxy login</html>";
const char* const kOtherObject = R"({"message":"moved"})";
const char* const kNothing = "";

std::string BaseUrl(const JiraCatalogHttpFixture& fx) { return "http://127.0.0.1:" + std::to_string(fx.Port()); }

TrackerConfig GitHubConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg;
    cfg.TrackerType = "github";
    cfg.GitHubBaseUrl = BaseUrl(fx);
    cfg.GitHubPat = "pat";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    return cfg;
}

// Saves `cfg` where the calls without a configuration parameter read it; needs a TestEnvGuard.
TrackerConfig SaveGitHubConfig(const JiraCatalogHttpFixture& fx, int projectNumber) {
    TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig wanted = GitHubConfig(fx);
    cfg.TrackerType = wanted.TrackerType;
    cfg.GitHubBaseUrl = wanted.GitHubBaseUrl;
    cfg.GitHubPat = wanted.GitHubPat;
    cfg.GitHubOwner = wanted.GitHubOwner;
    cfg.GitHubRepo = wanted.GitHubRepo;
    cfg.GitHubProjectNumber = projectNumber;
    ConfigManager::Save(cfg);
    return ConfigManager::Load();
}

template <typename T> void CheckEmptySuccess(const Result<std::vector<T>, TrackerError>& result) {
    REQUIRE(result);
    CHECK(result.value().empty());
}

struct GitHubSearchRun {
    std::vector<CachedTicket> Rows;
    bool FullSync = true;
    std::string FetchError;
    std::string Warning;
    TrackerError Error;

    GitHubSearchRun(const JiraCatalogHttpFixture& fx, const std::string& query) {
        Rows = smatchet::github::FetchIssuesViaRestApi(BaseUrl(fx), "pat", "o", "r", query, &FullSync, &FetchError,
                                                       &Warning, nullptr, &Error);
    }
};

struct JiraSearchRun {
    std::size_t Rows = 0;
    TrackerIssueFetchSummary Summary;

    explicit JiraSearchRun(const JiraCatalogHttpFixture& fx) {
        JiraClient client;
        const TrackerConfig cfg = fx.Config();
        const ViewsStore views;
        Summary = client.FetchIssuesStreamed([this](std::vector<CachedTicket>&& batch) { Rows += batch.size(); },
                                             []() { return false; }, &cfg, &views);
    }
};

const char* const kGraphQl = "/graphql";
const char* const kJiraSearch = "/rest/api/3/search/jql";

// A project whose two fields the grid shows, and one page of its items.
const char* const kBoard = R"({"data":{"organization":{"projectV2":{"id":"PVT_1","title":"Roadmap","fields":{"nodes":[
    {"id":"PVTF_text","name":"Team Notes","dataType":"TEXT"},
    {"id":"PVTF_num","name":"Points","dataType":"NUMBER"}]}}},"user":null}})";

std::vector<TrackerField> BoardFields() {
    TrackerField field;
    field.Id = "pv2.team-notes";
    field.SchemaCustom = "PVTF_text";
    return {field};
}

int CountBoardFields(const std::vector<TrackerField>& fields) {
    int count = 0;
    for (const TrackerField& field : fields) {
        count += field.Id.compare(0, 4, "pv2.") == 0 ? 1 : 0;
    }
    return count;
}

} // namespace

TEST_CASE("Unreadable answer: a GitHub commit feed shows no submissions") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg = GitHubConfig(fx);
    cfg.GitCommitRepos = "o/good,o/bad";
    fx.ScriptRaw("/repos/o/good/commits", 200, R"([{"sha":"aaa","commit":{"message":"kept"}}])", "application/json");
    std::vector<Vcs::VcsSubmission> rows;
    std::string error;

    for (const char* body : {kCutOff, kHtml, kOtherObject, kNothing, "[{}]"}) {
        CAPTURE(body);
        fx.ScriptRaw("/repos/o/bad/commits", 200, body, "application/json");
        CHECK(Vcs::GitHubCommitsForUser(cfg, "alice@example.com", 5, rows, error));
        CHECK(rows.size() == 1); // the other repository's commits stay
        CHECK(error.empty());
    }

    fx.ScriptRaw("/repos/o/bad/commits", 200, "[]", "application/json");
    CHECK(Vcs::GitHubCommitsForUser(cfg, "alice@example.com", 5, rows, error));
    CHECK(rows.size() == 1);
    CHECK(error.empty());
}

TEST_CASE("Unreadable answer: a GitHub search page without its result list is mostly a completed sync") {
    JiraCatalogHttpFixture fx;
    for (const char* body : {R"({"data":{"search":{"issueCount":0}}})",
                             R"({"data":{"search":{"nodes":[{}],"pageInfo":{"hasNextPage":false}}}})"}) {
        CAPTURE(body);
        fx.ScriptRaw(kGraphQl, 200, body, "application/json", "POST");
        const GitHubSearchRun run(fx, "");
        CHECK(run.FullSync);
        CHECK(run.FetchError.empty());
        CHECK(run.Error.IsOk());
    }

    fx.ScriptRaw(kGraphQl, 200,
                 R"({"data":{"search":{"issueCount":0,"nodes":[],"pageInfo":{"hasNextPage":false,"endCursor":null}}}})",
                 "application/json", "POST");
    const GitHubSearchRun empty(fx, "");
    CHECK(empty.Rows.empty());
    CHECK(empty.FullSync);
    CHECK(empty.FetchError.empty());
    CHECK(empty.Warning.empty());
}

TEST_CASE("Unreadable answer: a GitHub search page that is partly unreadable counts as the whole view") {
    JiraCatalogHttpFixture fx;
    const std::string good = R"({"__typename":"Issue","number":1,"title":"one","state":"OPEN",
                                 "repository":{"name":"r","owner":{"login":"o"}}})";
    const std::string lastPage = R"("pageInfo":{"hasNextPage":false,"endCursor":null})";
    std::string search;
    SUBCASE("a result without its number") {
        search = "\"nodes\":[" + good + R"(,{"__typename":"Issue","title":"no number"}],)" + lastPage;
    }
    SUBCASE("a result that is null") { search = "\"nodes\":[" + good + ",null]," + lastPage; }
    SUBCASE("no word on whether there are more pages") { search = "\"nodes\":[" + good + "]"; }
    fx.ScriptRaw(kGraphQl, 200, "{\"data\":{\"search\":{" + search + "}}}", "application/json", "POST");
    const GitHubSearchRun run(fx, "");
    CHECK(run.Rows.size() == 1);
    CHECK(run.FullSync);
    CHECK(run.FetchError.empty());
    CHECK(run.Warning.empty());
}

TEST_CASE("Unreadable answer: pull requests the view leaves out are not unreadable results") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw(kGraphQl, 200,
                 R"({"data":{"search":{"issueCount":1,"nodes":[{"__typename":"PullRequest","number":4}],
                     "pageInfo":{"hasNextPage":false,"endCursor":null}}}})",
                 "application/json", "POST");
    const GitHubSearchRun run(fx, "is:issue");
    CHECK(run.Rows.empty());
    CHECK(run.FullSync);
    CHECK(run.Warning.empty());
}

TEST_CASE("Unreadable answer: a commit without its hash is a commit row") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw("/repos/o/r/commits", 200, R"([{"sha":"abc1234def","commit":{"message":"kept"}},{}])",
                 "application/json");
    const GitHubSearchRun run(fx, "type = commit");
    CHECK(run.Rows.size() == 2);
    CHECK(run.FullSync);
    CHECK(run.Warning.empty());

    fx.ScriptRaw("/repos/o/r/commits", 200, "[{}]", "application/json");
    const GitHubSearchRun nothingReadable(fx, "type = commit");
    CHECK(nothingReadable.FullSync);
    CHECK(nothingReadable.Error.IsOk());
}

TEST_CASE("Unreadable answer: one GitHub issue read by key is a row even without a number") {
    JiraCatalogHttpFixture fx;
    for (const char* body : {"{}", R"({"number":0,"title":"zero"})", R"({"number":"7"})", R"({"number":9})"}) {
        CAPTURE(body);
        fx.ScriptRaw("/repos/o/r/issues/7", 200, body, "application/json");
        const auto read = smatchet::github::FetchIssuesForKeysViaRestApi(BaseUrl(fx), "pat", {"o/r#7"});
        REQUIRE(read);
        CHECK(read.value().size() == 1);
    }
}

TEST_CASE("Unreadable answer: GitHub teams and team members are an empty list") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    const char* const teams = "/orgs/o/teams";
    const char* const members = "/orgs/o/teams/core/members";

    for (const char* body : {kCutOff, kHtml, kOtherObject}) {
        CAPTURE(body);
        fx.ScriptRaw(teams, 200, body, "application/json");
        CheckEmptySuccess(client.FetchUserGroupNames(cfg, "octocat"));
        CheckEmptySuccess(client.FetchGroupMembers(cfg, "Core"));
        fx.ScriptRaw(teams, 200, R"([{"name":"Core","slug":"core"}])", "application/json");
        fx.ScriptRaw(members, 200, body, "application/json");
        CheckEmptySuccess(client.FetchGroupMembers(cfg, "Core"));
    }

    fx.ScriptRaw(members, 200, "[]", "application/json");
    CheckEmptySuccess(client.FetchGroupMembers(cfg, "Core"));
    fx.ScriptRaw(teams, 200, "[]", "application/json");
    CheckEmptySuccess(client.FetchUserGroupNames(cfg, "octocat"));
    // A token without read:org is refused; the window then says that groups are not available.
    fx.ScriptRaw(teams, 403, "{}", "application/json");
    CheckEmptySuccess(client.FetchUserGroupNames(cfg, "octocat"));
}

TEST_CASE("Unreadable answer: a GitHub board is taken for a missing or an empty one") {
    JiraCatalogHttpFixture fx;
    const auto fetch = [&fx]() { return smatchet::github::FetchProjectV2Catalog(BaseUrl(fx), "pat", "o", 5); };
    for (const char* body : {R"({})", R"({"data":null})", R"({"data":{}})",
                             R"({"data":{"organization":{"projectV2":{"title":"no id"}},"user":null}})"}) {
        CAPTURE(body);
        fx.ScriptRaw(kGraphQl, 200, body, "application/json", "POST");
        const auto read = fetch();
        REQUIRE_FALSE(read);
        CHECK(read.error().Kind == TrackerErrorKind::InvalidRequest);
    }
    SUBCASE("GitHub says that there is no such project") {
        for (const char* body : {R"({"data":{"organization":null,"user":null}})",
                                 R"({"data":{"organization":null,"user":{"projectV2":null}}})",
                                 R"({"data":null,"errors":[{"message":"nope"}]})"}) {
            CAPTURE(body);
            fx.ScriptRaw(kGraphQl, 200, body, "application/json", "POST");
            const auto missing = fetch();
            REQUIRE_FALSE(missing);
            CHECK(missing.error().Kind == TrackerErrorKind::InvalidRequest);
        }
    }
    SUBCASE("a project whose fields are missing") {
        fx.ScriptRaw(kGraphQl, 200,
                     R"({"data":{"organization":{"projectV2":{"id":"PVT_1","fields":null}},"user":null}})",
                     "application/json", "POST");
        const auto read = fetch();
        REQUIRE(read);
        CHECK(read.value().Fields.empty());
    }
    SUBCASE("a project without fields") {
        fx.ScriptRaw(kGraphQl, 200,
                     R"({"data":{"organization":{"projectV2":{"id":"PVT_1","fields":{"nodes":[]}}},"user":null}})",
                     "application/json", "POST");
        const auto empty = fetch();
        REQUIRE(empty);
        CHECK(empty.value().Fields.empty());
    }
}

TEST_CASE("Unreadable answer: GitHub board values that were not read are reported as cleared") {
    JiraCatalogHttpFixture fx;
    const auto fetch = [&fx]() {
        return smatchet::github::FetchProjectV2ItemValues(BaseUrl(fx), "pat", "PVT_1", BoardFields(), nullptr, {},
                                                          nullptr);
    };
    for (const char* items : {R"({"pageInfo":{"hasNextPage":false}})", R"({"nodes":[]})",
                              R"({"nodes":[null],"pageInfo":{"hasNextPage":false}})",
                              R"({"nodes":[],"pageInfo":{"hasNextPage":true,"endCursor":null}})",
                              R"({"pageInfo":{"hasNextPage":false},"nodes":[
                                  {"content":{"number":7,"repository":{"name":"r","owner":{"login":"o"}}}}]})"}) {
        CAPTURE(items);
        fx.ScriptRaw(kGraphQl, 200, std::string(R"({"data":{"node":{"items":)") + items + "}}}", "application/json",
                     "POST");
        CHECK(fetch().has_value());
    }
    fx.ScriptRaw(kGraphQl, 200, R"({"data":{"node":{"items":{"nodes":[],"pageInfo":{"hasNextPage":false}}}}})",
                 "application/json", "POST");
    const auto empty = fetch();
    REQUIRE(empty);
    CHECK(empty.value().empty());
}

TEST_CASE("Unreadable answer: a lookup that lost the board items says the issue is not on the board") {
    JiraCatalogHttpFixture fx;
    const auto resolve = [&fx]() {
        return smatchet::github::ResolveProjectV2ItemId(BaseUrl(fx), "pat", "o", "r", 7, "PVT_1");
    };
    fx.ScriptRaw(kGraphQl, 200, R"({"data":{"repository":{"issueOrPullRequest":{}}}})", "application/json", "POST");
    const auto lost = resolve();
    REQUIRE(lost);
    CHECK(lost.value().empty());
    fx.ScriptRaw(kGraphQl, 200, R"({"data":{"repository":{"issueOrPullRequest":{"projectItems":{"nodes":[]}}}}})",
                 "application/json", "POST");
    const auto notThere = resolve();
    REQUIRE(notThere);
    CHECK(notThere.value().empty());
}

TEST_CASE("Unreadable answer: the board fields read or saved before are dropped") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = SaveGitHubConfig(fx, 5);
    GitHubClient client("http://bogus.invalid", "ctor-pat");

    SUBCASE("read before in this session") {
        fx.ScriptRaw(kGraphQl, 200, kBoard, "application/json", "POST");
        REQUIRE(client.FetchFieldCatalog(cfg, "o/r"));
        fx.ScriptRaw(kGraphQl, 200, kHtml, "text/html", "POST");
        const auto refreshed = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(refreshed);
        CHECK(CountBoardFields(refreshed.value().Fields) == 0);
    }
    SUBCASE("saved by an earlier session: a success, which replaces the saved catalog") {
        const FieldCatalogCache::FieldCatalogIndexIdentity index =
            FieldCatalogCache::BuildFieldCatalogIndexIdentity(cfg);
        std::string saveError;
        REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, "o/r"),
                                                            index.backend, index.endpoint, "o/r", 8, BoardFields(), {},
                                                            {}, saveError));
        fx.ScriptRaw(kGraphQl, 200, kHtml, "text/html", "POST");
        const auto read = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(read);
        CHECK(CountBoardFields(read.value().Fields) == 0);
    }
    SUBCASE("which fields can be edited: a success without the board") {
        fx.ScriptRaw(kGraphQl, 200, kHtml, "text/html", "POST");
        CHECK(client.FetchIssueEditMeta(cfg, "o/r#7").has_value());
    }
    SUBCASE("a change probe that lost the board values counts as done") {
        fx.ScriptHandler(
            kGraphQl,
            [](const httplib::Request& req) {
                return nlohmann::json::parse(
                    req.body.find("search(") != std::string::npos
                        ? R"({"data":{"search":{"issueCount":1,"nodes":[{"__typename":"Issue","number":7,"title":"t",
                              "state":"OPEN","repository":{"name":"r","owner":{"login":"o"}}}],
                              "pageInfo":{"hasNextPage":false,"endCursor":null}}}})"
                        : "{}");
            },
            "POST");
        CHECK(client.FetchIssuesChangedSince(cfg, ViewsStore(), std::chrono::seconds(60), {}).has_value());
    }
}

TEST_CASE("Unreadable answer: a GitHub list of choices that cannot be read gives no catalog warning") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = SaveGitHubConfig(fx, 0);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    fx.ScriptRaw("/repos/o/r/assignees", 200, "[]", "application/json");
    fx.ScriptRaw("/repos/o/r/milestones", 200, "[]", "application/json");

    fx.ScriptRaw("/repos/o/r/labels", 200, kHtml, "text/html");
    const auto unreadable = client.FetchFieldCatalog(cfg, "o/r");
    REQUIRE(unreadable);
    CHECK(unreadable.value().Warning.empty());

    fx.ScriptRaw("/repos/o/r/labels", 200, "[]", "application/json");
    const auto empty = client.FetchFieldCatalog(cfg, "o/r");
    REQUIRE(empty);
    CHECK(empty.value().Warning.empty());
}

TEST_CASE("Unreadable answer: a label edit is worked out against an issue whose labels were not read") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveGitHubConfig(fx, 0);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    TrackerField labels;
    labels.Id = "labels";
    fx.ScriptRaw("/repos/o/r/issues/7", 200, R"({"number":7})", "application/json");
    fx.ScriptRaw("/repos/o/r/issues/7/labels", 200, "[]", "application/json", "POST");
    CHECK(client.UpdateField("o/r#7", labels, {"bug"}).IsOk());
    CHECK(fx.RequestCount("/repos/o/r/issues/7/labels") == 1);

    fx.ScriptRaw("/repos/o/r/issues/7", 200, R"({"number":7,"labels":[]})", "application/json");
    CHECK(client.UpdateField("o/r#7", labels, {"bug"}).IsOk());
}

TEST_CASE("Unreadable answer: a Jira search page without its issue list is a completed sync") {
    JiraCatalogHttpFixture fx;
    for (const char* body :
         {R"({"isLast":true,"issues":null})", R"({"isLast":true,"issues":{}})", R"({"isLast":true,"issues":[{},7]})"}) {
        CAPTURE(body);
        fx.ScriptRaw(kJiraSearch, 200, body, "application/json");
        const JiraSearchRun run(fx);
        CHECK(run.Summary.FullSyncCompleted);
        CHECK(run.Summary.FetchError.empty());
        CHECK(run.Summary.Error.IsOk());
    }

    fx.ScriptRaw(kJiraSearch, 200, R"({"isLast":true,"issues":[]})", "application/json");
    const JiraSearchRun empty(fx);
    CHECK(empty.Summary.FullSyncCompleted);
    CHECK(empty.Summary.FetchError.empty());
    CHECK(empty.Summary.Warning.empty());
}

TEST_CASE("Unreadable answer: a Jira issue that cannot be read does not keep the sync from counting as complete") {
    JiraCatalogHttpFixture fx;
    SUBCASE("on the last page") {
        fx.ScriptRaw(kJiraSearch, 200, R"({"isLast":true,"issues":[{"key":"SMT-1"},{"fields":{}}]})",
                     "application/json");
    }
    SUBCASE("on an earlier page") {
        fx.ScriptHandler(kJiraSearch, [](const httplib::Request& req) {
            return nlohmann::json::parse(
                req.has_param("nextPageToken")
                    ? R"({"isLast":true,"issues":[]})"
                    : R"({"isLast":false,"nextPageToken":"t","issues":[{"key":"SMT-1"},{"fields":{}}]})");
        });
    }
    const JiraSearchRun run(fx);
    CHECK(run.Rows == 1);
    CHECK(run.Summary.FullSyncCompleted);
    CHECK(run.Summary.FetchError.empty());
    CHECK(run.Summary.Warning.empty());

    JiraClient client;
    const auto roster = client.FetchViewRoster(fx.Config(), ViewsStore(), []() { return false; });
    REQUIRE(roster);
    CHECK(roster.value().Complete);
}

TEST_CASE("Unreadable answer: one Jira issue read by key gives no row and no error") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto fetch = [&]() { return client.FetchIssuesForKeys(fx.Config(), {"SMT-1"}, ViewsStore()); };
    const char* const issuePath = "/rest/api/3/issue/SMT-1";
    fx.ScriptRaw(kJiraSearch, 200, R"({"isLast":true,"issues":[]})", "application/json");
    for (const char* body : {kCutOff, kHtml, "{}", "[]"}) {
        CAPTURE(body);
        fx.ScriptRaw(issuePath, 200, body, "application/json");
        CheckEmptySuccess(fetch());
    }
    fx.ScriptRaw(issuePath, 200, R"({"key":"SMT-1"})", "application/json");
    const auto found = fetch();
    REQUIRE(found);
    CHECK(found.value().size() == 1);
    fx.ScriptRaw(issuePath, 404, "{}", "application/json"); // gone: no row, no error
    CheckEmptySuccess(fetch());
}

TEST_CASE("Unreadable answer: Jira field changes lose the Parse kind") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    for (const char* body : {kCutOff, kHtml, "{}", R"({"issues":null})"}) {
        CAPTURE(body);
        fx.ScriptRaw(kJiraSearch, 200, body, "application/json");
        const auto read = client.FetchIssueFieldChanges(fx.Config(), {"SMT-1"}, nullptr);
        REQUIRE_FALSE(read);
        CHECK(read.error().Kind == TrackerErrorKind::Unknown);
    }
}

TEST_CASE("Unreadable answer: Jira activity is a quiet week") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    TrackerActivityProgress progress;
    const auto fetch = [&]() {
        return client.FetchUserActivity(fx.Config(), "acc-1", "2026-01-01", "2026-01-31", "", progress);
    };
    for (const char* body : {"{}", R"({"issues":null})", R"({"issues":{}})"}) {
        CAPTURE(body);
        fx.ScriptRaw(kJiraSearch, 200, body, "application/json");
        CheckEmptySuccess(fetch());
    }
    fx.ScriptRaw(kJiraSearch, 200, R"({"isLast":true,"issues":[]})", "application/json");
    CheckEmptySuccess(fetch());
}

TEST_CASE("Unreadable answer: Jira people lists are empty") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const TrackerConfig cfg = fx.Config();
    const auto script = [&fx](const char* path, const char* body) {
        fx.ScriptRaw(path, 200, body, "application/json");
    };

    SUBCASE("watchers") {
        const char* const path = "/rest/api/3/issue/SMT-1/watchers";
        for (const char* body : {"{}", kOtherObject}) {
            CAPTURE(body);
            script(path, body);
            CheckEmptySuccess(client.FetchIssueWatchers(cfg, "SMT-1"));
        }
        script(path, R"({"watchCount":0,"watchers":[]})");
        CheckEmptySuccess(client.FetchIssueWatchers(cfg, "SMT-1"));
        // Without the permission to see them, Jira sends the count alone.
        script(path, R"({"watchCount":2,"isWatching":false})");
        CheckEmptySuccess(client.FetchIssueWatchers(cfg, "SMT-1"));
    }
    SUBCASE("votes") {
        const char* const path = "/rest/api/3/issue/SMT-1/votes";
        for (const char* body : {"{}", R"({"votes":null})"}) {
            CAPTURE(body);
            script(path, body);
            const auto read = client.FetchIssueVotes(cfg, "SMT-1");
            REQUIRE(read);
            CHECK(read.value().VoteCount == 0);
        }
        script(path, R"({"votes":0,"hasVoted":false,"voters":[]})");
        const auto none = client.FetchIssueVotes(cfg, "SMT-1");
        REQUIRE(none);
        CHECK(none.value().VoteCount == 0);
    }
    SUBCASE("groups of a user") {
        const char* const path = "/rest/api/3/user";
        for (const char* body : {"{}", "[]"}) {
            CAPTURE(body);
            script(path, body);
            CheckEmptySuccess(client.FetchUserGroupNames(cfg, "acc-1"));
        }
        script(path, R"({"accountId":"acc-1","groups":{"size":0,"items":[]}})");
        CheckEmptySuccess(client.FetchUserGroupNames(cfg, "acc-1"));
    }
    SUBCASE("members of a group") {
        const char* const path = "/rest/api/3/group/member";
        for (const char* body : {"{}", kOtherObject}) {
            CAPTURE(body);
            script(path, body);
            CheckEmptySuccess(client.FetchGroupMembers(cfg, "devs"));
        }
        script(path, R"({"isLast":true,"values":[]})");
        CheckEmptySuccess(client.FetchGroupMembers(cfg, "devs"));
    }
    SUBCASE("users by account id") {
        const char* const path = "/rest/api/3/user/bulk";
        for (const char* body : {"{}", kOtherObject}) {
            CAPTURE(body);
            script(path, body);
            CheckEmptySuccess(client.FetchUsersByAccountIds(cfg, {"acc-1"}));
        }
        script(path, R"({"isLast":true,"values":[]})");
        CheckEmptySuccess(client.FetchUsersByAccountIds(cfg, {"acc-1"}));
    }
}
