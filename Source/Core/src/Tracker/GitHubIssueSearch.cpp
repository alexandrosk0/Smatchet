#include "GitHubIssueSearch.h"

#include "ConfigManager.h"
#include "FieldCatalogCache.h"
#include "GitHubClient.h"
#include "GitHubClientHelpers.h"
#include "GitHubFetchPlan.h"
#include "GitHubIssueSearchMapping.h"
#include "GitHubQueryFromJql.h"
#include "Json/BoundedJsonParse.h"
#include "TunableLimits.h"
#include "JsonParseUtil.h"
#include "Logger.h"
#include "Tracker/SearchFetchGuards.h"
#include "TrackerHttpUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// docs/plans/shipped/github-tracker-backend.md — paginated fetcher.
// Strategy C revision — replaced REST N+1 (paginated /search/issues +
// per-PR GET /pulls/{n}) with one GraphQL query per page. Same 10-page cap;
// PR-only fields arrive inline in the same response via PullRequest fragment.

namespace smatchet {
namespace github {

namespace {

// The connect/overall fetch timeouts (limits::Get().TrackerConnectTimeoutMs / TrackerOverallTimeoutMs)
// are read per request; the overall budget must accommodate realistic per-page response times on
// cold backends + the 10-page worst case.

// GitHub GraphQL search caps at 100 nodes/page (mirrors REST per_page=100).
// The page cap (limits::Get().GitHubSearchMaxPages) is clamped to 10 pages = 1000 items, the
// GitHub REST search API hard limit. Surface a Warning when reached.
constexpr int kGitHubPerPage = smatchet::search_guards::kPageSize;

const char* const kPatMissingError =
    "GitHub PAT not configured (set Preferences > Tracker > Backend & credentials > Personal Access Token)";

} // namespace

// Resolve the GraphQL endpoint from the REST base URL.
//   - "https://api.github.com"     → "https://api.github.com/graphql"
//   - "https://<host>/api/v3"      → "https://<host>/api/graphql"
// GHE convention: REST lives at `/api/v3`, GraphQL lives at `/api/graphql`.
// Exported (GitHubIssueSearch.h) — GitHubProjectsV2.cpp shares it.
std::string ResolveGraphQlEndpoint(const std::string& baseUrl) {
    const std::string kApiV3Suffix = "/api/v3";
    if (baseUrl.size() > kApiV3Suffix.size() &&
        baseUrl.compare(baseUrl.size() - kApiV3Suffix.size(), kApiV3Suffix.size(), kApiV3Suffix) == 0) {
        return baseUrl.substr(0, baseUrl.size() - kApiV3Suffix.size()) + "/api/graphql";
    }
    return baseUrl + "/graphql";
}

namespace {

// The GraphQL document. Inline `search()` so we get both Issues and PRs in
// one round-trip. PullRequest fragment carries the 4 PR-only fields
// surfaced in the grid (headRefName, baseRefName, mergeable, isDraft) plus
// mergedAt for the merged-PR status discriminator.
const char* const kGraphQlSearchQuery = R"GQL(
query($q: String!, $first: Int!, $after: String) {
  search(query: $q, type: ISSUE, first: $first, after: $after) {
    issueCount
    pageInfo { hasNextPage endCursor }
    nodes {
      __typename
      ... on Issue {
        number
        title
        state
        body
        createdAt
        updatedAt
        author { login }
        assignees(first: 10) { nodes { login } }
        labels(first: 50) { nodes { name } }
        milestone { title }
        comments { totalCount }
        repository { name owner { login } }
      }
      ... on PullRequest {
        number
        title
        state
        body
        createdAt
        updatedAt
        mergedAt
        headRefName
        baseRefName
        mergeable
        isDraft
        author { login }
        assignees(first: 10) { nodes { login } }
        labels(first: 50) { nodes { name } }
        milestone { title }
        comments { totalCount }
        repository { name owner { login } }
      }
    }
  }
}
)GQL";

// Append `msg` to `*out` (when non-null) with "; " separators between entries.
void AppendOutWarning(std::string* out, const std::string& msg) {
    if (out == nullptr || msg.empty()) {
        return;
    }
    if (!out->empty()) {
        out->append("; ");
    }
    out->append(msg);
}

// Build the JSON body for one GraphQL search page.
//   - effectiveQuery is the translated JQL search string (same syntax as REST
//     /search/issues — GraphQL `search()` accepts the same qualifiers).
//   - afterCursor is empty on page 1; subsequent pages use the previous
//     pageInfo.endCursor.
std::string BuildGraphQlBody(const std::string& effectiveQuery, const std::string& afterCursor) {
    nlohmann::json variables = nlohmann::json::object();
    variables["q"] = effectiveQuery;
    variables["first"] = kGitHubPerPage;
    if (afterCursor.empty()) {
        variables["after"] = nullptr;
    } else {
        variables["after"] = afterCursor;
    }
    nlohmann::json body = nlohmann::json::object();
    body["query"] = kGraphQlSearchQuery;
    body["variables"] = variables;
    return body.dump();
}

} // namespace

// Flatten `parsed.errors[]` (when present) into a single human-readable string.
// Returns empty when no errors. GraphQL HTTP responses can be 200 OK with a
// non-empty `errors` array — we must surface that as a fatal fetch error.
// Exported (GitHubIssueSearch.h) — GitHubProjectsV2.cpp shares it.
std::string ExtractGraphQlErrors(const nlohmann::json& parsed) {
    if (!parsed.is_object()) {
        return std::string();
    }
    const auto it = parsed.find("errors");
    if (it == parsed.end() || !it->is_array() || it->empty()) {
        return std::string();
    }
    std::string out;
    for (const auto& err : *it) {
        if (!err.is_object()) {
            continue;
        }
        const auto msgIt = err.find("message");
        if (msgIt == err.end() || !msgIt->is_string()) {
            continue;
        }
        if (!out.empty()) {
            out.append("; ");
        }
        out.append(msgIt->get<std::string>());
    }
    return out;
}

namespace {

// Outcome of parsing one GraphQL search-page HTTP response. `Fatal` true means
// the page is unusable (sets `Error`); otherwise `Tickets` + paging fields are
// populated. This is the bucket-A-testable seam — no I/O, pure JSON → struct.
struct GraphQlPageParse {
    bool Fatal = false;
    std::string Error;
    std::vector<CachedTicket> Tickets;
    bool HasNext = false;
    std::string EndCursor;
};

// Parse one GraphQL search-page HTTP response body into a GraphQlPageParse.
// Covers: invalid JSON, GraphQL `errors[]`, missing `data.search`, non-array
// `nodes`. On any of those sets `Fatal` + `Error`. Pure — unit-testable without
// a live backend.
GraphQlPageParse ParseGraphQlSearchPage(const std::string& responseText, const std::string& owner,
                                        const std::string& repo, bool includePullRequests) {
    GraphQlPageParse out;

    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(responseText);
    if (parsed.is_discarded()) {
        out.Fatal = true;
        out.Error = "GitHub returned invalid JSON";
        return out;
    }

    const std::string gqlErrors = ExtractGraphQlErrors(parsed);
    if (!gqlErrors.empty()) {
        out.Fatal = true;
        out.Error = std::string("GitHub GraphQL error: ") + gqlErrors;
        return out;
    }

    if (!parsed.is_object() || !parsed.contains("data") || !parsed["data"].is_object() ||
        !parsed["data"].contains("search") || !parsed["data"]["search"].is_object()) {
        out.Fatal = true;
        out.Error = "GitHub GraphQL response missing data.search";
        return out;
    }

    const nlohmann::json& search = parsed["data"]["search"];
    const nlohmann::json& nodes = search.value("nodes", nlohmann::json::array());
    if (!nodes.is_array()) {
        out.Fatal = true;
        out.Error = "GitHub GraphQL search.nodes not an array";
        return out;
    }

    out.Tickets = MapGraphQlNodesToTickets(nodes, owner, repo, includePullRequests);

    const nlohmann::json& pageInfo = search.value("pageInfo", nlohmann::json::object());
    {
        const auto it = pageInfo.find("hasNextPage");
        if (it != pageInfo.end() && it->is_boolean()) {
            out.HasNext = it->get<bool>();
        }
    }
    {
        const auto it = pageInfo.find("endCursor");
        if (it != pageInfo.end() && it->is_string()) {
            out.EndCursor = it->get<std::string>();
        }
    }
    return out;
}

// Surface a fatal page-parse failure on the caller's out-params (split out of RunGraphQlIssueSearch to keep
// that loop under the function-size cap).
void ReportGraphQlParseFailure(const std::string& error, int page, std::string* outFetchError,
                               TrackerError* outFetchErrorStructured, bool* outFatal) {
    if (outFetchError) {
        *outFetchError = error;
    }
    if (outFetchErrorStructured) {
        *outFetchErrorStructured = TrackerErrorParse(error);
    }
    LOG_ERROR("GitHubIssueSearch::RunGraphQlIssueSearch parse failure on page %d: %s", page, error.c_str());
    if (outFatal) {
        *outFatal = true;
    }
}

// github-commit-tracker-rows — run the GraphQL issue/PR search loop. Appends
// mapped tickets to `accum` and emits each page via `emitPage(page, isLast)`.
// `isFinalSource` controls whether this source owns the terminal `isLast`
// emission (false when a commit fetch will run afterwards). Returns
// fullSyncCompleted; sets `*outFatal` true + `*outFetchError` on a fatal error.
bool RunGraphQlIssueSearch(const std::string& endpoint, const cpr::Header& headers, const std::string& graphQlQuery,
                           const std::string& owner, const std::string& repo, bool includePullRequests,
                           bool isFinalSource, std::vector<CachedTicket>& accum,
                           const std::function<void(const std::vector<CachedTicket>&, bool)>& emitPage,
                           std::string* outFetchError, std::string* outWarning, bool* outFatal,
                           TrackerError* outFetchErrorStructured) {
    if (outFatal) {
        *outFatal = false;
    }
    bool reachedShortPage = false;
    std::string cursor;           // empty → page 1; subsequent pages use endCursor.
    size_t totalFetchedBytes = 0; // cumulative response size guard
    const int kGitHubMaxPages = smatchet::search_guards::GitHubMaxPages();
    const size_t kGitHubMaxTotalFetchBytes = smatchet::search_guards::GitHubMaxTotalFetchBytes();
    const size_t kGitHubMaxResultCount = smatchet::search_guards::GitHubMaxResultCount();
    const smatchet::search_guards::Deadline deadline = smatchet::search_guards::StartSearchDeadline();

    for (int page = 1; page <= kGitHubMaxPages; ++page) {
        // Wall-clock guard on the whole walk (the per-request timeout only bounds one page).
        if (deadline.Expired()) {
            AppendOutWarning(outWarning, "GitHub fetch time limit reached; further results not fetched. "
                                         "Narrow your view JQL to fit.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: wall-clock limit reached before page %d", page);
            break;
        }
        const std::string body = BuildGraphQlBody(graphQlQuery, cursor);
        const cpr::Response resp = TrackerPostLogged("GitHubClient", endpoint, headers, body);

        if (resp.status_code != 200) {
            const std::string msg = ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
            if (outFetchError) {
                *outFetchError =
                    std::string("GitHub fetch error (HTTP ") + std::to_string(resp.status_code) + "): " + msg;
            }
            if (outFetchErrorStructured) {
                // 2xx-other would map to Ok() in FromHttpStatus (FIX-1 precedent) — wrap Unknown.
                const std::string detail =
                    std::string("GitHub fetch error (HTTP ") + std::to_string(resp.status_code) + "): " + msg;
                *outFetchErrorStructured = (resp.status_code >= 200 && resp.status_code < 300)
                                               ? TrackerErrorUnknown(detail, static_cast<int>(resp.status_code))
                                               : TrackerErrorFromHttpStatus(static_cast<int>(resp.status_code), detail);
            }
            LOG_ERROR("GitHubIssueSearch::RunGraphQlIssueSearch GraphQL HTTP %ld on page %d: %s", resp.status_code,
                      page, msg.c_str());
            if (outFatal) {
                *outFatal = true;
            }
            return false;
        }

        // Track cumulative response size for total-fetch guard.
        totalFetchedBytes += resp.text.size();
        if (totalFetchedBytes > kGitHubMaxTotalFetchBytes) {
            AppendOutWarning(outWarning, std::string("GitHub total result size exceeds ") +
                                             std::to_string(kGitHubMaxTotalFetchBytes / 1024 / 1024) + "MB; stopped.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: total fetch size (%zu bytes) exceeds limit (%zu bytes)",
                     totalFetchedBytes, kGitHubMaxTotalFetchBytes);
            return false;
        }

        GraphQlPageParse parse = ParseGraphQlSearchPage(resp.text, owner, repo, includePullRequests);
        if (parse.Fatal) {
            ReportGraphQlParseFailure(parse.Error, page, outFetchError, outFetchErrorStructured, outFatal);
            return false;
        }

        std::vector<CachedTicket> pageTickets = std::move(parse.Tickets);
        const bool hasNext = parse.HasNext;
        const std::string endCursor = parse.EndCursor;

        bool isLastPage = false;
        bool stopLoop = false;

        // Guard result count to prevent memory exhaustion from massive result sets. Only a
        // truncation when more pages remain; the final page is never reported as cut short.
        if (hasNext && accum.size() + pageTickets.size() >= kGitHubMaxResultCount) {
            AppendOutWarning(outWarning, std::string("GitHub result count reached ") +
                                             std::to_string(kGitHubMaxResultCount) + " items; stopped.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: result count (%zu total) reached limit (%zu)",
                     accum.size() + pageTickets.size(), kGitHubMaxResultCount);
            isLastPage = true;
            stopLoop = true;
        }
        if (!hasNext) {
            reachedShortPage = true;
            isLastPage = true;
            stopLoop = true;
        } else if (page == kGitHubMaxPages) {
            AppendOutWarning(outWarning, std::string("GitHub fetch page cap (") + std::to_string(kGitHubMaxPages) +
                                             ") reached; further results not fetched. Narrow your view JQL to fit.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: page cap %d reached", kGitHubMaxPages);
            isLastPage = true;
            stopLoop = true;
        } else if (endCursor.empty()) {
            AppendOutWarning(outWarning,
                             "GitHub GraphQL pageInfo.endCursor missing while hasNextPage=true; stopped early.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: empty endCursor with hasNextPage=true; "
                     "stopping page %d without claiming full sync",
                     page);
            isLastPage = true;
            stopLoop = true;
        }

        LOG_INFO("GitHubIssueSearch::RunGraphQlIssueSearch: page %d mapped=%zu isLast=%d", page, pageTickets.size(),
                 isLastPage ? 1 : 0);

        emitPage(pageTickets, isLastPage && isFinalSource);

        accum.insert(accum.end(), std::make_move_iterator(pageTickets.begin()),
                     std::make_move_iterator(pageTickets.end()));

        if (stopLoop) {
            break;
        }
        cursor = endCursor;
    }
    return reachedShortPage;
}

// github-commit-tracker-rows — fetch the most-recent page (≤100) of commits for
// the configured repo via REST `/repos/{o}/{r}/commits`. Appends mapped commit
// rows to `accum` + emits a single page via `emitPage`. Commit-fetch failure is
// non-fatal: it appends a warning and returns false (fullSync not completed) so
// the caller propagates FullSyncCompleted=false and cached rows aren't pruned.
bool RunCommitFetch(const std::string& baseUrl, const cpr::Header& headers, const std::string& owner,
                    const std::string& repo, bool isFinalSource, std::vector<CachedTicket>& accum,
                    const std::function<void(const std::vector<CachedTicket>&, bool)>& emitPage,
                    std::string* outWarning) {
    const std::string url = baseUrl + BuildCommitListUrlSuffix(owner, repo, kGitHubPerPage);
    const limits::LimitsConfig lim = limits::Get();
    const cpr::Response resp =
        TrackerGetLogged("GitHubClient", url, headers, static_cast<long>(lim.TrackerConnectTimeoutMs),
                         static_cast<long>(lim.TrackerOverallTimeoutMs));

    if (resp.status_code != 200) {
        const std::string msg = ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
        AppendOutWarning(outWarning, std::string("GitHub commit fetch failed (HTTP ") +
                                         std::to_string(resp.status_code) + "): " + msg +
                                         " — cached commit rows preserved.");
        LOG_ERROR("GitHubIssueSearch::RunCommitFetch HTTP %ld: %s", resp.status_code, msg.c_str());
        const std::vector<CachedTicket> empty;
        emitPage(empty, isFinalSource);
        return false;
    }

    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    if (parsed.is_discarded() || !parsed.is_array()) {
        AppendOutWarning(outWarning, "GitHub commit fetch returned invalid JSON — cached commit rows preserved.");
        LOG_ERROR("GitHubIssueSearch::RunCommitFetch invalid JSON / not an array");
        const std::vector<CachedTicket> empty;
        emitPage(empty, isFinalSource);
        return false;
    }

    std::vector<CachedTicket> pageTickets;
    pageTickets.reserve(parsed.size());
    for (const auto& c : parsed) {
        if (!c.is_object()) {
            continue;
        }
        try {
            pageTickets.push_back(MapCommitJsonToCachedTicket(c, owner, repo));
        } catch (const std::exception&) {
            // Malformed commit — skip silently (Pillar 3). Aggregate count
            // below is enough for diagnostics.
        }
    }
    LOG_INFO("GitHubIssueSearch::RunCommitFetch: fetched %zu commit rows", pageTickets.size());

    emitPage(pageTickets, isFinalSource);
    accum.insert(accum.end(), std::make_move_iterator(pageTickets.begin()), std::make_move_iterator(pageTickets.end()));
    return true;
}

} // namespace

std::vector<CachedTicket> FetchIssuesViaRestApi(const std::string& baseUrl, const std::string& pat,
                                                const std::string& owner, const std::string& repo,
                                                const std::string& jqlQueryOrEmpty, bool* outFullSyncCompleted,
                                                std::string* outFetchError, std::string* outWarning) {
    return FetchIssuesViaRestApi(baseUrl, pat, owner, repo, jqlQueryOrEmpty, outFullSyncCompleted, outFetchError,
                                 outWarning, nullptr, nullptr);
}

namespace {

// Result of translating JQL into the GraphQL fetch shape: the resolved query
// string, the source-run flags from the fetch plan, and whether translation
// failed. On failure the error is already written to the fetch-error out param.
struct GitHubFetchSetup {
    bool fatal = false;
    std::string graphQlQuery;
    bool includePullRequests = false;
    bool includeCommits = false;
    bool includeIssuesOrPullRequests = false;
    // Item 18c (user-info-window) — canonical `owner/repo#N` key from a JQL
    // `key = ...` clause; the fetch post-filters rows to this single issue.
    std::string keyFilter;
};

// Translate JQL once and build the GraphQL query + run flags. Warnings are
// non-fatal and appended to `outWarning`; a translation failure sets
// `outFetchError` and returns `fatal = true`.
GitHubFetchSetup BuildGitHubFetchSetup(const std::string& owner, const std::string& repo,
                                       const std::string& jqlQueryOrEmpty, std::string* outFetchError,
                                       std::string* outWarning, const std::string& extraSearchQualifier = {}) {
    GitHubFetchSetup setup;

    const JqlToGitHubResult translated = TranslateJqlToGitHubSearch(jqlQueryOrEmpty, owner, repo);
    if (!translated.Ok) {
        if (outFetchError) {
            *outFetchError = std::string("JQL translation failed: ") + translated.Error;
        }
        setup.fatal = true;
        return setup;
    }
    if (!translated.Warning.empty()) {
        AppendOutWarning(outWarning, translated.Warning);
    }

    const GitHubFetchPlan plan =
        ComputeGitHubFetchPlan(owner, repo, translated.Query, translated.IncludePullRequests, translated.IncludeCommits,
                               translated.IncludeIssuesOrPullRequests);
    if (!plan.warning.empty()) {
        AppendOutWarning(outWarning, plan.warning);
    }

    // GraphQL path always uses `search()` with the same qualifier syntax as
    // REST /search/issues. The fetch plan was built for the REST split (its
    // `effectiveQuery` is empty on the repo-scoped path because REST
    // /repos/{o}/{r}/issues doesn't accept `q=`); GraphQL accepts the same
    // qualifier syntax universally, so we prefer `translated.Query` (which
    // already carries the `repo:owner/repo` prefix when configured) and only
    // fall back to `plan.effectiveQuery` for the cross-repo no-JQL case where
    // it carries the "is:issue is:open" fallback.
    // Repo-scoped JQL is honoured here (GraphQL search accepts the qualifiers
    // REST /repos/{o}/{r}/issues couldn't). Strategy C deviation from the
    // original plan, documented in the plan-doc § Deviations.
    std::string graphQlQuery = translated.Query.empty() ? plan.effectiveQuery : translated.Query;
    if (graphQlQuery.empty()) {
        graphQlQuery = "is:issue is:open";
    }
    // Append the change-monitor's native `updated:>=<ISO>` window (or any caller qualifier) to the
    // already-translated query so GitHub applies it server-side — idle change probes come back
    // near-empty instead of downloading the whole view.
    if (!extraSearchQualifier.empty()) {
        graphQlQuery += " ";
        graphQlQuery += extraSearchQualifier;
    }
    setup.graphQlQuery = std::move(graphQlQuery);
    setup.includePullRequests = plan.includePullRequests;
    setup.includeCommits = plan.includeCommits;
    setup.includeIssuesOrPullRequests = plan.includeIssuesOrPullRequests;
    setup.keyFilter = translated.KeyFilter;
    return setup;
}

// #984 diagnosability — a user query carrying an `is:` qualifier that maps zero
// rows is the silent-drop signature (e.g. `is:pr` returning PRs the mapper
// discards). With the translator fix this should no longer fire for `is:pr`, but
// the breadcrumb stays for any future passthrough/flag mismatch.
void WarnIfIsQualifierMappedZeroRows(const std::string& jqlQueryOrEmpty, const std::string& graphQlQuery,
                                     bool includePullRequests, bool zeroRows) {
    if (zeroRows && jqlQueryOrEmpty.find("is:") != std::string::npos) {
        LOG_WARN("GitHubIssueSearch::FetchIssuesViaRestApi: 0 rows for an is:-qualified query '%s' (includePRs=%d) — "
                 "check that native is: qualifiers set the matching include-flags",
                 graphQlQuery.c_str(), includePullRequests ? 1 : 0);
    }
}

} // namespace

// SMATCHET_DEVIATION(rule=function-too-long,duplication; reason=REST fetch out-param reset prologue shared with LinearIssueSearch; the function is also over the size cap; owner=tracker; revisit=2027-10-31)
std::vector<CachedTicket>
FetchIssuesViaRestApi(const std::string& baseUrl, const std::string& pat, const std::string& owner,
                      const std::string& repo, const std::string& jqlQueryOrEmpty, bool* outFullSyncCompleted,
                      std::string* outFetchError, std::string* outWarning,
                      const std::function<void(const std::vector<CachedTicket>& page, bool isLast)>& onPage,
                      TrackerError* outFetchErrorStructured, const std::string& extraSearchQualifier) {
    if (outFullSyncCompleted) {
        *outFullSyncCompleted = false;
    }

    if (pat.empty()) {
        if (outFetchError) {
            *outFetchError = kPatMissingError;
        }
        if (outFetchErrorStructured) {
            *outFetchErrorStructured = TrackerErrorInvalidRequest(kPatMissingError);
        }
        return {};
    }

    const GitHubFetchSetup setup =
        BuildGitHubFetchSetup(owner, repo, jqlQueryOrEmpty, outFetchError, outWarning, extraSearchQualifier);
    if (setup.fatal) {
        // Setup failures are config/JQL-translation class; classify from the composed text.
        if (outFetchErrorStructured && outFetchError) {
            *outFetchErrorStructured = TrackerErrorInvalidRequest(*outFetchError);
        }
        return {};
    }
    const std::string& graphQlQuery = setup.graphQlQuery;
    const std::string endpoint = ResolveGraphQlEndpoint(baseUrl);
    const cpr::Header headers = BuildGitHubHeaders(pat);

    // github-commit-tracker-rows — orchestrate up to two row sources: the
    // GraphQL issue/PR search and the REST commit fetch. The terminal `isLast`
    // emission must fire exactly once total; the final source that runs owns it.
    const bool willRunCommits = setup.includeCommits; // already downgraded if owner/repo missing
    const bool willRunIssues = setup.includeIssuesOrPullRequests;

    std::vector<CachedTicket> results;
    bool emittedTerminal = false;
    const std::string& keyFilter = setup.keyFilter;
    auto emit = [&](const std::vector<CachedTicket>& page, bool isLast) {
        if (!onPage) {
            return;
        }
        // Item 18c — a `key = owner/repo#N` clause narrows each streamed page to
        // that single issue (the mapper writes the canonical key to ticket.id).
        if (!keyFilter.empty()) {
            std::vector<CachedTicket> kept;
            for (const auto& t : page) {
                if (t.id == keyFilter) {
                    kept.push_back(t);
                }
            }
            onPage(kept, isLast);
        } else {
            onPage(page, isLast);
        }
        if (isLast) {
            emittedTerminal = true;
        }
    };
    // Fire a terminal empty page when no source claimed `isLast` (e.g. a fatal
    // issue error, or nothing ran at all). Idempotent.
    auto emitTerminalIfNeeded = [&]() {
        if (onPage && !emittedTerminal) {
            const std::vector<CachedTicket> empty;
            onPage(empty, /*isLast*/ true);
            emittedTerminal = true;
        }
    };

    bool issuesFullSync = true; // vacuously complete when the source isn't run
    bool commitsFullSync = true;

    // Item 18c — the run functions accumulate unfiltered pages into the results
    // vector, so the aggregate return value needs the same single-issue narrowing.
    auto applyKeyFilter = [&]() {
        if (!keyFilter.empty()) {
            results.erase(std::remove_if(results.begin(), results.end(),
                                         [&keyFilter](const CachedTicket& t) { return t.id != keyFilter; }),
                          results.end());
        }
    };

    if (willRunIssues) {
        bool fatal = false;
        issuesFullSync = RunGraphQlIssueSearch(endpoint, headers, graphQlQuery, owner, repo, setup.includePullRequests,
                                               /*isFinalSource=*/!willRunCommits, results, emit, outFetchError,
                                               outWarning, &fatal, outFetchErrorStructured);
        if (fatal) {
            emitTerminalIfNeeded();
            if (outFullSyncCompleted) {
                *outFullSyncCompleted = false;
            }
            applyKeyFilter();
            return results;
        }
    }

    if (willRunCommits) {
        commitsFullSync =
            RunCommitFetch(baseUrl, headers, owner, repo, /*isFinalSource=*/true, results, emit, outWarning);
    }

    // Safety net — if neither source emitted a terminal page (e.g. a
    // commits-only view downgraded to no sources), still close the stream.
    emitTerminalIfNeeded();
    applyKeyFilter();

    if (outFullSyncCompleted) {
        // Never claim full sync when nothing ran (e.g. commits-only view with no
        // owner/repo, downgraded to zero sources) — a spurious true would prune
        // every cached row against an empty result.
        const bool anySourceRan = willRunIssues || willRunCommits;
        *outFullSyncCompleted = anySourceRan && issuesFullSync && commitsFullSync;
    }
    LOG_INFO("GitHubIssueSearch::FetchIssuesViaRestApi: fetched %zu rows (issues=%d commits=%d includePRs=%d)",
             results.size(), willRunIssues ? 1 : 0, willRunCommits ? 1 : 0, setup.includePullRequests ? 1 : 0);
    WarnIfIsQualifierMappedZeroRows(jqlQueryOrEmpty, setup.graphQlQuery, setup.includePullRequests, results.empty());
    return results;
}

Result<std::vector<CachedTicket>, TrackerError>
FetchIssuesForKeysViaRestApi(const std::string& baseUrl, const std::string& pat,
                             const std::vector<std::string>& issueKeys) {
    using FetchResult = Result<std::vector<CachedTicket>, TrackerError>;
    std::vector<CachedTicket> outTickets;
    if (issueKeys.empty()) {
        return FetchResult::Ok(std::move(outTickets));
    }
    if (pat.empty()) {
        return FetchResult::Err(TrackerErrorAuth(kPatMissingError));
    }

    const cpr::Header headers = BuildGitHubHeaders(pat);
    const limits::LimitsConfig lim = limits::Get();
    for (const std::string& key : issueKeys) {
        ParsedIssueKey parsed;
        if (!ParseGitHubIssueKey(key, parsed)) {
            return FetchResult::Err(
                TrackerErrorInvalidRequest(std::string("Invalid GitHub issue key (expected owner/repo#N): ") + key));
        }
        const std::string url =
            baseUrl + "/repos/" + parsed.Owner + "/" + parsed.Repo + "/issues/" + std::to_string(parsed.Number);
        const cpr::Response resp =
            TrackerGetLogged("GitHubClient", url, headers, static_cast<long>(lim.TrackerConnectTimeoutMs),
                             static_cast<long>(lim.TrackerOverallTimeoutMs));
        if (resp.status_code != 200) {
            const std::string msg = ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
            const std::string outError = std::string("GitHub fetch error for ") + key + " (HTTP " +
                                         std::to_string(resp.status_code) + "): " + msg;
            LOG_ERROR("GitHubIssueSearch::FetchIssuesForKeysViaRestApi HTTP %ld on %s: %s", resp.status_code,
                      key.c_str(), msg.c_str());
            return FetchResult::Err(ClassifyRejectedHttpStatus(resp.status_code, outError));
        }
        // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
        nlohmann::json parsed_json = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
        if (parsed_json.is_discarded() || !parsed_json.is_object()) {
            return FetchResult::Err(TrackerErrorParse(std::string("Invalid JSON in single-issue response for ") + key));
        }
        try {
            CachedTicket t = MapIssueOrPullRequestJsonToCachedTicket(parsed_json, parsed.Owner, parsed.Repo);
            // Single-issue path doesn't currently enrich PR rows (callers are
            // FetchIssuesForKeys which works on issue keys); strip the
            // sentinel so it doesn't leak into the cache.
            t.fieldValues.erase(kIsPullRequestSentinel);
            outTickets.push_back(std::move(t));
        } catch (const std::exception& ex) {
            return FetchResult::Err(TrackerErrorParse(std::string("Failed to parse issue ") + key + ": " + ex.what()));
        }
    }
    return FetchResult::Ok(std::move(outTickets));
}

namespace {

// One list of choices a repository offers for a field.
struct RepositoryOptionList {
    const char* Route;
    const char* NameKey;
    const char* FieldId;
    const char* What;          // in messages
    TrackerFieldFamily Family; // of the field once it has choices
    int MaxPages;
    bool KeepWhenCut; // the editor also takes a value that is not listed
    bool AllStates;
};

// The grid copies a multi-select's list for every visible cell on every frame, so the caps keep that well inside a
// frame.
const RepositoryOptionList kRepositoryOptionLists[] = {
    {"/assignees", "login", "assignee", "assignees", TrackerFieldFamily::UserMulti, 2, false, false},
    {"/labels", "name", "labels", "labels", TrackerFieldFamily::Labels, 2, true, false},
    {"/milestones", "title", "milestone", "milestones", TrackerFieldFamily::SelectSingle, 4, false, true},
};

// Appends the names of one page. Closed milestones go to `closed`, to be listed last.
void AppendOptionNames(const nlohmann::json& page, const RepositoryOptionList& list,
                       std::vector<TrackerFieldOption>& options, std::vector<TrackerFieldOption>& closed) {
    for (const nlohmann::json& entry : page) {
        TrackerFieldOption option;
        option.Value = JsonStringFieldOr(entry, list.NameKey);
        // Labels are edited as one comma-joined text, so a name with a comma would be written as two labels.
        const bool splits = list.Family == TrackerFieldFamily::Labels && option.Value.find(',') != std::string::npos;
        if (option.Value.empty() || splits) {
            continue;
        }
        option.Id = option.Value;
        (JsonStringFieldOr(entry, "state") == "closed" ? closed : options).push_back(std::move(option));
    }
}

// The choices of `list` in `repository`. A list that is too long for a picker comes back empty, which leaves a text
// box, unless the editor also takes unlisted values.
Result<std::vector<TrackerFieldOption>, TrackerError>
FetchRepositoryOptions(const GitHubRequestAuth& auth, const std::string& repository, const RepositoryOptionList& list) {
    using OptionsResult = Result<std::vector<TrackerFieldOption>, TrackerError>;
    constexpr std::size_t kPerPage = 100;
    const std::string url = auth.BaseUrl + "/repos/" + repository + list.Route;
    const std::string what = std::string("Listing the ") + list.What + " of " + repository;
    const cpr::Header headers = BuildGitHubHeaders(auth.Pat);
    std::vector<TrackerFieldOption> options;
    std::vector<TrackerFieldOption> closed;
    bool complete = false;
    for (int page = 1; page <= list.MaxPages && !complete; ++page) {
        cpr::Parameters params;
        params.Add({"per_page", std::to_string(kPerPage)});
        params.Add({"page", std::to_string(page)});
        if (list.AllStates) {
            params.Add({"state", "all"}); // an issue can be in a closed milestone
        }
        const Result<nlohmann::json, TrackerError> answer = TrackerGetJson("GitHubClient", url, headers, what, params);
        if (!answer) {
            return OptionsResult::Err(answer.error());
        }
        if (!answer.value().is_array()) {
            return OptionsResult::Err(TrackerErrorParse(what + ": the answer is not a list."));
        }
        if (answer.value().size() > kPerPage) {
            break; // the server ignores the page size
        }
        AppendOptionNames(answer.value(), list, options, closed);
        complete = answer.value().size() < kPerPage;
    }
    options.insert(options.end(), std::make_move_iterator(closed.begin()), std::make_move_iterator(closed.end()));
    if (!complete) {
        LOG_INFO("GitHubClient: %s has more %s than a picker is given", repository.c_str(), list.What);
        if (!list.KeepWhenCut) {
            options.clear();
        }
    }
    return OptionsResult::Ok(std::move(options));
}

// The fields of the catalog last saved for this configuration, read when first asked for.
class SavedCatalogFields {
  public:
    SavedCatalogFields(const TrackerConfig& cfg, const std::string& projectKey) : cfg_(cfg), projectKey_(projectKey) {}

    bool Exists() {
        if (!read_) {
            read_ = true;
            std::vector<TrackerComponent> components;
            std::vector<TrackerIssueTypeCreateMeta> issueTypes;
            std::string error;
            std::size_t loadedIndex = 0;
            const std::vector<std::string> keys = {FieldCatalogCache::BuildFieldCatalogCacheKey(cfg_, projectKey_),
                                                   FieldCatalogCache::BuildFieldCatalogCacheKey(cfg_, std::string())};
            exists_ = FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot(keys, fields_, components, issueTypes, error,
                                                                          loadedIndex);
        }
        return exists_;
    }

    std::vector<TrackerFieldOption> OptionsOf(const std::string& fieldId) {
        if (!Exists()) {
            return {};
        }
        const auto field =
            std::find_if(fields_.begin(), fields_.end(), [&fieldId](const TrackerField& f) { return f.Id == fieldId; });
        return field != fields_.end() ? field->AllowedValueOptions : std::vector<TrackerFieldOption>();
    }

  private:
    const TrackerConfig& cfg_;
    const std::string& projectKey_;
    std::vector<TrackerField> fields_;
    bool read_ = false;
    bool exists_ = false;
};

} // namespace

} // namespace github
} // namespace smatchet

Result<std::string, TrackerError> GitHubClient::AddRepositoryOptions(const TrackerConfig& cfg,
                                                                     const smatchet::github::GitHubRequestAuth& auth,
                                                                     const std::string& projectKey,
                                                                     std::vector<TrackerField>& fields) {
    using WarningResult = Result<std::string, TrackerError>;
    const std::string repository = cfg.GitHubOwner.empty() || cfg.GitHubRepo.empty()
                                       ? smatchet::github::ExtractGitHubProjectAnchor(projectKey)
                                       : cfg.GitHubOwner + "/" + cfg.GitHubRepo;
    if (auth.Pat.empty() || repository.empty()) {
        return WarningResult::Ok(std::string());
    }
    smatchet::github::SavedCatalogFields saved(cfg, projectKey);
    std::string unreadable;
    TrackerError lastError;
    for (const auto& list : smatchet::github::kRepositoryOptionLists) {
        const auto field =
            std::find_if(fields.begin(), fields.end(), [&list](const TrackerField& f) { return f.Id == list.FieldId; });
        if (field == fields.end()) {
            continue;
        }
        // Once GitHub cannot be reached, the other lists are not asked for: each would wait for its own timeout.
        if (!lastError.IsTransport()) {
            auto options = smatchet::github::FetchRepositoryOptions(auth, repository, list);
            lastError = options ? TrackerError::Ok() : options.error();
            if (options) {
                field->AllowedValueOptions = std::move(options.value());
            }
        }
        if (!lastError.IsOk()) {
            // The refreshed catalog replaces the saved one, so a failed read must not empty the list in it (Pillar 6).
            if (lastError.IsTransport() && saved.Exists()) {
                return WarningResult::Err(lastError);
            }
            field->AllowedValueOptions = saved.OptionsOf(list.FieldId);
            LOG_WARN("GitHubClient: the %s of %s cannot be read, using %zu saved: %s", list.What, repository.c_str(),
                     field->AllowedValueOptions.size(), lastError.Detail.c_str());
            if (lastError.IsRetryable()) {
                unreadable += (unreadable.empty() ? "" : ", ") + std::string(list.What);
            }
        }
        if (!field->AllowedValueOptions.empty()) {
            field->Family = list.Family;
        }
    }
    return WarningResult::Ok(unreadable.empty() ? std::string()
                                                : "GitHub could not list the " + unreadable + " of " + repository +
                                                      "; saved choices are used where there are any.");
}
