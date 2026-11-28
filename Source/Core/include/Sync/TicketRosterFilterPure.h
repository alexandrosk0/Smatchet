#pragma once

// TicketRosterFilterPure — pure keep-set filtering over a ticket roster. Extracted because the
// same erase-remove-if appears on both sides of the multi-pane cache scoping: the sync service
// converges a pane's in-memory roster onto the ids its OWN query returned, and the local-data
// refresh narrows the namespace-wide `GetAllTickets` read down to the same recorded set (the
// SQLite cache is one backend-keyed namespace shared by every pane, ADR-0018 decision 4).
// Header-only + dependency-free so both the Sync TU and the AppController TU can use it.

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

#include "CachedTicketTypes.h"

namespace smatchet {

/// How a pane's refresh from the local cache reads its roster, from the pane's recorded owned-id set.
///   WholeNamespace - no set was ever recorded (a cold start): the whole backend namespace is the best seed.
///   OwnedIds       - read exactly the recorded ids (plus the row the caller just saved, when it names one).
///   Nothing        - a recorded EMPTY set (a retired pane, issue #2063) and no saved row: the roster renders empty.
enum class PaneRosterRead { WholeNamespace, OwnedIds, Nothing };

inline PaneRosterRead DecidePaneRosterRead(bool hasOwned, bool ownedEmpty, bool hasAdmitId) {
    if (!hasOwned) {
        return PaneRosterRead::WholeNamespace;
    }
    return (ownedEmpty && !hasAdmitId) ? PaneRosterRead::Nothing : PaneRosterRead::OwnedIds;
}

/// Erase every row whose `id` is absent from `keep`, preserving the order of the survivors.
/// Returns the number of rows removed (0 = the roster already matched the keep set).
inline std::size_t RetainTicketsInKeepSet(std::vector<CachedTicket>& rows,
                                          const std::unordered_set<std::string>& keep) {
    const std::size_t before = rows.size();
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&keep](const CachedTicket& t) { return keep.find(t.id) == keep.end(); }),
               rows.end());
    return before - rows.size();
}

} // namespace smatchet
