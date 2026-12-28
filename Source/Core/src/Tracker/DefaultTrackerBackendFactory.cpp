#include "DefaultTrackerBackendFactory.h"

#include "ConfigManager.h"
#include "GitHubClient.h"
#include "ITrackerBackend.h"
#include "JiraClient.h"
#include "LinearClient.h"
#include "Logger.h"
#include "PlaneClient.h"
#include "StringUtil.h"
#include "Tracker/TrackerHttpPure.h"

namespace {

// The clients send a base address given as http://, or without a scheme, to https:// instead unless it is this machine,
// so the credential never travels unencrypted. A self-hosted tracker that only answers on http:// then fails with a TLS
// error; this line in the log is what says why.
void WarnIfCleartextBase(const char* tracker, const std::string& configuredBase) {
    if (TrackerHttpPure::ShouldUpgradeCleartextBase(configuredBase)) {
        LOG_WARN("%s: the configured address does not start with https:// and is not this machine. Requests go to "
                 "https:// on the same host and port instead; change the address to https://.",
                 tracker);
    }
}

} // namespace

std::unique_ptr<ITrackerBackend> DefaultTrackerBackendFactory::Create(const std::string& trackerType,
                                                                      const TrackerConfig& cfg) {
    // Case-insensitive match against the four shipped backends. Anything we don't recognise
    // falls back to Jira so existing configs with stale / empty TrackerType values keep
    // booting (this matches the pre-factory behaviour where `Initialize` defaulted to
    // Jira via the `else` branch).
    const std::string lower = ToLowerAsciiCopy(trackerType);
    if (lower == "plane") {
        WarnIfCleartextBase("Plane", cfg.PlaneUrl);
        // Bound to the caller's workspace: a queued write never follows a change of it (#2922).
        return std::make_unique<PlaneClient>(cfg);
    }
    if (lower == "github") {
        // docs/plans/shipped/github-tracker-backend.md — GitHub as third tracker.
        // Built from the CALLER's live cfg, never a ConfigManager::Load() disk re-read —
        // the prefs "Save & Sync" path reaches here while the debounced config save is
        // still pending, so a disk read would latch a stale/empty PAT (issue #979).
        WarnIfCleartextBase("GitHub", cfg.GitHubBaseUrl);
        // Bound to the caller's server: a write never follows a change of it (#3444).
        return std::make_unique<GitHubClient>(cfg);
    }
    if (lower == "linear") {
        // Slice 1 of docs/plans/linear-tracker-backend.md — Linear as fourth tracker.
        // Same #979 live-cfg contract as GitHub: build from the caller's in-memory config,
        // never a disk re-read that races the debounced prefs save.
        WarnIfCleartextBase("Linear", cfg.LinearBaseUrl);
        // Bound to the caller's team: a queued create never follows a change of it (#2922).
        return std::make_unique<LinearClient>(cfg);
    }
    // Bound to the caller's live site, so a write still in flight when the active site changes stays on it (#2734).
    return std::make_unique<JiraClient>(cfg);
}
