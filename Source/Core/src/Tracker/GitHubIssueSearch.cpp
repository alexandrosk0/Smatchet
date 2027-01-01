#include "GitHubIssueSearch.h"

#include "ConfigManager.h"
#include "FieldCatalogCache.h"
#include "GitHubClient.h"
#include "GitHubClientHelpers.h"
#include "GitHubFetchPlan.h"
#include "GitHubIssueHierarchy.h" // IsUnknownFieldAnswer, OnlyParentsHidden
#include "GitHubIssueSearchMapping.h"
#include "GitHubQueryFromJql.h"
#include "Json/BoundedJsonParse.h"
#include "TunableLimits.h"
#include "JsonParseUtil.h"
#include "Logger.h"
#include "Tracker/SearchFetchGuards.h"
#include "Tracker/TrackerHttpPure.h" // RedactHttpBodyForLog
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <unordered_set>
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

// Most results GitHub serves for one search, whatever the number of matches.
constexpr std::size_t kGitHubSearchWindow = 1000;

constexpr long kHttpConflict = 409;
constexpr long kHttpNotFound = 404;
constexpr long kHttpGone = 410; // a deleted issue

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

std::string GitHubIssueSelection(bool withParent) {
    const std::string fields =
        "number title state body createdAt updatedAt author { login } assignees(first: 10) { nodes { login } } "
        "labels(first: 50) { nodes { name } } milestone { title } comments { totalCount } "
        "repository { name owner { login } }";
    return withParent ? fields + " parent { number title repository { name owner { login } } }" : fields;
}

namespace {

// What the search asks of each result. A server without sub-issues does not know the parent.
enum class SearchFields { WithParent, WithoutParent, KeysOnly };

const char* const kKeySelection = "number repository { name owner { login } }";

// The GraphQL document. Inline `search()` so we get both Issues and PRs in
// one round-trip. PullRequest fragment carries the 4 PR-only fields
// surfaced in the grid (headRefName, baseRefName, mergeable, isDraft) plus
// mergedAt for the merged-PR status discriminator.
std::string SearchDocument(SearchFields fields) {
    const bool keysOnly = fields == SearchFields::KeysOnly;
    const std::string ofIssue = keysOnly ? kKeySelection : GitHubIssueSelection(fields == SearchFields::WithParent);
    const std::string ofPullRequest =
        keysOnly ? kKeySelection
                 : "mergedAt headRefName baseRefName mergeable isDraft " + GitHubIssueSelection(/*withParent=*/false);
    return "query($q: String!, $first: Int!, $after: String) {\n"
           "  search(query: $q, type: ISSUE, first: $first, after: $after) {\n"
           "    issueCount\n"
           "    pageInfo { hasNextPage endCursor }\n"
           "    nodes {\n"
           "      __typename\n"
           "      ... on Issue { " +
           ofIssue +
           " }\n"
           "      ... on PullRequest { " +
           ofPullRequest +
           " }\n"
           "    }\n"
           "  }\n"
           "}\n";
}

// Build the JSON body for one GraphQL search page.
//   - effectiveQuery is the translated JQL search string (same syntax as REST
//     /search/issues — GraphQL `search()` accepts the same qualifiers).
//   - afterCursor is empty on page 1; subsequent pages use the previous
//     pageInfo.endCursor.
std::string BuildGraphQlBody(const std::string& effectiveQuery, const std::string& afterCursor, SearchFields fields) {
    nlohmann::json variables = nlohmann::json::object();
    variables["q"] = effectiveQuery;
    variables["first"] = kGitHubPerPage;
    if (afterCursor.empty()) {
        variables["after"] = nullptr;
    } else {
        variables["after"] = afterCursor;
    }
    nlohmann::json body = nlohmann::json::object();
    body["query"] = SearchDocument(fields);
    body["variables"] = variables;
    return body.dump();
}

// One page of the search. A server without sub-issues refuses a query that names the parent; `fields` then changes and
// the page is asked for without it.
cpr::Response RequestSearchPage(const std::string& endpoint, const cpr::Header& headers, const std::string& query,
                                const std::string& cursor, SearchFields& fields,
                                const std::function<bool()>& shouldCancel) {
    cpr::Response resp = TrackerPostQueryLogged("GitHubClient", endpoint, headers,
                                                BuildGraphQlBody(query, cursor, fields), shouldCancel);
    if (fields == SearchFields::WithParent && resp.status_code == 200 &&
        resp.text.find("undefinedField") != std::string::npos &&
        IsUnknownFieldAnswer(smatchet::json_safe::ParseBoundedOrDiscarded(resp.text))) {
        LOG_INFO("GitHubIssueSearch: this GitHub server has no sub-issues");
        fields = SearchFields::WithoutParent;
        resp = TrackerPostQueryLogged("GitHubClient", endpoint, headers, BuildGraphQlBody(query, cursor, fields),
                                      shouldCancel);
    }
    return resp;
}

} // namespace

// Flatten `parsed.errors[]` (when present) into a single human-readable string.
// Returns empty when no errors. GraphQL HTTP responses can be 200 OK with a
// non-empty `errors` array — we must surface that as a fatal fetch error.
// Exported (GitHubIssueSearch.h) — GitHubProjectsV2.cpp shares it.
// SMATCHET_DEVIATION(rule=duplication; reason=same small helper as in LinearIssueSearch.cpp, an independent client; owner=tracker; revisit=never)
void AppendOutWarning(std::string* out, const std::string& msg) {
    if (out == nullptr || msg.empty()) {
        return;
    }
    if (!out->empty()) {
        out->append("; ");
    }
    out->append(msg);
}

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
    TrackerErrorKind Kind = TrackerErrorKind::Parse; ///< of `Error`
    std::vector<CachedTicket> Tickets;
    std::size_t NodeCount = 0;    // nodes served, before the mapper drops any
    std::size_t Unreadable = 0;   // nodes of a kind the view shows that could not be mapped to a row
    std::int64_t MatchCount = -1; // issueCount: every match, served or not; -1 when absent
    bool Unclear = false;         // more than was asked for, or errors or results of a kind this search does not know
    bool HasNext = false;
    std::string EndCursor;
};

// GitHub answers a throttled or refused query with HTTP 200 and an `errors[]` entry whose `type` says why. Parse for
// any other type. A throttle wins over the rest: it passes by itself, so the query must be sent again.
TrackerErrorKind KindOfGraphQlErrors(const nlohmann::json& errors) {
    TrackerErrorKind kind = TrackerErrorKind::Parse;
    for (const nlohmann::json& error : errors) {
        const nlohmann::json::const_iterator type = error.is_object() ? error.find("type") : error.end();
        if (!error.is_object() || type == error.end() || !type->is_string()) {
            continue;
        }
        const std::string& name = type->get_ref<const std::string&>();
        if (name == "RATE_LIMITED" || name == "RATE_LIMIT") {
            return TrackerErrorKind::RateLimited;
        }
        if (name == "FORBIDDEN" || name == "INSUFFICIENT_SCOPES") {
            kind = TrackerErrorKind::Auth;
        } else if (name == "NOT_FOUND") {
            kind = TrackerErrorKind::NotFound;
        }
    }
    return kind;
}

// How many of `nodes` should become a row: all but another kind of result, and pull requests in a view without them.
std::size_t CountWantedNodes(const nlohmann::json& nodes, bool includePullRequests) {
    return static_cast<std::size_t>(
        std::count_if(nodes.begin(), nodes.end(), [includePullRequests](const nlohmann::json& node) {
            const std::string type = node.is_object() ? JsonStringFieldOr(node, "__typename") : std::string();
            return type.empty() || type == "Issue" || (type == "PullRequest" && includePullRequests);
        }));
}

// True for a page that has rows to show but is no proof that others are missing.
bool IsUnclearPage(const nlohmann::json& answer, const nlohmann::json& nodes) {
    const auto errors = answer.find("errors");
    if (errors != answer.end() && !errors->is_null() && !(errors->is_array() && errors->empty()) &&
        !OnlyParentsHidden(answer)) {
        return true;
    }
    return nodes.size() > static_cast<std::size_t>(kGitHubPerPage) ||
           std::any_of(nodes.begin(), nodes.end(), [](const nlohmann::json& node) {
               const std::string type = JsonStringFieldOr(node, "__typename");
               return type != "Issue" && type != "PullRequest";
           });
}

// Parse one GraphQL search-page HTTP response body into a GraphQlPageParse.
// Covers: invalid JSON, GraphQL `errors[]`, missing `data.search`, missing or
// non-array `nodes`, and nodes of which none can be read. On any of those sets `Fatal` + `Error`. Pure — unit-testable
// without a live backend.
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
    if (!gqlErrors.empty() && !OnlyParentsHidden(parsed)) {
        out.Fatal = true;
        out.Error = std::string("GitHub GraphQL error: ") + gqlErrors;
        out.Kind = KindOfGraphQlErrors(parsed["errors"]);
        return out;
    }

    // SMATCHET_DEVIATION(rule=duplication; reason=same page checks as in LinearIssueSearch.cpp, an independent client; owner=tracker; revisit=never)
    if (!parsed.is_object() || !parsed.contains("data") || !parsed["data"].is_object() ||
        !parsed["data"].contains("search") || !parsed["data"]["search"].is_object()) {
        out.Fatal = true;
        out.Error = "GitHub GraphQL response missing data.search";
        return out;
    }

    const nlohmann::json& search = parsed["data"]["search"];
    const auto nodes = search.find("nodes");
    if (nodes == search.end() || !nodes->is_array()) {
        out.Fatal = true;
        out.Error = "GitHub GraphQL search.nodes not an array";
        return out;
    }

    out.Tickets = MapGraphQlNodesToTickets(*nodes, owner, repo, includePullRequests);
    out.NodeCount = nodes->size();
    out.Unclear = IsUnclearPage(parsed, *nodes);
    const std::size_t wanted = CountWantedNodes(*nodes, includePullRequests);
    out.Unreadable = wanted - (std::min)(wanted, out.Tickets.size());
    if (out.Tickets.empty() && out.Unreadable != 0) {
        out.Fatal = true;
        out.Error = "GitHub returned search results that cannot be read";
        return out;
    }
    const auto matchIt = search.find("issueCount");
    if (matchIt != search.end() && matchIt->is_number_integer()) {
        out.MatchCount = matchIt->get<std::int64_t>();
    }

    // Without a readable hasNextPage this is not known to be the last page. More pages and no cursor stops the walk
    // without a claim that every row was seen.
    out.HasNext = true;
    const auto pageInfo = search.find("pageInfo");
    if (pageInfo != search.end() && pageInfo->is_object()) {
        const auto hasNext = pageInfo->find("hasNextPage");
        if (hasNext != pageInfo->end() && hasNext->is_boolean()) {
            out.HasNext = hasNext->get<bool>();
            out.EndCursor = JsonStringFieldOr(*pageInfo, "endCursor");
        }
    }
    return out;
}

// Put a rejected response on the caller's fetch-error out-params, the message and its classified twin alike.
void ReportFetchHttpFailure(const cpr::Response& response, const std::string& detail, std::string* outFetchError,
                            TrackerError* outFetchErrorStructured) {
    if (outFetchError) {
        *outFetchError = detail;
    }
    if (outFetchErrorStructured) {
        *outFetchErrorStructured = ClassifyRejectedTrackerResponse(response, detail);
    }
}

void ReportSearchHttpFailure(const cpr::Response& response, int page, std::string* outFetchError,
                             TrackerError* outFetchErrorStructured, bool* outFatal) {
    const std::string msg = ExtractGitHubErrorMessage(static_cast<int>(response.status_code), response.text);
    ReportFetchHttpFailure(
        response, std::string("GitHub fetch error (HTTP ") + std::to_string(response.status_code) + "): " + msg,
        outFetchError, outFetchErrorStructured);
    LOG_ERROR("GitHubIssueSearch::RunGraphQlIssueSearch GraphQL HTTP %ld on page %d: %s", response.status_code, page,
              msg.c_str());
    if (outFatal) {
        *outFatal = true;
    }
}

// Surface a fatal page-parse failure on the caller's out-params (split out of RunGraphQlIssueSearch to keep
// that loop under the function-size cap).
void ReportGraphQlParseFailure(const std::string& error, TrackerErrorKind kind, int page, std::string* outFetchError,
                               TrackerError* outFetchErrorStructured, bool* outFatal) {
    if (outFetchError) {
        *outFetchError = error;
    }
    if (outFetchErrorStructured) {
        *outFetchErrorStructured = TrackerErrorParse(error);
        outFetchErrorStructured->Kind = kind;
    }
    LOG_ERROR("GitHubIssueSearch::RunGraphQlIssueSearch parse failure on page %d: %s", page, error.c_str());
    if (outFatal) {
        *outFatal = true;
    }
}

bool IsCancelled(const std::function<bool()>& shouldCancel) { return shouldCancel && shouldCancel(); }

// True when the walk ended on the server's word (hasNextPage=false) although more rows match (#3315). GitHub
// serves at most 1000 results for one search and then reports no further page; only issueCount says that
// more match. Without a count, a walk that filled the whole window is not taken for a complete one.
bool SearchWindowCutShort(std::size_t nodesServed, std::int64_t matchCount) {
    if (matchCount < 0) {
        return nodesServed >= kGitHubSearchWindow;
    }
    return static_cast<std::uint64_t>(matchCount) > nodesServed;
}

void ReportSearchWindowCut(std::size_t nodesServed, std::int64_t matchCount, std::string* outWarning) {
    AppendOutWarning(outWarning, "GitHub search returned " + std::to_string(nodesServed) + " of " +
                                     (matchCount < 0 ? std::string("more") : std::to_string(matchCount)) +
                                     " matches; further results not fetched. Narrow your view JQL to fit.");
    LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: search window ended at %zu of %lld matches", nodesServed,
             static_cast<long long>(matchCount));
}

// False, with a warning, when results of a walk could not be read: it then does not know every row of the view, and
// the cached rows must stay.
bool EveryResultWasRead(std::size_t unreadable, std::string* outWarning) {
    if (unreadable == 0) {
        return true;
    }
    AppendOutWarning(outWarning, std::to_string(unreadable) +
                                     " GitHub result(s) could not be read; the rows saved before are kept.");
    LOG_WARN("GitHubIssueSearch: %zu result(s) could not be read", unreadable);
    return false;
}

// Whether a row that is missing from the list is really no match. A match that goes away moves the ones after it up,
// so the first of the next page is never served.
class ListProof {
  public:
    void Add(const GraphQlPageParse& page) {
        const bool sameCount = page.MatchCount >= 0 && (matchCount_ < 0 || page.MatchCount == matchCount_);
        holds_ = holds_ && !page.Unclear && sameCount;
        matchCount_ = page.MatchCount;
        for (const CachedTicket& row : page.Tickets) {
            holds_ = ids_.insert(row.id).second && holds_; // served twice, so another one was not served
        }
    }

    bool Holds(std::string* outWarning) const {
        if (!holds_) {
            AppendOutWarning(outWarning, "GitHub's list changed while it was read, so an issue may be missing; "
                                         "the rows saved before are kept.");
            LOG_WARN("GitHubIssueSearch: the list changed between two pages or its answer was unclear");
        }
        return holds_;
    }

  private:
    bool holds_ = true;
    std::int64_t matchCount_ = -1; // of the last page
    std::unordered_set<std::string> ids_;
};

// github-commit-tracker-rows — run the GraphQL issue/PR search loop. Appends
// mapped tickets to `accum` and emits each page via `emitPage(page, isLast)`.
// `isFinalSource` controls whether this source owns the terminal `isLast`
// emission (false when a commit fetch will run afterwards). Returns
// fullSyncCompleted; sets `*outFatal` true + `*outFetchError` on a fatal error.
bool RunGraphQlIssueSearch(const std::string& endpoint, const cpr::Header& headers, const std::string& graphQlQuery,
                           const std::string& owner, const std::string& repo, bool includePullRequests, bool keysOnly,
                           bool isFinalSource, std::vector<CachedTicket>& accum,
                           const std::function<void(const std::vector<CachedTicket>&, bool)>& emitPage,
                           std::string* outFetchError, std::string* outWarning, bool* outFatal,
                           TrackerError* outFetchErrorStructured, const std::function<bool()>& shouldCancel) {
    if (outFatal) {
        *outFatal = false;
    }
    bool reachedShortPage = false;
    std::string cursor;           // empty → page 1; subsequent pages use endCursor.
    size_t totalFetchedBytes = 0; // cumulative response size guard
    std::size_t nodesServed = 0;
    std::size_t unreadable = 0;
    ListProof proof;
    SearchFields fields = keysOnly ? SearchFields::KeysOnly : SearchFields::WithParent;
    const int kGitHubMaxPages = smatchet::search_guards::GitHubMaxPages();
    const size_t kGitHubMaxTotalFetchBytes = smatchet::search_guards::GitHubMaxTotalFetchBytes();
    const size_t kGitHubMaxResultCount = smatchet::search_guards::GitHubMaxResultCount();
    const smatchet::search_guards::Deadline deadline = smatchet::search_guards::StartSearchDeadline();

    for (int page = 1; page <= kGitHubMaxPages; ++page) {
        if (IsCancelled(shouldCancel)) {
            return false;
        }
        // Wall-clock guard on the whole walk (the per-request timeout only bounds one page).
        if (deadline.Expired()) {
            AppendOutWarning(outWarning, "GitHub fetch time limit reached; further results not fetched. "
                                         "Narrow your view JQL to fit.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: wall-clock limit reached before page %d", page);
            break;
        }
        const cpr::Response resp = RequestSearchPage(endpoint, headers, graphQlQuery, cursor, fields, shouldCancel);
        if (IsCancelled(shouldCancel)) {
            return false; // an incomplete walk, not a failed one
        }

        if (resp.status_code != 200) {
            ReportSearchHttpFailure(resp, page, outFetchError, outFetchErrorStructured, outFatal);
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
            ReportGraphQlParseFailure(parse.Error, parse.Kind, page, outFetchError, outFetchErrorStructured, outFatal);
            return false;
        }
        proof.Add(parse);

        std::vector<CachedTicket> pageTickets = std::move(parse.Tickets);
        bool isLastPage = false;
        bool stopLoop = false;

        // Guard result count to prevent memory exhaustion from massive result sets. Only a
        // truncation when more pages remain; the final page is never reported as cut short.
        if (parse.HasNext && accum.size() + pageTickets.size() >= kGitHubMaxResultCount) {
            AppendOutWarning(outWarning, std::string("GitHub result count reached ") +
                                             std::to_string(kGitHubMaxResultCount) + " items; stopped.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: result count (%zu total) reached limit (%zu)",
                     accum.size() + pageTickets.size(), kGitHubMaxResultCount);
            isLastPage = true;
            stopLoop = true;
        }
        nodesServed += parse.NodeCount;
        unreadable += parse.Unreadable;
        if (!parse.HasNext) {
            reachedShortPage = !SearchWindowCutShort(nodesServed, parse.MatchCount);
            if (!reachedShortPage) {
                ReportSearchWindowCut(nodesServed, parse.MatchCount, outWarning);
            }
            isLastPage = true;
            stopLoop = true;
        } else if (!stopLoop && page == kGitHubMaxPages) {
            // SMATCHET_DEVIATION(rule=duplication; reason=same page walk as in LinearIssueSearch.cpp, an independent client; owner=tracker; revisit=never)
            AppendOutWarning(outWarning, std::string("GitHub fetch page cap (") + std::to_string(kGitHubMaxPages) +
                                             ") reached; further results not fetched. Narrow your view JQL to fit.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: page cap %d reached", kGitHubMaxPages);
            isLastPage = true;
            stopLoop = true;
        } else if (!stopLoop && parse.EndCursor.empty()) {
            AppendOutWarning(outWarning,
                             "GitHub GraphQL pageInfo.endCursor missing before the last page; stopped early.");
            LOG_WARN("GitHubIssueSearch::RunGraphQlIssueSearch: no endCursor on page %d; not a full sync", page);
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
        cursor = std::move(parse.EndCursor);
    }
    const bool everyResultRead = EveryResultWasRead(unreadable, outWarning);
    return proof.Holds(outWarning) && everyResultRead && reachedShortPage;
}

// The rows of a commit list. An entry that is not a readable commit is left out; the caller compares the counts.
std::vector<CachedTicket> MapCommitList(const nlohmann::json& commits, const std::string& owner,
                                        const std::string& repo) {
    std::vector<CachedTicket> rows;
    if (!commits.is_array()) {
        return rows;
    }
    rows.reserve(commits.size());
    for (const auto& commit : commits) {
        if (JsonStringFieldOr(commit, "sha").empty()) {
            continue; // the hash is the row's identity
        }
        try {
            rows.push_back(MapCommitJsonToCachedTicket(commit, owner, repo));
        } catch (const std::exception& ex) {
            LOG_DEBUG("GitHubIssueSearch: skipped a commit that cannot be read: %s", ex.what());
        }
    }
    return rows;
}

// github-commit-tracker-rows — fetch the most-recent page (≤100) of commits for
// the configured repo via REST `/repos/{o}/{r}/commits`. Appends mapped commit
// rows to `accum` + emits a single page via `emitPage`. A failure returns false
// (fullSync not completed), so the caller propagates FullSyncCompleted=false and
// cached rows aren't pruned. `isOnlySource` says how a failure is reported: after
// a completed issue search it is a warning, but when commits are the whole view
// nothing was fetched, so it is the fetch error (#3310).
bool RunCommitFetch(const std::string& baseUrl, const cpr::Header& headers, const std::string& owner,
                    const std::string& repo, bool isFinalSource, bool isOnlySource, std::vector<CachedTicket>& accum,
                    const std::function<void(const std::vector<CachedTicket>&, bool)>& emitPage,
                    std::string* outFetchError, std::string* outWarning, TrackerError* outFetchErrorStructured,
                    const std::function<bool()>& shouldCancel) {
    const std::string url = baseUrl + BuildCommitListUrlSuffix(owner, repo, kGitHubPerPage);
    const cpr::Response resp = TrackerGetLogged("GitHubClient", url, headers, shouldCancel);
    if (IsCancelled(shouldCancel)) {
        return false; // an incomplete fetch, not a failed one
    }

    if (resp.status_code != 200) {
        const std::string msg = ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
        const std::string detail =
            std::string("GitHub commit fetch failed (HTTP ") + std::to_string(resp.status_code) + "): " + msg;
        // 409 is GitHub's answer for a repository without commits: the server was reached and nothing is wrong.
        if (isOnlySource && resp.status_code != kHttpConflict) {
            ReportFetchHttpFailure(resp, detail, outFetchError, outFetchErrorStructured);
        } else {
            AppendOutWarning(outWarning, detail + " — cached commit rows preserved.");
        }
        LOG_ERROR("GitHubIssueSearch::RunCommitFetch HTTP %ld: %s", resp.status_code, msg.c_str());
        const std::vector<CachedTicket> empty;
        emitPage(empty, isFinalSource);
        return false;
    }

    // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
    nlohmann::json parsed = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
    std::vector<CachedTicket> pageTickets = MapCommitList(parsed, owner, repo);
    if (!parsed.is_array() || (pageTickets.empty() && !parsed.empty())) {
        const std::string detail = "GitHub commit fetch returned invalid JSON";
        if (isOnlySource) {
            if (outFetchError) {
                *outFetchError = detail;
            }
            if (outFetchErrorStructured) {
                *outFetchErrorStructured = TrackerErrorParse(detail);
            }
        } else {
            AppendOutWarning(outWarning, detail + " — cached commit rows preserved.");
        }
        LOG_ERROR("GitHubIssueSearch::RunCommitFetch invalid JSON / not a list of commits");
        const std::vector<CachedTicket> empty;
        emitPage(empty, isFinalSource);
        return false;
    }

    LOG_INFO("GitHubIssueSearch::RunCommitFetch: fetched %zu commit rows", pageTickets.size());
    const std::size_t unreadable = parsed.size() - pageTickets.size();

    emitPage(pageTickets, isFinalSource);
    accum.insert(accum.end(), std::make_move_iterator(pageTickets.begin()), std::make_move_iterator(pageTickets.end()));
    return EveryResultWasRead(unreadable, outWarning);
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

// True when `query` already carries the `is:issue` term, as its own space-separated word.
bool HasIssueQualifier(const std::string& query) { return (" " + query + " ").find(" is:issue ") != std::string::npos; }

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
    // Pull requests are dropped below when the view does not ask for them, but they would still use up the
    // 1000-result window (#3315).
    if (!plan.includePullRequests && plan.includeIssuesOrPullRequests && !HasIssueQualifier(graphQlQuery)) {
        graphQlQuery += " is:issue";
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
    // The qualifier narrows the search only: the commit list would come back whole on every probe.
    setup.includeCommits = plan.includeCommits && extraSearchQualifier.empty();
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
                      TrackerError* outFetchErrorStructured, const std::string& extraSearchQualifier,
                      const std::function<bool()>& shouldCancel, bool keysOnly) {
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
        issuesFullSync =
            RunGraphQlIssueSearch(endpoint, headers, graphQlQuery, owner, repo, setup.includePullRequests, keysOnly,
                                  /*isFinalSource=*/!willRunCommits, results, emit, outFetchError, outWarning, &fatal,
                                  outFetchErrorStructured, shouldCancel);
        if (fatal) {
            emitTerminalIfNeeded();
            if (outFullSyncCompleted) {
                *outFullSyncCompleted = false;
            }
            applyKeyFilter();
            return results;
        }
    }

    if (IsCancelled(shouldCancel)) {
        issuesFullSync = false;
    } else if (willRunCommits) {
        commitsFullSync =
            RunCommitFetch(baseUrl, headers, owner, repo, /*isFinalSource=*/true, /*isOnlySource=*/!willRunIssues,
                           results, emit, outFetchError, outWarning, outFetchErrorStructured, shouldCancel);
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
    // A change probe normally finds nothing, and a cancelled walk has not looked at everything.
    if (extraSearchQualifier.empty() && !IsCancelled(shouldCancel)) {
        WarnIfIsQualifierMappedZeroRows(jqlQueryOrEmpty, setup.graphQlQuery, setup.includePullRequests,
                                        results.empty());
    }
    return results;
}

Result<std::vector<CachedTicket>, TrackerError> FetchWholeView(const GitHubRequestAuth& auth, const TrackerConfig& cfg,
                                                               const std::string& extraSearchQualifier, bool keysOnly) {
    using ViewResult = Result<std::vector<CachedTicket>, TrackerError>;
    if (auth.Pat.empty()) {
        return ViewResult::Err(TrackerErrorAuth(kPatMissingError));
    }
    bool complete = false;
    std::string error;
    std::string warning;
    TrackerError classified;
    // The ticket monitor's walk, which nothing else can stop: it gets the background time limit, not a view load's.
    const search_guards::Deadline deadline = search_guards::StartProbeDeadline();
    std::vector<CachedTicket> rows = FetchIssuesViaRestApi(
        auth.BaseUrl, auth.Pat, cfg.GitHubOwner, cfg.GitHubRepo, cfg.JqlQuery, &complete, &error, &warning,
        /*onPage=*/nullptr, &classified, extraSearchQualifier, [&deadline]() { return deadline.Expired(); }, keysOnly);
    if (!error.empty()) {
        TrackerError failure = classified.IsOk() ? TrackerErrorUnknown(error) : std::move(classified);
        failure.Detail = RedactHttpBodyForLog(failure.Detail);
        return ViewResult::Err(std::move(failure));
    }
    if (!complete) {
        if (deadline.Expired()) {
            AppendOutWarning(&warning, "time limit reached.");
        }
        return ViewResult::Err(
            TrackerErrorUnknown("GitHub view not read to the end: " + RedactHttpBodyForLog(warning)));
    }
    return ViewResult::Ok(std::move(rows));
}

// SMATCHET_DEVIATION(rule=duplication; reason=empty-input prologue shared with the Linear key fetch, an independent client; owner=tracker; revisit=never)
Result<std::vector<CachedTicket>, TrackerError>
FetchIssuesForKeysViaRestApi(const std::string& baseUrl, const std::string& pat,
                             const std::vector<std::string>& issueKeys, const std::function<bool()>& shouldCancel,
                             TrackerError* outSkipped, std::vector<std::string>* outMoved) {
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
    // One deleted or mistyped key must not cost the caller the other issues (#2961). It is an error only when no
    // key at all resolved, so a caller that asked for one issue learns that it is gone.
    TrackerError firstSkipped = TrackerError::Ok();
    const auto skipKey = [&firstSkipped](TrackerError error) {
        LOG_WARN("GitHubIssueSearch::FetchIssuesForKeysViaRestApi: skipped — %s", error.Detail.c_str());
        if (firstSkipped.IsOk()) {
            firstSkipped = std::move(error);
        }
    };
    for (const std::string& key : issueKeys) {
        if (IsCancelled(shouldCancel)) {
            return FetchResult::Err(TrackerErrorCancelled());
        }
        ParsedIssueKey parsed;
        if (!ParseGitHubIssueKey(key, parsed)) {
            skipKey(
                TrackerErrorInvalidRequest(std::string("Invalid GitHub issue key (expected owner/repo#N): ") + key));
            continue;
        }
        const std::string url =
            baseUrl + "/repos/" + parsed.Owner + "/" + parsed.Repo + "/issues/" + std::to_string(parsed.Number);
        const cpr::Response resp = shouldCancel ? TrackerGetLogged("GitHubClient", url, headers, shouldCancel)
                                                : TrackerGetLogged("GitHubClient", url, headers,
                                                                   static_cast<long>(lim.TrackerConnectTimeoutMs),
                                                                   static_cast<long>(lim.TrackerOverallTimeoutMs));
        if (resp.status_code != 200 && IsCancelled(shouldCancel)) {
            return FetchResult::Err(TrackerErrorCancelled());
        }
        // Any other redirect is a sign-in or a captive portal's page, which says nothing about the issue.
        if (outMoved != nullptr && (resp.status_code == 301 || resp.status_code == 307 || resp.status_code == 308)) {
            LOG_WARN("GitHubIssueSearch::FetchIssuesForKeysViaRestApi: HTTP %ld for %s: the issue was moved",
                     resp.status_code, key.c_str());
            outMoved->push_back(key);
            continue;
        }
        if (resp.status_code != 200) {
            const std::string msg = ExtractGitHubErrorMessage(static_cast<int>(resp.status_code), resp.text);
            const std::string outError = std::string("GitHub fetch error for ") + key + " (HTTP " +
                                         std::to_string(resp.status_code) + "): " + msg;
            if (resp.status_code == kHttpNotFound || resp.status_code == kHttpGone) {
                skipKey(ClassifyRejectedHttpStatus(resp.status_code, outError));
                continue;
            }
            LOG_ERROR("GitHubIssueSearch::FetchIssuesForKeysViaRestApi HTTP %ld on %s: %s", resp.status_code,
                      key.c_str(), msg.c_str());
            return FetchResult::Err(ClassifyRejectedTrackerResponse(resp, outError));
        }
        // Bounded parse of the untrusted HTTP body (discarded on failure) — audit: unbounded-recursion-DoS.
        nlohmann::json parsed_json = smatchet::json_safe::ParseBoundedOrDiscarded(resp.text);
        const auto number = parsed_json.is_object() ? parsed_json.find("number") : parsed_json.end();
        // An object without the number asked for is not that issue: mapped, it would be a row of empty or foreign
        // fields.
        if (!parsed_json.is_object() || number == parsed_json.end() || !number->is_number_integer() ||
            number->get<std::int64_t>() != parsed.Number) {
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
    if (outSkipped != nullptr) {
        *outSkipped = std::move(firstSkipped);
    } else if (outTickets.empty() && !firstSkipped.IsOk()) {
        return FetchResult::Err(std::move(firstSkipped));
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
            if (lastError.KeepsCachedData()) {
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
