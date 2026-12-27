#include "IssueCreatePipelineHelpers.h"

#include "StringUtil.h"
#include "TrackerFieldPayloadPure.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace IssueCreatePipelineHelpers {

Result<nlohmann::json, TrackerError> BuildUpdatePayloadFromFields(ITrackerIssueMutations& client,
                                                                  const IssueDraft& draft,
                                                                  const std::vector<TrackerField>& catalog) {
    using PayloadResult = Result<nlohmann::json, TrackerError>;
    if (!TrimCopy(draft.ParentKey).empty()) {
        return PayloadResult::Err(
            TrackerErrorInvalidRequest("The parent of an issue cannot be changed here for this tracker. Remove the "
                                       "parent and try again."));
    }
    nlohmann::json payload = nlohmann::json::object();
    for (const auto& entry : draft.FieldValues) {
        const std::string& id = entry.first;
        const auto listed =
            std::find_if(catalog.begin(), catalog.end(), [&id](const TrackerField& f) { return f.Id == id; });
        // `project` is where a new issue goes, except for a tracker that lists it as a field of the issue.
        const bool draftOnly =
            id.compare(0, 2, "__") == 0 || (IssueDraftHelpers::IsCreateSuppressedFieldId(id) && id != "status") ||
            (IssueDraftHelpers::IsSpecialDraftFieldId(id) && (id != "project" || listed == catalog.end()));
        if (id.empty() || draftOnly || TrimCopy(entry.second).empty()) {
            continue;
        }
        TrackerField unlisted;
        unlisted.Id = id;
        const TrackerField& field = listed != catalog.end() ? *listed : unlisted;
        const bool several = id == "labels" || field.IsArray;
        const PayloadResult value =
            client.BuildFieldPayload(field, several ? TrackerFieldPayloadPure::SplitCommaSeparatedTrimmed(entry.second)
                                                    : std::vector<std::string>{entry.second});
        if (!value) {
            return value;
        }
        payload.update(value.value());
    }
    return PayloadResult::Ok(std::move(payload));
}

CachedTicket MergeDraftIntoCachedTicketForUpdate(const CachedTicket& existing, const IssueDraft& draft,
                                                 const std::string& issueKey,
                                                 const nlohmann::json& putFieldsSucceeded) {
    CachedTicket t = existing;
    t.id = issueKey;
    if (putFieldsSucceeded.is_object()) {
        for (auto it = putFieldsSucceeded.begin(); it != putFieldsSucceeded.end(); ++it) {
            const std::string fieldId = it.key();
            const auto dit = draft.FieldValues.find(fieldId);
            if (dit != draft.FieldValues.end()) {
                t.fieldValues[fieldId] = dit->second;
            }
        }
    }
    if (!draft.IssueTypeName.empty()) {
        t.fieldValues["issuetype"] = draft.IssueTypeName;
    } else if (!draft.IssueTypeId.empty()) {
        t.fieldValues["issuetype"] = draft.IssueTypeId;
    }
    if (!draft.ParentKey.empty()) {
        t.fieldValues["parent"] = draft.ParentKey;
    }
    return t;
}

} // namespace IssueCreatePipelineHelpers
