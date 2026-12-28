#pragma once

// TicketRosterFilterPure — pure keep-set filtering and ordering over a ticket roster. Extracted because the
// same erase-remove-if appears on both sides of the multi-pane cache scoping: the sync service
// converges a pane's in-memory roster onto the ids its OWN query returned, and the local-data
// refresh narrows the namespace-wide `GetAllTickets` read down to the same recorded set (the
// SQLite cache is one backend-keyed namespace shared by every pane, ADR-0018 decision 4).
// Header-only + dependency-free so both the Sync TU and the AppController TU can use it.

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CachedTicketTypes.h"

namespace smatchet {

/// How a pane's refresh from the local cache reads its roster, from the pane's recorded owned-id set.
///   WholeNamespace - no pane of the site ever recorded a set (a cold start): the whole namespace is the best seed.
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

namespace ticket_order_detail {

/// Shared body of the two orderings below: `idAt(i)` is the id that belongs at position `i` of `count`. Rows it does
/// not name go last, in their current relative order. Allocates nothing when they lead already.
template <typename IdAt>
inline bool OrderTicketsBy(std::vector<CachedTicket>& rows, std::size_t count, const IdAt& idAt) {
    // The common case, checked without a map: the named rows already lead, in order.
    std::size_t lead = 0;
    while (lead < count && lead < rows.size() && rows[lead].id == idAt(lead)) {
        ++lead;
    }
    if (lead == count || lead == rows.size()) {
        return false;
    }
    std::unordered_map<std::string, std::size_t> rankById;
    rankById.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        rankById.emplace(idAt(i), i); // the first of a repeated id wins
    }
    std::vector<std::pair<std::size_t, std::size_t>> order; // (rank, current position)
    order.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const std::unordered_map<std::string, std::size_t>::const_iterator it = rankById.find(rows[i].id);
        order.emplace_back(it != rankById.end() ? it->second : count, i);
    }
    if (std::is_sorted(order.begin(), order.end())) {
        return false; // a named id has no row, but the rows present are in order
    }
    std::sort(order.begin(), order.end()); // the position breaks ties, so this is stable
    std::vector<CachedTicket> sorted;
    sorted.reserve(rows.size());
    for (const std::pair<std::size_t, std::size_t>& entry : order) {
        sorted.push_back(std::move(rows[entry.second]));
    }
    rows.swap(sorted);
    return true;
}

} // namespace ticket_order_detail

/// Puts the rows named by `ids` first, in that order; the others follow in their current relative order. Ids with no
/// row are skipped. Returns whether a row moved.
inline bool OrderTicketsByIds(std::vector<CachedTicket>& rows, const std::vector<std::string>& ids) {
    return ticket_order_detail::OrderTicketsBy(rows, ids.size(),
                                               [&ids](std::size_t i) -> const std::string& { return ids[i]; });
}

/// Gives `rows` the order of the roster `shown` they are about to replace: a cache read refreshes what a pane shows
/// and never moves it. Rows `shown` does not hold go last, in their current relative order. Returns whether a row
/// moved.
inline bool OrderTicketsLikeRoster(std::vector<CachedTicket>& rows, const std::vector<CachedTicket>& shown) {
    return ticket_order_detail::OrderTicketsBy(rows, shown.size(),
                                               [&shown](std::size_t i) -> const std::string& { return shown[i].id; });
}

} // namespace smatchet
