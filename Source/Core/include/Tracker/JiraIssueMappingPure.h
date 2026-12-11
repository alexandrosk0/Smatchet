#ifndef SMATCHET_JIRA_ISSUE_MAPPING_PURE_H
#define SMATCHET_JIRA_ISSUE_MAPPING_PURE_H

// Slice 1 of deterministic-jira-test-backend — pure-logic helpers
// extracted from JiraIssueSearch.cpp (which pulls cpr) so the doctest rig and the
// fixture-backed fake can exercise Jira JSON normalization without HTTP. Mirrors the
// Plane (Slice 2 of autonomous-debugging-no-creds) and GitHub pure-mapping splits.
// Surfaces:
//   - BuildFetchFieldListsFromView: builds the Jira `fields` query param list and the
//     selected-fields subset from the active ViewsStore entry.
//   - AppendCachedTicketFromJiraSearchIssue: maps one Jira search-result issue JSON
//     to a CachedTicket appended onto a results vector. The comment-fetch callback is
//     injectable so tests can supply in-memory data without HTTP.

#include "CachedTicketTypes.h"
#include "Tracker/TrackerAttachmentTypes.h"
#include "TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct ViewsStore;

namespace smatchet {
namespace jira {

/// The six Jira duration-in-seconds field ids — the single source of truth
/// that TrackerFieldValueUtils::IsTimeDurationField delegates to.
bool IsJiraDurationSecondsFieldKey(const std::string& fieldKey);

/// Result of matching a requested status against Jira's `transitions` array.
/// `id` is empty when no candidate was found. `usedNameFallback` is true when the
/// match came from the LAST-RESORT transition-name heuristic (not an exact status
/// id / `to.name`) — the caller logs a divergence warning in that case (this pure
/// unit is Logger-free by contract).
struct JiraTransitionMatch {
    std::string id;
    bool usedNameFallback = false;
    std::string transitionName; // populated only when usedNameFallback
    std::string toStatusName;   // the matched transition's actual to.name (for the warn)
    /// A target id was given but no transition leads to it; matched by `to.name` instead (a status
    /// merged across workflows, whose id in this issue's workflow differs).
    bool usedStatusNameMatch = false;
    std::string toStatusId; // populated only when usedStatusNameMatch
};

/// Find the transition id that leads to the requested status. Priority, applied
/// GLOBALLY across all transitions (not per-transition — #670): (1) exact status
/// id, (2) exact `to.name` (case-insensitive), then only if NEITHER matched any
/// transition, (3) transition-name fallback (first match). A per-transition
/// priority could return an early transition whose *name* matched the requested
/// status ahead of a later transition that actually *leads* there → wrong status.
JiraTransitionMatch FindJiraTransitionId(const nlohmann::json& transitionsArray, const std::string& targetStatusId,
                                         const std::string& targetStatusName);

/// Parse a Jira /transitions response into the list of statuses (id, name)
/// reachable from the issue's current state. Returns empty vector if transitionsArray
/// is not valid or contains no transitions. A target reached by a global or looped transition
/// is marked ReachableFromAnyStatus.
std::vector<TrackerFieldOption> ParseAvailableTransitionTargets(const nlohmann::json& transitionsArray);

/// Fills `outFieldsList` (all fields to request from Jira) and `outSelectedFields`
/// (the subset to populate on CachedTicket) from the active view in `viewStore`.
/// Falls back to a sensible default set when no active view or no fields are configured.
void BuildFetchFieldListsFromView(const ViewsStore& viewStore, std::vector<std::string>& outFieldsList,
                                  std::vector<std::string>& outSelectedFields);

/// True when the `history` column is selected, i.e. the search must ask Jira to expand the
/// changelog. `history` is the only consumer of it, and the expansion makes every issue body much
/// larger - so it is requested only then.
bool NeedsChangelogExpand(const std::vector<std::string>& selectedFields);

/// `<base>/rest/api/3/search/jql?jql=<jqlEncoded>&maxResults=<n>&fields=<fieldsCsv>[&expand=changelog]`.
/// The ONE place a Jira search URL is assembled; `jqlEncoded` is already URL-encoded by the caller.
std::string BuildJiraSearchUrl(const std::string& base, const std::string& jqlEncoded, int maxResults,
                               const std::string& fieldsCsv, bool expandChangelog);

/// `<base>/rest/api/3/issue/<keyEncoded>?fields=<fieldsCsv>[&expand=changelog]`.
std::string BuildJiraIssueUrl(const std::string& base, const std::string& keyEncoded, const std::string& fieldsCsv,
                              bool expandChangelog);

/// Maps one Jira search-result issue JSON object to a CachedTicket appended onto
/// `results`. Returns false (without appending) when the JSON is malformed.
/// `fetchIssueComments` is called lazily when the inline comment array is empty but
/// `total > 0`; tests pass an in-memory callback, production passes an HTTP fetch.
bool AppendCachedTicketFromJiraSearchIssue(
    const nlohmann::json& issue, const std::vector<std::string>& selectedFields,
    const std::function<bool(const std::string&, nlohmann::json&)>& fetchIssueComments,
    std::vector<CachedTicket>& results);

/// Map Jira attachment objects to TrackerIssueAttachment. Accepts the upload reply (an array of attachment
/// objects), an issue fetched with `?fields=attachment` (`fields.attachment`), or a bare attachment array.
/// An entry without a string `filename` is skipped; `created` is parsed as ISO-8601 with an offset
/// (0 when absent or unreadable). Returns false when `j` has none of these shapes.
bool ParseJiraAttachments(const nlohmann::json& j, std::vector<TrackerIssueAttachment>& out);

/// The site's attachment settings from `GET /rest/api/3/attachment/meta`.
struct JiraAttachmentMeta {
    bool Enabled = true;
    std::uint64_t UploadLimitBytes = 0; ///< 0 when the reply names no limit
};

/// Parse `{"enabled": bool, "uploadLimit": number}`. Returns false (leaving `out` at its defaults) when the
/// reply is not an object or `enabled` is not a boolean.
bool ParseJiraAttachmentMeta(const nlohmann::json& j, JiraAttachmentMeta& out);

/// Seconds since the epoch for a Jira timestamp such as `2026-01-02T03:04:05.678+0100`; 0 when unreadable.
std::int64_t ParseJiraTimestampToUnixSec(const std::string& iso);

} // namespace jira
} // namespace smatchet

#endif // SMATCHET_JIRA_ISSUE_MAPPING_PURE_H
