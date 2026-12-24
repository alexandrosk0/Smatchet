// TicketRosterFilterPure.test.cpp — multi-pane cache scoping (pane-stale-delete-collision plan).
//
// Unit-tests the pure keep-set roster filter shared by TicketSyncService's session convergence and
// AppController's namespace-wide local-data refresh: rows outside the keep set are dropped, the
// survivors keep their relative order, an empty keep set clears the roster, and a keep set that
// already covers everything reports zero removals (the callers use that to skip a republish).

#include "Sync/TicketRosterFilterPure.h"

#include "doctest/doctest.h"

using smatchet::DecidePaneRosterRead;
using smatchet::OrderTicketsByIds;
using smatchet::OrderTicketsLikeRoster;
using smatchet::PaneRosterRead;
using smatchet::RetainTicketsInKeepSet;

namespace {
std::vector<CachedTicket> Roster(const std::vector<std::string>& ids) {
    std::vector<CachedTicket> rows;
    rows.reserve(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        CachedTicket t;
        t.id = ids[i];
        rows.push_back(t);
    }
    return rows;
}

std::vector<std::string> Ids(const std::vector<CachedTicket>& rows) {
    std::vector<std::string> ids;
    ids.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        ids.push_back(rows[i].id);
    }
    return ids;
}
} // namespace

TEST_CASE("RetainTicketsInKeepSet: drops sibling rows and preserves survivor order") {
    std::vector<CachedTicket> rows = Roster({"A-1", "B-9", "A-2", "B-7", "A-3"});
    const std::unordered_set<std::string> keep = {"A-1", "A-2", "A-3"};
    CHECK(RetainTicketsInKeepSet(rows, keep) == 2);
    CHECK(Ids(rows) == std::vector<std::string>({"A-1", "A-2", "A-3"}));
}

TEST_CASE("RetainTicketsInKeepSet: keep set covering everything removes nothing") {
    std::vector<CachedTicket> rows = Roster({"A-1", "A-2"});
    const std::unordered_set<std::string> keep = {"A-1", "A-2", "A-3"};
    CHECK(RetainTicketsInKeepSet(rows, keep) == 0);
    CHECK(Ids(rows) == std::vector<std::string>({"A-1", "A-2"}));
}

TEST_CASE("RetainTicketsInKeepSet: empty keep set clears the roster") {
    std::vector<CachedTicket> rows = Roster({"A-1", "A-2"});
    CHECK(RetainTicketsInKeepSet(rows, std::unordered_set<std::string>()) == 2);
    CHECK(rows.empty());
}

TEST_CASE("RetainTicketsInKeepSet: empty roster is a no-op") {
    std::vector<CachedTicket> rows;
    const std::unordered_set<std::string> keep = {"A-1"};
    CHECK(RetainTicketsInKeepSet(rows, keep) == 0);
    CHECK(rows.empty());
}

TEST_CASE("DecidePaneRosterRead: no recorded set reads the whole namespace, whatever else is known") {
    CHECK(DecidePaneRosterRead(false, false, false) == PaneRosterRead::WholeNamespace);
    CHECK(DecidePaneRosterRead(false, true, true) == PaneRosterRead::WholeNamespace);
}

TEST_CASE("DecidePaneRosterRead: a recorded non-empty set reads exactly its ids") {
    CHECK(DecidePaneRosterRead(true, false, false) == PaneRosterRead::OwnedIds);
    CHECK(DecidePaneRosterRead(true, false, true) == PaneRosterRead::OwnedIds);
}

TEST_CASE("DecidePaneRosterRead: a retirement tombstone reads nothing unless the caller just saved a row") {
    CHECK(DecidePaneRosterRead(true, true, false) == PaneRosterRead::Nothing);
    CHECK(DecidePaneRosterRead(true, true, true) == PaneRosterRead::OwnedIds);
}

TEST_CASE("OrderTicketsByIds: rows take the listed order and the others follow as they were") {
    std::vector<CachedTicket> rows = Roster({"P-2", "A-1", "A-10", "P-1", "A-2"});
    CHECK(OrderTicketsByIds(rows, {"A-1", "A-2", "A-10"}));
    CHECK(Ids(rows) == std::vector<std::string>({"A-1", "A-2", "A-10", "P-2", "P-1"}));
}

TEST_CASE("OrderTicketsByIds: a roster already in order is left alone") {
    std::vector<CachedTicket> rows = Roster({"A-1", "A-2", "A-10", "P-1"});
    CHECK_FALSE(OrderTicketsByIds(rows, {"A-1", "A-2", "A-10"}));
    CHECK_FALSE(OrderTicketsByIds(rows, {"A-1", "A-7", "A-2", "A-10"})); // a listed id with no row
    CHECK_FALSE(OrderTicketsByIds(rows, {"A-1", "A-2", "A-10", "P-1", "A-11"}));
    CHECK_FALSE(OrderTicketsByIds(rows, {}));
    CHECK(Ids(rows) == std::vector<std::string>({"A-1", "A-2", "A-10", "P-1"}));

    std::vector<CachedTicket> none;
    CHECK_FALSE(OrderTicketsByIds(none, {"A-1"}));
}

TEST_CASE("OrderTicketsByIds: the first place of a repeated id counts, and rows keep their content") {
    std::vector<CachedTicket> rows = Roster({"A-3", "A-2", "A-1"});
    rows[0].fieldValues["summary"] = "three";
    CHECK(OrderTicketsByIds(rows, {"A-1", "A-2", "A-1", "A-3"}));
    CHECK(Ids(rows) == std::vector<std::string>({"A-1", "A-2", "A-3"}));
    CHECK(rows[2].GetFieldValue("summary") == "three");
}

TEST_CASE("OrderTicketsLikeRoster: a refresh keeps the shown order and puts new rows last") {
    std::vector<CachedTicket> read = Roster({"A-1", "A-10", "A-11", "A-2"});
    CHECK(OrderTicketsLikeRoster(read, Roster({"A-2", "A-9", "A-1", "A-10"})));
    CHECK(Ids(read) == std::vector<std::string>({"A-2", "A-1", "A-10", "A-11"}));

    std::vector<CachedTicket> seed = Roster({"A-1", "A-10", "A-2"});
    CHECK_FALSE(OrderTicketsLikeRoster(seed, {})); // nothing shown yet: the read's own order stands
    CHECK(Ids(seed) == std::vector<std::string>({"A-1", "A-10", "A-2"}));
}
