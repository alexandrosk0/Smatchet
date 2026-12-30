#ifndef SMATCHET_JIRA_ISSUE_BULK_MUTATION_H
#define SMATCHET_JIRA_ISSUE_BULK_MUTATION_H

// Private header of JiraIssueBulkMutation.cpp. The bulk edit is a free function, so a loopback test can shorten the
// waits.

#include "Tracker/TrackerBulkEditTypes.h"
#include "TrackerFieldSchema.h"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <functional>
#include <string>
#include <vector>

struct TrackerConfig;

namespace smatchet {
namespace jira {

/// One site with one account: the whole bulk edit, its status requests and its read-back use the same one.
struct JiraBulkSite {
    std::string Base;
    cpr::Header Headers;
    std::string Key;     ///< names the site and the account
    std::string TaskKey; ///< names the site in JiraBulkTaskMemory: a task also overwrites what another account saved
};
JiraBulkSite MakeJiraBulkSite(const TrackerConfig& cfg);

struct JiraBulkTiming {
    std::vector<long> PollDelaysMs = {500, 1000, 2000}; ///< the last one repeats
    long StallLimitMs = 60000;                          ///< give up following a task without progress for this long
    long FollowLimitMs = 135000;                        ///< and in any case after this long
    std::vector<long> RereadDelaysMs = {2000, 5000, 10000};
    long ReadBackLimitMs = 45000; ///< both limits end a request that is under way: at most 3 minutes together
    /// How long a write whose answer was lost holds its cells back: there is no task to ask about.
    long LostAnswerHoldMs = 180000;
};

struct JiraBulkOutcome {
    std::vector<TrackerBulkRowResult> Rows; ///< exactly one per id, in order
    bool BulkRefused = false;               ///< this account may not use bulk edits here (403, or no such endpoint)
};

/// Writes `payload` (the payload of a single save) to every issue with one bulk edit and follows its task. The write is
/// never sent twice, and it stays in JiraBulkTaskMemory from the moment it is sent until its task has ended
/// (LostAnswerHoldMs when Jira never named one). Worker threads only.
JiraBulkOutcome RunJiraBulkEdit(const JiraBulkSite& site, const TrackerField& field, const nlohmann::json& payload,
                                const std::vector<std::string>& issueIds, const std::function<bool()>& shouldStop,
                                const JiraBulkTiming& timing);

/// Ok unless a bulk edit that may still run writes one of `fieldIds` of this issue: sent now, the new value could be
/// overwritten by the older one. The error says that nothing was sent. It has WaitsForSetup unless Jira refused the
/// sign-in or could not be reached. Asks Jira only for a cell that is in JiraBulkTaskMemory. Worker threads only.
TrackerError CheckNoBulkEditRunning(const JiraBulkSite& site, const std::vector<std::string>& fieldIds,
                                    const std::string& issueIdOrKey, const std::function<bool()>& cancelled,
                                    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

} // namespace jira
} // namespace smatchet

#endif // SMATCHET_JIRA_ISSUE_BULK_MUTATION_H
