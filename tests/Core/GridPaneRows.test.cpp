// Which rows a grid pane draws: never those of another site or Linear user than its own (ADR 0028).

#include "Ui/GridPaneRows.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

using Rows = std::shared_ptr<const std::vector<CachedTicket>>;

Rows OneRow(const std::string& id) {
    std::vector<CachedTicket> rows(1);
    rows[0].id = id;
    return std::make_shared<const std::vector<CachedTicket>>(std::move(rows));
}

/// What TakePaneRows reads from AppController.
struct FakeApp {
    std::string FocusedKey;
    Rows Focused;
    std::map<std::string, std::string> Keys; ///< the panes that have a context of their own
    std::map<std::string, Rows> Published;

    std::string FocusedCacheBackendKey() const { return FocusedKey; }
    std::string PaneCacheBackendKey(const std::string& pane) const {
        const auto it = Keys.find(pane);
        return it == Keys.end() ? FocusedKey : it->second;
    }
    Rows GetActiveTicketsSnapshot() const { return Focused; }
    std::uint64_t GetActiveTicketsRevision() const { return 7; }
    Rows GetPaneTicketsSnapshot(const std::string& pane) const {
        const auto it = Published.find(pane);
        return it == Published.end() ? nullptr : it->second;
    }
    std::uint64_t GetPaneTicketsRevision(const std::string&) const { return 3; }
};

const char* const kFirstUser = "Linear@api.linear.app/eng#aaaa.1111";
const char* const kSecondUser = "Linear@api.linear.app/eng#aaaa.2222";

smatchet::cache_keys::ShownLinearRows User(const char* owner) {
    smatchet::cache_keys::ShownLinearRows shown;
    shown.Owners = {owner};
    shown.UserIsKnown = true;
    return shown;
}

} // namespace

TEST_CASE("TakePaneRows: a pane keeps its copy while its context is gone, but not for another Linear user") {
    FakeApp app;
    app.FocusedKey = kFirstUser;
    app.Focused = OneRow("ENG-9");
    app.Keys["second"] = kFirstUser;
    app.Published["second"] = OneRow("ENG-1");
    GridPane pane;
    pane.id = "second";
    smatchet::ui::TakePaneRows(app, User("aaaa.1111"), pane);
    REQUIRE(pane.ticketsSnapshot->size() == 1u);
    CHECK(pane.snapshotRevision == 3u);

    app.Published.clear(); // hidden for a while: the pane has a new context without rows
    smatchet::ui::TakePaneRows(app, User("aaaa.1111"), pane);
    REQUIRE(pane.ticketsSnapshot->size() == 1u);
    CHECK((*pane.ticketsSnapshot)[0].id == "ENG-1");

    app.Keys["second"] = kSecondUser;
    smatchet::ui::TakePaneRows(app, User("aaaa.2222"), pane);
    REQUIRE(static_cast<bool>(pane.ticketsSnapshot));
    CHECK(pane.ticketsSnapshot->empty());

    app.Published["second"] = OneRow("ENG-2"); // and the new user's rows come as soon as there are some
    smatchet::ui::TakePaneRows(app, User("aaaa.2222"), pane);
    REQUIRE(pane.ticketsSnapshot->size() == 1u);
    CHECK((*pane.ticketsSnapshot)[0].id == "ENG-2");
}

TEST_CASE("TakePaneRows: rows of a user the settings no longer name are gone at once, before the pane syncs") {
    FakeApp app;
    app.FocusedKey = kFirstUser;
    app.Focused = OneRow("ENG-1");
    app.Keys["second"] = kFirstUser;
    app.Published["second"] = OneRow("ENG-1");
    for (const bool focused : {true, false}) {
        CAPTURE(focused);
        GridPane pane;
        pane.id = "second";
        pane.focused = focused;
        smatchet::ui::TakePaneRows(app, User("aaaa.2222"), pane);
        REQUIRE(static_cast<bool>(pane.ticketsSnapshot));
        CHECK(pane.ticketsSnapshot->empty());
        smatchet::ui::TakePaneRows(app, User("aaaa.1111"), pane); // switched back
        CHECK(pane.ticketsSnapshot->size() == 1u);
    }
}

TEST_CASE("ForgetRowsOfOtherLinearUsers: a pane that is not drawn holds nothing of the previous user either") {
    GridPane pane;
    pane.ticketsSnapshot = OneRow("ENG-1");
    pane.snapshotRevision = 3;
    pane.snapshotCacheKey = kFirstUser;
    pane.cachedSortedIndices = {0};
    pane.filteredIndices = {0};
    pane.cachedSortValid = true;
    pane.gridState.RectSel.Rows = {0};
    pane.gridState.RectSel.KeepIssueIds = {"ENG-1"};
    pane.gridState.SetActiveCell("ENG-1", "summary", 0, 0, 1);

    smatchet::ui::ForgetRowsOfOtherLinearUsers(User("aaaa.1111"), pane);
    CHECK(pane.ticketsSnapshot->size() == 1u);
    CHECK(pane.gridState.ActiveIssueId == "ENG-1");

    smatchet::ui::ForgetRowsOfOtherLinearUsers(User("aaaa.2222"), pane);
    CHECK(pane.ticketsSnapshot->empty());
    CHECK(pane.filteredIndices.empty());
    CHECK_FALSE(pane.cachedSortValid);
    CHECK(pane.gridState.RectSel.Rows.empty());
    CHECK(pane.gridState.RectSel.KeepIssueIds.empty());
    CHECK(pane.gridState.ActiveIssueId.empty());
}

TEST_CASE("TakePaneRows: a pane without rows borrows the focused pane's only when both are on one site") {
    FakeApp app;
    app.FocusedKey = "Jira@a.example.com#0123";
    app.Focused = OneRow("PROJ-1");
    app.Keys["same"] = app.FocusedKey;
    app.Keys["other"] = "Jira@b.example.com#4567";
    GridPane same;
    same.id = "same";
    GridPane other;
    other.id = "other";
    smatchet::ui::TakePaneRows(app, {}, same);
    smatchet::ui::TakePaneRows(app, {}, other);
    CHECK(same.ticketsSnapshot->size() == 1u);
    CHECK(same.snapshotRevision == 7u);
    CHECK(other.ticketsSnapshot->empty());
}
