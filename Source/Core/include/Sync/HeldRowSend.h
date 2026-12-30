#pragma once

// HeldRowSend: "Send with the current key" for a queued Linear write of which nothing proves whose it is
// (cache_keys::QueuedHold::UnknownAccount). The user confirms one row and one account; the row then becomes that
// account's and the normal replay sends it. Every check runs again on the worker that writes the row, so a change of
// the key, the account or the row while the confirmation was open sends nothing.

#include "ISyncCache.h"

#include <cstdint>
#include <string>
#include <vector>

struct TrackerConfig;
struct TrackerField;

namespace smatchet {
namespace sync {

/// What the user was shown and confirmed.
struct HeldRowSend {
    SyncQueue Queue = SyncQueue::Creates;
    std::int64_t Id = 0;
    PendingRowAccount Row; ///< the row as it was shown
    std::string CacheKey;  ///< the workspace that was named (cache_keys::TrackerCacheBackendKey)
    std::string Account;   ///< the account that will send it (cache_keys::QueuedAccountMark)
};

enum class HeldRowSendResult {
    Queued,         ///< the row is the confirmed account's now; replay sends it
    AccountChanged, ///< the settings name another account than the confirmed one, or the row waits for another reason
    RowChanged,     ///< the row was changed, sent or removed meanwhile
    Failed,         ///< its payload or the local database cannot be read
};

/// The account mark `row` holds, wherever its queue keeps it. Empty when it has none or cannot be read.
std::string AccountMarkOf(SyncQueue queue, const PendingRowAccount& row);

/// Fills in the account a send would use now. False, `send` unchanged, unless `cfg` names a known Linear account and
/// `send.Row` waits only because its own account is not known.
bool OfferHeldRowSend(const TrackerConfig& cfg, HeldRowSend& send);

/// Worker: gives the row to the confirmed account if everything still is as it was confirmed. `cfg` is read by the
/// caller right before. Never sends by itself.
HeldRowSendResult ApplyHeldRowSend(ISyncCache& cache, const TrackerConfig& cfg, const HeldRowSend& send);

/// The new value of a queued field edit, for the user to check. False when it has no readable form, or when the payload
/// holds anything else than that value: Linear gets the whole payload. `catalog` may be null.
bool DescribeFieldEdit(const std::string& fieldId, const std::string& payload, const std::vector<TrackerField>* catalog,
                       std::string& out);

/// What a queued draft would write, for the user to check. The queue of new issues also holds updates of existing ones
/// (bulk import).
struct DraftWrite {
    std::string IssueKey; ///< the issue it changes; empty for a new one
    std::string Team;     ///< of a new issue; empty for the configured one when only its id is known
    std::vector<std::string>
        Lines; ///< "<field>: <value>", further lines of a value indented: the title first, the description last
};

/// False when the draft cannot be read or one of its values has no readable form: a partial list would misstate it.
/// `catalog` may be null. Files are left out: the Linear client sends none.
bool DescribeDraftWrite(const std::string& payload, const std::vector<TrackerField>* catalog, const TrackerConfig& cfg,
                        DraftWrite& out);

} // namespace sync
} // namespace smatchet
