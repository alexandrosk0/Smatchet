#pragma once

// CacheRecreateReportPure - the wording of a failed local-cache recreate, shared by the `cache.recreate`
// command and the Preferences "Delete and recreate" button. Header-only, C++14, no platform headers.
//
// The recreate can fail BEFORE it deleted anything (nothing changed) or AFTER (the cache files
// are gone but the fresh database could not be opened, or a -wal/-shm sidecar would not delete). Telling a user
// "was not recreated" in the second case is wrong: the cached rows and the queued offline edits are already lost.
//
// The recreate runs on a worker behind a "recreating" gate (AppController::StartRecreateLocalCacheDatabase), so its
// result arrives later as a CacheRecreateOutcome on the UI thread.

#include "Persistence/LocalCacheStatusPure.h"

#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {
namespace sync {

/// What a finished recreate did. `Wiped` is true as soon as any cache file was deleted, so it can be true even
/// when the recreate failed (a reopen failure, a sidecar that would not delete); `Error` is empty on success.
struct CacheRecreateOutcome {
    bool Ok = false;
    bool Wiped = false;
    std::string Error;
    /// Set with `Ok`: the new database is in place, but a file of the old one could not be deleted (it was moved
    /// aside and can still hold cached data). Empty when the wipe removed everything.
    std::string Warning;
    /// This outcome is of a repair, not a recreate: the damaged file is moved aside instead of deleted and the offline
    /// queues are carried over from the moved copy where they can be read. `Wiped` then means the damaged file was
    /// moved aside (so it is true even when the repair failed afterwards).
    bool Repaired = false;
    /// A repair only: how many queued rows were carried over, and which queue tables could not be copied whole.
    std::int64_t RecoveredRows = 0;
    std::vector<std::string> IncompleteTables;
    /// A repair only: where the damaged file now is (`<db>.corrupt-<ts>`), kept for the user to inspect or send on.
    std::string QuarantinedPath;
};

/// Why a recreate cannot start now ("" = it can): no database path is configured, the application is shutting
/// down, another recreate is already running, or the cache is not open on its durable file (a session-only run has
/// no file of its own to delete, and deleting the file the open just failed on could only lose more), or the open
/// file is an older one borrowed for this session (it belongs to the location it was left at: a wipe there would
/// take a copy another build still uses). A refusal changes nothing.
inline std::string CacheRecreateStartRefusal(bool dbPathEmpty, bool shuttingDown, bool alreadyRecreating,
                                             bool cacheNotOpen = false, bool cacheOpening = false,
                                             bool usingLegacyPath = false) {
    if (dbPathEmpty) {
        return "Local cache database path is not set.";
    }
    if (shuttingDown) {
        return "Application is shutting down.";
    }
    if (alreadyRecreating) {
        return "The local cache is already being recreated.";
    }
    if (cacheOpening) {
        return "The local cache is still opening. Try again in a moment.";
    }
    if (usingLegacyPath) {
        return "This session is using a cache file from an older location, so it cannot be recreated. Restart Smatchet "
               "to move it to the current location first.";
    }
    if (cacheNotOpen) {
        return "The local cache is not open on its database file, so it cannot be recreated. Restart Smatchet after "
               "fixing the cause.";
    }
    return std::string();
}

/// Why a REPAIR cannot start now ("" = it can): everything that refuses a recreate, plus a cache with no corruption
/// reported (a repair moves the file aside, so it is only for a file that failed). A refusal changes nothing.
inline std::string CacheRepairStartRefusal(bool dbPathEmpty, bool shuttingDown, bool alreadyRecreating,
                                           bool cacheNotOpen, bool cacheOpening, bool usingLegacyPath,
                                           bool corruptionReported) {
    const std::string common = CacheRecreateStartRefusal(dbPathEmpty, shuttingDown, alreadyRecreating, cacheNotOpen,
                                                         cacheOpening, usingLegacyPath);
    if (!common.empty()) {
        return common;
    }
    if (!corruptionReported) {
        return "No damage to the local cache has been reported, so there is nothing to repair.";
    }
    return std::string();
}

/// The failure text of a repair that did not finish. `moved`: the damaged file was already moved aside.
inline std::string DescribeCacheRepairFailure(bool moved, const std::string& detail) {
    if (!moved) {
        return "Local cache was not repaired: " + detail;
    }
    return "The damaged local cache was moved aside, but the new database could not be set up: " + detail;
}

/// The success text of a repair: how much of the queue came across, and what did not.
inline std::string DescribeCacheRepairSuccess(const CacheRecreateOutcome& outcome) {
    std::string text = "Local database repaired: " + std::to_string(outcome.RecoveredRows) +
                       " queued item(s) carried over; refreshing issues.";
    if (!outcome.IncompleteTables.empty()) {
        text += " Could not read part of: ";
        for (std::size_t i = 0; i < outcome.IncompleteTables.size(); ++i) {
            text += (i == 0 ? "" : ", ") + outcome.IncompleteTables[i];
        }
        text += ".";
    }
    return text;
}

/// `wiped`: whether any cache file was deleted before the failure. `detail`: the error text of the failed step.
inline std::string DescribeCacheRecreateFailure(bool wiped, const std::string& detail) {
    if (!wiped) {
        return "Local cache was not recreated: " + detail;
    }
    return "Local cache was wiped (cached issues and queued offline edits are gone) but the new database could not "
           "be set up: " +
           detail + " Run sync.full or restart to refill it.";
}

/// The failure text for a finished recreate; "" when it succeeded.
inline std::string DescribeCacheRecreateOutcome(const CacheRecreateOutcome& outcome) {
    if (outcome.Ok) {
        return std::string();
    }
    return outcome.Repaired ? DescribeCacheRepairFailure(outcome.Wiped, outcome.Error)
                            : DescribeCacheRecreateFailure(outcome.Wiped, outcome.Error);
}

/// Brings the recovery record of `status` (the "was damaged and has been rebuilt" line in Preferences) up to date with
/// a finished repair or recreate; returns whether `status` changed. A repair that finished records what it did, as a
/// corrupt-file rebuild at startup does, and the record stays until something replaces it (it is also stored in the
/// new file, so a later launch reads it back). A recreate that deleted the database clears it: the file the record
/// described is gone and the new, empty one has none (#2592); that holds even when the new database could not be
/// set up, since the next open starts from no file either. A recreate that deleted nothing, and a repair that did not
/// finish, leave it as it was. `nowSec` stamps a repair's record.
inline bool ApplyCacheRebuildToStatus(smatchet::persistence::LocalCacheStatus& status,
                                      const CacheRecreateOutcome& outcome, std::int64_t nowSec) {
    if (outcome.Repaired) {
        if (!outcome.Ok) {
            return false;
        }
        status.RepairSuggested = false;
        smatchet::persistence::LocalCacheRecoveryReport& recovery = status.LastRecovery;
        recovery = smatchet::persistence::LocalCacheRecoveryReport();
        recovery.Rebuilt = true;
        recovery.WhenSec = nowSec;
        recovery.QuarantinedPath = outcome.QuarantinedPath;
        recovery.Reason = "repair";
        recovery.SalvageAttempted = true;
        recovery.SalvagedRows = outcome.RecoveredRows;
        recovery.IncompleteTables = outcome.IncompleteTables;
        return true;
    }
    if (!outcome.Wiped) {
        return false;
    }
    status.LastRecovery = smatchet::persistence::LocalCacheRecoveryReport();
    return true;
}

} // namespace sync
} // namespace smatchet
