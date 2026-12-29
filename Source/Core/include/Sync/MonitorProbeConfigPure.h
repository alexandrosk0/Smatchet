#pragma once

// MonitorProbeConfigPure - which tracker config one change-monitor cycle probes a pane with (docs/plans/active/
// delta-sync.md § Phases (phase 6)). Header-only, C++14, no I/O, so the choice is unit-testable without an
// AppController.

#include "Config/CacheBackendKeyPure.h" // TrackerCacheBackendKey: same site (and Jira account)
#include "Config/ConfigManager.h"       // TrackerConfig

#include <string>
#include <utility>

namespace smatchet {
namespace sync {

/// Copies the tracker secrets of `globalCfg` over `sessionCfg` when both have the same cache key (#2268): the same
/// site and, for Jira and Linear, the same account (their keys hash it); for Plane and GitHub the key names the site
/// and workspace / repository only. The Jira and Plane readers (and GitHub's
/// per-request auth) build their auth from the config of each request, and a session config keeps the secrets it was
/// latched with: without this, a token saved after a pane's last sync left that pane's probes failing with 401 until it
/// synced again. Copying is safe because a pane's config is the global one with its TrackerType overridden - there are
/// no per-pane credentials, so the global secret is the one the pane's next sync sends anyway. If per-pane credentials
/// are ever added, this check needs a real account identity. A pane on another site keeps its own secrets: the
/// global ones belong to the focused site and would pair that site's token with this one's host.
inline void RefreshSessionSecretsFromGlobal(const TrackerConfig& globalCfg, TrackerConfig& sessionCfg) {
    if (smatchet::cache_keys::TrackerCacheBackendKey(globalCfg) !=
        smatchet::cache_keys::TrackerCacheBackendKey(sessionCfg)) {
        return;
    }
    sessionCfg.Email = globalCfg.Email;
    sessionCfg.ApiToken = globalCfg.ApiToken;
    sessionCfg.PlaneApiKey = globalCfg.PlaneApiKey;
    sessionCfg.GitHubPat = globalCfg.GitHubPat;
    sessionCfg.LinearApiKey = globalCfg.LinearApiKey;
    sessionCfg.LinearAccounts = globalCfg.LinearAccounts; // says that the replaced API key is of the same user
}

/// The config a monitor cycle probes a pane with.
///
/// The pane's rows answer its latest sync session, so that session's config (`sessionCfg`) wins whole: its query (an
/// empty one is the backend's default query, not "unknown"), its repository or project (GitHubOwner / GitHubRepo, ...)
/// and its SelectedFields. Probing a pane with the focused pane's config instead ran its query against the focused
/// pane's repository, and the membership reconcile then dropped the pane's rows as "left the view". Only the monitor's
/// own settings - whether it runs, its interval and whether it may take the delta (roster) path - stay global: they are
/// read from `globalCfg`, and so are the secrets when `globalCfg` has the same cache key
/// (RefreshSessionSecretsFromGlobal). A pane without a session is not probed at all: nothing it shows answers a query,
/// and the focused pane's config would send the focused query through this pane's own tracker (#3023).
inline TrackerConfig ChooseMonitorProbeConfig(const TrackerConfig& globalCfg, TrackerConfig sessionCfg) {
    sessionCfg.TicketChangeMonitorEnabled = globalCfg.TicketChangeMonitorEnabled;
    sessionCfg.TicketChangeMonitorIntervalSec = globalCfg.TicketChangeMonitorIntervalSec;
    sessionCfg.DeltaSyncEnabled = globalCfg.DeltaSyncEnabled;
    RefreshSessionSecretsFromGlobal(globalCfg, sessionCfg);
    return sessionCfg; // a by-value parameter is moved out implicitly
}

} // namespace sync
} // namespace smatchet
