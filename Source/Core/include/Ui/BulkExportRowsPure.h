// BulkExportRowsPure.h: which tickets the Bulk export window writes, from the grid pane alone. No ImGui.
#pragma once

#include "GridPane.h"
#include "Ui/GridSelectionRowsPure.h"

#include <cstddef>
#include <set>
#include <vector>

/// The tickets a bulk export of `pane` writes: the selected rows (picked rows and the rows of a cell range), in the
/// order shown, or every ticket of `all` when nothing is selected. A range of one cell is only the grid's cursor, which
/// every click leaves behind, so it is not a selection. The rows are positions in `pane.filteredIndices`, and those
/// index the snapshot the pane drew: a newer one, which a sync publishes while the pane is hidden, has its tickets at
/// other places.
inline std::vector<CachedTicket> CollectBulkExportTickets(const GridPane& pane, const std::vector<CachedTicket>* all) {
    const GridRectSelection& sel = pane.gridState.RectSel;
    if (sel.Rows.empty() && !(sel.Active && sel.RangeMulti)) {
        return all != nullptr ? *all : std::vector<CachedTicket>();
    }
    std::set<int> rows = sel.Rows;
    if (sel.RangeMulti) {
        const std::vector<int> ranged = GridRangeRows(sel, static_cast<int>(pane.filteredIndices.size()));
        rows.insert(ranged.begin(), ranged.end());
    }
    std::vector<CachedTicket> tickets;
    if (!pane.ticketsSnapshot) {
        return tickets;
    }
    tickets.reserve(rows.size());
    for (const int row : rows) {
        if (row < 0 || static_cast<std::size_t>(row) >= pane.filteredIndices.size()) {
            continue;
        }
        const std::size_t index = pane.filteredIndices[static_cast<std::size_t>(row)];
        if (index < pane.ticketsSnapshot->size()) {
            tickets.push_back((*pane.ticketsSnapshot)[index]);
        }
    }
    return tickets;
}
