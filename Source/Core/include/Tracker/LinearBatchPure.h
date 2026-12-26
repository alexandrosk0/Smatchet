#ifndef SMATCHET_LINEAR_BATCH_PURE_H
#define SMATCHET_LINEAR_BATCH_PURE_H

// Pure (cpr-free) request builders and answer readers for Linear's issueBatchUpdate, used by
// LinearIssueBatchMutation.cpp. Every reader is safe on any JSON shape.

#include "LinearClientHelpers.h" // ParsedLinearIssueKey

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace smatchet {
namespace linear {

/// issueBatchUpdate takes 1 to 50 issues.
constexpr std::size_t kIssueBatchMaxRows = 50;

const char* IssueBatchLookupDocument();
const char* IssueBatchUpdateMutationDocument();

/// Reads back only what `input` (an IssueUpdateInput) sets. Empty when it sets something that cannot be compared.
std::string IssueBatchValuesDocument(const nlohmann::json& input);

/// `{filter, first}` for the issues with these keys / these UUIDs.
nlohmann::json BuildIssueBatchLookupVariables(const std::vector<ParsedLinearIssueKey>& keys);
nlohmann::json BuildIssueBatchValuesVariables(const std::vector<std::string>& uuids);

/// The `nodes` of an answer's `issues` object; null when it has none.
const nlohmann::json* FindIssueNodes(const nlohmann::json& issues);

/// Identifier ("ENG-123") to UUID of every node that has both.
std::unordered_map<std::string, std::string> MapIdentifiersToUuids(const nlohmann::json& nodes);

/// The UUIDs that the payload of an issueBatchUpdate lists as updated.
std::vector<std::string> ParseBatchUpdatedUuids(const nlohmann::json& payload);

/// True when `node` (from IssueBatchValuesDocument) holds every value of `input`. Labels are compared as a set.
bool IssueNodeHoldsInput(const nlohmann::json& node, const nlohmann::json& input);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_BATCH_PURE_H
