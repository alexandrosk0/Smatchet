#include <doctest/doctest.h>

#include "Ui/GridReadOnlyPure.h"

using smatchet::grid::CellReadOnlyReason;
using smatchet::grid::ColumnHeaderLocked;
using smatchet::grid::ColumnReadOnlyReason;
using smatchet::grid::ReadOnlyReason;
using Plan = TicketGridColumn::RenderPlan;

namespace {
TicketGridColumn FieldColumn(Plan plan) {
    TicketGridColumn column;
    column.ColumnKind = TicketGridColumn::Kind::FieldValue;
    column.FieldId = "field";
    column.Plan = plan;
    column.CatalogResolved = true;
    column.NeedsAllowEditsCheck = plan != Plan::PlainText;
    return column;
}

ReadOnlyReason Cell(const TicketGridColumn& column, bool gridReadOnly, bool preference, bool allowed) {
    return CellReadOnlyReason(column, /*opensViewer=*/false, gridReadOnly, preference, allowed);
}
} // namespace

TEST_CASE("an editable cell has no reason") {
    const TicketGridColumn column = FieldColumn(Plan::TextEditor);
    CHECK(Cell(column, false, false, true) == ReadOnlyReason::None);
    CHECK_FALSE(ColumnHeaderLocked(column, false));
}

TEST_CASE("an editable column names what blocks this cell") {
    const TicketGridColumn column = FieldColumn(Plan::TextEditor);
    CHECK(Cell(column, true, true, true) == ReadOnlyReason::Preference);
    CHECK(Cell(column, true, false, true) == ReadOnlyReason::TrackerError);
    CHECK(Cell(column, false, false, false) == ReadOnlyReason::Issue);
    CHECK_FALSE(ColumnHeaderLocked(column, false)); // passing reasons lock no header
}

TEST_CASE("the column's own reason comes before read-only mode") {
    TicketGridColumn column = FieldColumn(Plan::PlainText);
    CHECK(Cell(column, true, true, false) == ReadOnlyReason::NoGridEditor);
    column.CatalogReadOnly = true;
    CHECK(Cell(column, true, true, false) == ReadOnlyReason::Field);
    CHECK(ColumnHeaderLocked(column, false));
}

TEST_CASE("a field the catalog does not know yet is not called read-only by the tracker") {
    TicketGridColumn column = FieldColumn(Plan::PlainText);
    column.CatalogResolved = false;
    CHECK(ColumnReadOnlyReason(column, false) == ReadOnlyReason::NoFieldInfo);
    CHECK_FALSE(ColumnHeaderLocked(column, false));
}

TEST_CASE("cells that do something else on a click get no mark") {
    CHECK(ColumnReadOnlyReason(FieldColumn(Plan::PlainText), /*opensViewer=*/true) == ReadOnlyReason::None);
    TicketGridColumn special = FieldColumn(Plan::SpecialAttachment);
    special.NeedsAllowEditsCheck = false;
    CHECK(Cell(special, true, true, false) == ReadOnlyReason::None);
    TicketGridColumn id;
    id.ColumnKind = TicketGridColumn::Kind::Id;
    CHECK(Cell(id, true, true, false) == ReadOnlyReason::None);
}
