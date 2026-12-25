// The tick-box dropdown of a grid cell sends one edit for all its ticks, once it is gone (GridListEdit.h).

#include <doctest/doctest.h>

#include "GridListEdit.h"
#include "SpreadsheetState.h"
#include "Ui/SmatchetUiSession.h"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

using Values = std::vector<std::string>;
namespace gl = smatchet::gridlist;

namespace {

PendingFieldEdit Edit(const std::string& issue, const Values& values, const std::string& pane = "p1") {
    PendingFieldEdit edit;
    edit.IssueId = issue;
    edit.Values = values;
    edit.OriginalValue = "was " + issue;
    edit.Target.PaneId = pane;
    return edit;
}

} // namespace

TEST_CASE("GridListEdit: ticks collect while the dropdown is open and leave as one edit when it closes") {
    SpreadsheetState state;
    std::vector<PendingFieldEdit> out;
    CHECK(gl::OpenValues(state, "A::f", {"1"}, 10, out) == Values{"1"});
    gl::Collect(state, Edit("A", {"1", "2"}));
    gl::FinishClosed(state, 10, out);
    CHECK(out.empty()); // drawn this frame: still open

    // The live value moves under the open dropdown (a sync): the ticks stay.
    CHECK(gl::OpenValues(state, "A::f", {"9"}, 11, out) == Values{"1", "2"});
    PendingFieldEdit later = Edit("A", {"1", "2", "3"}, "p2");
    later.OriginalValue = "moved";
    gl::Collect(state, std::move(later));
    gl::FinishClosed(state, 11, out);
    CHECK(out.empty());

    gl::FinishClosed(state, 12, out); // not drawn: closed, scrolled away or hidden
    REQUIRE(out.size() == 1);
    CHECK(out[0].IssueId == "A");
    CHECK(out[0].Values == Values{"1", "2", "3"});
    CHECK(out[0].OriginalValue == "was A"); // the first tick's base and pane
    CHECK(out[0].Target.PaneId == "p1");
    gl::FinishClosed(state, 13, out);
    CHECK(out.size() == 1);
    CHECK(gl::OpenValues(state, "A::f", {"9"}, 14, out) == Values{"9"}); // a new open starts from the live value
}

TEST_CASE("GridListEdit: a value stays seen after it is unticked, until the dropdown closes") {
    SpreadsheetState state;
    std::vector<PendingFieldEdit> out;
    gl::OpenValues(state, "A::f", {}, 10, out);
    CHECK(state.ListEdit.Seen.empty());
    gl::Collect(state, Edit("A", {"new"}));
    gl::Collect(state, Edit("A", {"new", "other"}));
    gl::Collect(state, Edit("A", {"other"}));
    CHECK(state.ListEdit.Seen == Values{"new", "other"});
    gl::OpenValues(state, "B::f", {}, 11, out); // another cell's dropdown starts over
    CHECK(state.ListEdit.Seen.empty());
    REQUIRE(out.size() == 1);
    CHECK(out[0].Values == Values{"other"});
}

TEST_CASE("GridListEdit: no edit when nothing changed in the end") {
    SpreadsheetState state;
    std::vector<PendingFieldEdit> out;
    gl::OpenValues(state, "A::f", {}, 1, out);
    CHECK(gl::OpenValues(state, "A::f", {"2", "1"}, 2, out) == Values{"2", "1"}); // the options loaded meanwhile
    gl::FinishClosed(state, 3, out);
    CHECK(out.empty());

    gl::OpenValues(state, "A::f", {"2", "1"}, 4, out);
    gl::Collect(state, Edit("A", {"1"}));
    gl::Collect(state, Edit("A", {"1", "2"})); // ticked back, in another order
    gl::FinishClosed(state, 5, out);
    CHECK(out.empty());

    gl::OpenValues(state, "A::f", {"1"}, 6, out);
    gl::Collect(state, Edit("A", {})); // clear all is a change
    gl::FinishClosed(state, 7, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].Values.empty());
}

TEST_CASE("GridListEdit: FinishNow takes the ticks of a dropdown that is still drawing, once") {
    SpreadsheetState state;
    std::vector<PendingFieldEdit> out;
    gl::OpenValues(state, "A::f", {"1"}, 1, out);
    gl::Collect(state, Edit("A", {"1", "2"}));
    gl::FinishNow(state, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].Values == Values{"1", "2"});
    gl::FinishNow(state, out);
    CHECK(out.size() == 1);
}

TEST_CASE("GridListEdit: another cell's dropdown hands over the edit left behind") {
    SpreadsheetState state;
    std::vector<PendingFieldEdit> out;
    gl::OpenValues(state, "A::f", {"1"}, 1, out);
    gl::Collect(state, Edit("A", {}));
    CHECK(gl::OpenValues(state, "B::f", {"5"}, 2, out) == Values{"5"});
    REQUIRE(out.size() == 1);
    CHECK(out[0].IssueId == "A");
    gl::FinishClosed(state, 3, out);
    CHECK(out.size() == 1);
}
