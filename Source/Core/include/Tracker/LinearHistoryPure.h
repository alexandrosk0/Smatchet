#ifndef SMATCHET_LINEAR_HISTORY_PURE_H
#define SMATCHET_LINEAR_HISTORY_PURE_H

// Pure mapping of the history of a Linear issue: to field changes, and to the activity of one person.

#include "ITrackerActivity.h"
#include "TrackerFieldChange.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace linear {

constexpr std::size_t kMaxLinearHistoryEntries = 25; // read of one issue, the latest first

/// The changes in `issue.history.nodes`, with the field ids and the wording of the grid. One entry can hold several.
/// A person, status or other record Linear no longer shows is named "unavailable", so that a change to it does not
/// read as a cleared field. An edit of the description is left out: Linear records it without its text. Texts are cut
/// to 1,000 bytes, and entries after the first kMaxLinearHistoryEntries are not read.
std::vector<TrackerFieldChange> FieldChangesFromLinearIssue(const nlohmann::json& issue);

/// The changes in `issue.history.nodes` that the person `accountId` made on the days `dayFrom` to `dayTo` (YYYY-MM-DD,
/// both included, empty for open), with the texts and limits above. People are told apart by id, never by name. A link
/// that does not lead to linear.app is left out.
std::vector<TrackerActivityEntry> ActivityFromLinearIssue(const nlohmann::json& issue, const std::string& accountId,
                                                          const std::string& dayFrom, const std::string& dayTo);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_HISTORY_PURE_H
