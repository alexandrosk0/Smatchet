#ifndef SMATCHET_GITHUB_ISSUE_SEARCH_H
#define SMATCHET_GITHUB_ISSUE_SEARCH_H

// Private header — declarations for the GitHub issue-fetch helpers used by
// GitHubClient::FetchIssues / FetchIssuesForKeys. Not part of the public
// Source/Core/include surface; lives next to its implementation so only
// GitHubClient.cpp + GitHubIssueSearch.cpp pick it up.
// docs/plans/shipped/github-tracker-backend.md.

#include "CachedTicketTypes.h"
#include "GitHubClientHelpers.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

struct TrackerConfig;

namespace smatchet {
namespace github {

/// Build the Authorization + Accept + API-version + User-Agent header set used
/// by every GitHub REST call. Mirrors the helper in the anon
/// namespace of GitHubClient.cpp — re-exposed here so GitHubIssueSearch.cpp
/// can reuse it without copying the implementation.
// SMATCHET_DEVIATION(rule=duplication; reason=free-function declarations matching their sibling search headers; owner=tracker; revisit=never)
cpr::Header BuildGitHubHeaders(const std::string& pat);

/// GraphQL endpoint for a REST base URL ("https://api.github.com" → ".../graphql";
/// GHE "https://<host>/api/v3" → "https://<host>/api/graphql"). Shared by the
/// GraphQL search path here and the Projects v2 surface (GitHubProjectsV2.cpp).
// SMATCHET_DEVIATION(rule=duplication; reason=free-function declarations matching their sibling search headers; owner=tracker; revisit=never)
std::string ResolveGraphQlEndpoint(const std::string& baseUrl);

/// The fields of an issue that a row is mapped from (MapGraphQlNodesToTickets), as a GraphQL selection. `withParent`
/// adds the parent, which a server without sub-issues does not know.
std::string GitHubIssueSelection(bool withParent);

/// Flatten a GraphQL response's `errors[]` into one human-readable string
/// (empty = no errors). GraphQL responds 200 OK even when errors[] is set, so
/// every GraphQL caller must consult this. Shared with GitHubProjectsV2.cpp.
std::string ExtractGraphQlErrors(const nlohmann::json& parsed);

/// Append `msg` to `*out` (when non-null) with "; " between entries.
void AppendOutWarning(std::string* out, const std::string& msg);

/// Paginated fetch entry point used by GitHubClient::FetchIssues.
/// Two flow shapes selected by owner/repo presence:
///   - owner+repo non-empty → GET /repos/{owner}/{repo}/issues?state=all
///     (per_page=100, paginate by page=N). The repo-scoped REST endpoint
///     does not accept a `q=` search expression, so any non-empty JQL is
///     reported back via outWarning rather than applied server-side.
///   - both empty → GET /search/issues?q=<encoded translated JQL>&per_page=100
///     (paginate by page=N). The user is responsible for ensuring their JQL
///     scopes the search (cross-repo path).
/// Soft cap: 10 pages (≈1000 issues). When reached, surfaces a Warning and
/// returns the partial result rather than failing — matches the
/// PlaneIssueSearch / JiraIssueSearch convention.
/// `*outFullSyncCompleted` is true iff the loop exited because the server
/// returned a short page (last page) AND no fatal error or cap fired.
/// `*outFetchError` is set on a fatal error (HTTP failure, JSON parse).
/// `*outWarning` is set on non-fatal degradations (cap hit, repo-path JQL
/// drop, translator warnings).
std::vector<CachedTicket> FetchIssuesViaRestApi(const std::string& baseUrl, const std::string& pat,
                                                const std::string& owner, const std::string& repo,
                                                const std::string& jqlQueryOrEmpty, bool* outFullSyncCompleted,
                                                std::string* outFetchError, std::string* outWarning);

// SMATCHET_DEVIATION(rule=duplication; reason=backend API declaration symmetry with LinearIssueSearch.h; owner=tracker; revisit=never)
/// Latency fix — same as `FetchIssuesViaRestApi` but emits each page's
/// mapped tickets via `onPage` as soon as the page mapping completes (before
/// the next page's HTTP roundtrip). Used by `GitHubClient::FetchIssuesStreamed`
/// so the grid populates progressively (t+1.7s, t+3.4s, ...) instead of
/// all-at-once after the last page returns.
/// `onPage` is invoked with the mapped + sentinel-stripped tickets for that
/// page, and `isLast == true` on the final invocation (last page OR cap hit
/// OR fatal error mid-stream). `isLast` fires exactly once for any non-empty
/// fetch (zero pages → no callback invocations). When `onPage` is null the
/// helper accumulates into the return vector with no per-page emission,
/// matching the legacy single-shot contract.
/// Return value: same accumulated vector as the legacy overload (for callers
/// like single-shot tests that still want the all-at-once snapshot). The
/// streaming callers ignore the return value and consume the per-page batches.
/// `outFetchErrorStructured` (optional) receives the classified twin of `outFetchError`
/// (retire-transport-error-text item 12), filled at the same composition sites.
// SMATCHET_DEVIATION(rule=duplication; reason=backend API declaration symmetry with LinearIssueSearch.h; owner=tracker; revisit=never)
/// `extraSearchQualifier` (optional) is appended verbatim to the final GraphQL `search()`
/// query string (space-separated) after JQL translation — used by the ticket-change monitor
/// to add a native `updated:>=<ISO>` window that GitHub applies server-side. Empty = no-op.
/// It cannot narrow the commit list, so a call with a qualifier fetches no commit rows.
/// `shouldCancel` (optional) is polled before each page and inside its retry wait; when it fires, no further
/// page is requested, no error is set and `*outFullSyncCompleted` stays false.
/// `keysOnly` asks GitHub for no more of an issue than its key.
/// A list that changed between two pages, or an answer that is unclear, gives its rows but is not a full sync: what is
/// missing may only not have been served.
std::vector<CachedTicket>
FetchIssuesViaRestApi(const std::string& baseUrl, const std::string& pat, const std::string& owner,
                      const std::string& repo, const std::string& jqlQueryOrEmpty, bool* outFullSyncCompleted,
                      std::string* outFetchError, std::string* outWarning,
                      const std::function<void(const std::vector<CachedTicket>& page, bool isLast)>& onPage,
                      TrackerError* outFetchErrorStructured = nullptr, const std::string& extraSearchQualifier = {},
                      const std::function<bool()>& shouldCancel = nullptr, bool keysOnly = false);

/// The whole view of `cfg` for the ticket monitor, or an Err when it was not a full sync: a missing row would pass for
/// one that left. A warning alone is no reason to refuse it: the grid leaves out the same parts of the query (#2941).
/// `extraSearchQualifier` as above; with `keysOnly` the rows have their id and nothing else to rely on.
Result<std::vector<CachedTicket>, TrackerError> FetchWholeView(const GitHubRequestAuth& auth, const TrackerConfig& cfg,
                                                               const std::string& extraSearchQualifier, bool keysOnly);

/// Single-issue lookup loop used by GitHubClient::FetchIssuesForKeys.
/// For each key in `issueKeys` (canonical `owner/repo#N` shape), issues a
/// GET /repos/{owner}/{repo}/issues/{number}. A malformed key and an issue that
/// does not exist (404 / 410) are skipped; when no key resolved, the first of
/// them is the Err. Any other failure stops the loop and is returned as Err, and so does `shouldCancel`.
/// With `outSkipped`, the first skipped key goes there instead, and the result is Ok even when no key resolved.
/// With `outMoved`, a key answered with 301, 307 or 308 goes there and the loop goes on. A redirect is never followed.
Result<std::vector<CachedTicket>, TrackerError>
FetchIssuesForKeysViaRestApi(const std::string& baseUrl, const std::string& pat,
                             const std::vector<std::string>& issueKeys,
                             const std::function<bool()>& shouldCancel = nullptr, TrackerError* outSkipped = nullptr,
                             std::vector<std::string>* outMoved = nullptr);

} // namespace github
} // namespace smatchet

#endif // SMATCHET_GITHUB_ISSUE_SEARCH_H
