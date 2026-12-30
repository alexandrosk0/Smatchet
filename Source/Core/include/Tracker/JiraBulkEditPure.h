#ifndef SMATCHET_JIRA_BULK_EDIT_PURE_H
#define SMATCHET_JIRA_BULK_EDIT_PURE_H

// Pure (cpr-free) request builders and answer readers for Jira Cloud's bulk edit, used by JiraIssueBulkMutation.cpp.
// Every reader is safe on any JSON shape.

#include "TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace smatchet {
namespace jira {

/// Below this, one read, one write and at least one status request do not beat single saves.
constexpr std::size_t kBulkEditMinRows = 10;
/// Jira takes 1000 issues, subtasks included. Fewer leave room for those, and one lost answer leaves fewer rows open.
constexpr std::size_t kBulkEditMaxRows = 200;
/// The issues that one `issue/bulkfetch` returns for any field.
constexpr std::size_t kBulkFetchMaxIssues = 100;

/// `editedFieldsInput` for the payload of a single save (`{field.Id: value}`). Null when this field or value has no
/// bulk form here: a cleared value, a value without the id that Jira asks for, or a field kind that is not listed.
nlohmann::json BuildBulkFieldInput(const TrackerField& field, const nlohmann::json& payload);

/// Body of `POST /bulk/issues/fields`.
nlohmann::json BuildBulkEditBody(const std::string& fieldId, const nlohmann::json& fieldInput,
                                 const std::vector<std::string>& issueIds);

/// Body of `POST /issue/bulkfetch` for one field.
nlohmann::json BuildBulkFetchBody(const std::vector<std::string>& idsOrKeys, const std::string& fieldId);

/// Key and id of every issue in a bulkfetch answer, each mapped to the id.
std::unordered_map<std::string, std::string> MapIssueKeysToIds(const nlohmann::json& answer);

/// The id of one issue of a bulkfetch answer; empty when it has none.
std::string ReadIssueId(const nlohmann::json& issue);

enum class BulkValueMatch : std::uint8_t {
    Holds,
    Differs,
    Unreadable, ///< the answer has no value for this field, so it says nothing
};

/// Compares the field in one issue of a bulkfetch answer with the payload of the save. Lists are compared as sets.
BulkValueMatch CompareIssueValue(const nlohmann::json& issue, const std::string& fieldId,
                                 const nlohmann::json& payload);

/// The id of the task that a bulk edit started; empty when the answer has none.
std::string ParseBulkTaskId(const nlohmann::json& answer);

/// `GET /bulk/queue/{taskId}`.
struct BulkTaskProgress {
    std::string Status; ///< empty when the answer is unreadable
    long long Percent = 0;
    bool Ended = false; ///< Jira writes nothing more for this task
    std::unordered_set<std::string> ProcessedIds;
    std::unordered_map<std::string, std::string> FailedReasons; ///< by issue id
};
BulkTaskProgress ParseBulkTaskProgress(const nlohmann::json& answer);

} // namespace jira
} // namespace smatchet

#endif // SMATCHET_JIRA_BULK_EDIT_PURE_H
