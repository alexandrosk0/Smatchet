// Bucket-A doctest for the rows a grid gesture acts on (Ui/GridSelectionRowsPure.h): a cell range's member rows, and
// the rows the cell menu's bulk edit writes for a right-click on a cell. Header-only, no ImGui.

#include "Ui/BulkExportRowsPure.h"
#include "Ui/GridSelectionRowsPure.h"

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

namespace {

const std::vector<std::string> kIds = {"A-1", "A-2", "A-3", "A-4", "A-5", "A-6"};
const std::vector<std::string> kFields = {"key", "priority", "summary"};

const std::string& IdAt(int row) { return kIds[static_cast<std::size_t>(row)]; }
const std::string& FieldAt(int col) { return kFields[static_cast<std::size_t>(col)]; }

GridRectSelection Range(int r0, int c0, int r1, int c1) {
    GridRectSelection sel;
    sel.SetRange(r0, c0, r1, c1, static_cast<int>(kIds.size()), IdAt, static_cast<int>(kFields.size()), FieldAt);
    return sel;
}

} // namespace

TEST_CASE("ResolveBulkRows: whole-row selection holding the click, two rows or more") {
    GridRectSelection sel;
    sel.Rows = {1, 2, 4};
    CHECK(ResolveBulkRows(sel, 2, 1, 6) == std::set<int>{1, 2, 4});
    CHECK(ResolveBulkRows(sel, 3, 1, 6).empty()); // the click is outside the selection
    sel.Rows = {2};
    CHECK(ResolveBulkRows(sel, 2, 1, 6).empty()); // one row is not a bulk edit
}

TEST_CASE("ResolveBulkRows: a range over several rows of one column") {
    const GridRectSelection sel = Range(1, 1, 3, 1);
    CHECK(ResolveBulkRows(sel, 2, 1, 6) == std::set<int>{1, 2, 3});
    CHECK(ResolveBulkRows(sel, 1, 1, 6) == std::set<int>{1, 2, 3}); // any member row, the edges included
    CHECK(ResolveBulkRows(sel, 4, 1, 6).empty());                   // below the range
    CHECK(ResolveBulkRows(sel, 2, 2, 6).empty());                   // a column outside the range
}

TEST_CASE("ResolveBulkRows: a range over several rows and columns writes the clicked column's rows") {
    const GridRectSelection sel = Range(0, 1, 2, 2);
    CHECK(ResolveBulkRows(sel, 1, 1, 6) == std::set<int>{0, 1, 2});
    CHECK(ResolveBulkRows(sel, 1, 2, 6) == std::set<int>{0, 1, 2});
    CHECK(ResolveBulkRows(sel, 1, 0, 6).empty()); // the key column is outside the range
}

TEST_CASE("ResolveBulkRows: a range of one row, or one cell, is not a bulk edit") {
    CHECK(ResolveBulkRows(Range(2, 1, 2, 2), 2, 1, 6).empty());
    CHECK(ResolveBulkRows(Range(2, 1, 2, 1), 2, 1, 6).empty());
    CHECK(ResolveBulkRows(GridRectSelection(), 2, 1, 6).empty());
}

TEST_CASE("GridRangeRows: member rows only, clipped to the rows shown") {
    GridRectSelection sel = Range(1, 1, 4, 1);
    CHECK(GridRangeRows(sel, 6) == std::vector<int>{1, 2, 3, 4});
    CHECK(GridRangeRows(sel, 3) == std::vector<int>{1, 2});
    sel.RowInRange[2] = 0; // a re-sort put a non-member between two members
    CHECK(GridRangeRows(sel, 6) == std::vector<int>{1, 3, 4});
    sel.RowInRange.clear(); // no membership: the corners decide
    CHECK(GridRangeRows(sel, 6) == std::vector<int>{1, 2, 3, 4});
    CHECK(GridRangeRows(GridRectSelection(), 6).empty());
}

TEST_CASE("CopyActsOnSelection: a click inside a multi-cell selection copies the selection") {
    GridRectSelection rows;
    rows.Rows = {1, 3};
    CHECK(CopyActsOnSelection(rows, 3, 2));       // a cell of a selected row
    CHECK_FALSE(CopyActsOnSelection(rows, 2, 2)); // a row outside the selection

    const GridRectSelection range = Range(1, 1, 3, 2);
    CHECK(CopyActsOnSelection(range, 2, 1));
    CHECK_FALSE(CopyActsOnSelection(range, 2, 0)); // a column outside the range
    CHECK_FALSE(CopyActsOnSelection(range, 5, 1)); // a row outside the range

    CHECK_FALSE(CopyActsOnSelection(Range(2, 1, 2, 1), 2, 1)); // one cell: the clicked cell is the selection
    CHECK_FALSE(CopyActsOnSelection(GridRectSelection(), 2, 1));
}

TEST_CASE("GridSelectedRows: a one-cell range is the cursor, not a selection (#3238)") {
    CHECK(GridSelectedRows(GridRectSelection(), 6).empty());
    CHECK(GridSelectedRows(Range(2, 1, 2, 1), 6).empty());                   // a clicked cell
    CHECK(GridSelectedRows(Range(2, 1, 2, 2), 6) == std::set<int>{2});       // two cells of one row
    CHECK(GridSelectedRows(Range(3, 1, 1, 1), 6) == std::set<int>{1, 2, 3}); // dragged upwards
    GridRectSelection sel = Range(1, 1, 3, 1);
    sel.RowInRange[2] = 0; // a re-sort put a non-member between two members
    sel.Rows = {0, 3, 9};
    CHECK(GridSelectedRows(sel, 6) == std::set<int>{0, 1, 3});
    GridRectSelection picked = Range(4, 1, 4, 1);
    picked.Rows = {0};
    CHECK(GridSelectedRows(picked, 6) == std::set<int>{0}); // the cursor adds no row to the picks
}

TEST_CASE("BulkExportTickets: the rows the grid shows, found by issue in the live list (#3238, #3239)") {
    const auto ticket = [](const char* id, const char* summary) {
        CachedTicket t;
        t.id = id;
        t.fieldValues["summary"] = summary;
        return t;
    };
    const auto ids = [](const std::vector<CachedTicket>& tickets) {
        std::string out;
        for (const CachedTicket& t : tickets) {
            out += t.id;
        }
        return out;
    };
    const std::vector<CachedTicket> shown = {ticket("A", "a"), ticket("B", "b"), ticket("C", "c"), ticket("D", "d")};
    using Tickets = std::vector<CachedTicket>;
    using Order = std::vector<std::size_t>;
    const auto exported = [](const GridRectSelection& sel, const Tickets* drawnTickets, const Order& drawnOrder,
                             const Tickets& liveTickets, const char* drawnSite = "site") {
        BulkExportDrawn drawn;
        drawn.Tickets = drawnTickets;
        drawn.Order = &drawnOrder;
        drawn.SiteKey = drawnSite;
        return BulkExportTickets(sel, drawn, liveTickets, "site");
    };
    const Order order = {3, 1, 0}; // sorted, and a search hides C

    // Nothing selected, or one clicked cell: every row shown, in the order shown.
    CHECK(ids(exported(GridRectSelection(), &shown, order, shown)) == "DBA");
    CHECK(ids(exported(Range(1, 1, 1, 1), &shown, order, shown)) == "DBA");
    CHECK(ids(exported(Range(0, 1, 1, 1), &shown, order, shown)) == "DB");
    CHECK(exported(GridRectSelection(), &shown, {}, shown).empty()); // the search matches nothing

    // A sync put Z first and removed D while the grid was hidden: the same issues, with their newer values.
    const std::vector<CachedTicket> live = {ticket("Z", "z"), ticket("A", "a"), ticket("B", "newer"), ticket("C", "c")};
    GridRectSelection picked;
    picked.Rows = {0, 1};
    const std::vector<CachedTicket> out = exported(picked, &shown, order, live);
    CHECK(ids(out) == "B");
    CHECK(out.front().GetFieldValue("summary") == "newer");
    // Nothing selected: the new ticket is written too, and C stays out because the search hides it.
    CHECK(ids(exported(GridRectSelection(), &shown, order, live)) == "BAZ");
    // Another view was loaded meanwhile: all of it.
    const std::vector<CachedTicket> otherView = {ticket("X", "x"), ticket("Y", "y")};
    CHECK(ids(exported(GridRectSelection(), &shown, order, otherView)) == "XY");

    CHECK(ids(exported(GridRectSelection(), &shown, {9, 1}, shown)) == "B"); // an index past the snapshot
    CHECK(ids(exported(picked, nullptr, {}, live)) == "ZABC");               // nothing drawn yet

    // The grid drew another site, with the same issue key: its rows and selection say nothing about this list.
    CHECK(ids(exported(picked, &shown, order, live, "other site")) == "ZABC");
    CHECK(ids(exported(GridRectSelection(), &shown, order, live, "other site")) == "ZABC");
}
