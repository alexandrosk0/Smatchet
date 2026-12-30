#pragma once

// BulkImportStatusPure — the Status column of Bulk Import as data (pure: no ImGui, test-linkable). A row is
// waiting to be sent ("queued", "waiting for cache…", "submitting..."); done — created / updated ("ok KEY"),
// skipped, saved to the offline queue because the tracker could not be reached ("queued offline #<id>",
// Quality Pillar 6), or sent with its outcome unknown ("outcome unknown: …", it may have been created).
// Any other text is a failed or stopped row.

#include "Tracker/IssueCreatePipeline.h" // IssueCreateResult

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace ui {
namespace bulkimport {

constexpr const char* kQueuedStatus = "queued"; ///< waiting to be sent — not the offline queue
constexpr const char* kWaitingForCacheStatus = "waiting for cache\xE2\x80\xA6";
constexpr const char* kSubmittingStatus = "submitting...";
constexpr const char* kQueuedOfflinePrefix = "queued offline #";
constexpr const char* kUnknownOutcomePrefix = "outcome unknown: ";

/// The status of a row saved to the offline queue as row `queueId`. `why` says what it waits for when that is not the
/// tracker's answer; null otherwise.
inline std::string QueuedOfflineStatus(std::int64_t queueId, const char* why = nullptr) {
    return kQueuedOfflinePrefix + std::to_string(queueId) + (why != nullptr ? std::string(". ") + why : std::string());
}

/// The status of a created or updated row. It names the fields and files that did not reach the issue, so a re-run is
/// not trusted to fix them.
inline std::string DoneStatus(const IssueCreateResult& result) {
    return "ok " + result.IssueKey + (HasPartialFailure(result) ? " (" + PartialFailureSummary(result) + ")" : "");
}

/// True once a row has left the dispatch pipeline (done, failed, skipped, stopped or a parse error).
inline bool IsStatusTerminal(const std::string& status) {
    return !status.empty() && status != kQueuedStatus && status != kWaitingForCacheStatus &&
           status != kSubmittingStatus;
}

/// The status of a row whose create was sent but may or may not have been applied (its response was lost).
inline std::string UnknownOutcomeStatus(const std::string& detail) { return kUnknownOutcomePrefix + detail; }

/// True when a re-run must not send the row again: created / updated, skipped, saved to the offline queue
/// (the queue sends it on reconnect), or sent with an unknown outcome — sending either of the last two
/// again could create the issue twice. Editing the row makes it a new draft, which is sent normally.
inline bool IsStatusHandedOff(const std::string& status) {
    return status.rfind("ok", 0) == 0 || status.rfind("skipped", 0) == 0 ||
           status.rfind(kQueuedOfflinePrefix, 0) == 0 || status.rfind(kUnknownOutcomePrefix, 0) == 0;
}

/// Handed-off rows the current preview does not show, by serialized draft: their statuses come back when a later parse
/// brings the same draft again. Kept until the window closes.
using SetAsideHandoffs = std::map<std::string, std::deque<std::string>>;

/// Match completed handoffs by the entire serialized draft, independent of row order. Consume each
/// match once so adding an identical row still leaves that additional draft eligible for submission.
/// What the new parse does not match stays in `setAside`: a parse in the wrong format, or of another text,
/// must not make rows already created eligible again once the first text is back. `previousUpdates` names the previous
/// drafts that change an existing issue; those are not set aside: sending one again makes no duplicate, and it may be
/// meant (A, then B, then A to put the first value back).
inline std::vector<std::string> PreserveHandedOffStatuses(const std::vector<std::string>& previousDrafts,
                                                          const std::vector<std::string>& previousStatuses,
                                                          const std::vector<std::string>& previousUpdates,
                                                          const std::vector<std::string>& drafts,
                                                          SetAsideHandoffs& setAside) {
    for (std::size_t i = 0; i < previousDrafts.size() && i < previousStatuses.size(); ++i) {
        if (IsStatusHandedOff(previousStatuses[i])) {
            setAside[previousDrafts[i]].push_back(previousStatuses[i]);
        }
    }
    std::vector<std::string> statuses(drafts.size());
    for (std::size_t i = 0; i < drafts.size(); ++i) {
        const auto found = setAside.find(drafts[i]);
        if (found == setAside.end()) {
            continue;
        }
        statuses[i] = std::move(found->second.front());
        found->second.pop_front();
        if (found->second.empty()) {
            setAside.erase(found);
        }
    }
    for (const std::string& update : previousUpdates) {
        setAside.erase(update);
    }
    return statuses;
}

} // namespace bulkimport
} // namespace ui
} // namespace smatchet
