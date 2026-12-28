#ifndef SMATCHET_PLANE_HISTORY_PURE_H
#define SMATCHET_PLANE_HISTORY_PURE_H

// Plane's activity list of one work item -> TrackerFieldChange.

#include "PlaneIssueMappingPure.h"
#include "TrackerFieldChange.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace plane {

constexpr std::size_t kMaxPlaneHistoryEntries = 25; // read of one issue, the latest ones
constexpr std::size_t kMaxPlaneHistoryIssues = 20;  // one request each, so the rest is compared by row

/// The field changes in `activities`, the results of a work item's activity list, in its order. Each text is cut to
/// 1,000 bytes and entries after the first kMaxPlaneHistoryEntries are not read. An assignee or label is "+name" when
/// added and "-name" when removed, because Plane records each on its own. `users` turns the author's id into a name.
std::vector<TrackerFieldChange> FieldChangesFromPlaneActivities(const nlohmann::json& activities,
                                                                const std::string& issueKey,
                                                                const std::vector<UserDisplayLookup>& users);

} // namespace plane
} // namespace smatchet

#endif // SMATCHET_PLANE_HISTORY_PURE_H
