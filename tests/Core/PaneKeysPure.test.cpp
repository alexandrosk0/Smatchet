// PaneKeysPure.test.cpp — bucket-A coverage of the tab-key dispatch rules (Ui/PaneKeysPure.h) and of the
// pure closed-pane stack that pane.reopen pops (SmatchetGridPaneWindows_detail.cpp). INPUT_UX_AUDIT.md
// #143-#146. No ImGui, no UI loop.

#include "GridPane.h"
#include "SmatchetGridPaneWindows.h"
#include "Ui/PaneKeysPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::ui::PaneKeyAllowed;
using smatchet::ui::PaneKeyBlockedWhileTyping;
using smatchet::ui::PaneKeyNeedsPaneWindowFocus;
using smatchet::ui::ResolvePaneTabIndex;

TEST_CASE("PaneKeys: only pane.close is held back while typing and needs a pane window") {
    CHECK(PaneKeyBlockedWhileTyping("pane.close"));
    CHECK(PaneKeyNeedsPaneWindowFocus("pane.close"));
    for (const char* other : {"pane.new", "pane.next", "pane.prev", "pane.focus", "pane.reopen", "view.delete",
                              "view.next", "grid.search.focus"}) {
        INFO(other);
        CHECK_FALSE(PaneKeyBlockedWhileTyping(other));
        CHECK_FALSE(PaneKeyNeedsPaneWindowFocus(other));
    }
    CHECK_FALSE(PaneKeyBlockedWhileTyping(nullptr));
    CHECK_FALSE(PaneKeyNeedsPaneWindowFocus(nullptr));
}

TEST_CASE("PaneKeys: Ctrl+W runs only with no text field active and a pane window focused") {
    CHECK(PaneKeyAllowed("pane.close", /*typing=*/false, /*paneWindowFocused=*/true, /*desktopMode=*/true));
    CHECK_FALSE(PaneKeyAllowed("pane.close", /*typing=*/true, /*paneWindowFocused=*/true, /*desktopMode=*/true));
    CHECK_FALSE(PaneKeyAllowed("pane.close", /*typing=*/false, /*paneWindowFocused=*/false, /*desktopMode=*/true));
    CHECK_FALSE(PaneKeyAllowed("pane.close", /*typing=*/true, /*paneWindowFocused=*/false, /*desktopMode=*/true));
}

TEST_CASE("PaneKeys: no pane key runs in the mobile shell, other commands are untouched") {
    for (const char* id : {"pane.close", "pane.new", "pane.next", "pane.prev", "pane.focus", "pane.reopen"}) {
        INFO(id);
        CHECK_FALSE(PaneKeyAllowed(id, false, true, /*desktopMode=*/false));
    }
    CHECK(PaneKeyAllowed("view.next", false, true, /*desktopMode=*/false));
    CHECK(smatchet::ui::IsPaneCommandId("pane.close"));
    CHECK_FALSE(smatchet::ui::IsPaneCommandId("panel.grow"));
    CHECK_FALSE(smatchet::ui::IsPaneCommandId(nullptr));
}

TEST_CASE("PaneKeys: the other tab keys and unrelated commands are never held back") {
    for (const char* id : {"pane.new", "pane.next", "pane.prev", "pane.focus", "view.next", "ui.zoom.in"}) {
        INFO(id);
        CHECK(PaneKeyAllowed(id, /*typing=*/true, /*paneWindowFocused=*/false, /*desktopMode=*/true));
        CHECK(PaneKeyAllowed(id, /*typing=*/false, /*paneWindowFocused=*/true, /*desktopMode=*/true));
    }
}

TEST_CASE("PaneKeys: Ctrl+1..8 pick that tab, Ctrl+9 the last, a missing tab does nothing") {
    CHECK(ResolvePaneTabIndex(3, 1, false) == 0);
    CHECK(ResolvePaneTabIndex(3, 3, false) == 2);
    CHECK(ResolvePaneTabIndex(3, 4, false) == -1); // Ctrl+4 with three tabs
    CHECK(ResolvePaneTabIndex(3, 0, false) == -1);
    CHECK(ResolvePaneTabIndex(3, -2, false) == -1);
    CHECK(ResolvePaneTabIndex(3, 0, true) == 2);   // Ctrl+9
    CHECK(ResolvePaneTabIndex(12, 0, true) == 11); // last whatever the count
    CHECK(ResolvePaneTabIndex(3, 1, true) == 2);   // last wins over index
    CHECK(ResolvePaneTabIndex(0, 1, false) == -1);
    CHECK(ResolvePaneTabIndex(0, 0, true) == -1);
}

namespace {
ClosedPaneDescriptor Closed(const std::string& view) {
    ClosedPaneDescriptor c;
    c.backendKey = "jira";
    c.viewId = view;
    c.title = view;
    return c;
}
} // namespace

TEST_CASE("Closed panes: the reopen stack keeps the newest five, newest popped first") {
    using SmatchetGridPaneWindows::detail::PopClosedPane;
    using SmatchetGridPaneWindows::detail::PushClosedPanes;
    std::vector<ClosedPaneDescriptor> stack;
    PushClosedPanes(stack, {Closed("v1"), Closed("v2"), Closed("v3")});
    PushClosedPanes(stack, {Closed("v4"), Closed("v5"), Closed("v6"), Closed("v7")});
    REQUIRE(stack.size() == kClosedPaneStackCap);
    ClosedPaneDescriptor out;
    for (const char* expected : {"v7", "v6", "v5", "v4", "v3"}) {
        REQUIRE(PopClosedPane(stack, out));
        CHECK(out.viewId == expected);
    }
    CHECK(stack.empty());
}

TEST_CASE("Closed panes: popping an empty stack reports false and leaves the output alone") {
    std::vector<ClosedPaneDescriptor> stack;
    ClosedPaneDescriptor out = Closed("keep");
    CHECK_FALSE(SmatchetGridPaneWindows::detail::PopClosedPane(stack, out));
    CHECK(out.viewId == "keep");
}

TEST_CASE("PaneKeys: the pane.focus rows are told apart in the shortcut editor") {
    using smatchet::ui::PaneFocusRowSuffix;
    CHECK(PaneFocusRowSuffix("pane.focus", "{\"index\":3}") == " (tab 3)");
    CHECK(PaneFocusRowSuffix("pane.focus", "{\"index\": 8}") == " (tab 8)");
    CHECK(PaneFocusRowSuffix("pane.focus", "{\"last\":true}") == " (last tab)");
    CHECK(PaneFocusRowSuffix("pane.focus", "{}").empty());
    CHECK(PaneFocusRowSuffix("pane.focus", "{\"index\":0}").empty());
    CHECK(PaneFocusRowSuffix("pane.next", "{\"index\":3}").empty());
}
