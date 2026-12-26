#ifndef SMATCHET_ISSUE_CREATE_PIPELINE_HELPERS_H
#define SMATCHET_ISSUE_CREATE_PIPELINE_HELPERS_H

#include "ITrackerIssueMutations.h"
#include "IssueDraft.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

/**
 * Pure-logic helpers extracted from IssueCreatePipeline.cpp so they can be unit-tested
 * without standing up an ITrackerBackend or LocalCacheManager: the update payload of a draft, and the
 * cache merge that runs after a successful PUT — no I/O, no network, no DB.
 *
 * The matching `.cpp` definitions live in IssueCreatePipelineHelpers.cpp.
 */
namespace IssueCreatePipelineHelpers {

/**
 * Overlay `draft` onto a copy of `existing`, but only for field ids that appear as keys in
 * `putFieldsSucceeded` (the inner Jira `fields` object that the PUT call accepted). Also
 * stamps `issueKey` onto the resulting ticket id, and writes draft IssueType / Parent onto
 * the cache row when set. Used by RunUpdateExisting to keep the cache row in sync with what
 * the server actually accepted, without touching fields the user didn't change.
 */
CachedTicket MergeDraftIntoCachedTicketForUpdate(const CachedTicket& existing, const IssueDraft& draft,
                                                 const std::string& issueKey, const nlohmann::json& putFieldsSucceeded);

/**
 * The update of an existing issue for a tracker whose UpdateIssueFields takes several BuildFieldPayload results merged
 * into one object. Only values the draft sets are included, `status` too. A field the tracker cannot edit, or a parent,
 * is refused instead of dropped; server-managed columns (created, updated) and an issue type are left out.
 */
Result<nlohmann::json, TrackerError> BuildUpdatePayloadFromFields(ITrackerIssueMutations& client,
                                                                  const IssueDraft& draft,
                                                                  const std::vector<TrackerField>& catalog);

} // namespace IssueCreatePipelineHelpers

#endif
