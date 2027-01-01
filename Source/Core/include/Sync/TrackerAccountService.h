#pragma once

// TrackerAccountService — asks Linear once per API key whose key it is and remembers the answer in the settings, so
// that a queued write is only sent to the workspace, and as the user, it was written for
// (plan linear-account-identity). The other trackers name their site in the settings and are never asked.

#include "ITrackerConnectivity.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

class ITrackerBackendFactory;
class LocalCacheManager;
struct CachedTicket;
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

/// Takes over what a connection check said about the key in `cfg`: an account not known yet, or the new address of a
/// renamed workspace, which the place of a view and the address of an issue are made of. Writes only then. Worker.
void NoteProbedAccount(const TrackerConfig& cfg, const TrackerAccountIdentity& account);

/// Gives the queued writes of the Linear team `cfg` names the cache key of its account, where that is proven: all of
/// them under an API key that is known to be this user's by now, and this user's field edits of an older version whose
/// issue's saved address names the workspace. The rest stay and wait. Nothing while the account is not known. Also
/// notes the account as the one used last (a settings write when another one was). Worker: a database write. Logs a
/// failure and returns the rows moved until then; the next sync tries again.
std::size_t AdoptProvenLinearWrites(LocalCacheManager& cache, const TrackerConfig& cfg);

/// Adds the rows an older version saved for the Linear team `cfg` names whose saved address proves they are of its
/// workspace, unless `rows` has them. `cacheKey` is the key `rows` were read with: nothing is added for any other key
/// than the one of `cfg`'s known account, nor once an API key of anybody else is known here, since the older rows do
/// not say who read them. Keeps the grid filled until the first sync saves rows under that key.
/// Worker: a database read, which may throw.
void AddProvenLinearRows(LocalCacheManager& cache, const TrackerConfig& cfg, const std::string& cacheKey,
                         std::vector<CachedTicket>& rows);

class TrackerAccountService {
  public:
    TrackerAccountService() = default;
    TrackerAccountService(const TrackerAccountService&) = delete;
    TrackerAccountService& operator=(const TrackerAccountService&) = delete;

    /// Worker only: a file read and at most one network request. Panes that ask about one key at the same time share
    /// the request. `cfg.LinearAccounts` becomes the saved list, the new account included; nothing else changes. A
    /// known account is noted as the one used last, which writes the file when another one was.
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
