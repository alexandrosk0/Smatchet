#ifndef SMATCHET_LINEAR_ISSUE_BATCH_MUTATION_H
#define SMATCHET_LINEAR_ISSUE_BATCH_MUTATION_H

// Private header of LinearIssueBatchMutation.cpp. The batch is a free function, so a loopback test can shorten the
// waits before each re-read.

#include "LinearClientHelpers.h" // LinearRequestAuth
#include "Tracker/TrackerBulkEditTypes.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace smatchet {
namespace linear {

/// Sends `input` (an IssueUpdateInput) to every issue with one issueBatchUpdate, after one lookup of the UUIDs.
/// Exactly one result per id, in order. When the answer to the write is missing, the issues are read back after each of
/// `rereadDelaysMs`, with the same `auth`. The write is never sent twice. Worker threads only.
std::vector<TrackerBulkRowResult> RunIssueBatchUpdate(const LinearRequestAuth& auth, const nlohmann::json& input,
                                                      const std::vector<std::string>& issueIds,
                                                      const std::function<bool()>& shouldStop,
                                                      const std::vector<long>& rereadDelaysMs);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_ISSUE_BATCH_MUTATION_H
