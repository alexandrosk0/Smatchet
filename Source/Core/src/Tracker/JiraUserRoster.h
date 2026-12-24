#pragma once

#include "Tracker/TrackerFieldSchema.h"
#include "TrackerError.h"

#include <string>
#include <vector>

struct TrackerConfig;

namespace smatchet {
namespace jira {

/// Body of JiraClient::FetchUsers. `outFailure` carries the kind of a failed request, so the field catalog can tell a
/// roster it may get later from one it may never read; it is Ok for every other failure.
bool FetchUserRoster(const TrackerConfig& cfg, std::vector<TrackerUser>& outUsers, std::string& outError,
                     TrackerError& outFailure);

} // namespace jira
} // namespace smatchet
