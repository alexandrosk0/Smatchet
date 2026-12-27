#ifndef SMATCHET_LINEAR_HISTORY_PURE_H
#define SMATCHET_LINEAR_HISTORY_PURE_H

// Pure JSON -> TrackerFieldChange mapping for the history of a Linear issue.

#include "TrackerFieldChange.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <vector>

namespace smatchet {
namespace linear {

constexpr std::size_t kMaxLinearHistoryEntries = 25; // read of one issue, the latest first

/// The changes in `issue.history.nodes`, with the field ids and the wording of the grid. One entry can hold several.
/// A person, status or other record Linear no longer shows is named "unavailable", so that a change to it does not
/// read as a cleared field. An edit of the description is left out: Linear records it without its text. Texts are cut
/// to 1,000 bytes, and entries after the first kMaxLinearHistoryEntries are not read.
std::vector<TrackerFieldChange> FieldChangesFromLinearIssue(const nlohmann::json& issue);

} // namespace linear
} // namespace smatchet

#endif // SMATCHET_LINEAR_HISTORY_PURE_H
