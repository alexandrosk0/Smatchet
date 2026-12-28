#ifndef SMATCHET_GITHUB_PROJECTS_V2_H
#define SMATCHET_GITHUB_PROJECTS_V2_H

// Private header — cpr-bound orchestration for the GitHub Projects v2 field
// surface (docs/plans/shipped/github-projects-v2-fields.md). Lives next to its
// implementation like GitHubIssueSearch.h: only the GitHub client's .cpp files
// pick it up. The pure wire contract (documents, parsers,
// value builders) is in the public GitHubProjectsV2Pure.h; this layer only adds
// the GraphQL POSTs, pagination, and error classification.

#include "GitHubProjectsV2Pure.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace smatchet {
namespace github {

/// One GraphQL POST, its answer parsed within the bounded-JSON limits and every failure classified. `what` names the
/// call in errors and logs. `tolerateErrors` returns an answer that also lists errors (the dual org/user project query
/// has one by design); the caller then judges the data. `shouldCancel` ends it with a Cancelled error. With it,
/// a lost reply is sent again, so of the mutations only one that sets a state may use this. Used by GitHubPeople.cpp
/// too.
Result<nlohmann::json, TrackerError> RunGraphQlQuery(const std::string& baseUrl, const std::string& pat,
                                                     const char* document, const nlohmann::json& variables,
                                                     const char* what, bool tolerateErrors,
                                                     const std::function<bool()>& shouldCancel = nullptr);

/// Fetch the configured project's identity + representable custom fields.
/// One GraphQL round-trip. `owner` is cfg.GitHubOwner (org or user login);
/// `projectNumber` is cfg.GitHubProjectNumber. `shouldCancel` ends it with a Cancelled error.
Result<ProjectV2Catalog, TrackerError> FetchProjectV2Catalog(const std::string& baseUrl, const std::string& pat,
                                                             const std::string& owner, int projectNumber,
                                                             const std::function<bool()>& shouldCancel = nullptr);

/// Fetch every item's field values for the project, keyed by ticket key
/// ("owner/repo#N"). Paginated at 100/page with a 5-page soft cap (~500 items);
/// `outWarning` is set when the cap truncates. `catalogFields` maps field node
/// ids to the grid's "pv2.<slug>" ids. With `wantedKeys` the walk ends as soon as
/// all of them were found. `shouldCancel` ends it with a Cancelled error.
Result<std::map<std::string, std::vector<std::pair<std::string, std::string>>>, TrackerError>
FetchProjectV2ItemValues(const std::string& baseUrl, const std::string& pat, const std::string& projectNodeId,
                         const std::vector<TrackerField>& catalogFields, std::string* outWarning,
                         const std::vector<std::string>& wantedKeys = {},
                         const std::function<bool()>& shouldCancel = nullptr);

/// Resolve the project item id for one issue/PR. Ok("") when the issue is not
/// an item of the project (the caller surfaces a targeted error).
Result<std::string, TrackerError> ResolveProjectV2ItemId(const std::string& baseUrl, const std::string& pat,
                                                         const std::string& owner, const std::string& repo,
                                                         long long issueNumber, const std::string& projectNodeId);

/// Apply one field edit: `valueOrNull` non-null → updateProjectV2ItemFieldValue;
/// null → clearProjectV2ItemFieldValue. Returns Ok() on success.
TrackerError UpdateProjectV2FieldValue(const std::string& baseUrl, const std::string& pat,
                                       const std::string& projectNodeId, const std::string& itemNodeId,
                                       const std::string& fieldNodeId, const nlohmann::json& valueOrNull);

} // namespace github
} // namespace smatchet

#endif // SMATCHET_GITHUB_PROJECTS_V2_H
