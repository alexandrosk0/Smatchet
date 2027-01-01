#include "Ui/ActionKeysPure.h"

#include "Config/KeybindingsConfig.h"

#include <doctest/doctest.h>

using smatchet::ui::ActionKeyAllowed;
using smatchet::ui::ActionKeyContext;
using smatchet::ui::FormatsText;
using smatchet::ui::KeybindingRowSuffix;
using smatchet::ui::KeyboardStamp;
using smatchet::ui::NewIssueButtonShown;
using smatchet::ui::PastesAsPlainText;
using smatchet::ui::RefreshRowSuffix;
using smatchet::ui::WithKeyLine;

TEST_CASE("save keys need the focused pane's keyboard and an unsaved view") {
    for (const char* id : {"view.save_active", "view.save_as_new"}) {
        ActionKeyContext at;
        CHECK_FALSE(ActionKeyAllowed(id, false, at));
        at.focusedPaneHasKeyboard = true;
        CHECK_FALSE(ActionKeyAllowed(id, false, at));
        at.viewUnsaved = true;
        CHECK(ActionKeyAllowed(id, false, at));
        at.typing = true; // a save chord still saves mid-edit, as in a spreadsheet
        CHECK(ActionKeyAllowed(id, false, at));
        at.focusedPaneHasKeyboard = false;
        CHECK_FALSE(ActionKeyAllowed(id, false, at));
    }
}

TEST_CASE("Views dashboard keys act only while the dashboard has the keyboard") {
    ActionKeyContext at;
    CHECK_FALSE(ActionKeyAllowed("view.dashboard.apply", false, at));
    CHECK_FALSE(ActionKeyAllowed("view.dashboard.new_view", false, at));
    at.viewsDashboardHasKeyboard = true;
    CHECK(ActionKeyAllowed("view.dashboard.apply", false, at));
    CHECK(ActionKeyAllowed("view.dashboard.new_view", false, at));
    at.typing = true;
    CHECK(ActionKeyAllowed("view.dashboard.apply", false, at));
    CHECK_FALSE(ActionKeyAllowed("view.dashboard.new_view", false, at));
}

TEST_CASE("F5 stays with the Scripts window while it has the keyboard") {
    ActionKeyContext at;
    CHECK(ActionKeyAllowed("view.refresh_active", true, at));
    at.scriptsHasKeyboard = true;
    CHECK_FALSE(ActionKeyAllowed("view.refresh_active", true, at));
    CHECK_FALSE(ActionKeyAllowed("ui.zoom.in", true, at)); // whatever the user bound to F5
    CHECK(ActionKeyAllowed("view.refresh_active", false, at));
}

TEST_CASE("keys with no rule run from anywhere, and a null id never runs") {
    const ActionKeyContext at;
    CHECK(ActionKeyAllowed("issue.new_draft", false, at));
    CHECK(ActionKeyAllowed("view.refresh_active", false, at));
    CHECK(ActionKeyAllowed("ui.command_palette", false, at));
    CHECK_FALSE(ActionKeyAllowed(nullptr, false, at));
}

TEST_CASE("a key needs the tracker exactly when its menu item does") {
    using smatchet::ui::KeyNeedsTracker;
    for (const char* id : {"ui.command_palette", "ui.open_view", "view.switcher", "view.refresh_active",
                           "issue.new_draft", "view.toggle.bulk_import", "view.toggle.mcp_server"}) {
        CAPTURE(id);
        CHECK(KeyNeedsTracker(id, "{}"));
    }
    const std::string dashboard = "view.toggle.views_dashboard";
    CHECK(KeyNeedsTracker(dashboard, "{\"action\":\"show\",\"via\":\"open_project_view\"}"));
    CHECK_FALSE(KeyNeedsTracker(dashboard, "{\"action\":\"show\"}"));
    CHECK_FALSE(KeyNeedsTracker("view.toggle.preferences", "{\"action\":\"show\"}"));
    CHECK_FALSE(KeyNeedsTracker("view.toggle.log", "{}"));
    CHECK_FALSE(KeyNeedsTracker("", ""));
}

TEST_CASE("the shipped Open Project View row needs the tracker and the Views dashboard row does not") {
    int needs = 0;
    int free = 0;
    for (const Keybinding& b : KeybindingsConfig::Defaults().Bindings) {
        if (b.CommandId == "view.toggle.views_dashboard") {
            ++(smatchet::ui::KeyNeedsTracker(b.CommandId, b.ArgsJson) ? needs : free);
        }
    }
    CHECK(needs == 1);
    CHECK(free == 1);
}

TEST_CASE("Ctrl+Shift+V pastes only over a text field and only with exactly those modifiers") {
    CHECK(PastesAsPlainText(true, true, true, false, false, true));
    CHECK_FALSE(PastesAsPlainText(false, true, true, false, false, true));
    CHECK_FALSE(PastesAsPlainText(true, false, true, false, false, true));
    CHECK_FALSE(PastesAsPlainText(true, true, false, false, false, true));
    CHECK_FALSE(PastesAsPlainText(true, true, true, true, false, true));
    CHECK_FALSE(PastesAsPlainText(true, true, true, false, true, true));
    CHECK_FALSE(PastesAsPlainText(true, true, true, false, false, false));
}

TEST_CASE("Ctrl+B and Ctrl+I format only in a description or comment box and only with Ctrl alone") {
    CHECK(FormatsText(true, true, false, false, false, true));
    CHECK_FALSE(FormatsText(false, true, false, false, false, true));
    CHECK_FALSE(FormatsText(true, false, false, false, false, true));
    CHECK_FALSE(FormatsText(true, true, true, false, false, true));
    CHECK_FALSE(FormatsText(true, true, false, true, false, true));
    CHECK_FALSE(FormatsText(true, true, false, false, true, true));
    CHECK_FALSE(FormatsText(true, true, false, false, false, false));
}

TEST_CASE("a keyboard stamp holds for the frame after it and then expires") {
    KeyboardStamp stamp;
    CHECK_FALSE(stamp.HeldAt(0));
    stamp.Note(10);
    CHECK(stamp.HeldAt(10));
    CHECK(stamp.HeldAt(11));
    CHECK_FALSE(stamp.HeldAt(12));
}

TEST_CASE("only the full refresh row gets a suffix") {
    CHECK(RefreshRowSuffix("view.refresh_active", "{}").empty());
    CHECK(RefreshRowSuffix("view.refresh_active", "{\"full\":false}").empty());
    CHECK(RefreshRowSuffix("view.refresh_active", "{\"full\":true}") == " (full download)");
    CHECK(RefreshRowSuffix("view.refresh_active", "{ \"full\": true }") == " (full download)");
    CHECK(RefreshRowSuffix("view.refresh_active", "{\"full\":false,\"x\":true}").empty());
    CHECK(RefreshRowSuffix("view.next", "{\"full\":true}").empty());
}

TEST_CASE("a shortcut row's suffix tells rows of one command apart") {
    CHECK(KeybindingRowSuffix("view.refresh_active", "{\"full\":true}") == " (full download)");
    CHECK(KeybindingRowSuffix("view.refresh_active", "{}").empty());
    CHECK(KeybindingRowSuffix("pane.focus", "{\"index\":3}") == " (tab 3)");
    CHECK(KeybindingRowSuffix("pane.focus", "{\"last\":true}") == " (last tab)");
    CHECK(KeybindingRowSuffix("ui.zoom.in", "{}").empty());
    CHECK(KeybindingRowSuffix("view.toggle.views_dashboard", "{\"action\":\"show\",\"via\":\"open_project_view\"}") ==
          " (File menu)");
    CHECK(KeybindingRowSuffix("view.toggle.views_dashboard", "{\"action\":\"show\"}").empty());
}

TEST_CASE("a button tooltip names every key bound to its command, and none for a cleared row") {
    KeybindingsConfig cfg = KeybindingsConfig::Defaults();
    const std::string keys = BoundHotkeyDisplayAll(cfg.Bindings, "view.refresh_active", "{}");
    CHECK(WithKeyLine("Lead.", "Keys: ", keys) == "Lead.\nKeys: F5 / Ctrl+R");
    CHECK(WithKeyLine("Lead.", "Keys: ", BoundHotkeyDisplayAll(cfg.Bindings, "issue.new_draft", "{}")) ==
          "Lead.\nKeys: Ctrl+N");
    CHECK(WithKeyLine("Lead.", "Keys: ", BoundHotkeyDisplayAll(cfg.Bindings, "pane.new", "{}")) ==
          "Lead.\nKeys: Ctrl+T");
    const int row = cfg.FindBindingIndex("issue.new_draft", "{}");
    REQUIRE(row >= 0);
    cfg.Bindings[static_cast<std::size_t>(row)].Hotkeys.clear();
    CHECK(WithKeyLine("Lead.", "Keys: ", BoundHotkeyDisplayAll(cfg.Bindings, "issue.new_draft", "{}")) == "Lead.");
}

TEST_CASE("NewIssueDraftAllowed: only the Read-only preference refuses a new draft") {
    CHECK(smatchet::ui::NewIssueDraftAllowed(false));
    CHECK_FALSE(smatchet::ui::NewIssueDraftAllowed(true));
}

TEST_CASE("NewIssueButtonShown: the header button waits for a first tracker answer and obeys Read-only") {
    CHECK(NewIssueButtonShown(/*trackerEverReached=*/true, /*readOnlyPreference=*/false));
    CHECK_FALSE(NewIssueButtonShown(/*trackerEverReached=*/false, /*readOnlyPreference=*/false));
    CHECK_FALSE(NewIssueButtonShown(/*trackerEverReached=*/true, /*readOnlyPreference=*/true));
}
