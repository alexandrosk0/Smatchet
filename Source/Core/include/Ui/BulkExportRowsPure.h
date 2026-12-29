// BulkExportRowsPure.h — which tickets the Bulk export window writes, from the rows the grid shows and the selection.
//
// Header-only and free of ImGui, so tests/Core/GridSelectionRowsPure.test.cpp links nothing extra.
#pragma once

#include "CachedTicketTypes.h"
#include "GridSelectionRowsPure.h"
#include "SpreadsheetState.h"

#include <cstddef>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/// What the pane drew last: its tickets, the shown rows as indices into them, and the tracker site they are from.
struct BulkExportDrawn {
    const std::vector<CachedTicket>* Tickets = nullptr; ///< null: nothing drawn yet
    const std::vector<std::size_t>* Order = nullptr;
    std::string SiteKey;
};

/// The tickets of the selected rows (GridSelectedRows), or of every row the grid shows when nothing is selected, in the
/// order shown. `live` is newer than `drawn` while the grid is behind another tab, so a row is found in it by issue id,
/// never by index (#3239), and one that left it is not written. With nothing selected, live tickets the pane never drew
/// (a sync or a view switch behind that tab) are written after the rows, whatever a search would say of them: only a
/// row the grid is known to hide is left out. When the pane has drawn nothing of `liveSiteKey`, `live` is written
/// whole: rows and a selection of another site say nothing about it, though its issues can have the same ids.
inline std::vector<CachedTicket> BulkExportTickets(const GridRectSelection& sel, const BulkExportDrawn& drawn,
                                                   const std::vector<CachedTicket>& live,
                                                   const std::string& liveSiteKey) {
    if (drawn.Tickets == nullptr || drawn.Order == nullptr || drawn.SiteKey != liveSiteKey) {
        return live;
    }
    const std::vector<CachedTicket>& shown = *drawn.Tickets;
    const std::vector<std::size_t>& order = *drawn.Order;
    const int rowCount = static_cast<int>(order.size());
    const bool anySelected = sel.RangeMulti || !sel.Rows.empty();
    std::vector<int> rows;
    if (anySelected) {
        const std::set<int> selected = GridSelectedRows(sel, rowCount);
        rows.assign(selected.begin(), selected.end());
    } else {
        rows.reserve(order.size());
        for (int row = 0; row < rowCount; ++row) {
            rows.push_back(row);
        }
    }
    std::unordered_map<std::string, const CachedTicket*> liveById;
    liveById.reserve(live.size());
    for (const CachedTicket& ticket : live) {
        liveById.emplace(ticket.id, &ticket);
    }
    std::vector<CachedTicket> out;
    out.reserve(rows.size());
    for (const int row : rows) {
        const std::size_t index = order[static_cast<std::size_t>(row)];
        if (index >= shown.size()) {
            continue; // the snapshot shrank before the grid rebuilt its order
        }
        const auto it = liveById.find(shown[index].id);
        if (it != liveById.end()) {
            out.push_back(*it->second);
        }
    }
    if (!anySelected && &live != &shown) {
        std::unordered_set<std::string> shownIds;
        shownIds.reserve(shown.size());
        for (const CachedTicket& ticket : shown) {
            shownIds.insert(ticket.id);
        }
        for (const CachedTicket& ticket : live) {
            if (shownIds.count(ticket.id) == 0) {
                out.push_back(ticket);
            }
        }
    }
    return out;
}
