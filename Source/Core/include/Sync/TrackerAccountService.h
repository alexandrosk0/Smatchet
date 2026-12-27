#pragma once

// TrackerAccountService — asks Linear once per API key whose key it is and remembers the answer in the settings, so
// that a queued write is only sent to the workspace, and as the user, it was written for
// (plan linear-account-identity). The other trackers name their site in the settings and are never asked.

#include "ITrackerConnectivity.h"

#include <cstdint>
#include <mutex>
#include <string>

class ITrackerBackendFactory;
struct TrackerConfig;

namespace smatchet {
namespace sync {

enum class AccountIdentification {
    Known,       ///< nothing to ask: another tracker, no API key, or the account is in the settings
    Unreachable, ///< no answer; ask again later
    Refused,     ///< Linear answered, but did not name the account
};

/// Whether the key in `cfg` still has to be identified. No I/O; any thread.
bool NeedsAccountIdentification(const TrackerConfig& cfg);

/// Saves the account a reachability check with the key in `cfg` named. False when it named none. Blocking file write.
bool RememberTrackerAccount(const TrackerConfig& cfg, const TrackerAccountIdentity& account);

class TrackerAccountService {
  public:
    TrackerAccountService() = default;
    TrackerAccountService(const TrackerAccountService&) = delete;
    TrackerAccountService& operator=(const TrackerAccountService&) = delete;

    /// Worker only: a file read and at most one network request. Panes that ask about one key at the same time share
    /// the request. `cfg.LinearAccounts` becomes the saved list, the new account included; nothing else changes.
    AccountIdentification Identify(TrackerConfig& cfg, ITrackerBackendFactory& factory);

  private:
    AccountIdentification Ask(const TrackerConfig& cfg, ITrackerBackendFactory& factory);

    std::mutex askMutex_; ///< held during the request
    std::mutex lastMutex_;
    // The last request, guarded by lastMutex_. `lastNumber_` tells a caller that waited for one that it finished
    // meanwhile.
    std::uint64_t lastNumber_ = 0;
    std::string lastKeyHash_;
    std::string lastHost_;
    AccountIdentification lastResult_ = AccountIdentification::Unreachable;
};

} // namespace sync
} // namespace smatchet
