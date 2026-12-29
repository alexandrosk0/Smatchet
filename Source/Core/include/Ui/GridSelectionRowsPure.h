// GridSelectionRowsPure.h — which sort-order rows a grid gesture acts on, from the selection alone: the rows of a cell
// range (fill-down, Ctrl+Enter, and the cell menu's bulk edit) and the rows a right-click on a cell acts on.
//
// Header-only and standard-library-only (SpreadsheetState.h is too), so tests/Core/GridSelectionRowsPure.test.cpp
// links nothing extra.
#pragma once

#include "SpreadsheetState.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <vector>

/// The rows of the cell range, in the order shown: its members only (a re-sort can put other rows between them).
/// Empty without an active range. An empty RowInRange means the corners alone decide.
inline std::vector<int> GridRangeRows(const GridRectSelection& sel, int rowCount) {
    std::vector<int> rows;
    if (!sel.Active) {
        return rows;
    }
    for (int row = (std::max)(sel.MinRow(), 0); row <= sel.MaxRow() && row < rowCount; ++row) {
        const std::size_t at = static_cast<std::size_t>(row);
        if (sel.RowInRange.empty() || (at < sel.RowInRange.size() && sel.RowInRange[at])) {
            rows.push_back(row);
        }
    }
    return rows;
}

/// The rows the user selected, in the order shown: the whole-row picks and the rows of a cell range of more than one
/// cell. A one-cell range is only the cursor (GridRectSelection::RangeMulti), so a clicked cell selects no row.
inline std::set<int> GridSelectedRows(const GridRectSelection& sel, int rowCount) {
    std::set<int> rows;
    if (sel.RangeMulti) {
        const std::vector<int> range = GridRangeRows(sel, rowCount);
        rows.insert(range.begin(), range.end());
    }
    for (const int row : sel.Rows) {
        if (row >= 0 && row < rowCount) {
            rows.insert(row);
        }
    }
    return rows;
}

/// True when a right-click "Copy" on (`row`, `col`) copies the selection instead of the one cell: the click is inside a
/// selected row, or inside a cell range of more than one cell. A click outside the selection, or a one-cell range,
/// copies the clicked cell.
inline bool CopyActsOnSelection(const GridRectSelection& sel, int row, int col) {
    return sel.RowSelected(row) || (sel.RangeMulti && sel.RectContains(row, col));
}

/// The rows a cell menu's bulk edit writes for a right-click on (`clickedRow`, `clickedCol`): the whole-row selection
/// when it holds the click (two rows or more), else the rows of the cell range when it holds the click (two rows or
/// more; the clicked column is the one written, whatever else the range spans). Empty when the click is outside the
/// selection or the selection is one row.
inline std::set<int> ResolveBulkRows(const GridRectSelection& sel, int clickedRow, int clickedCol, int rowCount) {
    if (sel.RowSelected(clickedRow) && sel.Rows.size() >= 2) {
        return sel.Rows;
    }
    if (sel.RectContains(clickedRow, clickedCol)) {
        const std::vector<int> rows = GridRangeRows(sel, rowCount);
        if (rows.size() >= 2) {
            return std::set<int>(rows.begin(), rows.end());
        }
    }
    return std::set<int>();
}
