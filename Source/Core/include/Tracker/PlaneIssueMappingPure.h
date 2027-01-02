#ifndef SMATCHET_PLANE_ISSUE_MAPPING_PURE_H
#define SMATCHET_PLANE_ISSUE_MAPPING_PURE_H

// Slice 2 of docs/plans/shipped/autonomous-debugging-no-creds.md — pure-logic JSON →
// CachedTicket mapping helpers extracted out of PlaneIssueSearch.cpp (which
// pulls cpr) so the doctest rig can exercise them without HTTP. Mirrors the
// GitHub backend's split (`GitHubIssueSearchMapping.{h,cpp}`).
// Surfaces:
//   - MapPlaneWorkItemJsonToCachedTicket: maps a single Plane `/work-items`
//     list entry to a CachedTicket. Honours the same Plane shape branches the
//     production fetcher does (state_detail/state/state, assignees+assignee_details,
//     cycle_details/cycle, label_details/labels, type_detail/type), preserves
//     description_html via fieldRichValues["description"], and synthesises the
//     visual `<identifier>-<sequence>` key.
//   - MapPlaneWorkItemsArrayToCachedTickets: applies the per-issue mapper to
//     each element of a `results` array, optionally returning a `key → uuid`
//     map for the caller's keyToId cache. Silently skips items that throw
//     during mapping (parity with the production fetcher's per-issue try/catch).
//   - BuildPlaneAuthHeaders: pure-logic header building (x-api-key,
//     Accept/Content-Type) — mirror of `PlaneClient::BuildPlaneHeaders` so the
//     header shape is testable without instantiating a PlaneClient.
//   - NextPaginationCursor: reads `next_page_results` + `next_cursor` from a
//     Plane list payload and returns the next cursor (empty when no more
//     pages). Drives pagination tests without a live server.

#include "CachedTicketTypes.h"
#include "SmatchetResult.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

struct TrackerConfig;

namespace smatchet {
namespace plane {

/// Look up a user's display name by Plane account id. Production code threads
/// the same data through a `std::vector<TrackerUser>` — the mapper accepts the
/// same vector indirectly via an opaque pair list to avoid coupling the pure
/// header to the full TrackerUser shape.
struct UserDisplayLookup {
    std::string AccountId;
    std::string DisplayName;
};

/// Gives the identifier ("SMT") of the project with this id, or empty when this account sees no such project. False
/// when the projects could not be read, so that nothing is known about it.
using ProjectIdentifierLookup = std::function<bool(const std::string& projectId, std::string& outIdentifier)>;

/// Per-issue JSON → CachedTicket mapper. `projectIdentifier` is the Plane
/// project's short identifier (e.g. "SMT"); when empty, the synthesised key
/// falls back to `#<sequence_id>` then UUID. `users` resolves assignee account
/// ids that the payload didn't already expand via `assignee_details`. Throws
/// nlohmann::json::exception on malformed input — the array variant catches.
/// `parent` becomes the parent's key: Plane does not send its title. The field is left out when the
/// answer has no parent field or `identifierOf` does not know the parent's project; it is empty when there is none.
/// `ParentNotRead` is set when that is because the projects could not be read.
CachedTicket MapPlaneWorkItemJsonToCachedTicket(const nlohmann::json& issue, const std::string& projectIdentifier,
                                                const std::vector<UserDisplayLookup>& users,
                                                const ProjectIdentifierLookup& identifierOf = {});

/// The id of the project `issue` is in: `project` is an id, or an object when the server expands it.
std::string PlaneProjectIdOf(const nlohmann::json& issue);

/// Batch wrapper around MapPlaneWorkItemJsonToCachedTicket. Skips items whose
/// mapping throws (production code logs via LOG_WARN; pure-logic helper stays
/// logger-free). When `outKeyToId` is non-null, fills it with the visual-key →
/// uuid associations for the caller's cache.
std::vector<CachedTicket> MapPlaneWorkItemsArrayToCachedTickets(
    const nlohmann::json& results, const std::string& projectIdentifier, const std::vector<UserDisplayLookup>& users,
    std::unordered_map<std::string, std::string>* outKeyToId, const ProjectIdentifierLookup& identifierOf = {});

/// The visual key Plane work items are shown under: `<projectIdentifier>-<sequenceId>` when both are
/// known, `#<sequenceId>` with the sequence only, else `uuid`. The one rule for every Plane surface
/// (search mapping, create response, activity feed), so a key never differs between them.
std::string PlaneVisualIssueKey(const std::string& projectIdentifier, const std::string& sequenceId,
                                const std::string& uuid);

/// Pure-logic header builder. Mirrors `PlaneClient::BuildPlaneHeaders` so the
/// header shape is testable without instantiating a PlaneClient (which would
/// pull a recursive_mutex into the test rig).
std::unordered_map<std::string, std::string> BuildPlaneAuthHeaders(const std::string& planeApiKey);

/// Returns the next cursor token (empty when no more pages or when the payload
/// signals end-of-list). Reads both `next_page_results` (bool) and
/// `next_cursor` (string) from a Plane list-endpoint payload.
std::string NextPaginationCursor(const nlohmann::json& listPayload);

/// True when a Plane list payload says that no page follows it: `next_page_results` is false, or the payload is a plain
/// array, which has no pages. An object that does not say so may be cut short, so the list it ends is not complete.
bool SaysNoPageFollows(const nlohmann::json& listPayload);

/// Pull a `key` string member from a Plane structured-query JSON blob (mirror of
/// the production `ExtractProjectFromPlaneQuery`). "" sentinel covers "no key
/// member" and "malformed JSON" — callers treat empty as "no key clause".
std::string ExtractKeyFromPlaneQuery(const std::string& planeQueryJson);

/// Inverse of `ExtractKeyFromPlaneQuery`: the structured query that lists one issue. Its project is the one the key
/// names, which can differ from the view's; the project lookup accepts an identifier as well as a UUID. Empty for a
/// key that names no project (a bare UUID).
std::string BuildPlaneIssueKeyQuery(const std::string& issueKey);

/// BACKLOG_CODE_REVIEW.md §B4-v2 — build the comma-joined `sequence_id__in` value
/// for Plane's work-items list filter from a set of requested issue keys.
/// Each visual key is `<identifier>-<sequence_id>` (e.g. `SMT-123`); the numeric
/// suffix after the LAST `-` is the Plane `sequence_id`. Only keys whose suffix is
/// a run of ASCII digits contribute. If ANY key fails to parse (a bare UUID, a
/// malformed key, an empty token), the whole filter is abandoned — returns "" so
/// the caller falls back to the unfiltered early-exit sweep and never silently
/// drops the unparseable key from the result set (correctness over speed).
/// Duplicate sequence_ids are de-duplicated; output order follows first-seen input
/// order (stable, so the URL is deterministic for a given key set). Empty input
/// returns "".
std::string BuildPlaneSequenceIdInFilter(const std::vector<std::string>& issueKeys);

/// True for the canonical 8-4-4-4-12 hex form Plane uses for every id.
bool LooksLikePlaneUuid(const std::string& s);

/// The `<identifier>` of a visual key such as `SMT-123`; empty when `key` is not one (a UUID, `#12`, free text).
std::string PlaneProjectIdentifierOfKey(const std::string& key);

/// A person's name as Smatchet stores and shows it: commas become spaces, because several assignees are stored in
/// one text joined with ", ". The member list and the issue mapping both use it, so the two always match.
std::string PlanePersonLabel(const std::string& displayName);

/// The `noun` of ResolvePlaneIds for people.
constexpr const char* kPlaneMemberNoun = "member";

/// The ids behind `values`, each an id, a name from `known`, or several of either joined with commas. Duplicates
/// are dropped and the order is kept. A value that names nothing in `known`, or several entries, is an error (the
/// write must not go out without that person); with an empty `known` there is nothing to check against, so values
/// pass through and Plane decides. `noun` names the kind in the message (kPlaneMemberNoun, "label"); a message about
/// members names nobody, because it is kept in the audit trail.
Result<std::vector<std::string>> ResolvePlaneIds(const std::vector<std::string>& values,
                                                 const std::vector<UserDisplayLookup>& known, const char* noun);

/// Plane's priorities, in the order they are offered.
const std::vector<std::string>& PlanePriorities();

/// `raw` as Plane spells it; an empty text is "none". An error names the five valid values.
Result<std::string> NormalizePlanePriority(const std::string& raw);

/// The body Plane takes for `fields`. An `assignee` entry (a comma-joined id text, one id as queued by older
/// versions, null, or a list) becomes the `assignees` list, and an empty or null priority becomes "none". The
/// queue keeps `assignee` as a text under the field's own id, so the conflict dialog can show and re-use it.
nlohmann::json ToPlaneWireFields(const nlohmann::json& fields);

} // namespace plane
} // namespace smatchet

#endif // SMATCHET_PLANE_ISSUE_MAPPING_PURE_H
