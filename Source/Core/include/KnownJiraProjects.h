#pragma once

// KnownJiraProjects — which configured Jira site is known to have which project (work item 02, spec B6.3, design
// C10.3). A bare issue key such as `BLOOP-109` names no host, so the link gesture asks this unit which of the user's
// own sites has project `BLOOP`. It reads only what Smatchet already holds, per site: (a) the project list the
// project picker last saved, (b) the project part of the cached ticket ids; and, for the ACTIVE site only, online,
// when the text is a list of keys only (spec B6.3 c), one live project list through the picker's own call, which
// saves the list for next time. Offline nothing is requested.
//
// Worker-only: it reads the lookup cache and the ticket cache and may wait on the tracker. The UI thread starts it
// on a background task and polls `Job::Done`. Never throws. The answer holds only the asked-for projects, so its
// size is bounded by the number of keys the text held (at most jira_links::kMaxBareKeys).

#include "Tracker/JiraLinkGesturePure.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class ILookupCache;
class ISyncCache;
class ITrackerConnectivity;

namespace smatchet {
namespace known_projects {

struct SiteRef {
    std::string Authority;       ///< jira_links::ConfiguredSiteAuthority of the row
    std::string CacheBackendKey; ///< cache_keys::JiraSiteCacheKey for the row ("" reads nothing for it)
    bool Active = false;         ///< the active row: the only one a live list may be asked for
};

struct Request {
    std::vector<SiteRef> Sites;
    std::vector<std::string> Projects; ///< asked-for project keys, upper case; empty asks nothing
    std::shared_ptr<ILookupCache> Lookups;
    std::shared_ptr<ISyncCache> Tickets;
    bool Offline = false;
    /// The live list may be asked (keys-only text, a Jira pane focused). Needs `LiveConnectivity` and no `Offline`.
    bool AllowLive = false;
    /// The focused Jira backend's connectivity and a handle that keeps its owner alive while the worker runs.
    ITrackerConnectivity* LiveConnectivity = nullptr;
    std::shared_ptr<void> LiveKeepAlive;
    std::int64_t LookupTtlSec = 0; ///< the saved project list's lifetime (0 always asks the tracker)
    /// Shared by every lookup of the process: at most one live project list is in flight, so repeated pastes cannot
    /// stack requests on the tracker. A lookup that finds it set skips its live list and reports an unchecked answer.
    std::shared_ptr<std::atomic<bool>> LiveInFlight;
    /// Asked on the worker just before the live list: true while the Jira client would still send to the active row's
    /// site (the client reads the saved configuration, which can change after the request was built). False skips the
    /// live list and reports an unchecked answer. Null means no check.
    std::function<bool()> LiveSiteCurrent;
};

/// The shared state of one lookup. Everything but the two atomics is written by the worker before `Done` is released
/// and read by the UI thread after it is acquired.
struct Job {
    std::atomic<bool> Done{false};
    std::atomic<bool> LiveAsked{false}; ///< a live project list was requested (the UI shows a cue after 0.3 s)
    std::vector<jira_links::SiteProjects> Sites;
    bool Offline = false;    ///< the request was made offline: a miss means "not known here", not "not found"
    bool ReadFailed = false; ///< a read or the live list failed, so a miss may not be a real "no"
};

/// Fills `job` from `request` and releases `Done` last, on every path (a throw included).
void Read(const Request& request, Job& job);

} // namespace known_projects
} // namespace smatchet
