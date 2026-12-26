#include "LinearIssueBatchMutation.h"

#include "LinearClient.h"
#include "LinearIssueSearch.h" // PostLinearGraphQl
#include "LinearMutationPure.h"
#include "Logger.h"
#include "Tracker/LinearBatchPure.h"
#include "Tracker/TrackerBulkEditWait.h"

#include <algorithm>
#include <cstddef>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// One value for many issues (docs/plans/bulk-edit-one-request.md): one lookup of the UUIDs, then one issueBatchUpdate.
// Linear's answer names the issues it updated, and only those count as saved.

namespace smatchet {
namespace linear {

namespace {

struct BatchRows {
    std::vector<TrackerBulkRowResult> Results;
    std::vector<std::string> Uuids; // per row; empty when the row is not part of the write
};

void SetRow(TrackerBulkRowResult& row, TrackerBulkRowState state, const TrackerError& error) {
    row.State = state;
    row.Error = error;
}

void SetSentRows(BatchRows& rows, TrackerBulkRowState state, const TrackerError& error) {
    for (std::size_t i = 0; i < rows.Results.size(); ++i) {
        if (!rows.Uuids[i].empty()) {
            SetRow(rows.Results[i], state, error);
        }
    }
}

std::vector<std::string> UniqueSentUuids(const BatchRows& rows) {
    std::vector<std::string> unique;
    std::unordered_set<std::string> seen;
    for (const std::string& uuid : rows.Uuids) {
        if (!uuid.empty() && seen.insert(uuid).second) {
            unique.push_back(uuid);
        }
    }
    return unique;
}

// Fills `rows.Uuids`. A key that the lookup does not find stays NotApplied: a single save resolves it through
// `issue(id:)`, which may still know an archived or moved issue.
void ResolveUuids(const LinearRequestAuth& auth, BatchRows& rows) {
    std::vector<ParsedLinearIssueKey> keys;
    for (TrackerBulkRowResult& row : rows.Results) {
        ParsedLinearIssueKey key;
        if (ParseLinearIssueKey(row.IssueId, key)) {
            keys.push_back(key);
        }
        TrackerError notFound = TrackerErrorNotFound("Linear issue '" + row.IssueId + "' not found", 0);
        notFound.RequestNotSent = true;
        SetRow(row, TrackerBulkRowState::NotApplied, notFound);
    }
    if (keys.empty()) {
        return;
    }
    const Result<nlohmann::json, TrackerError> answer =
        PostLinearGraphQl(auth.ApiUrl, auth.ApiKey, IssueBatchLookupDocument(), BuildIssueBatchLookupVariables(keys));
    const nlohmann::json* nodes = answer ? FindIssueNodes(answer.value()) : nullptr;
    if (nodes == nullptr) {
        TrackerError error = answer ? TrackerErrorParse("Linear's issue lookup is unreadable") : answer.error();
        error.RequestNotSent = true; // the write was not sent; the kind says whether waiting can help
        LOG_ERROR("LinearClient::BulkUpdateField: issue lookup failed — %s", error.Detail.c_str());
        for (TrackerBulkRowResult& row : rows.Results) {
            row.Error = error;
        }
        return;
    }
    const std::unordered_map<std::string, std::string> uuids = MapIdentifiersToUuids(*nodes);
    for (std::size_t i = 0; i < rows.Results.size(); ++i) {
        const auto found = uuids.find(rows.Results[i].IssueId);
        if (found != uuids.end()) {
            rows.Uuids[i] = found->second;
        }
    }
}

void MarkApplied(BatchRows& rows, const std::vector<std::string>& uuids) {
    const std::unordered_set<std::string> applied(uuids.begin(), uuids.end());
    for (std::size_t i = 0; i < rows.Results.size(); ++i) {
        if (!rows.Uuids[i].empty() && applied.count(rows.Uuids[i]) != 0) {
            SetRow(rows.Results[i], TrackerBulkRowState::Applied, TrackerError::Ok());
        }
    }
}

bool HasUnknownRow(const BatchRows& rows) {
    return std::any_of(rows.Results.begin(), rows.Results.end(),
                       [](const TrackerBulkRowResult& row) { return row.State == TrackerBulkRowState::Unknown; });
}

// The answer to the write is missing for some rows. A row that shows our value counts as saved. Any other row stays
// Unknown, because Linear may still be applying the write.
void ReadBackUnknownRows(const LinearRequestAuth& auth, const nlohmann::json& input, BatchRows& rows,
                         const std::function<bool()>& shouldStop, const std::vector<long>& delaysMs) {
    const std::string document = IssueBatchValuesDocument(input);
    if (document.empty()) {
        return;
    }
    const nlohmann::json variables = BuildIssueBatchValuesVariables(UniqueSentUuids(rows));
    for (const long delayMs : delaysMs) {
        if (!HasUnknownRow(rows) || !tracker::WaitUnlessStopped(delayMs, shouldStop)) {
            return;
        }
        const Result<nlohmann::json, TrackerError> answer =
            PostLinearGraphQl(auth.ApiUrl, auth.ApiKey, document, variables);
        const nlohmann::json* nodes = answer ? FindIssueNodes(answer.value()) : nullptr;
        if (nodes == nullptr) {
            LOG_WARN("LinearClient::BulkUpdateField: could not read the issues back — %s",
                     answer ? "unreadable answer" : answer.error().Detail.c_str());
            continue;
        }
        std::vector<std::string> landed;
        for (const nlohmann::json& node : *nodes) {
            if (IssueNodeHoldsInput(node, input)) {
                landed.push_back(StringOrEmpty(node, "id"));
            }
        }
        MarkApplied(rows, landed);
    }
}

// Sends the write once and sets every sent row to Applied, NotApplied or Unknown.
void SendBatch(const LinearRequestAuth& auth, const nlohmann::json& input, BatchRows& rows) {
    const char* const mutation = "issueBatchUpdate";
    nlohmann::json variables = nlohmann::json::object();
    variables["ids"] = UniqueSentUuids(rows);
    variables["input"] = input;
    nlohmann::json refused;
    const Result<nlohmann::json, TrackerError> answer =
        PostLinearGraphQl(auth.ApiUrl, auth.ApiKey, IssueBatchUpdateMutationDocument(), variables, &refused);
    if (!answer) {
        const TrackerError& error = answer.error();
        LOG_ERROR("LinearClient::BulkUpdateField: %s failed — %s", mutation, error.Detail.c_str());
        const bool notApplied = error.ProvablyNotApplied() && !LinearErrorFollowsMutation(refused, mutation);
        SetSentRows(rows, notApplied ? TrackerBulkRowState::NotApplied : TrackerBulkRowState::Unknown, error);
        return;
    }
    if (!HasMutationPayload(answer.value(), mutation)) {
        SetSentRows(rows, TrackerBulkRowState::Unknown,
                    TrackerErrorParse("Linear's answer does not say whether issueBatchUpdate ran"));
        return;
    }
    nlohmann::json unusedIssue;
    if (!ParseMutationSucceeded(answer.value(), mutation, unusedIssue)) {
        SetSentRows(rows, TrackerBulkRowState::NotApplied,
                    TrackerErrorInvalidRequest("Linear issueBatchUpdate returned success=false"));
        return;
    }
    SetSentRows(rows, TrackerBulkRowState::Unknown, TrackerErrorParse("Linear's answer does not list this issue"));
    MarkApplied(rows, ParseBatchUpdatedUuids(answer.value()));
}

} // namespace

std::vector<TrackerBulkRowResult> RunIssueBatchUpdate(const LinearRequestAuth& auth, const nlohmann::json& input,
                                                      const std::vector<std::string>& issueIds,
                                                      const std::function<bool()>& shouldStop,
                                                      const std::vector<long>& rereadDelaysMs) {
    const auto stopped = [&shouldStop]() { return shouldStop && shouldStop(); };
    if (stopped()) {
        return MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied, TrackerErrorCancelled());
    }
    if (issueIds.empty() || issueIds.size() > kIssueBatchMaxRows || !input.is_object() || input.empty()) {
        return MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied,
                                   TrackerErrorInvalidRequest("Linear takes 1 to 50 issues and a value per batch"));
    }
    BatchRows rows;
    rows.Results = MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied, TrackerError::Ok());
    rows.Uuids.resize(issueIds.size());
    ResolveUuids(auth, rows);
    if (UniqueSentUuids(rows).empty()) {
        return std::move(rows.Results);
    }
    if (stopped()) { // checked here because a cancel inside the POST could not be told from a lost answer
        SetSentRows(rows, TrackerBulkRowState::NotApplied, TrackerErrorCancelled());
        return std::move(rows.Results);
    }
    SendBatch(auth, input, rows);
    ReadBackUnknownRows(auth, input, rows, shouldStop, rereadDelaysMs);
    const auto applied = std::count_if(rows.Results.begin(), rows.Results.end(), [](const TrackerBulkRowResult& row) {
        return row.State == TrackerBulkRowState::Applied;
    });
    LOG_INFO("LinearClient::BulkUpdateField: %zu issues in one request, %zu confirmed", issueIds.size(),
             static_cast<std::size_t>(applied));
    return std::move(rows.Results);
}

} // namespace linear
} // namespace smatchet

TrackerBulkLimits LinearClient::BulkFieldEditLimits(const TrackerField& field,
                                                    const std::vector<std::string>& values) const {
    TrackerBulkLimits limits;
    // A description is long text that merges per issue, so it stays a single save.
    if (field.Id != "description" && smatchet::linear::BuildIssueUpdateInput(field, values)) {
        limits.MinRows = 2;
        limits.MaxRows = smatchet::linear::kIssueBatchMaxRows;
    }
    return limits;
}

std::vector<TrackerBulkRowResult> LinearClient::BulkUpdateField(const TrackerField& /*field*/,
                                                                const std::vector<std::string>& /*values*/,
                                                                const nlohmann::json& payload,
                                                                const std::vector<std::string>& issueIds,
                                                                const std::function<bool()>& shouldStop) {
    const smatchet::linear::LinearRequestAuth auth = ResolveAuth(nullptr);
    if (auth.ApiKey.empty()) {
        return MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied,
                                   TrackerErrorAuth("Linear API key not configured (set Preferences > Tracker > "
                                                    "Backend & credentials > API Key)"));
    }
    return smatchet::linear::RunIssueBatchUpdate(auth, smatchet::linear::ToIssueUpdateInput(payload), issueIds,
                                                 shouldStop, {2000, 5000, 10000});
}
