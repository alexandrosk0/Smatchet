// Bucket-A doctest of the tickets the Bulk export window writes (Ui/BulkExportRowsPure.h). No ImGui.

#include "Ui/BulkExportRowsPure.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

std::vector<CachedTicket> Tickets(const std::vector<std::string>& ids) {
    std::vector<CachedTicket> tickets(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        tickets[i].id = ids[i];
    }
    return tickets;
}

GridPane MakePane(const std::vector<std::string>& ids, std::vector<std::size_t> shown) {
    GridPane pane;
    pane.ticketsSnapshot = std::make_shared<const std::vector<CachedTicket>>(Tickets(ids));
    pane.filteredIndices = std::move(shown);
    return pane;
}

void SelectRange(GridPane& pane, int firstRow, int lastRow) {
    static const std::string kField = "summary";
    const auto idAt = [&pane](int row) -> const std::string& {
        return (*pane.ticketsSnapshot)[pane.filteredIndices[static_cast<std::size_t>(row)]].id;
    };
    const auto fieldAt = [](int) -> const std::string& { return kField; };
    pane.gridState.RectSel.SetRange(firstRow, 0, lastRow, 0, static_cast<int>(pane.filteredIndices.size()), idAt, 1,
                                    fieldAt);
}

std::string Exported(const GridPane& pane, const std::vector<CachedTicket>* all) {
    std::string ids;
    for (const CachedTicket& ticket : CollectBulkExportTickets(pane, all)) {
        ids += ticket.id;
    }
    return ids;
}

} // namespace

TEST_CASE("CollectBulkExportTickets: a clicked cell is not a selection, so every ticket is exported (#3238)") {
    GridPane pane = MakePane({"A", "B", "C"}, {0, 1, 2});
    const std::vector<CachedTicket> all = Tickets({"A", "B", "C"});
    CHECK(Exported(pane, &all) == "ABC");
    SelectRange(pane, 1, 1);
    REQUIRE(pane.gridState.RectSel.Active);
    CHECK(Exported(pane, &all) == "ABC");
    CHECK(Exported(pane, nullptr).empty());
}

TEST_CASE("CollectBulkExportTickets: a range and picked rows are exported together, in the order shown") {
    GridPane pane = MakePane({"A", "B", "C", "D"}, {3, 2, 1, 0});
    const std::vector<CachedTicket> all = Tickets({"A", "B", "C", "D"});
    SelectRange(pane, 1, 2);
    CHECK(Exported(pane, &all) == "CB");
    pane.gridState.RectSel.Rows = {0, 2};
    CHECK(Exported(pane, &all) == "DCB");
    pane.gridState.RectSel.RowInRange[1] = 0; // a re-sort split the range
    CHECK(Exported(pane, &all) == "DB");
}

TEST_CASE("CollectBulkExportTickets: selected rows are read from the snapshot the pane drew (#3239)") {
    GridPane pane = MakePane({"A", "B", "C"}, {0, 1, 2});
    pane.gridState.RectSel.Rows = {1};
    const std::vector<CachedTicket> newer = Tickets({"new", "A", "B", "C"}); // published while the pane is hidden
    CHECK(Exported(pane, &newer) == "B");
}

TEST_CASE("CollectBulkExportTickets: rows that are gone export nothing, never everything") {
    GridPane pane = MakePane({"A", "B"}, {1});
    const std::vector<CachedTicket> all = Tickets({"A", "B"});
    pane.gridState.RectSel.Rows = {-1, 1, 7};
    CHECK(Exported(pane, &all).empty());
    pane.gridState.RectSel.Rows = {0};
    CHECK(Exported(pane, &all) == "B");
    pane.ticketsSnapshot.reset();
    CHECK(Exported(pane, &all).empty());
}
