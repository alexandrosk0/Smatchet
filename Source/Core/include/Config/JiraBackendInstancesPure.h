#pragma once

#include "ConfigManager.h"

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace jira_backends {

/// Host used for equality / cache keys: scheme, path, port, and case stripped.
std::string NormalizeJiraHost(const std::string& domain);

bool HostsMatch(const std::string& a, const std::string& b);

/// Ensure JiraBackends[0] exists, seeded from Domain/Email/ApiToken when empty.
void EnsureHydrated(TrackerConfig& cfg);

/// After Load: `JiraBackends` currently holds JSON extras only. Prepend the first
/// instance from live Domain/Email/ApiToken. Does not overlay the active instance
/// onto live fields — call `ApplyActiveLiveFields` after env/CLI overrides.
void AdoptLoadedExtras(TrackerConfig& cfg);

/// When the first instance is active, copy live Domain/Email/ApiToken onto
/// JiraBackends[0] (Load-mutate-Save of those fields is the first site). Then
/// copy instance 0 onto the live fields so Save writes the first site at the
/// legacy top-level keys. Extra-active configs leave [0] unchanged so the extra
/// overlay does not leak into the first-instance keys.
void PrepareForPersist(TrackerConfig& cfg);

/// The token requests to `site` use: its own, or JiraBackends[0]'s when it has none. Empty when its own one is stored
/// but could not be decrypted.
const std::string& TokenFor(const TrackerConfig& cfg, const JiraBackendInstance& site);

/// Overlay Domain/Email/ApiToken with the active instance; an empty extra email
/// inherits from JiraBackends[0], and so does a token (TokenFor).
void ApplyActiveLiveFields(TrackerConfig& cfg);

/// Select an existing instance by host. Returns false when the host is unknown.
bool SelectActive(TrackerConfig& cfg, const std::string& domain);

/// Append an extra site. Empty/duplicate hosts return false.
bool AddExtra(TrackerConfig& cfg, const JiraBackendInstance& inst);

/// Remove JiraBackends[1 + extraIndex]. Falls back to instance 0 when the removed
/// row was active. extraIndex is 0-based among extras only.
bool RemoveExtraAt(TrackerConfig& cfg, std::size_t extraIndex);

/// Replace extras ([1+]) from `extras`. `previousHosts` (parallel to `extras`, optional) names the
/// host each submitted row had before the edit ("" for a row added in this edit), so the active
/// extra follows its own row: kept when renamed, instance 0 when its row was removed. Without it,
/// an active host still submitted stays active, and otherwise the active extra falls back to
/// instance 0. Returns false if any extra was rejected (empty or duplicate host). Does not overlay
/// live Domain (Preferences Test connection probes instance 0).
bool ReplaceExtras(TrackerConfig& cfg, const std::vector<JiraBackendInstance>& extras,
                   const std::vector<std::string>* previousHosts = nullptr);

const JiraBackendInstance* FindByHost(const TrackerConfig& cfg, const std::string& domain);

} // namespace jira_backends
} // namespace smatchet
