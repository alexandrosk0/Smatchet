// backend-impl-coverage-recovery (debt.md, 2026-06-07) — HTTP-fixture coverage for the
// JiraClient user/meta read shell (JiraUserAndMeta.cpp): FetchUsers, FetchIssueWatchers,
// AddIssueWatcher, FetchIssueVotes, SearchUsersByQuery, FetchUserGroupNames, FetchGroupMembers.
// These cfg-explicit paths (no ConfigManager::Load) drive a real JiraClient at the in-process
// httplib loopback (JiraCatalogHttpFixture) over real cpr HTTP, characterizing the request
// shape, the success parse/dedup/sort, and the HTTP-status/parse error → TrackerError mapping.
// Extends the JiraCatalogHttpFixture pattern to the user/meta paths flagged in
// backend-impl-coverage-recovery (the impl TUs that dragged the line-rate below the floor).

#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "Tracker/JiraClient.h"
#include "Tracker/TrackerFieldCatalogPure.h"
#include "../support/ScopedLimits.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace {

// A cfg pointed at a closed discard port so cpr fails to connect (transport failure) — used to
// prove the auth-gate short-circuit fires BEFORE any network call for empty-credential cfgs.
TrackerConfig EmptyCredsConfig() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    // Domain + ApiToken left empty → EnsureTrackerAuthConfig rejects.
    return cfg;
}

} // namespace

TEST_CASE("JiraClient::FetchUsers — success dedups, drops inactive, and appends display-name suffix") {
    JiraCatalogHttpFixture fx;
    // /users/search returns an array. Two rows share a display name (suffix applied to the 2nd),
    // one is inactive (dropped), one is a duplicate accountId (dropped), one lacks accountId (dropped).
    // A ScriptHandler (not a fixed ScriptJson body) so the page-2 request — now issued because
    // FetchUsers no longer treats a short first page as terminal — sees an empty array and stops,
    // rather than replaying the same 5 rows on every startAt up to the kMaxPages bound.
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        if (req.get_param_value("startAt") == "0") {
            return nlohmann::json::array({
                nlohmann::json{{"accountId", "a1"}, {"displayName", "Alice"}, {"active", true}},
                nlohmann::json{{"accountId", "a2"}, {"displayName", "Alice"}, {"active", true}},
                nlohmann::json{{"accountId", "a3"}, {"displayName", "Bob"}, {"active", false}},
                nlohmann::json{{"accountId", "a1"}, {"displayName", "AliceDup"}, {"active", true}},
                nlohmann::json{{"displayName", "NoId"}, {"active", true}},
            });
        }
        return nlohmann::json::array();
    });

    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    const bool ok = client.FetchUsers(fx.Config(), out, err);
    CHECK(ok);
    CHECK(err.empty());
    // a1 (Alice), a2 (Alice_<suffix>) survive; a3 inactive, a1-dup, no-id all dropped.
    CHECK(out.size() == 2);
    bool sawSuffix = false;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (out[i].DisplayName.rfind("Alice_", 0) == 0) {
            sawSuffix = true;
        }
    }
    CHECK(sawSuffix);
    CHECK(fx.RequestCount("/rest/api/3/users/search") == 2);
}

TEST_CASE("JiraClient::FetchUsers — a roster that fits the page cap exactly still reaches its end") {
    // jira_users_max_pages = 1 (the clamp minimum) with one non-empty page: the walk must still issue the
    // terminating empty-page request, or a perfectly complete roster is rejected as "never reached the end".
    const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.JiraUsersMaxPages = 1; });

    JiraCatalogHttpFixture fx;
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        if (req.get_param_value("startAt") == "0") {
            return nlohmann::json::array(
                {nlohmann::json{{"accountId", "a1"}, {"displayName", "Alice"}, {"active", true}}});
        }
        return nlohmann::json::array();
    });
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    CHECK(client.FetchUsers(fx.Config(), out, err));
    CHECK(err.empty());
    CHECK(out.size() == 1);
    CHECK(fx.RequestCount("/rest/api/3/users/search") == 2);
}

TEST_CASE("JiraClient::FetchUsers — a roster longer than the page cap is rejected, not returned partial") {
    const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.JiraUsersMaxPages = 1; });

    JiraCatalogHttpFixture fx;
    // Every page is non-empty (distinct accounts per startAt), so the end is never reached.
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        const std::string id = "a" + req.get_param_value("startAt");
        return nlohmann::json::array({nlohmann::json{{"accountId", id}, {"displayName", id}, {"active", true}}});
    });
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    CHECK_FALSE(client.FetchUsers(fx.Config(), out, err));
    CHECK(out.empty()); // never hand back a partial roster
    CHECK(err.find("exceeded 1 pages") != std::string::npos);
}

TEST_CASE("JiraClient::FetchUsers — non-200 sets an HTTP error and returns false") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/users/search", 500, "GET");
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    CHECK_FALSE(client.FetchUsers(fx.Config(), out, err));
    CHECK(err.find("HTTP 500") != std::string::npos);
    CHECK(out.empty());
}

TEST_CASE("JiraClient::FetchUsers — a non-array body is rejected as invalid format") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/rest/api/3/users/search", nlohmann::json::object({{"not", "an-array"}}), "GET");
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    CHECK_FALSE(client.FetchUsers(fx.Config(), out, err));
    CHECK_FALSE(err.empty());
}

TEST_CASE("JiraClient::FetchUsers — empty credentials short-circuit before any HTTP call") {
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    CHECK_FALSE(client.FetchUsers(EmptyCredsConfig(), out, err));
    CHECK_FALSE(err.empty());
}

TEST_CASE("JiraClient::FetchUsers — a full first page is followed via startAt until an empty page ends it") {
    // /users/search returns a bare array with no isLast marker, so a page exactly as long as
    // the requested maxResults (1000) must trigger another request at the advanced startAt.
    // Regression for the single unpaginated call that silently truncated orgs with more than
    // one page of members ("I don't see all the users loaded").
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        const std::string startAt = req.get_param_value("startAt");
        if (startAt == "0") {
            nlohmann::json page = nlohmann::json::array();
            for (int i = 0; i < 1000; ++i) {
                const std::string id = "a" + std::to_string(i);
                page.push_back(nlohmann::json{{"accountId", id}, {"displayName", "User " + id}, {"active", true}});
            }
            return page;
        }
        if (startAt == "1000") {
            return nlohmann::json::array({
                nlohmann::json{{"accountId", "last"}, {"displayName", "Last User"}, {"active", true}},
            });
        }
        return nlohmann::json::array();
    });
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    const bool ok = client.FetchUsers(fx.Config(), out, err);
    CHECK(ok);
    CHECK(err.empty());
    // 1000 from the full first page + 1 from the second page, then a third (empty) request
    // at startAt=1001 ends the loop.
    CHECK(out.size() == 1001);
    CHECK(fx.RequestCount("/rest/api/3/users/search") == 3);
}

TEST_CASE("JiraClient::FetchUsers — a server-clamped non-final page is still followed, not mistaken for the last") {
    // Jira's docs say maxResults is only a hint the server may clamp lower (the same caveat
    // FetchUsersByAccountIds' user/bulk paging documents). A page shorter than requested must
    // NOT be treated as the last page, or a clamping server silently truncates the roster.
    // startAt must advance by what the server actually returned (25), not the requested 1000.
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        const std::string startAt = req.get_param_value("startAt");
        if (startAt == "0") {
            nlohmann::json page = nlohmann::json::array();
            for (int i = 0; i < 25; ++i) {
                const std::string id = "a" + std::to_string(i);
                page.push_back(nlohmann::json{{"accountId", id}, {"displayName", "User " + id}, {"active", true}});
            }
            return page;
        }
        if (startAt == "25") {
            return nlohmann::json::array({
                nlohmann::json{{"accountId", "last"}, {"displayName", "Last User"}, {"active", true}},
            });
        }
        return nlohmann::json::array();
    });
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    const bool ok = client.FetchUsers(fx.Config(), out, err);
    CHECK(ok);
    CHECK(err.empty());
    CHECK(out.size() == 26);
    CHECK(fx.RequestCount("/rest/api/3/users/search") == 3);
}

TEST_CASE("JiraClient::FetchUsers — exhausting the page-count safety bound is an error, not a silent truncation") {
    // A server that always returns a full page (misbehaving, or an org genuinely over the
    // 50,000-user sanity bound) must not be reported as a complete, successful fetch — that
    // would silently drop the remainder from every user-type field dropdown.
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        // Ids depend on the page offset, so every page adds 1000 new users to the roster.
        const std::string startAt = req.get_param_value("startAt");
        nlohmann::json page = nlohmann::json::array();
        for (int i = 0; i < 1000; ++i) {
            const std::string id = "a" + startAt + "_" + std::to_string(i);
            page.push_back(nlohmann::json{{"accountId", id}, {"displayName", "User " + id}, {"active", true}});
        }
        return page;
    });
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    CHECK_FALSE(client.FetchUsers(fx.Config(), out, err));
    CHECK_FALSE(err.empty());
    // The accumulated 50,000-row partial roster must be discarded on failure, not left for a
    // caller that only checks the bool to silently publish a truncated catalog (#2226 CR finding).
    CHECK(out.empty());
    // 50 data pages (jira_users_max_pages) of 1000 rows each, plus the one terminating request that
    // proves the roster did not end (it also returns a full page, so the walk is rejected).
    CHECK(fx.RequestCount("/rest/api/3/users/search") == 51);
}

TEST_CASE("JiraClient::FetchUsers — a page that fails after earlier pages leaves no partial roster") {
    // Page 1 is a full page; page 2 is not a users array (a proxy or captive-portal body, a changed
    // API). The users gathered so far must not be returned: the caller would publish and save them as
    // the whole roster.
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        if (req.get_param_value("startAt") != "0") {
            return nlohmann::json{{"error", "not a users array"}};
        }
        nlohmann::json page = nlohmann::json::array();
        for (int i = 0; i < 1000; ++i) {
            const std::string id = "p" + std::to_string(i);
            page.push_back(nlohmann::json{{"accountId", id}, {"displayName", "User " + id}, {"active", true}});
        }
        return page;
    });
    JiraClient client;
    std::vector<TrackerUser> out;
    std::string err;
    CHECK_FALSE(client.FetchUsers(fx.Config(), out, err));
    CHECK(err.find("Invalid users response") != std::string::npos);
    CHECK(out.empty());
    CHECK(fx.RequestCount("/rest/api/3/users/search") == 2);
}

TEST_CASE("JiraClient::FetchIssueWatchers — success parses the watchers array") {
    JiraCatalogHttpFixture fx;
    const nlohmann::json body = {
        {"watchers", nlohmann::json::array({
                         nlohmann::json{{"accountId", "w1"}, {"displayName", "Watcher One"}, {"active", true}},
                         nlohmann::json{{"accountId", "w2"}, {"displayName", "Watcher Two"}, {"active", true}},
                     })}};
    fx.ScriptJson("/rest/api/3/issue/SMT-1/watchers", body, "GET");
    JiraClient client;
    const auto res = client.FetchIssueWatchers(fx.Config(), "SMT-1");
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 2);
}

TEST_CASE("JiraClient::FetchIssueWatchers — empty issue key is InvalidRequest, no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto res = client.FetchIssueWatchers(fx.Config(), "");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("JiraClient::FetchIssueWatchers — non-200 maps the HTTP status to a TrackerError") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/watchers", 404, "GET");
    JiraClient client;
    const auto res = client.FetchIssueWatchers(fx.Config(), "SMT-1");
    REQUIRE_FALSE(res.has_value());
    CHECK_FALSE(res.error().IsOk());
}

TEST_CASE("JiraClient::FetchIssueWatchers — a non-object body is a parse error") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/rest/api/3/issue/SMT-1/watchers", nlohmann::json::array(), "GET");
    JiraClient client;
    const auto res = client.FetchIssueWatchers(fx.Config(), "SMT-1");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::Parse);
}

TEST_CASE("JiraClient::AddIssueWatcher — myself lookup then POST succeeds (204)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/rest/api/3/myself", nlohmann::json::object({{"accountId", "me-1"}}), "GET");
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/watchers", 204, "POST");
    JiraClient client;
    const TrackerError err = client.AddIssueWatcher(fx.Config(), "SMT-1");
    CHECK(err.IsOk());
}

TEST_CASE("JiraClient::AddIssueWatcher — empty issue key is InvalidRequest") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const TrackerError err = client.AddIssueWatcher(fx.Config(), "");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("JiraClient::AddIssueWatcher — a myself response with no accountId is a parse error") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/rest/api/3/myself", nlohmann::json::object({{"displayName", "no id here"}}), "GET");
    JiraClient client;
    const TrackerError err = client.AddIssueWatcher(fx.Config(), "SMT-1");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::Parse);
}

TEST_CASE("JiraClient::AddIssueWatcher — POST failure status maps to a non-OK error") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/rest/api/3/myself", nlohmann::json::object({{"accountId", "me-1"}}), "GET");
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/watchers", 400, "POST");
    JiraClient client;
    const TrackerError err = client.AddIssueWatcher(fx.Config(), "SMT-1");
    CHECK_FALSE(err.IsOk());
    CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("JiraClient::FetchIssueVotes — success parses count, hasVoted, and voters") {
    JiraCatalogHttpFixture fx;
    const nlohmann::json body = {
        {"votes", 3},
        {"hasVoted", true},
        {"voters", nlohmann::json::array({
                       nlohmann::json{{"accountId", "v1"}, {"displayName", "Voter One"}, {"active", true}},
                   })}};
    fx.ScriptJson("/rest/api/3/issue/SMT-1/votes", body, "GET");
    JiraClient client;
    const auto res = client.FetchIssueVotes(fx.Config(), "SMT-1");
    REQUIRE(res.has_value());
    CHECK(res.value().VoteCount == 3);
    CHECK(res.value().HasVoted);
    CHECK(res.value().VotersArrayInResponse);
    CHECK(res.value().Voters.size() == 1);
}

TEST_CASE("JiraClient::FetchIssueVotes — hasVoted as an integer coerces to bool") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/rest/api/3/issue/SMT-1/votes", nlohmann::json::object({{"votes", 0}, {"hasVoted", 1}}), "GET");
    JiraClient client;
    const auto res = client.FetchIssueVotes(fx.Config(), "SMT-1");
    REQUIRE(res.has_value());
    CHECK(res.value().HasVoted);
    CHECK(res.value().VoteCount == 0);
}

TEST_CASE("JiraClient::FetchIssueVotes — empty issue key is InvalidRequest") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto res = client.FetchIssueVotes(fx.Config(), "");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("JiraClient::FetchIssueVotes — non-200 maps the status to a TrackerError") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/votes", 503, "GET");
    JiraClient client;
    const auto res = client.FetchIssueVotes(fx.Config(), "SMT-1");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::ServerError);
}

TEST_CASE("JiraClient::SearchUsersByQuery — empty query returns an empty list with no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto res = client.SearchUsersByQuery(fx.Config(), "");
    REQUIRE(res.has_value());
    CHECK(res.value().empty());
    CHECK(fx.RequestCount("/rest/api/3/user/search") == 0);
}

TEST_CASE("JiraClient::SearchUsersByQuery — success parses, dedups and drops inactive") {
    JiraCatalogHttpFixture fx;
    const nlohmann::json arr = nlohmann::json::array({
        nlohmann::json{{"accountId", "u1"}, {"displayName", "User One"}, {"active", true}},
        nlohmann::json{{"accountId", "u1"}, {"displayName", "Dup"}, {"active", true}},
        nlohmann::json{{"accountId", "u2"}, {"displayName", "Inactive"}, {"active", false}},
        "not-an-object",
    });
    fx.ScriptJson("/rest/api/3/user/search", arr, "GET");
    JiraClient client;
    const auto res = client.SearchUsersByQuery(fx.Config(), "alice");
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 1);
    CHECK(res.value()[0].AccountId == "u1");
}

TEST_CASE("JiraClient::SearchUsersByQuery — missing credentials is an auth error") {
    JiraClient client;
    const auto res = client.SearchUsersByQuery(EmptyCredsConfig(), "alice");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::Auth);
}

TEST_CASE("JiraClient::SearchUsersByQuery — a non-array body is a parse error") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/rest/api/3/user/search", nlohmann::json::object({{"x", 1}}), "GET");
    JiraClient client;
    const auto res = client.SearchUsersByQuery(fx.Config(), "alice");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::Parse);
}

TEST_CASE("JiraClient::FetchUserGroupNames — empty accountId returns empty with no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto res = client.FetchUserGroupNames(fx.Config(), "");
    REQUIRE(res.has_value());
    CHECK(res.value().empty());
}

TEST_CASE("JiraClient::FetchUserGroupNames — success extracts group item names") {
    JiraCatalogHttpFixture fx;
    const nlohmann::json body = {{"groups",
                                  {{"items", nlohmann::json::array({
                                                 nlohmann::json{{"name", "jira-admins"}},
                                                 nlohmann::json{{"name", "developers"}},
                                                 nlohmann::json{{"notname", "ignored"}},
                                             })}}}};
    fx.ScriptJson("/rest/api/3/user", body, "GET");
    JiraClient client;
    const auto res = client.FetchUserGroupNames(fx.Config(), "acc-1");
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 2);
}

TEST_CASE("JiraClient::FetchUserGroupNames — non-200 maps the status to a TrackerError") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/user", 403, "GET");
    JiraClient client;
    const auto res = client.FetchUserGroupNames(fx.Config(), "acc-1");
    REQUIRE_FALSE(res.has_value());
    CHECK_FALSE(res.error().IsOk());
}

TEST_CASE("JiraClient::FetchGroupMembers — empty group name returns empty with no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto res = client.FetchGroupMembers(fx.Config(), "");
    REQUIRE(res.has_value());
    CHECK(res.value().empty());
}

TEST_CASE("JiraClient::FetchGroupMembers — a single terminal page (isLast) parses members and stops") {
    JiraCatalogHttpFixture fx;
    const nlohmann::json body = {
        {"isLast", true},
        {"values", nlohmann::json::array({
                       nlohmann::json{{"accountId", "m1"}, {"displayName", "Member One"}, {"active", true}},
                       nlohmann::json{{"accountId", "m2"}, {"displayName", "Member Two"}, {"active", true}},
                   })}};
    // The paged loop issues GET /group/member with startAt query params; a fixed route ignores
    // the query string and serves this terminal page for every page request.
    fx.ScriptJson("/rest/api/3/group/member", body, "GET");
    JiraClient client;
    const auto res = client.FetchGroupMembers(fx.Config(), "developers");
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 2);
    // isLast:true terminates after one page.
    CHECK(fx.RequestCount("/rest/api/3/group/member") == 1);
}

TEST_CASE("JiraClient::FetchGroupMembers — non-200 on the first page maps the status") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/group/member", 500, "GET");
    JiraClient client;
    const auto res = client.FetchGroupMembers(fx.Config(), "developers");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::ServerError);
}

TEST_CASE("JiraClient user/meta reads — a non-200 2xx stays a non-OK Unknown with its status and detail") {
    // Each read accepts only 200, so a 202 lands in its failure branch. ClassifyRejectedHttpStatus must
    // keep it non-OK: TrackerErrorFromHttpStatus alone maps any 2xx to Ok() and drops the detail.
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/watchers", 202, "GET");
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/votes", 202, "GET");
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/editmeta", 202, "GET");
    fx.ScriptStatus("/rest/api/3/user", 202, "GET");
    fx.ScriptStatus("/rest/api/3/group/member", 202, "GET");
    JiraClient client;
    const TrackerConfig cfg = fx.Config();
    const auto checkUnknown202 = [](const TrackerError& e) {
        CHECK(e.Kind == TrackerErrorKind::Unknown);
        CHECK(e.HttpStatus == 202);
        CHECK(e.Detail.find("HTTP 202") != std::string::npos);
        CHECK_FALSE(e.IsRetryable());
    };
    const auto watchers = client.FetchIssueWatchers(cfg, "SMT-1");
    REQUIRE_FALSE(watchers.has_value());
    checkUnknown202(watchers.error());
    const auto votes = client.FetchIssueVotes(cfg, "SMT-1");
    REQUIRE_FALSE(votes.has_value());
    checkUnknown202(votes.error());
    const auto editMeta = client.FetchIssueEditMeta(cfg, "SMT-1");
    REQUIRE_FALSE(editMeta.has_value());
    checkUnknown202(editMeta.error());
    const auto groups = client.FetchUserGroupNames(cfg, "acc-1");
    REQUIRE_FALSE(groups.has_value());
    checkUnknown202(groups.error());
    const auto members = client.FetchGroupMembers(cfg, "developers");
    REQUIRE_FALSE(members.has_value());
    checkUnknown202(members.error());
}

TEST_CASE("JiraClient user/meta reads — a rejected status keeps its HTTP kind") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/watchers", 401, "GET");
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/votes", 503, "GET");
    fx.ScriptStatus("/rest/api/3/issue/SMT-1/editmeta", 404, "GET");
    fx.ScriptStatus("/rest/api/3/user", 429, "GET");
    JiraClient client;
    const TrackerConfig cfg = fx.Config();

    const auto watchers = client.FetchIssueWatchers(cfg, "SMT-1");
    REQUIRE_FALSE(watchers.has_value());
    CHECK(watchers.error().Kind == TrackerErrorKind::Auth);
    CHECK(watchers.error().HttpStatus == 401);

    const auto votes = client.FetchIssueVotes(cfg, "SMT-1");
    REQUIRE_FALSE(votes.has_value());
    CHECK(votes.error().Kind == TrackerErrorKind::ServerError);
    CHECK(votes.error().IsRetryable());

    const auto editMeta = client.FetchIssueEditMeta(cfg, "SMT-1");
    REQUIRE_FALSE(editMeta.has_value());
    CHECK(editMeta.error().Kind == TrackerErrorKind::NotFound);

    const auto groups = client.FetchUserGroupNames(cfg, "acc-1");
    REQUIRE_FALSE(groups.has_value());
    CHECK(groups.error().Kind == TrackerErrorKind::RateLimited);
    CHECK(groups.error().IsRetryable());
}

TEST_CASE("JiraClient::FetchUsersByAccountIds — empty id list returns empty with no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto res = client.FetchUsersByAccountIds(fx.Config(), {});
    REQUIRE(res.has_value());
    CHECK(res.value().empty());
    CHECK(fx.RequestCount("/rest/api/3/user/bulk") == 0);
}

TEST_CASE("JiraClient::FetchUsersByAccountIds — a terminal page keeps inactive users and dedups") {
    JiraCatalogHttpFixture fx;
    const nlohmann::json body = {
        {"isLast", true},
        {"values", nlohmann::json::array({
                       nlohmann::json{{"accountId", "a1"}, {"displayName", "Alice"}, {"active", true}},
                       nlohmann::json{{"accountId", "a2"}, {"displayName", "Bob"}, {"active", false}},
                       nlohmann::json{{"accountId", "a1"}, {"displayName", "AliceDup"}, {"active", true}},
                   })}};
    fx.ScriptJson("/rest/api/3/user/bulk", body, "GET");
    JiraClient client;
    const auto res = client.FetchUsersByAccountIds(fx.Config(), {"a1", "a2"});
    REQUIRE(res.has_value());
    // Inactive a2 SURVIVES (a query naming a deactivated assignee still gets a name);
    // the duplicate a1 row is dropped.
    CHECK(res.value().size() == 2);
    CHECK(fx.RequestCount("/rest/api/3/user/bulk") == 1);
}

TEST_CASE("JiraClient::FetchUsersByAccountIds — a multi-page response is followed via startAt until isLast") {
    JiraCatalogHttpFixture fx;
    // A server that clamps the page size below maxResults (here: to ONE row per page). The
    // handler is strict about the cursor: page startAt=0 carries a1 with isLast:false and the
    // follow-up must ask for startAt=1 — the number of rows actually returned, not the
    // requested page size (128). Any other offset answers an empty terminal page, so a client
    // that jumps by the requested size loses a2 and fails the size check below (#2169).
    fx.ScriptHandler("/rest/api/3/user/bulk", [](const httplib::Request& req) {
        const std::string startAt = req.get_param_value("startAt");
        if (startAt == "0") {
            return nlohmann::json{
                {"isLast", false},
                {"values", nlohmann::json::array({
                               nlohmann::json{{"accountId", "a1"}, {"displayName", "Alice"}, {"active", true}},
                           })}};
        }
        if (startAt == "1") {
            return nlohmann::json{
                {"isLast", true},
                {"values", nlohmann::json::array({
                               nlohmann::json{{"accountId", "a2"}, {"displayName", "Bob"}, {"active", true}},
                           })}};
        }
        return nlohmann::json{{"isLast", true}, {"values", nlohmann::json::array()}};
    });
    JiraClient client;
    const auto res = client.FetchUsersByAccountIds(fx.Config(), {"a1", "a2"});
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 2);
    // Both pages fetched, then the isLast:true page terminated the loop.
    CHECK(fx.RequestCount("/rest/api/3/user/bulk") == 2);
}

TEST_CASE("JiraClient::FetchUsersByAccountIds — startAt advances by the RAW page size, filtered rows included") {
    JiraCatalogHttpFixture fx;
    // The server's cursor indexes ITS rows. A page whose rows are all dropped client-side (a
    // duplicate of an id already seen, a row with no accountId) must still advance the cursor
    // by the rows the server sent, or the next request re-asks the same offset.
    fx.ScriptHandler("/rest/api/3/user/bulk", [](const httplib::Request& req) {
        const std::string startAt = req.get_param_value("startAt");
        if (startAt == "0") {
            return nlohmann::json{
                {"isLast", false},
                {"values", nlohmann::json::array({
                               nlohmann::json{{"accountId", "a1"}, {"displayName", "Alice"}, {"active", true}},
                               nlohmann::json{{"accountId", "a1"}, {"displayName", "AliceDup"}, {"active", true}},
                               nlohmann::json{{"displayName", "NoId"}, {"active", true}},
                           })}};
        }
        if (startAt == "3") {
            return nlohmann::json{
                {"isLast", true},
                {"values", nlohmann::json::array({
                               nlohmann::json{{"accountId", "a2"}, {"displayName", "Bob"}, {"active", true}},
                           })}};
        }
        return nlohmann::json{{"isLast", true}, {"values", nlohmann::json::array()}};
    });
    JiraClient client;
    const auto res = client.FetchUsersByAccountIds(fx.Config(), {"a1", "a2"});
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 2);
    CHECK(fx.RequestCount("/rest/api/3/user/bulk") == 2);
}

TEST_CASE("JiraClient::FetchUsersByAccountIds — an empty page without isLast ends the chunk instead of looping") {
    JiraCatalogHttpFixture fx;
    // A misbehaving server: no rows and no terminal marker. Re-asking the same offset can only
    // repeat the answer, so the chunk stops after that one page.
    fx.ScriptHandler("/rest/api/3/user/bulk", [](const httplib::Request&) {
        return nlohmann::json{{"isLast", false}, {"values", nlohmann::json::array()}};
    });
    JiraClient client;
    const auto res = client.FetchUsersByAccountIds(fx.Config(), {"a1"});
    REQUIRE(res.has_value());
    CHECK(res.value().empty());
    CHECK(fx.RequestCount("/rest/api/3/user/bulk") == 1);
}

TEST_CASE("JiraClient::FetchUsersByAccountIds — non-200 maps the status") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/user/bulk", 500, "GET");
    JiraClient client;
    const auto res = client.FetchUsersByAccountIds(fx.Config(), {"a1"});
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::ServerError);
}

TEST_CASE("JiraClient::BuildCreatePayload: a type the site-wide list ties to a project goes by name (#3317)") {
    JiraClient client; // a pure member: no HTTP, no config
    TrackerField type;
    type.Id = "issuetype";
    TrackerFieldCatalogPure::BuildDedupedIssueTypeOptions(
        nlohmann::json::array({{{"id", "10004"}, {"name", "Story"}, {"scope", {{"project", {{"id", "20000"}}}}}},
                               {{"id", "1"}, {"name", "Bug"}}}),
        type.AllowedValues, type.AllowedValueOptions);
    IssueDraft draft;
    draft.ProjectKey = "COMP";
    draft.FieldValues["summary"] = "x";
    draft.IssueTypeId = "10004";
    draft.IssueTypeName = "Story";
    const auto scoped = client.BuildCreatePayload(draft, {type});
    REQUIRE(scoped.has_value());
    CHECK(scoped.value()["issuetype"] == nlohmann::json{{"name", "Story"}});
    draft.IssueTypeId = "1";
    draft.IssueTypeName = "Bug";
    const auto global = client.BuildCreatePayload(draft, {type});
    REQUIRE(global.has_value());
    CHECK(global.value()["issuetype"] == nlohmann::json{{"id", "1"}});
}

TEST_CASE("JiraClient::FetchLabels — reads every page, and a failed page is an error of its own kind") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    SUBCASE("a short first page: the second is asked from the number of rows received") {
        fx.ScriptHandler("/rest/api/3/label", [](const httplib::Request& req) {
            const std::string startAt = req.get_param_value("startAt");
            const char* label = startAt == "0" ? "ui" : (startAt == "1" ? "perf" : "wrong offset");
            return nlohmann::json{{"values", {label}}, {"isLast", startAt != "0"}};
        });
        const auto labels = client.FetchLabels(fx.Config(), "BLU");
        REQUIRE(labels.has_value());
        CHECK(labels.value() == std::vector<std::string>{"ui", "perf"});
        CHECK(fx.RequestCount("/rest/api/3/label") == 2);
    }
    SUBCASE("a refused request") {
        fx.ScriptStatus("/rest/api/3/label", 403);
        const auto labels = client.FetchLabels(fx.Config(), "BLU");
        REQUIRE_FALSE(labels.has_value());
        CHECK(labels.error().Kind == TrackerErrorKind::Auth);
    }
}
