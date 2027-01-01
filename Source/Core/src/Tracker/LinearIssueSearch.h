#ifndef SMATCHET_LINEAR_ISSUE_SEARCH_H
#define SMATCHET_LINEAR_ISSUE_SEARCH_H

// Private header — declarations for the Linear issue-fetch helpers used by
// LinearClient::FetchIssues / FetchIssuesStreamed / FetchIssuesForKeys. Not part
// of the public Source/Core/include surface; lives next to its implementation so
// only LinearClient.cpp + LinearIssueSearch.cpp pick it up.
// Slice 2 of docs/plans/linear-tracker-backend.md — mirrors the GitHub
// GitHubIssueSearch.h thin-adapter/pure-TU split.

#include "CachedTicketTypes.h"
#include "ITrackerActivity.h"
#include "LinearClientHelpers.h" // LinearRequestAuth
#include "SmatchetResult.h"
#include "TrackerError.h"
#include "TrackerFieldChange.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace smatchet {
namespace linear {

constexpr const char* kApiKeyMissingError =
    "Linear API key not configured (set Preferences > Tracker > Backend & credentials > API Key)";

/// Build the Authorization + Content-Type header set used by every Linear
/// GraphQL POST. Linear personal API keys are sent RAW (no `Bearer ` prefix —
/// `BuildLinearAuthHeaderValue` pins that contract); the body is always JSON.
/// Defined in LinearIssueSearch.cpp, declared here so LinearClient.cpp shares
/// the helper without copying it (mirrors GitHub's `BuildGitHubHeaders`).
cpr::Header BuildLinearHeaders(const std::string& apiKey);

/// Slice 2 — cursor-paginated `issues` fetch used by LinearClient::FetchIssues
/// and ::FetchIssuesStreamed. POSTs the GraphQL `issues(filter,first,after)`
/// query to `apiUrl`, building the `filter` variable by merging the team scope
/// (`teamKey` preferred, else `teamId`) with the JQL-subset translation of
/// `viewQuery`. Paginates via `pageInfo.endCursor` up to a soft cap, warning at
/// the cap rather than failing. Each page's mapped tickets are appended to the
/// returned vector AND emitted via `onPage(page, isLast)` (when non-null) as
/// soon as the page maps, so the grid populates progressively.
///   - `*outFullSyncCompleted` is true iff the loop exited because the server
///     reported `hasNextPage == false` (no cap / fatal-error short-circuit).
///   - `*outFetchError` is set on a fatal error (HTTP failure, JSON parse,
///     GraphQL `errors[]`).
///   - `*outWarning` is set on non-fatal degradations (cap hit, translator
///     warnings).
/// `shouldCancel` (optional) is polled before every page and while a page is retried; a cancelled fetch is neither
/// complete nor an error.
/// `onPage` fires `isLast == true` exactly once for any non-empty fetch (zero
/// pages → no callback invocations); a terminal empty page is emitted on a
/// fatal/zero-source path so the stream always closes.
// SMATCHET_DEVIATION(rule=duplication; reason=backend API declaration symmetry with GitHubIssueSearch.h; owner=tracker; revisit=never)
std::vector<CachedTicket> FetchIssuesViaGraphQl(
    const std::string& apiUrl, const std::string& apiKey, const std::string& teamId, const std::string& teamKey,
    const std::string& viewQuery, bool* outFullSyncCompleted, std::string* outFetchError, std::string* outWarning,
    /* `outFetchErrorStructured` (below, optional): classified twin of outFetchError
       (retire-transport-error-text item 12), filled at the same fatal branch. */
    const std::function<void(const std::vector<CachedTicket>& page, bool isLast)>& onPage,
    TrackerError* outFetchErrorStructured = nullptr, const std::function<bool()>& shouldCancel = nullptr);

/// The issues with these keys ("TEAM-123"), 50 per request. The first failure ends it and keeps its kind; a key of
/// another shape is refused before any request. A key Linear does not know, or whose issue is in the trash, has no row;
/// an archived issue has one. `cancelled` (optional) is asked before each request and while one is retried.
Result<std::vector<CachedTicket>, TrackerError>
FetchIssuesForKeysViaGraphQl(const LinearRequestAuth& auth, const std::vector<std::string>& issueKeys,
                             const std::function<bool()>& cancelled = nullptr);

/// The direct sub-issues of these issues, whatever team they are in, with the rules of the fetch by key. `truncated`
/// says that not all were read: there were more pages than are asked for, or no usable cursor to the next one.
Result<std::vector<CachedTicket>, TrackerError>
FetchChildrenOfKeysViaGraphQl(const LinearRequestAuth& auth, const std::vector<std::string>& parentKeys,
                              const std::function<bool()>& cancelled, bool& truncated);

/// The view's issues, all of them or an Err: a list cut short would make the ticket monitor remove rows. `updatedSince`
/// (ISO 8601, empty for all) leaves out those not updated since; with `keysOnly` a row has nothing but its id.
Result<std::vector<CachedTicket>, TrackerError>
FetchWholeViewViaGraphQl(const LinearRequestAuth& auth, const std::string& teamId, const std::string& teamKey,
                         const std::string& viewQuery, const std::string& updatedSince, bool keysOnly);

/// False only for an issue in Linear's trash. Linear answers a deleted issue and one the user may not see with the same
/// error, so both are an Err.
Result<bool, TrackerError> IssueExistsViaGraphQl(const LinearRequestAuth& auth, const std::string& issueKey);

/// The latest history entries (25 at most) of each of these issues. An issue Linear does not show has none.
Result<std::vector<TrackerFieldChange>, TrackerError>
FetchFieldChangesViaGraphQl(const LinearRequestAuth& auth, const std::vector<std::string>& issueKeys,
                            const std::function<bool()>& cancelled);

/// Whose changes, on which team's issues (the key, else the id), and on which days (YYYY-MM-DD, both included).
struct ActivityQuery {
    std::string TeamId;
    std::string TeamKey;
    std::string AccountId;
    std::string DayFrom;
    std::string DayTo;
};

/// One person's changes, newest first. Linear has no such list, so it is read from the latest history entries of the
/// issues updated since the first day, most recently updated first, up to limits::LinearActivityMaxPages pages. Any
/// failure is an Err: a part would pass for all of it.
/// An issue that is edited while the pages are read can move to one already read; its changes then show at the next
/// load.
Result<std::vector<TrackerActivityEntry>, TrackerError> FetchActivityViaGraphQl(const LinearRequestAuth& auth,
                                                                                const ActivityQuery& wanted,
                                                                                TrackerActivityProgress& progress,
                                                                                const std::function<bool()>& cancelled);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_ISSUE_SEARCH_H
