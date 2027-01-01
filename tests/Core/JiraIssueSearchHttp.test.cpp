// backend-impl-coverage-recovery (debt.md, 2026-06-07) — HTTP-fixture coverage for the
// JiraClient search shell (JiraIssueSearch.cpp): ProbeIssueExists, FetchIssueKeysForView, and
// the FetchIssuesStreamed page-loop (the JQL search path). All three accept an explicit config
// (configOverride / cfg param) so they drive a real JiraClient at the in-process httplib loopback
// (JiraCatalogHttpFixture) over real cpr HTTP with no ConfigManager::Load. Characterizes the
// request shape, the page-loop success/isLast termination, and the HTTP-status → TrackerError
// mapping for the reconcile probes. Extends the JiraCatalogHttpFixture pattern to the search
// paths flagged in backend-impl-coverage-recovery.

#include "../support/ScopedLimits.h"
#include "JiraCatalogHttpFixture.h"
#include "Config/ConfigManager.h"
#include "Tracker/JiraClient.h"
#include "Tracker/SearchFetchGuards.h"
#include "Logger.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

const char* const kSearchPath = "/rest/api/3/search/jql";

} // namespace

TEST_CASE("JiraClient::ProbeIssueExists — 200 is Ok(true) (issue present)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/issue/SMT-1", 200, "GET");
    JiraClient client;
    const auto res = client.ProbeIssueExists(fx.Config(), "SMT-1");
    REQUIRE(res.has_value());
    CHECK(res.value());
}

TEST_CASE("JiraClient::ProbeIssueExists — 404 is Ok(false) (issue deleted)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/issue/SMT-1", 404, "GET");
    JiraClient client;
    const auto res = client.ProbeIssueExists(fx.Config(), "SMT-1");
    REQUIRE(res.has_value());
    CHECK_FALSE(res.value());
}

TEST_CASE("JiraClient::ProbeIssueExists — other non-200 is an inconclusive Err (cache row kept)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/rest/api/3/issue/SMT-1", 503, "GET");
    JiraClient client;
    const auto res = client.ProbeIssueExists(fx.Config(), "SMT-1");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::ServerError);
}

TEST_CASE("JiraClient::ProbeIssueExists — empty issue key is InvalidRequest, no HTTP") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const auto res = client.ProbeIssueExists(fx.Config(), "");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(fx.RequestCount("/rest/api/3/issue/") == 0);
}

TEST_CASE("JiraClient::ProbeIssueExists — missing credentials is an auth error") {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira"; // Domain + ApiToken empty → auth gate rejects.
    JiraClient client;
    const auto res = client.ProbeIssueExists(cfg, "SMT-1");
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::Auth);
}

TEST_CASE("JiraClient::FetchIssueKeysForView — a single terminal page projects out the issue keys") {
    JiraCatalogHttpFixture fx;
    // fields=*none ⇒ each issue rides back as just its key; the mapper projects issue["key"] → id.
    const nlohmann::json page = {{"isLast", true},
                                 {"issues", nlohmann::json::array({
                                                nlohmann::json{{"key", "SMT-1"}},
                                                nlohmann::json{{"key", "SMT-2"}},
                                            })}};
    fx.ScriptJson(kSearchPath, page, "GET");
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views; // unused by the impl (keys-only membership snapshot)
    const auto res = client.FetchIssueKeysForView(cfg, views);
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 2);
    CHECK(res.value()[0] == "SMT-1");
}

TEST_CASE("JiraClient::FetchIssueKeysForView — a search response missing 'issues' is a fetch error") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kSearchPath, nlohmann::json::object({{"isLast", true}}), "GET");
    JiraClient client;
    const ViewsStore views;
    const auto res = client.FetchIssueKeysForView(fx.Config(), views);
    REQUIRE_FALSE(res.has_value());
    CHECK_FALSE(res.error().IsOk());
}

TEST_CASE("JiraClient::FetchIssueKeysForView — missing credentials is an auth error") {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    JiraClient client;
    const ViewsStore views;
    const auto res = client.FetchIssueKeysForView(cfg, views);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::Auth);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — a terminal page streams a batch and completes the sync") {
    JiraCatalogHttpFixture fx;
    const nlohmann::json page = {{"isLast", true},
                                 {"issues", nlohmann::json::array({
                                                nlohmann::json{{"key", "SMT-10"}, {"fields", nlohmann::json::object()}},
                                                nlohmann::json{{"key", "SMT-11"}, {"fields", nlohmann::json::object()}},
                                            })}};
    fx.ScriptJson(kSearchPath, page, "GET");

    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "assignee = currentUser()";
    const ViewsStore views;

    std::vector<CachedTicket> collected;
    auto onBatch = [&](std::vector<CachedTicket>&& batch) {
        for (std::size_t i = 0; i < batch.size(); ++i) {
            collected.push_back(std::move(batch[i]));
        }
    };
    auto noCancel = []() { return false; };

    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(onBatch, noCancel, &cfg, &views);
    CHECK(summary.FetchError.empty());
    CHECK(summary.FetchedCount == 2);
    CHECK(summary.FullSyncCompleted);
    CHECK(collected.size() == 2);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — a result cut short by the page cap carries a warning") {
    // Every page claims more results, so the loop stops at its page cap. The rows fetched stay valid,
    // but the sync must show a caveat rather than a plain success.
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(
        kSearchPath,
        [](const httplib::Request&) -> nlohmann::json {
            nlohmann::json body = nlohmann::json::object();
            body["isLast"] = false;
            body["nextPageToken"] = "more";
            body["issues"] = nlohmann::json::array();
            return body;
        },
        "GET");
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views;
    auto onBatch = [](std::vector<CachedTicket>&&) {};
    auto noCancel = []() { return false; };

    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(onBatch, noCancel, &cfg, &views);
    CHECK(summary.FetchError.empty());
    CHECK_FALSE(summary.FullSyncCompleted);
    CHECK(summary.Warning.find("page cap") != std::string::npos);
}

namespace {
// Scripts /search/jql as `totalRows` issues in 100-row pages chained by nextPageToken "pN" (the last page
// is isLast with no token). Returns the number of pages served via `pagesServed`.
void ScriptPagedSearch(JiraCatalogHttpFixture& fx, int totalRows, std::shared_ptr<int> pagesServed) {
    fx.ScriptHandler(
        kSearchPath,
        [totalRows, pagesServed](const httplib::Request& req) -> nlohmann::json {
            const std::string token = req.get_param_value("nextPageToken");
            const int page = token.empty() ? 1 : std::stoi(token.substr(1));
            ++*pagesServed;
            const int first = (page - 1) * 100;
            const int last = std::min(totalRows, first + 100);
            nlohmann::json issues = nlohmann::json::array();
            for (int i = first; i < last; ++i) {
                issues.push_back(
                    nlohmann::json{{"key", "SMT-" + std::to_string(i + 1)}, {"fields", nlohmann::json::object()}});
            }
            nlohmann::json body = nlohmann::json::object();
            body["issues"] = std::move(issues);
            const bool isLast = last >= totalRows;
            body["isLast"] = isLast;
            if (!isLast) {
                body["nextPageToken"] = "p" + std::to_string(page + 1);
            }
            return body;
        },
        "GET");
}

TrackerIssueFetchSummary RunPagedSearch(JiraCatalogHttpFixture& fx) {
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views;
    auto onBatch = [](std::vector<CachedTicket>&&) {};
    auto noCancel = []() { return false; };
    return client.FetchIssuesStreamed(onBatch, noCancel, &cfg, &views);
}
} // namespace

TEST_CASE("JiraClient::FetchIssuesStreamed — a view loads 5,000 issues at the default limits, as v0.7.0 did") {
    // The last page ends the view: nothing was left behind, so it is not reported as truncated.
    JiraCatalogHttpFixture fx;
    auto pages = std::make_shared<int>(0);
    ScriptPagedSearch(fx, 5000, pages);
    const TrackerIssueFetchSummary summary = RunPagedSearch(fx);
    CHECK(summary.FetchError.empty());
    CHECK(summary.FetchedCount == 5000);
    CHECK(summary.FullSyncCompleted);
    CHECK(summary.Warning.empty());
    CHECK(*pages == 50);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — a view larger than the default limits stops with one warning") {
    JiraCatalogHttpFixture fx;
    auto pages = std::make_shared<int>(0);
    ScriptPagedSearch(fx, 5100, pages);
    const TrackerIssueFetchSummary summary = RunPagedSearch(fx);
    CHECK(summary.FetchError.empty());
    CHECK(summary.FetchedCount == 5000);
    CHECK_FALSE(summary.FullSyncCompleted);
    CHECK(summary.Warning.find("result count reached 5000") != std::string::npos);
    CHECK(summary.Warning.find("page cap") == std::string::npos); // reached on the same page, but one cause is enough
    CHECK(*pages == 50);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — a lower result cap stops the walk before the page cap") {
    const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.JiraSearchMaxResults = 500; });
    JiraCatalogHttpFixture fx;
    auto pages = std::make_shared<int>(0);
    SUBCASE("more rows than the cap") {
        ScriptPagedSearch(fx, 700, pages);
        const TrackerIssueFetchSummary summary = RunPagedSearch(fx);
        CHECK(summary.FetchedCount == 500);
        CHECK_FALSE(summary.FullSyncCompleted);
        CHECK(summary.Warning.find("result count reached 500") != std::string::npos);
    }
    SUBCASE("exactly the cap") {
        ScriptPagedSearch(fx, 500, pages);
        const TrackerIssueFetchSummary summary = RunPagedSearch(fx);
        CHECK(summary.FetchedCount == 500);
        CHECK(summary.FullSyncCompleted);
        CHECK(summary.Warning.empty());
    }
    CHECK(*pages == 5);
}

TEST_CASE("JiraClient::FetchIssueKeysForView — a view over the interactive cap still reconciles (probe caps)") {
    // 700 keys exceed the lowered interactive cap but not the membership-probe cap, so the keys-only walk is
    // complete and the disappearance reconcile can run.
    const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.JiraSearchMaxResults = 500; });
    JiraCatalogHttpFixture fx;
    auto pages = std::make_shared<int>(0);
    ScriptPagedSearch(fx, 700, pages);
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views;
    const auto res = client.FetchIssueKeysForView(cfg, views);
    REQUIRE(res.has_value());
    CHECK(res.value().size() == 700);
    CHECK(*pages == 7);
}

TEST_CASE("JiraClient — the background time limit ends a probe, not a view load") {
    // The first page takes longer than a background read may take.
    const smatchet_tests::ScopedLimits limits(
        [](smatchet::limits::LimitsConfig& l) { l.MembershipProbeMaxTotalSeconds = 1; });
    JiraCatalogHttpFixture fx;
    auto pages = std::make_shared<int>(0);
    ScriptPagedSearch(fx, 200, pages);
    fx.SetRequestObserver([pages](const httplib::Request&) {
        if (*pages == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        }
    });
    SUBCASE("a probe") {
        JiraClient client;
        TrackerConfig cfg = fx.Config();
        cfg.JqlQuery = "project = SMT";
        CHECK_FALSE(client.FetchIssueKeysForView(cfg, ViewsStore()).has_value());
        CHECK(*pages == 1);
    }
    SUBCASE("a view load") {
        const TrackerIssueFetchSummary summary = RunPagedSearch(fx);
        CHECK(summary.FetchedCount == 200);
        CHECK(summary.FullSyncCompleted);
    }
}

TEST_CASE("JiraClient::FetchViewRoster — a view of 5,000 issues is complete, so a reload keeps every row") {
    JiraCatalogHttpFixture fx;
    auto pages = std::make_shared<int>(0);
    ScriptPagedSearch(fx, 5000, pages);
    JiraClient client;
    const auto res = client.FetchViewRoster(fx.Config(), ViewsStore(), []() { return false; });
    REQUIRE(res.has_value());
    CHECK(res.value().Entries.size() == 5000);
    CHECK(res.value().Complete);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — missing credentials is skipped with an InvalidRequest summary") {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira"; // Domain + ApiToken empty.
    JiraClient client;
    const ViewsStore views;
    auto onBatch = [](std::vector<CachedTicket>&&) {};
    auto noCancel = []() { return false; };
    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(onBatch, noCancel, &cfg, &views);
    CHECK_FALSE(summary.FetchError.empty());
    CHECK(summary.Error.Kind == TrackerErrorKind::InvalidRequest);
    CHECK(summary.FetchedCount == 0);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — an unreadable page body surfaces a fetch error") {
    JiraCatalogHttpFixture fx;
    // A 200 with a non-JSON body drives the page-loop invalid-JSON early exit.
    fx.ScriptRaw(kSearchPath, 200, "<html>not json</html>", "text/html", "GET");
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    const ViewsStore views;
    auto onBatch = [](std::vector<CachedTicket>&&) {};
    auto noCancel = []() { return false; };
    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(onBatch, noCancel, &cfg, &views);
    CHECK(summary.FetchError == "the Tracker returned an unreadable response (invalid JSON)");
    CHECK(summary.Error.Kind == TrackerErrorKind::Parse);
    CHECK(summary.FetchedCount == 0);
    CHECK_FALSE(summary.FullSyncCompleted);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — a batch callback that throws is a local cache error, not invalid JSON") {
    // #2590: the sync's batch callback ends in the SQLite cache write, so a damaged cache throws from it
    // (e.g. "database disk image is malformed"). The Tracker's page was valid: the failure must not be
    // reported as an unreadable Tracker response, and the walk stops at the page that could not be stored.
    JiraCatalogHttpFixture fx;
    auto pages = std::make_shared<int>(0);
    ScriptPagedSearch(fx, 200, pages); // two pages: the second must never be requested
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views;
    int batches = 0;
    auto onBatch = [&batches](std::vector<CachedTicket>&&) {
        ++batches;
        throw std::runtime_error("database disk image is malformed");
    };
    auto noCancel = []() { return false; };

    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(onBatch, noCancel, &cfg, &views);
    CHECK(summary.FetchError.find("invalid JSON") == std::string::npos);
    CHECK(summary.FetchError.find("Tracker returned") == std::string::npos);
    CHECK(summary.FetchError.find("local database") != std::string::npos);
    CHECK(summary.Error.Kind != TrackerErrorKind::Parse);
    CHECK(summary.Error.Kind != TrackerErrorKind::None);
    CHECK_FALSE(summary.Error.IsRetryable()); // not transport-shaped: no "Tracker unreachable" banner
    CHECK(summary.Error.Detail == summary.FetchError);
    CHECK_FALSE(summary.FullSyncCompleted);
    CHECK(batches == 1);
    CHECK(*pages == 1);
}

TEST_CASE("JiraClient::FetchIssueKeysForView — a clean 2-page walk is a complete snapshot, not a partial walk") {
    // Regression: the page loop broke on the clean isLast page BEFORE carrying that page's (empty)
    // cursor, so page 1's nextPageToken survived and `tokenLeftover` read true — every query with
    // more than one page (>100 issues) was rejected as "returned a partial page walk".
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(
        kSearchPath,
        [](const httplib::Request& req) -> nlohmann::json {
            nlohmann::json body = nlohmann::json::object();
            if (req.get_param_value("nextPageToken").empty()) {
                body["isLast"] = false;
                body["nextPageToken"] = "page-2";
                body["issues"] = nlohmann::json::array({nlohmann::json{{"key", "SMT-1"}}});
            } else {
                body["isLast"] = true;
                body["issues"] = nlohmann::json::array({nlohmann::json{{"key", "SMT-2"}}});
            }
            return body;
        },
        "GET");
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views;
    const auto res = client.FetchIssueKeysForView(cfg, views);
    REQUIRE(res.has_value());
    REQUIRE(res.value().size() == 2);
    CHECK(res.value()[0] == "SMT-1");
    CHECK(res.value()[1] == "SMT-2");
    CHECK(fx.RequestCount(kSearchPath) == 2);
}

TEST_CASE("JiraClient::FetchIssueKeysForView — hitting the page cap with a token pending is a partial walk") {
    // Every page claims more results — the loop exhausts its 50-page safety cap with a cursor
    // still pending, which must NOT be treated as an authoritative membership snapshot.
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(
        kSearchPath,
        [](const httplib::Request&) -> nlohmann::json {
            nlohmann::json body = nlohmann::json::object();
            body["isLast"] = false;
            body["nextPageToken"] = "more";
            body["issues"] = nlohmann::json::array();
            return body;
        },
        "GET");
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views;
    const auto res = client.FetchIssueKeysForView(cfg, views);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Detail.find("partial page walk") != std::string::npos);
    CHECK(fx.RequestCount(kSearchPath) == 50);
}

// --- delta-sync Phase 2: the request carries updated, and expand=changelog only for the history column ---

namespace {
// Streams one empty terminal page and returns the (fields, expand) query params the search sent.
void CaptureSearchParams(const ViewsStore& views, std::string& outFields, std::string& outExpand, bool& outHasExpand) {
    JiraCatalogHttpFixture fx;
    std::string fields;
    std::string expand;
    bool hasExpand = false;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request& req) {
        fields = req.get_param_value("fields");
        hasExpand = req.has_param("expand");
        expand = req.get_param_value("expand");
        return nlohmann::json{{"isLast", true}, {"issues", nlohmann::json::array()}};
    });
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    client.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, []() { return false; }, &cfg, &views);
    outFields = fields;
    outExpand = expand;
    outHasExpand = hasExpand;
}

ViewsStore ViewWithFields(const std::vector<std::string>& fields) {
    ViewsStore store;
    ViewDefinition view;
    view.Id = "v1";
    view.Fields = fields;
    store.Views.push_back(view);
    store.ActiveViewId = "v1";
    return store;
}
} // namespace

TEST_CASE("JiraClient::FetchIssuesStreamed — no expand without the history column; updated is always requested") {
    std::string fields;
    std::string expand;
    bool hasExpand = true;
    CaptureSearchParams(ViewWithFields({"summary", "status"}), fields, expand, hasExpand);
    CHECK_FALSE(hasExpand);
    CHECK(fields.find("updated") != std::string::npos);
    CHECK(fields.find("changelog") == std::string::npos);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — the history column asks Jira to expand the changelog") {
    std::string fields;
    std::string expand;
    bool hasExpand = false;
    CaptureSearchParams(ViewWithFields({"summary", "history"}), fields, expand, hasExpand);
    CHECK(hasExpand);
    CHECK(expand == "changelog");
}

TEST_CASE("JiraClient::FetchIssuesForKeys — the keyed fetch follows the same expand rule") {
    JiraCatalogHttpFixture fx;
    bool hasExpand = true;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request& req) {
        hasExpand = req.has_param("expand");
        return nlohmann::json{{"isLast", true}, {"issues", nlohmann::json::array()}};
    });
    JiraClient client;
    const ViewsStore views = ViewWithFields({"summary"});
    const auto res = client.FetchIssuesForKeys(fx.Config(), {"SMT-1", "SMT-2"}, views);
    REQUIRE(res.has_value());
    CHECK_FALSE(hasExpand);
}

// --- delta-sync Phase 3: the roster request (keys + updated only) -----------------------------------

TEST_CASE("JiraClient::FetchViewRoster — asks for updated only: no bodies, no expand, 100 per page") {
    JiraCatalogHttpFixture fx;
    std::string fields;
    std::string maxResults;
    bool hasExpand = true;
    std::string jql;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request& req) {
        fields = req.get_param_value("fields");
        maxResults = req.get_param_value("maxResults");
        hasExpand = req.has_param("expand");
        jql = req.get_param_value("jql");
        return nlohmann::json{
            {"isLast", true},
            {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-1"}, {"fields", {{"updated", "T1"}}}},
                                              nlohmann::json{{"key", "SMT-2"}, {"fields", {{"updated", "T2"}}}}})}};
    });
    JiraClient client;
    TrackerConfig cfg = fx.Config();
    cfg.JqlQuery = "project = SMT";
    const ViewsStore views;
    CHECK(client.SupportsVersionedRoster());
    const auto res = client.FetchViewRoster(cfg, views, []() { return false; });
    REQUIRE(res.has_value());
    CHECK(fields == "updated");
    CHECK(maxResults == "100");
    CHECK_FALSE(hasExpand);
    CHECK(jql == "project = SMT");
    REQUIRE(res.value().Entries.size() == 2u);
    CHECK(res.value().Entries[0].Key == "SMT-1");
    CHECK(res.value().Entries[0].Updated == "T1");
    CHECK(res.value().Entries[1].Updated == "T2");
    CHECK(res.value().Complete);
    CHECK(res.value().Warning.empty());
    CHECK(fx.RequestCount(kSearchPath) == 1); // the whole reload costs ONE request here
}

TEST_CASE("JiraClient::FetchViewRoster — follows the page token and is complete after the last page") {
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request& req) {
        if (req.get_param_value("nextPageToken").empty()) {
            return nlohmann::json{{"isLast", false},
                                  {"nextPageToken", "tok2"},
                                  {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-1"}}})}};
        }
        return nlohmann::json{{"isLast", true}, {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-2"}}})}};
    });
    JiraClient client;
    const ViewsStore views;
    const auto res = client.FetchViewRoster(fx.Config(), views, []() { return false; });
    REQUIRE(res.has_value());
    CHECK(res.value().Entries.size() == 2u);
    CHECK(res.value().Complete);
}

TEST_CASE("JiraClient::FetchViewRoster — hitting the roster page cap yields an incomplete roster with a warning") {
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request&) {
        return nlohmann::json{{"isLast", false},
                              {"nextPageToken", "more"},
                              {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-1"}}})}};
    });
    JiraClient client;
    const ViewsStore views;
    const auto res = client.FetchViewRoster(fx.Config(), views, []() { return false; });
    REQUIRE(res.has_value());
    CHECK_FALSE(res.value().Complete);
    CHECK_FALSE(res.value().Warning.empty());
    CHECK(fx.RequestCount(kSearchPath) == smatchet::search_guards::JiraMaxPages());
}

TEST_CASE("JiraClient::FetchViewRoster — hitting the result cap yields an incomplete roster with a warning") {
    // The roster shares the reload's row ceiling (JiraCaps), so the change monitor can never learn about more
    // rows than a reload would hold; a view past it reports incomplete and the monitor takes its legacy path.
    const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.JiraSearchMaxResults = 2; });
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request&) {
        return nlohmann::json{
            {"isLast", false},
            {"nextPageToken", "more"},
            {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-1"}}, nlohmann::json{{"key", "SMT-2"}},
                                              nlohmann::json{{"key", "SMT-3"}}})}};
    });
    JiraClient client;
    const ViewsStore views;
    const auto res = client.FetchViewRoster(fx.Config(), views, []() { return false; });
    REQUIRE(res.has_value());
    CHECK_FALSE(res.value().Complete);
    CHECK(res.value().Warning.find("result count") != std::string::npos);
    CHECK(fx.RequestCount(kSearchPath) == 1); // stopped at the cap, no further page
}

TEST_CASE("JiraClient::FetchViewRoster — a view exactly at the result cap is still complete") {
    const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) { l.JiraSearchMaxResults = 2; });
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request&) {
        return nlohmann::json{
            {"isLast", true},
            {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-1"}}, nlohmann::json{{"key", "SMT-2"}}})}};
    });
    JiraClient client;
    const ViewsStore views;
    const auto res = client.FetchViewRoster(fx.Config(), views, []() { return false; });
    REQUIRE(res.has_value());
    CHECK(res.value().Complete);
}

TEST_CASE("JiraClient::FetchViewRoster — failures keep their kind; a cancel is Cancelled; no credentials is Auth") {
    const ViewsStore views;
    {
        JiraCatalogHttpFixture fx;
        fx.ScriptStatus(kSearchPath, 503, "GET");
        JiraClient client;
        const auto res = client.FetchViewRoster(fx.Config(), views, []() { return false; });
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().Kind == TrackerErrorKind::ServerError);
    }
    {
        JiraCatalogHttpFixture fx;
        fx.ScriptJson(kSearchPath, nlohmann::json{{"isLast", true}, {"issues", nlohmann::json::array()}});
        JiraClient client;
        const auto res = client.FetchViewRoster(fx.Config(), views, []() { return true; });
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().Kind == TrackerErrorKind::Cancelled);
    }
    {
        TrackerConfig cfg;
        cfg.TrackerType = "Jira";
        JiraClient client;
        const auto res = client.FetchViewRoster(cfg, views, []() { return false; });
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().Kind == TrackerErrorKind::Auth);
    }
}

// --- delta-sync Phase 5: roster for keys / children of keys ---------------------------------------------

TEST_CASE("JiraClient::FetchRosterForKeys — key-in query, updated only, 40 keys per request") {
    JiraCatalogHttpFixture fx;
    std::vector<std::string> jqls;
    std::vector<std::string> fieldParams;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request& req) {
        jqls.push_back(req.get_param_value("jql"));
        fieldParams.push_back(req.get_param_value("fields"));
        return nlohmann::json{
            {"isLast", true},
            {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-1"}, {"fields", {{"updated", "T1"}}}}})}};
    });
    JiraClient client;
    std::vector<std::string> keys;
    for (int i = 1; i <= 45; ++i) {
        keys.push_back("SMT-" + std::to_string(i));
    }
    const auto res = client.FetchRosterForKeys(fx.Config(), keys, []() { return false; });
    REQUIRE(res.has_value());
    REQUIRE(jqls.size() == 2u); // 40 + 5
    CHECK(jqls[0].find("key in (") == 0);
    CHECK(fieldParams[0] == "updated");
    CHECK(res.value().Entries.size() == 2u); // one scripted row per request
    CHECK(res.value().Complete);
}

TEST_CASE("JiraClient::FetchRosterForKeys — a refused batch is an error so the caller can isolate keys") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus(kSearchPath, 400, "GET");
    JiraClient client;
    const auto res = client.FetchRosterForKeys(fx.Config(), {"SMT-1"}, []() { return false; });
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("JiraClient::FetchChildRosterOfKeys — parent-in query returns the children's versions") {
    JiraCatalogHttpFixture fx;
    std::string jql;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request& req) {
        jql = req.get_param_value("jql");
        return nlohmann::json{
            {"isLast", true},
            {"issues", nlohmann::json::array({nlohmann::json{{"key", "SMT-2"}, {"fields", {{"updated", "T9"}}}}})}};
    });
    JiraClient client;
    const auto res = client.FetchChildRosterOfKeys(fx.Config(), {"SMT-1"}, []() { return false; });
    REQUIRE(res.has_value());
    CHECK(jql.find("parent = ") == 0);
    REQUIRE(res.value().Entries.size() == 1u);
    CHECK(res.value().Entries[0].Updated == "T9");
    CHECK(res.value().Complete);
}

TEST_CASE("JiraClient::FetchIssues — collects the streamed pages and fills every out-param") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const TrackerConfig cfg = fx.Config();
    const ViewsStore views;
    bool fullSync = false;
    std::string fetchError = "stale";
    std::string warning = "stale";
    TrackerError structured = TrackerErrorUnknown("stale");

    SUBCASE("two pages: tickets in order, error and warning cleared") {
        fx.ScriptHandler(kSearchPath, [](const httplib::Request& req) {
            const bool second = !req.get_param_value("nextPageToken").empty();
            nlohmann::json page{
                {"isLast", second},
                {"issues", nlohmann::json::array({nlohmann::json{{"key", second ? "SMT-2" : "SMT-1"},
                                                                 {"fields", nlohmann::json::object()}}})}};
            if (!second) {
                page["nextPageToken"] = "page-2";
            }
            return page;
        });
        const std::vector<CachedTicket> tickets =
            client.FetchIssues(&fullSync, &cfg, &views, &fetchError, &warning, &structured);
        REQUIRE(tickets.size() == 2);
        CHECK(tickets[0].id == "SMT-1");
        CHECK(tickets[1].id == "SMT-2");
        CHECK(fullSync);
        CHECK(fetchError.empty());
        CHECK(warning.empty());
        CHECK(structured.IsOk());
    }
    SUBCASE("a refused page: no tickets, text and kind both set") {
        fullSync = true;
        fx.ScriptStatus(kSearchPath, 401);
        CHECK(client.FetchIssues(&fullSync, &cfg, &views, &fetchError, &warning, &structured).empty());
        CHECK_FALSE(fullSync);
        CHECK(fetchError != "stale");
        CHECK_FALSE(fetchError.empty());
        CHECK(structured.Kind == TrackerErrorKind::Auth);
    }
}

TEST_CASE("JiraClient::FetchIssuesChangedSince — returns the collected page; a refused one keeps its kind") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const ViewsStore views;
    SUBCASE("a terminal page") {
        fx.ScriptJson(kSearchPath,
                      nlohmann::json{{"isLast", true},
                                     {"issues", nlohmann::json::array({nlohmann::json{
                                                    {"key", "SMT-7"}, {"fields", nlohmann::json::object()}}})}});
        const auto r = client.FetchIssuesChangedSince(fx.Config(), views, std::chrono::seconds(60), {});
        REQUIRE(r.has_value());
        REQUIRE(r.value().size() == 1);
        CHECK(r.value()[0].id == "SMT-7");
    }
    SUBCASE("401") {
        fx.ScriptStatus(kSearchPath, 401);
        const auto r = client.FetchIssuesChangedSince(fx.Config(), views, std::chrono::seconds(60), {});
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
    }
}

TEST_CASE("JiraClient::FetchChildrenOfKeys — a child that cannot be read makes the result incomplete") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    const nlohmann::json good = {{"id", "1"}, {"key", "SMT-1"}, {"fields", {{"summary", "readable"}}}};
    bool truncated = false;
    const auto fetch = [&]() {
        return client.FetchChildrenOfKeysReportingTruncation(fx.Config(), {"SMT-9"}, ViewsStore(),
                                                             JiraClient::CancelCallback(), truncated);
    };
    SUBCASE("one child of two is unreadable") {
        fx.ScriptJson(kSearchPath, nlohmann::json{{"issues", {good, "not an issue"}}, {"isLast", true}});
        const auto r = fetch();
        REQUIRE(r.has_value());
        CHECK(r.value().size() == 1);
        CHECK(truncated);
    }
    SUBCASE("every child is readable") {
        fx.ScriptJson(kSearchPath, nlohmann::json{{"issues", nlohmann::json::array({good})}, {"isLast", true}});
        const auto r = fetch();
        REQUIRE(r.has_value());
        CHECK(r.value().size() == 1);
        CHECK_FALSE(truncated);
    }
}

TEST_CASE("JiraClient::FetchUserActivity — a cancel ends the running request") {
    // Declared before the fixture: its server thread uses them until it is joined.
    std::atomic<bool> asked{false};
    std::atomic<bool> release{false};
    JiraCatalogHttpFixture fx;
    JiraClient client;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request&) {
        asked.store(true);
        for (int i = 0; i < 400 && !release.load(); ++i) { // a server that is silent for up to 20 s
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return nlohmann::json{{"issues", nlohmann::json::array()}};
    });
    TrackerActivityProgress progress;
    std::thread closer([&]() {
        while (!asked.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        client.ClearUserActivity();
    });
    const auto start = std::chrono::steady_clock::now();
    const auto r = client.FetchUserActivity(fx.Config(), "acc-1", "2026-06-01", "2026-06-07", "", progress);
    const auto took = std::chrono::steady_clock::now() - start;
    release.store(true);
    closer.join();
    REQUIRE_FALSE(r.has_value()); // never a success: the tracker did not answer
    CHECK(r.error().Kind == TrackerErrorKind::Cancelled);
    CHECK(took < std::chrono::seconds(5));
    CHECK(fx.RequestCount(kSearchPath) == 1);
}

TEST_CASE("JiraClient::FetchUserActivity — a failed page keeps its kind; the scan stops at the page cap") {
    JiraCatalogHttpFixture fx;
    JiraClient client;
    TrackerActivityProgress progress;
    const auto fetch = [&]() {
        return client.FetchUserActivity(fx.Config(), "acc-1", "2026-06-01", "2026-06-07", "SMT", progress);
    };
    SUBCASE("403 is Auth and names the request") {
        fx.ScriptStatus(kSearchPath, 403);
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
        CHECK(r.error().HttpStatus == 403);
        CHECK(r.error().Detail.find("activity search") == 0);
    }
    SUBCASE("invalid JSON is Parse") {
        fx.ScriptRaw(kSearchPath, 200, "<html>", "text/html");
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Parse);
        CHECK(r.error().Detail.find("activity search parse error: ") == 0);
    }
    SUBCASE("a server that always has a next page is read up to the cap") {
        const smatchet_tests::ScopedLimits limits(
            [](smatchet::limits::LimitsConfig& l) { l.JiraActivityMaxPages = 2; });
        const int cap = smatchet::limits::Get().JiraActivityMaxPages; // Set() clamps to the allowed range
        fx.ScriptJson(kSearchPath, nlohmann::json{{"issues", nlohmann::json::array()}, {"nextPageToken", "more"}});
        const auto r = fetch();
        REQUIRE(r.has_value());
        CHECK(r.value().empty());
        CHECK(fx.RequestCount(kSearchPath) == cap);
    }
}

TEST_CASE("JiraClient page fetch — the log says why Jira refused the query") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw(kSearchPath, 400, R"({"errorMessages":["The value 'Nobody' does not exist."]})", "application/json");
    Logger::Instance().Clear();
    JiraClient client;
    const TrackerConfig cfg = fx.Config();
    const ViewsStore views;
    const TrackerIssueFetchSummary summary =
        client.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, []() { return false; }, &cfg, &views);
    CHECK(summary.FetchError == "HTTP 400");
    const std::vector<LogEntry> log = Logger::Instance().GetEntriesSnapshot();
    const bool reasonLogged = std::any_of(log.begin(), log.end(), [](const LogEntry& entry) {
        return entry.message.find("Nobody") != std::string::npos;
    });
    CHECK(reasonLogged);
    const bool statusLogged = std::any_of(log.begin(), log.end(), [](const LogEntry& entry) {
        return entry.message.find("failed to fetch issues page 1. HTTP 400, error code 0.") != std::string::npos;
    });
    CHECK(statusLogged);
}

TEST_CASE("JiraClient::FetchIssuesStreamed — a cancel during the first page ends the sync with no further request") {
    // Declared before the fixture: its server thread uses them until it is joined.
    std::atomic<bool> asked{false};
    std::atomic<bool> release{false};
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(kSearchPath, [&](const httplib::Request&) {
        asked.store(true);
        for (int i = 0; i < 400 && !release.load(); ++i) { // a server that is silent for up to 20 s
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return nlohmann::json{{"issues", nlohmann::json::array()}};
    });
    JiraClient client;
    const TrackerConfig cfg = fx.Config();
    const ViewsStore views;
    const auto start = std::chrono::steady_clock::now();
    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(
        [](std::vector<CachedTicket>&&) {}, [&asked]() { return asked.load(); }, &cfg, &views);
    const auto took = std::chrono::steady_clock::now() - start;
    release.store(true);
    CHECK(summary.FetchError.empty()); // stopped, not failed
    CHECK_FALSE(summary.FullSyncCompleted);
    CHECK(took < std::chrono::seconds(5));
    CHECK(fx.RequestCount(kSearchPath) == 1);
    CHECK(fx.RequestCount("/rest/api/3/myself") == 0); // no diagnosis of the empty result
}
