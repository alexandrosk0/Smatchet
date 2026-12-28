#ifndef SMATCHET_GITHUB_HISTORY_PURE_H
#define SMATCHET_GITHUB_HISTORY_PURE_H

// Pure JSON -> TrackerFieldChange mapping for the timeline of a GitHub issue or pull request.

#include "TrackerFieldChange.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace github {

constexpr std::size_t kMaxGitHubHistoryEntries = 25; // read of one issue, the latest ones

/// The GraphQL selection FieldChangesFromGitHubTimeline reads. A GitHub Enterprise server without sub-issues does not
/// know the parent events, and a pull request has no parent.
std::string GitHubTimelineSelection(bool pullRequest, bool withParent);

/// The changes in `issue.timelineItems.nodes`, with the field ids and the wording of the grid. A person or issue GitHub
/// no longer shows is named "unavailable". Labels and assignees are recorded one by one, as "+ui" and "-ui". Texts are
/// cut to 1,000 bytes, and entries after the first kMaxGitHubHistoryEntries are not read.
std::vector<TrackerFieldChange> FieldChangesFromGitHubTimeline(const nlohmann::json& issue,
                                                               const std::string& issueKey);

} // namespace github
} // namespace smatchet

#endif // SMATCHET_GITHUB_HISTORY_PURE_H
