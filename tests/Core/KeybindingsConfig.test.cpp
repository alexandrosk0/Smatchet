// Pure-logic tests for the rebindable keybinding table: KeybindingsConfig::Defaults()
// parity with the migrated hardcoded shortcut set, JSON round-trip, and the
// malformed-binding skip / missing-field default behaviour of from_json.
// docs/plans/shipped/keyboard-shortcuts-rebindable.md.

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include "Config/FixedShortcuts.h"
#include "Config/KeybindingsConfig.h"
#include "Ui/FixedShortcutsPure.h"

#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

struct ExpectedBinding {
    // Nullptr-terminated alias set. C++14 aggregate init zero-fills the tail, so a
    // single-combo row still writes just {"Ctrl+B"} and the rest read back as nullptr.
    // Cap 5 so zoom.in's four aliases still leave a nullptr terminator for the counter.
    const char* hotkeys[5];
    const char* commandId;
    const char* argsJson;
};

// Exact parity with KeybindingsConfig::Defaults() — order matters (first-seen wins
// at dispatch). If a default shortcut is added/removed/retargeted, update this table
// in the same change so the parity check stays a real guard, not a rubber stamp.
const ExpectedBinding kExpectedDefaults[] = {
    {{"Ctrl+B"}, "view.sidebar.primary", "{\"action\":\"toggle\"}"},
    {{"Ctrl+Alt+B"}, "view.sidebar.secondary", "{\"action\":\"toggle\"}"},
    {{"Ctrl+J"}, "view.panel.bottom", "{\"action\":\"toggle\"}"},
    {{"Ctrl+Shift+A"}, "view.assistant", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+F"}, "view.toggle.performance", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+D"}, "view.toggle.plan_doc_viewer", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+I"}, "view.toggle.bulk_import", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+X"}, "view.toggle.bulk_export", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+K"}, "view.toggle.mcp_server", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+L"}, "view.toggle.scripts", "{\"action\":\"show\"}"},
    {{"Ctrl+,"}, "view.toggle.preferences", "{\"action\":\"show\"}"},
    {{"Ctrl+Alt+D"}, "app.dock_debug.toggle", "{}"},
    {{"F11"}, "app.fullscreen.toggle", "{}"},
    {{"Ctrl+Shift+P", "Ctrl+K"}, "ui.command_palette", "{}"},
    {{"Ctrl+Shift+B"}, "app.bug_report.open", "{}"},
    // Menu-bar shortcuts wired by keybindings-menu-shortcuts-fix.md.
    // Zoom carries alias combos (docs/plans/keybindings-multi-combo.md): "Ctrl and +"
    // is Ctrl+Shift+= on a US layout, keypad variants are layout-independent, and
    // Ctrl+MouseWheelUp/Down match the browser zoom habit.
    {{"Ctrl+=", "Ctrl+Shift+=", "Ctrl+NumAdd", "Ctrl+MouseWheelUp"}, "ui.zoom.in", "{}"},
    {{"Ctrl+-", "Ctrl+NumSubtract", "Ctrl+MouseWheelDown"}, "ui.zoom.out", "{}"},
    {{"Ctrl+0", "Ctrl+Num0"}, "ui.zoom.reset", "{}"},
    // ui.open_view has no default key: Ctrl+Shift+V pastes as plain text in every text field.
    {{"Ctrl+Shift+G"}, "grid.clear_selection", "{}"},
    // Grid search focus (input UX audit #60); seeded into existing configs via
    // migrated_grid_search_focus_hotkey_v1.
    {{"Ctrl+F", "/"}, "grid.search.focus", "{}"},
    {{"Ctrl+O"}, "view.toggle.views_dashboard", "{\"action\":\"show\",\"via\":\"open_project_view\"}"},
    {{"Ctrl+Shift+E"}, "view.toggle.views_dashboard", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+U"}, "view.toggle.log", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+M"}, "view.toggle.backend_audit", "{\"action\":\"show\"}"},
    {{"Ctrl+Shift+N"}, "view.toggle.source_annotate", "{\"action\":\"toggle\"}"},
    // Notifications reveal — added with the notifications → view.toggle.notifications
    // rename (UX critique M8); seeded into existing configs via migrated_menu_shortcuts_v2.
    {{"Ctrl+Shift+Y"}, "view.toggle.notifications", "{\"action\":\"show\"}"},
    // Quick-create issue popup (quick-create-issue-unreal-context plan). Ctrl+Shift+J is
    // reserved by the Unreal host for the overlay visibility toggle — never seed it here.
    {{"Ctrl+Shift+T"}, "issue.quick_create.open", "{}"},
    // Keyboard equivalents for pointer gestures (docs/plans/input-ux-w2-gesture-keys.md); seeded into existing
    // configs via migrated_gesture_keys_v1.
    {{"Alt+Up"}, "ui.list.move_up", "{}"},
    {{"Alt+Down"}, "ui.list.move_down", "{}"},
    {{"Delete"}, "ui.list.remove", "{}"},
    {{"Shift+Alt+Down", "Shift+Alt+Right"}, "ui.splitter.grow", "{}"},
    {{"Shift+Alt+Up", "Shift+Alt+Left"}, "ui.splitter.shrink", "{}"},
    {{"Ctrl+Alt+PageUp"}, "view.panel.grow", "{}"},
    {{"Ctrl+Alt+PageDown"}, "view.panel.shrink", "{}"},
    // Primary actions with no key before the input UX audit (§ 4.4); seeded into existing configs
    // via migrated_action_keys_v1.
    {{"Ctrl+Shift+,"}, "preferences.search.focus", "{}"},
    {{"Ctrl+PageDown"}, "view.next", "{}"},
    {{"Ctrl+PageUp"}, "view.previous", "{}"},
    // Tab keys (INPUT_UX_AUDIT.md #143-#145); seeded into existing configs via migrated_tab_keys_v1.
    {{"Ctrl+W", "Ctrl+F4"}, "pane.close", "{}"},
    {{"Ctrl+T"}, "pane.new", "{}"},
    {{"Ctrl+Tab"}, "pane.next", "{}"},
    {{"Ctrl+Shift+Tab"}, "pane.prev", "{}"},
    {{"Ctrl+1"}, "pane.focus", "{\"index\":1}"},
    {{"Ctrl+2"}, "pane.focus", "{\"index\":2}"},
    {{"Ctrl+3"}, "pane.focus", "{\"index\":3}"},
    {{"Ctrl+4"}, "pane.focus", "{\"index\":4}"},
    {{"Ctrl+5"}, "pane.focus", "{\"index\":5}"},
    {{"Ctrl+6"}, "pane.focus", "{\"index\":6}"},
    {{"Ctrl+7"}, "pane.focus", "{\"index\":7}"},
    {{"Ctrl+8"}, "pane.focus", "{\"index\":8}"},
    {{"Ctrl+9"}, "pane.focus", "{\"last\":true}"},
    // Grid columns and sort rules from the keyboard (docs/plans/input-ux-w4-keyboard-remainders.md); seeded
    // into existing configs via migrated_grid_column_keys_v1.
    {{"Alt+Left"}, "grid.column.move_left", "{}"},
    {{"Alt+Right"}, "grid.column.move_right", "{}"},
    {{"Alt+-"}, "grid.column.narrow", "{}"},
    {{"Alt+="}, "grid.column.widen", "{}"},
    {{"Shift+Alt+S"}, "grid.sort.edit", "{}"},
    // The focused column of a read-only table; seeded into existing configs via migrated_table_column_keys_v1.
    {{"Shift+Alt+="}, "ui.table.column_grow", "{}"},
    {{"Shift+Alt+-"}, "ui.table.column_shrink", "{}"},
    // App-wide action keys (INPUT_UX_AUDIT.md #147-#151, #157); seeded into existing configs via
    // migrated_global_keys_v1.
    {{"F5", "Ctrl+R"}, "view.refresh_active", "{}"},
    {{"Ctrl+Shift+R", "Ctrl+F5"}, "view.refresh_active", "{\"full\":true}"},
    {{"Ctrl+N"}, "issue.new_draft", "{}"},
    {{"Ctrl+S"}, "view.save_active", "{}"},
    {{"Ctrl+Shift+S"}, "view.save_as_new", "{}"},
    {{"Alt+N"}, "view.dashboard.new_view", "{}"},
    {{"Ctrl+Enter"}, "view.dashboard.apply", "{}"},
    {{"F1", "Shift+/"}, "app.shortcuts.open", "{}"},
};

} // namespace

TEST_CASE("KeybindingsConfig::Defaults() reproduces the migrated hardcoded set") {
    const KeybindingsConfig c = KeybindingsConfig::Defaults();
    const size_t expectedCount = sizeof(kExpectedDefaults) / sizeof(kExpectedDefaults[0]);
    REQUIRE(c.Bindings.size() == expectedCount);
    for (size_t i = 0; i < expectedCount; ++i) {
        const Keybinding& b = c.Bindings[i];
        const ExpectedBinding& e = kExpectedDefaults[i];
        std::size_t expectedCombos = 0;
        while (expectedCombos < 5U && e.hotkeys[expectedCombos] != nullptr) {
            ++expectedCombos;
        }
        REQUIRE_MESSAGE(b.Hotkeys.size() == expectedCombos, e.hotkeys[0]);
        for (std::size_t h = 0; h < expectedCombos; ++h) {
            CHECK_MESSAGE(b.Hotkeys[h] == std::string(e.hotkeys[h]), e.hotkeys[h]);
        }
        CHECK_MESSAGE(b.CommandId == std::string(e.commandId), e.commandId);
        CHECK_MESSAGE(b.ArgsJson == std::string(e.argsJson), e.hotkeys[0]);
        CHECK(b.Enabled);
    }
}

TEST_CASE("Keybinding to_json emits the wire fields, dual-writing hotkey + hotkeys") {
    Keybinding b;
    b.CommandId = "view.toggle.performance";
    b.Hotkeys.push_back("Ctrl+Shift+F");
    b.ArgsJson = "{\"action\":\"show\"}";
    b.Enabled = false;

    const nlohmann::json j = b;
    CHECK(j.at("command_id").get<std::string>() == "view.toggle.performance");
    CHECK(j.at("hotkey").get<std::string>() == "Ctrl+Shift+F");
    CHECK(j.at("args_json").get<std::string>() == "{\"action\":\"show\"}");
    CHECK(j.at("enabled").get<bool>() == false);
    REQUIRE(j.at("hotkeys").is_array());
    REQUIRE(j.at("hotkeys").size() == 1);
    CHECK(j.at("hotkeys")[0].get<std::string>() == "Ctrl+Shift+F");

    // The legacy scalar carries the PRIMARY combo so an older build reading this file
    // still gets a working shortcut instead of an unbound action.
    Keybinding multi;
    multi.CommandId = "ui.zoom.in";
    multi.Hotkeys.push_back("Ctrl+=");
    multi.Hotkeys.push_back("Ctrl+Shift+=");
    const nlohmann::json jm = multi;
    CHECK(jm.at("hotkey").get<std::string>() == "Ctrl+=");
    CHECK(jm.at("hotkeys").size() == 2);
}

TEST_CASE("Keybinding from_json fills defaults for missing fields") {
    const nlohmann::json empty = nlohmann::json::object();
    const Keybinding b = empty.get<Keybinding>();
    CHECK(b.CommandId.empty());
    CHECK(b.Hotkeys.empty());
    CHECK(b.PrimaryHotkey().empty());
    CHECK(b.ArgsJson == "{}"); // args_json default is an empty JSON object literal
    CHECK(b.Enabled);          // enabled default is true
}

TEST_CASE("Keybinding from_json reads the legacy scalar and the alias list together") {
    // A config written before combos were a list: scalar only -> a one-combo set.
    nlohmann::json legacy = nlohmann::json::object();
    legacy["command_id"] = "ui.zoom.in";
    legacy["hotkey"] = "Ctrl+=";
    const Keybinding fromLegacy = legacy.get<Keybinding>();
    REQUIRE(fromLegacy.Hotkeys.size() == 1);
    CHECK(fromLegacy.Hotkeys[0] == "Ctrl+=");

    // List only -> order preserved.
    nlohmann::json listOnly = nlohmann::json::object();
    listOnly["command_id"] = "ui.zoom.in";
    listOnly["hotkeys"] = nlohmann::json::array({"Ctrl+=", "Ctrl+Shift+=", "Ctrl+NumAdd"});
    const Keybinding fromList = listOnly.get<Keybinding>();
    REQUIRE(fromList.Hotkeys.size() == 3);
    CHECK(fromList.Hotkeys[0] == "Ctrl+=");
    CHECK(fromList.Hotkeys[2] == "Ctrl+NumAdd");

    // Both, with the scalar duplicating hotkeys[0] — the shape a current build writes.
    // Must de-dup, so a save/load round-trip is a no-op rather than growing the set.
    nlohmann::json both = nlohmann::json::object();
    both["command_id"] = "ui.zoom.in";
    both["hotkey"] = "Ctrl+=";
    both["hotkeys"] = nlohmann::json::array({"Ctrl+=", "Ctrl+Shift+="});
    const Keybinding fromBoth = both.get<Keybinding>();
    REQUIRE(fromBoth.Hotkeys.size() == 2);
    CHECK(fromBoth.Hotkeys[0] == "Ctrl+=");

    // Both, disjoint (hand-edited): the scalar is appended last, never dropped.
    nlohmann::json disjoint = nlohmann::json::object();
    disjoint["command_id"] = "ui.zoom.in";
    disjoint["hotkey"] = "Ctrl+Up";
    disjoint["hotkeys"] = nlohmann::json::array({"Ctrl+="});
    const Keybinding fromDisjoint = disjoint.get<Keybinding>();
    REQUIRE(fromDisjoint.Hotkeys.size() == 2);
    CHECK(fromDisjoint.Hotkeys[0] == "Ctrl+=");
    CHECK(fromDisjoint.Hotkeys[1] == "Ctrl+Up");

    // Stray non-string / empty entries are skipped, the rest of the set survives.
    nlohmann::json messy = nlohmann::json::object();
    messy["command_id"] = "ui.zoom.in";
    messy["hotkeys"] = nlohmann::json::array({"Ctrl+=", 7, "", "Ctrl+NumAdd"});
    const Keybinding fromMessy = messy.get<Keybinding>();
    REQUIRE(fromMessy.Hotkeys.size() == 2);
    CHECK(fromMessy.Hotkeys[0] == "Ctrl+=");
    CHECK(fromMessy.Hotkeys[1] == "Ctrl+NumAdd");
}

TEST_CASE("KeybindingsConfig survives a full JSON round-trip") {
    const KeybindingsConfig original = KeybindingsConfig::Defaults();
    const nlohmann::json j = original;
    const KeybindingsConfig back = j.get<KeybindingsConfig>();

    REQUIRE(back.Bindings.size() == original.Bindings.size());
    for (size_t i = 0; i < original.Bindings.size(); ++i) {
        CHECK(back.Bindings[i].CommandId == original.Bindings[i].CommandId);
        CHECK(back.Bindings[i].Hotkeys == original.Bindings[i].Hotkeys);
        CHECK(back.Bindings[i].ArgsJson == original.Bindings[i].ArgsJson);
        CHECK(back.Bindings[i].Enabled == original.Bindings[i].Enabled);
    }
}

TEST_CASE("KeybindingsConfig from_json skips malformed bindings, keeps the rest") {
    // One well-formed object, one non-object entry, and one object whose command_id
    // is the wrong JSON type (number, not string) — the latter throws inside
    // j.value() and is caught + skipped. Only the well-formed binding survives.
    const nlohmann::json j = {
        {"bindings", nlohmann::json::array({
                         {{"command_id", "view.toggle.performance"},
                          {"hotkey", "Ctrl+Shift+F"},
                          {"args_json", "{}"},
                          {"enabled", true}},
                         42,                  // non-object — skipped
                         {{"command_id", 5}}, // command_id wrong type — throws, skipped
                     })},
    };
    const KeybindingsConfig c = j.get<KeybindingsConfig>();
    REQUIRE(c.Bindings.size() == 1);
    CHECK(c.Bindings[0].CommandId == "view.toggle.performance");
    CHECK(c.Bindings[0].PrimaryHotkey() == "Ctrl+Shift+F");
}

TEST_CASE("KeybindingsConfig from_json yields an empty table when bindings is absent or not an array") {
    const KeybindingsConfig none = nlohmann::json::object().get<KeybindingsConfig>();
    CHECK(none.Bindings.empty());

    const nlohmann::json notArray = {{"bindings", "nope"}};
    const KeybindingsConfig bad = notArray.get<KeybindingsConfig>();
    CHECK(bad.Bindings.empty());
}

TEST_CASE("FindBindingIndex keys on (commandId, argsJson), not commandId alone") {
    KeybindingsConfig c;
    c.Bindings.push_back(Keybinding());
    c.Bindings[0].CommandId = "view.sidebar.primary";
    c.Bindings[0].ArgsJson = "{\"action\":\"toggle\"}";
    c.Bindings.push_back(Keybinding());
    c.Bindings[1].CommandId = "view.sidebar.primary";
    c.Bindings[1].ArgsJson = "{\"action\":\"show\"}";

    CHECK(c.FindBindingIndex("view.sidebar.primary", "{\"action\":\"toggle\"}") == 0);
    CHECK(c.FindBindingIndex("view.sidebar.primary", "{\"action\":\"show\"}") == 1);
    CHECK(c.FindBindingIndex("view.sidebar.primary", "{}") == -1);
    CHECK(c.FindBindingIndex("nope", "{}") == -1);
}

TEST_CASE("SetBindingHotkey upserts: mutates an existing row, appends a new one") {
    KeybindingsConfig c = KeybindingsConfig::Defaults();
    const size_t before = c.Bindings.size();

    // Existing action (app.bug_report.open / "{}") — mutate in place, no growth.
    const int idx = c.SetBindingHotkey("app.bug_report.open", "{}", "Ctrl+Alt+G");
    CHECK(idx >= 0);
    CHECK(c.Bindings.size() == before);
    CHECK(c.Bindings[static_cast<size_t>(idx)].PrimaryHotkey() == "Ctrl+Alt+G");
    CHECK(c.Bindings[static_cast<size_t>(idx)].CommandId == "app.bug_report.open");

    // Re-enable on upsert: a disabled row comes back enabled.
    c.Bindings[static_cast<size_t>(idx)].Enabled = false;
    c.SetBindingHotkey("app.bug_report.open", "{}", "Ctrl+Alt+H");
    CHECK(c.Bindings[static_cast<size_t>(idx)].Enabled);

    // New action — appends.
    const int added = c.SetBindingHotkey("view.export", "{}", "Ctrl+E");
    CHECK(added == static_cast<int>(c.Bindings.size()) - 1);
    CHECK(c.Bindings.size() == before + 1);
    CHECK(c.Bindings[static_cast<size_t>(added)].PrimaryHotkey() == "Ctrl+E");
    CHECK(c.Bindings[static_cast<size_t>(added)].Enabled);
}

TEST_CASE("SetBindingHotkey REPLACES the alias set, it does not append") {
    // "This action's shortcut is now X" — the quick-bind popup and every config
    // migration mean exactly that, so a multi-combo action collapses to one combo.
    // AddBindingHotkey is the additive door.
    KeybindingsConfig c = KeybindingsConfig::Defaults();
    const int zi = c.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zi >= 0);
    REQUIRE(c.Bindings[static_cast<size_t>(zi)].Hotkeys.size() == 4);

    c.SetBindingHotkey("ui.zoom.in", "{}", "Ctrl+Up");
    REQUIRE(c.Bindings[static_cast<size_t>(zi)].Hotkeys.size() == 1);
    CHECK(c.Bindings[static_cast<size_t>(zi)].Hotkeys[0] == "Ctrl+Up");

    // An empty hotkey leaves the row listed but unbound (still rebindable in the editor).
    c.SetBindingHotkey("ui.zoom.in", "{}", "");
    CHECK(c.Bindings[static_cast<size_t>(zi)].Hotkeys.empty());
    CHECK(c.FindBindingIndex("ui.zoom.in", "{}") == zi);
}

TEST_CASE("AddBindingHotkey / RemoveBindingHotkey manage one alias at a time") {
    KeybindingsConfig c = KeybindingsConfig::Defaults();
    const int zi = c.FindBindingIndex("ui.zoom.out", "{}");
    REQUIRE(zi >= 0);
    const size_t rows = c.Bindings.size();
    REQUIRE(c.Bindings[static_cast<size_t>(zi)].Hotkeys.size() == 3);

    CHECK(c.AddBindingHotkey("ui.zoom.out", "{}", "Ctrl+Down") == zi);
    CHECK(c.Bindings[static_cast<size_t>(zi)].Hotkeys.size() == 4);
    CHECK(c.Bindings.size() == rows); // adds a combo, not a row

    // Duplicate add is a no-op on the set.
    c.AddBindingHotkey("ui.zoom.out", "{}", "Ctrl+Down");
    CHECK(c.Bindings[static_cast<size_t>(zi)].Hotkeys.size() == 4);

    // Empty is rejected outright.
    CHECK(c.AddBindingHotkey("ui.zoom.out", "{}", "") == -1);

    // Adding to an unknown action appends a fresh row.
    const int added = c.AddBindingHotkey("view.export", "{}", "Ctrl+E");
    CHECK(added == static_cast<int>(c.Bindings.size()) - 1);
    CHECK(c.Bindings.size() == rows + 1);

    // Adding re-enables a disabled action.
    c.Bindings[static_cast<size_t>(zi)].Enabled = false;
    c.AddBindingHotkey("ui.zoom.out", "{}", "Ctrl+PageDown");
    CHECK(c.Bindings[static_cast<size_t>(zi)].Enabled);

    CHECK(c.RemoveBindingHotkey("ui.zoom.out", "{}", "Ctrl+Down"));
    CHECK(c.Bindings[static_cast<size_t>(zi)].Hotkeys.size() == 4); // 3 defaults + Ctrl+PageDown
    CHECK_FALSE(c.Bindings[static_cast<size_t>(zi)].HasHotkey("Ctrl+Down"));
    CHECK_FALSE(c.RemoveBindingHotkey("ui.zoom.out", "{}", "Ctrl+Down")); // already gone
    CHECK_FALSE(c.RemoveBindingHotkey("nope", "{}", "Ctrl+Down"));        // unknown action

    // Removing the LAST combo keeps the row listed and unbound — same contract as
    // "Clear", so the action stays visible and rebindable in the editor.
    while (!c.Bindings[static_cast<size_t>(zi)].Hotkeys.empty()) {
        c.RemoveBindingHotkey("ui.zoom.out", "{}", c.Bindings[static_cast<size_t>(zi)].Hotkeys[0]);
    }
    CHECK(c.FindBindingIndex("ui.zoom.out", "{}") == zi);
}

TEST_CASE("Keybinding combo accessors dedup, preserve order, and report outcomes") {
    Keybinding b;
    CHECK(b.PrimaryHotkey().empty());
    CHECK_FALSE(b.HasHotkey("Ctrl+="));

    CHECK(b.AddHotkey("Ctrl+="));
    CHECK(b.AddHotkey("Ctrl+Shift+="));
    CHECK_FALSE(b.AddHotkey("Ctrl+=")); // duplicate
    CHECK_FALSE(b.AddHotkey(""));       // empty
    REQUIRE(b.Hotkeys.size() == 2);
    CHECK(b.PrimaryHotkey() == "Ctrl+="); // primary is the FIRST combo, insertion-ordered

    CHECK(b.RemoveHotkey("Ctrl+="));
    CHECK(b.PrimaryHotkey() == "Ctrl+Shift+="); // the next alias becomes primary
    CHECK_FALSE(b.RemoveHotkey("Ctrl+="));
}

TEST_CASE("RemoveBinding erases the matching action and reports the outcome") {
    KeybindingsConfig c = KeybindingsConfig::Defaults();
    const size_t before = c.Bindings.size();

    CHECK(c.RemoveBinding("app.fullscreen.toggle", "{}"));
    CHECK(c.Bindings.size() == before - 1);
    CHECK(c.FindBindingIndex("app.fullscreen.toggle", "{}") == -1);

    // Second remove of the same action is a no-op false.
    CHECK_FALSE(c.RemoveBinding("app.fullscreen.toggle", "{}"));
    CHECK(c.Bindings.size() == before - 1);
}

TEST_CASE("BoundHotkeyDisplayForArgs resolves distinct-args bindings to distinct keys") {
    // One command id, two args, two keys — the menu's "Open Project View" vs
    // "Views Dashboard" case. String equality alone can't tell them apart from the
    // wrong key; semantic args matching must pick the right Hotkey for each.
    const KeybindingsConfig c = KeybindingsConfig::Defaults();
    CHECK(BoundHotkeyDisplayForArgs(c.Bindings, "view.toggle.views_dashboard",
                                    "{\"action\":\"show\",\"via\":\"open_project_view\"}") == "Ctrl+O");
    CHECK(BoundHotkeyDisplayForArgs(c.Bindings, "view.toggle.views_dashboard", "{\"action\":\"show\"}") ==
          "Ctrl+Shift+E");
}

TEST_CASE("BoundHotkeyDisplayForArgs matches args by JSON semantics, not string bytes") {
    std::vector<Keybinding> bindings;
    Keybinding b;
    b.CommandId = "view.toggle.views_dashboard";
    b.Hotkeys.push_back("Ctrl+O");
    b.ArgsJson = "{\"action\":\"show\",\"via\":\"open_project_view\"}";
    b.Enabled = true;
    bindings.push_back(b);

    // Same object, keys in the opposite order — semantic equality must still match.
    CHECK(BoundHotkeyDisplayForArgs(bindings, "view.toggle.views_dashboard",
                                    "{\"via\":\"open_project_view\",\"action\":\"show\"}") == "Ctrl+O");
}

TEST_CASE("BoundHotkeyDisplayForArgs treats empty and \"{}\" args as equivalent") {
    std::vector<Keybinding> bindings;
    Keybinding b;
    b.CommandId = "ui.zoom.in";
    b.Hotkeys.push_back("Ctrl+=");
    b.ArgsJson = "{}";
    b.Enabled = true;
    bindings.push_back(b);

    CHECK(BoundHotkeyDisplayForArgs(bindings, "ui.zoom.in", "{}") == "Ctrl+=");
    CHECK(BoundHotkeyDisplayForArgs(bindings, "ui.zoom.in", "") == "Ctrl+=");

    // An empty-args query must NOT match a non-empty-args binding.
    bindings[0].ArgsJson = "{\"delta\":1}";
    CHECK(BoundHotkeyDisplayForArgs(bindings, "ui.zoom.in", "{}").empty());
}

TEST_CASE("BoundHotkeyDisplayForArgs rejects deeply nested args and compares them as empty") {
    // Args come from the user-editable keybindings file. A depth bomb must be rejected by the bounded
    // parse (an unbounded one overflows the stack tearing the DOM down) and then count as empty args.
    const std::string bomb = std::string(100000, '[') + std::string(100000, ']');
    std::vector<Keybinding> bindings;
    Keybinding b;
    b.CommandId = "ui.zoom.in";
    b.Hotkeys.push_back("Ctrl+=");
    b.ArgsJson = bomb;
    b.Enabled = true;
    bindings.push_back(b);

    CHECK(BoundHotkeyDisplayForArgs(bindings, "ui.zoom.in", "{}") == "Ctrl+=");
    bindings[0].ArgsJson = "{}";
    CHECK(BoundHotkeyDisplayForArgs(bindings, "ui.zoom.in", bomb) == "Ctrl+=");
}

TEST_CASE("BoundHotkeyDisplayForArgs returns empty for unbound or disabled bindings") {
    const KeybindingsConfig c = KeybindingsConfig::Defaults();
    // No such command id.
    CHECK(BoundHotkeyDisplayForArgs(c.Bindings, "no.such.command", "{}").empty());

    // Right command, wrong args — no match.
    CHECK(BoundHotkeyDisplayForArgs(c.Bindings, "view.toggle.log", "{\"action\":\"hide\"}").empty());

    // A disabled binding is skipped.
    std::vector<Keybinding> bindings;
    Keybinding b;
    b.CommandId = "ui.zoom.in";
    b.Hotkeys.push_back("Ctrl+=");
    b.ArgsJson = "{}";
    b.Enabled = false;
    bindings.push_back(b);
    CHECK(BoundHotkeyDisplayForArgs(bindings, "ui.zoom.in", "{}").empty());
}

TEST_CASE("BoundHotkeyDisplay* surface the PRIMARY combo, BoundHotkeyDisplayAll the whole set") {
    // Menus, palette rows and menu-bar shortcut columns are too narrow for a list, so
    // the single-combo helpers must keep returning exactly one combo even now that an
    // action can carry three. Pinned explicitly so a future "join them all" change to
    // these helpers breaks a test rather than the menu layout.
    const KeybindingsConfig c = KeybindingsConfig::Defaults();
    CHECK(BoundHotkeyDisplay(c.Bindings, "ui.zoom.in") == "Ctrl+=");
    CHECK(BoundHotkeyDisplayForArgs(c.Bindings, "ui.zoom.in", "{}") == "Ctrl+=");

    // Roomy surfaces (toolbar tooltip, quick-bind "also bound" line) get everything.
    CHECK(BoundHotkeyDisplayAll(c.Bindings, "ui.zoom.in", "{}") ==
          "Ctrl+= / Ctrl+Shift+= / Ctrl+NumAdd / Ctrl+MouseWheelUp");
    CHECK(BoundHotkeyDisplayAll(c.Bindings, "ui.zoom.out", "{}", ", ") ==
          "Ctrl+-, Ctrl+NumSubtract, Ctrl+MouseWheelDown");

    // A single-combo action reads the same through both doors.
    CHECK(BoundHotkeyDisplayAll(c.Bindings, "app.fullscreen.toggle", "{}") == "F11");

    // Unbound / unknown / disabled all yield "".
    CHECK(BoundHotkeyDisplayAll(c.Bindings, "no.such.command", "{}").empty());
    std::vector<Keybinding> disabled;
    Keybinding b;
    b.CommandId = "ui.zoom.in";
    b.Hotkeys.push_back("Ctrl+=");
    b.ArgsJson = "{}";
    b.Enabled = false;
    disabled.push_back(b);
    CHECK(BoundHotkeyDisplayAll(disabled, "ui.zoom.in", "{}").empty());
}

// RepairSeededChordCollisions relies on this: a chord on two rows that both hold it as their own
// default could not be attributed to a seed. A new default that reuses a chord fails here.
TEST_CASE("KeybindingsConfig Defaults() puts no chord on two identities") {
    const KeybindingsConfig d = KeybindingsConfig::Defaults();
    for (std::size_t i = 0; i < d.Bindings.size(); ++i) {
        for (const std::string& hotkey : d.Bindings[i].Hotkeys) {
            for (std::size_t j = i + 1; j < d.Bindings.size(); ++j) {
                INFO(hotkey << " on " << d.Bindings[i].CommandId << " and " << d.Bindings[j].CommandId);
                CHECK_FALSE(d.Bindings[j].HasHotkey(hotkey));
            }
        }
    }
}

// "Close view" means close the focused pane, never delete a saved view (INPUT_UX_AUDIT.md #143): no default
// key may run a command that deletes anything, and pane.reopen stays unbound because Ctrl+Shift+T is
// Quick Create.
TEST_CASE("KeybindingsConfig Defaults() binds no deleting command, and not pane.reopen") {
    const KeybindingsConfig d = KeybindingsConfig::Defaults();
    for (const Keybinding& b : d.Bindings) {
        INFO(b.CommandId);
        CHECK(b.CommandId.find("delete") == std::string::npos);
        CHECK(b.CommandId != "pane.reopen");
    }
    const int close = d.FindBindingIndex("pane.close", "{}");
    REQUIRE(close >= 0);
    CHECK(d.Bindings[static_cast<std::size_t>(close)].HasHotkey("Ctrl+W"));
    CHECK(d.FindBindingIndex("issue.quick_create.open", "{}") >= 0);
    CHECK(d.Bindings[static_cast<std::size_t>(d.FindBindingIndex("issue.quick_create.open", "{}"))].HasHotkey(
        "Ctrl+Shift+T"));
}

namespace {
Keybinding MakeRow(const char* commandId, std::vector<std::string> hotkeys, const char* argsJson = "{}",
                   bool enabled = true) {
    Keybinding b;
    b.CommandId = commandId;
    b.Hotkeys = std::move(hotkeys);
    b.ArgsJson = argsJson;
    b.Enabled = enabled;
    return b;
}

KeybindingsConfig SyntheticDefaults() {
    KeybindingsConfig d;
    d.Bindings.push_back(MakeRow("seeded.a", {"Ctrl+1", "Ctrl+2"}));
    d.Bindings.push_back(MakeRow("seeded.b", {"Ctrl+3"}));
    d.Bindings.push_back(MakeRow("other.c", {"Ctrl+9"}));
    return d;
}
} // namespace

TEST_CASE("RepairSeededChordCollisions removes a seeded default chord a non-default holder has") {
    KeybindingsConfig kb;
    kb.Bindings.push_back(MakeRow("seeded.a", {"Ctrl+1", "Ctrl+2"}));
    kb.Bindings.push_back(MakeRow("user.x", {"Ctrl+2"}, "{\"k\":1}"));
    std::vector<KeybindingChordRemoval> removals;

    CHECK(RepairSeededChordCollisions(kb, SyntheticDefaults(), {"seeded.a"}, &removals) == 1);

    REQUIRE(kb.Bindings.size() == 2);
    CHECK(kb.Bindings[0].Hotkeys == std::vector<std::string>{"Ctrl+1"});
    CHECK(kb.Bindings[1].Hotkeys == std::vector<std::string>{"Ctrl+2"});
    REQUIRE(removals.size() == 1);
    CHECK(removals[0].Hotkey == "Ctrl+2");
    CHECK(removals[0].CommandId == "seeded.a");
    CHECK(removals[0].ArgsJson == "{}");
    CHECK(removals[0].HolderCommandId == "user.x");
    CHECK(removals[0].RowErased == false);
    // A second run on its own output removes nothing.
    CHECK(RepairSeededChordCollisions(kb, SyntheticDefaults(), {"seeded.a"}, nullptr) == 0);
    CHECK(kb.Bindings.size() == 2);
}

TEST_CASE("RepairSeededChordCollisions erases a row it empties, and only that row") {
    KeybindingsConfig kb;
    kb.Bindings.push_back(MakeRow("seeded.b", {"Ctrl+3"}));
    kb.Bindings.push_back(MakeRow("seeded.a", {})); // already empty on input: a deliberate "cleared"
    kb.Bindings.push_back(MakeRow("user.x", {"Ctrl+3", "Ctrl+1"}));
    std::vector<KeybindingChordRemoval> removals;

    CHECK(RepairSeededChordCollisions(kb, SyntheticDefaults(), {"seeded.a", "seeded.b"}, &removals) == 1);

    REQUIRE(kb.Bindings.size() == 2);
    CHECK(kb.Bindings[0].CommandId == "seeded.a");
    CHECK(kb.Bindings[0].Hotkeys.empty());
    CHECK(kb.Bindings[1].CommandId == "user.x");
    REQUIRE(removals.size() == 1);
    CHECK(removals[0].CommandId == "seeded.b");
    CHECK(removals[0].RowErased == true);
}

TEST_CASE("RepairSeededChordCollisions leaves rows outside the eligible list and disabled rows alone") {
    KeybindingsConfig kb;
    kb.Bindings.push_back(MakeRow("seeded.a", {"Ctrl+1"}));
    kb.Bindings.push_back(MakeRow("seeded.b", {"Ctrl+3"}, "{}", /*enabled*/ false));
    kb.Bindings.push_back(MakeRow("user.x", {"Ctrl+1", "Ctrl+3"}));

    CHECK(RepairSeededChordCollisions(kb, SyntheticDefaults(), {"seeded.b"}, nullptr) == 0);
    CHECK(RepairSeededChordCollisions(kb, SyntheticDefaults(), {}, nullptr) == 0);

    REQUIRE(kb.Bindings.size() == 3);
    CHECK(kb.Bindings[0].Hotkeys == std::vector<std::string>{"Ctrl+1"});
    CHECK(kb.Bindings[1].Hotkeys == std::vector<std::string>{"Ctrl+3"});
}

TEST_CASE("RepairSeededChordCollisions skips a holder that has the chord as its own default") {
    // A defaults table that, unlike Defaults(), puts Ctrl+1 on two rows: neither copy can be told
    // apart from a seed, so neither row is touched.
    KeybindingsConfig defaults = SyntheticDefaults();
    defaults.Bindings[2].Hotkeys.push_back("Ctrl+1");
    KeybindingsConfig kb;
    kb.Bindings.push_back(MakeRow("seeded.a", {"Ctrl+1"}));
    kb.Bindings.push_back(MakeRow("other.c", {"Ctrl+1"}));
    // A disabled non-default holder and a holder of the SAME identity do not count either.
    kb.Bindings.push_back(MakeRow("user.y", {"Ctrl+1"}, "{}", /*enabled*/ false));
    kb.Bindings.push_back(MakeRow("seeded.a", {"Ctrl+1"}));

    CHECK(RepairSeededChordCollisions(kb, defaults, {"seeded.a"}, nullptr) == 0);
    CHECK(kb.Bindings.size() == 4);
}

TEST_CASE("RepairSeededChordCollisions keeps a non-default combo on an eligible row (the mirror case)") {
    KeybindingsConfig kb;
    // The user moved seeded.a onto other.c's default chord; other.c was not seeded by any flag.
    kb.Bindings.push_back(MakeRow("seeded.a", {"Ctrl+9"}));
    kb.Bindings.push_back(MakeRow("other.c", {"Ctrl+9"}));

    CHECK(RepairSeededChordCollisions(kb, SyntheticDefaults(), {"seeded.a"}, nullptr) == 0);
    CHECK(kb.Bindings[0].Hotkeys == std::vector<std::string>{"Ctrl+9"});
    CHECK(kb.Bindings[1].Hotkeys == std::vector<std::string>{"Ctrl+9"});
}

// The documented limit: combos compare as exact strings, so a non-canonical spelling of the same
// chord is not a collision to the repair (dispatch parses both and still fires both rows).
TEST_CASE("RepairSeededChordCollisions compares combos as exact strings") {
    KeybindingsConfig defaults;
    defaults.Bindings.push_back(MakeRow("ui.zoom.in", {"Ctrl+Shift+="}));
    KeybindingsConfig kb;
    kb.Bindings.push_back(MakeRow("ui.zoom.in", {"Ctrl+Shift+="}));
    kb.Bindings.push_back(MakeRow("user.x", {"Ctrl++"}));

    CHECK(RepairSeededChordCollisions(kb, defaults, {"ui.zoom.in"}, nullptr) == 0);
    CHECK(kb.Bindings[0].Hotkeys == std::vector<std::string>{"Ctrl+Shift+="});
}

// INPUT_UX_AUDIT #78: the per-row Reset shows only where a row drifted from its built-in default, and
// restores just that row; the Undo of Clear / "x" puts the removed combos back.
TEST_CASE("FindDefaultBinding: built-in actions resolve, user-added rows do not") {
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    REQUIRE(!defaults.Bindings.empty());
    const Keybinding& first = defaults.Bindings.front();
    const Keybinding* found = FindDefaultBinding(first.CommandId, first.ArgsJson);
    REQUIRE(found != nullptr);
    CHECK(found->Hotkeys == first.Hotkeys);
    CHECK(FindDefaultBinding("no.such.command", "{}") == nullptr);
    CHECK(FindDefaultBinding(first.CommandId, "{\"never\":\"used\"}") == nullptr); // args are part of the key
}

TEST_CASE("KeybindingDiffersFromDefault and ResetKeybindingToDefault") {
    const KeybindingsConfig defaults = KeybindingsConfig::Defaults();
    const int zoomIn = defaults.FindBindingIndex("ui.zoom.in", "{}");
    REQUIRE(zoomIn >= 0);
    const Keybinding def = defaults.Bindings[static_cast<std::size_t>(zoomIn)];
    Keybinding row = def;
    CHECK_FALSE(KeybindingDiffersFromDefault(row));

    // Same combos in another order still match the default.
    REQUIRE(row.Hotkeys.size() > 1);
    std::swap(row.Hotkeys.front(), row.Hotkeys.back());
    CHECK(row.Hotkeys != def.Hotkeys);
    CHECK_FALSE(KeybindingDiffersFromDefault(row));

    row.Hotkeys.push_back("Ctrl+Alt+Shift+F9");
    CHECK(KeybindingDiffersFromDefault(row));
    CHECK(ResetKeybindingToDefault(row));
    CHECK(row.Hotkeys == def.Hotkeys);
    CHECK_FALSE(KeybindingDiffersFromDefault(row));

    row.Enabled = !def.Enabled;
    CHECK(KeybindingDiffersFromDefault(row));
    CHECK(ResetKeybindingToDefault(row));
    CHECK(row.Enabled == def.Enabled);

    row.Hotkeys.clear();
    CHECK(KeybindingDiffersFromDefault(row)); // a cleared default row offers Reset

    Keybinding custom;
    custom.CommandId = "no.such.command";
    custom.Hotkeys.push_back("Ctrl+F9");
    CHECK_FALSE(KeybindingDiffersFromDefault(custom)); // no default, no Reset
    CHECK_FALSE(ResetKeybindingToDefault(custom));
    CHECK(custom.Hotkeys.size() == 1);

    // Rows that share a command id resolve by their args.
    const Keybinding* tab3 = FindDefaultBinding("pane.focus", "{\"index\":3}");
    const Keybinding* lastTab = FindDefaultBinding("pane.focus", "{\"last\":true}");
    REQUIRE(tab3 != nullptr);
    REQUIRE(lastTab != nullptr);
    CHECK(tab3->PrimaryHotkey() == "Ctrl+3");
    CHECK(lastTab->PrimaryHotkey() == "Ctrl+9");
}

TEST_CASE("RestoreRemovedHotkeys: whole set back in order, or the missing combos when the row moved on") {
    Keybinding row;
    row.CommandId = "ui.zoom.in";
    const std::vector<std::string> before = {"Ctrl+=", "Ctrl+Shift+=", "Ctrl+NumAdd"};

    // Undo of an "x" on the middle chip: the row still holds exactly what the removal left.
    row.Hotkeys = {"Ctrl+=", "Ctrl+NumAdd"};
    CHECK(RestoreRemovedHotkeys(row, before, row.Hotkeys));
    CHECK(row.Hotkeys == before);

    // Undo of Clear after the user added a combo meanwhile: the removed ones come back, nothing is lost.
    row.Hotkeys = {"Ctrl+F9"};
    CHECK(RestoreRemovedHotkeys(row, before, std::vector<std::string>()));
    CHECK(row.Hotkeys.size() == 4);
    CHECK(row.Hotkeys.front() == "Ctrl+F9");
    CHECK(row.HasHotkey("Ctrl+Shift+="));

    // Nothing to restore.
    row.Hotkeys = before;
    CHECK_FALSE(RestoreRemovedHotkeys(row, before, before));
}

namespace {

Keybinding FixedRow(const char* commandId, const char* combo) {
    Keybinding b;
    b.CommandId = commandId;
    b.ArgsJson = "{}";
    b.Hotkeys = {combo};
    return b;
}

const char* FixedIdFor(const Keybinding& row) {
    static const KeybindingsConfig kDefaults = KeybindingsConfig::Defaults();
    const smatchet::ui::FixedShortcutClash clash = smatchet::ui::FindFixedShortcutClash(row, kDefaults);
    return clash.Fixed != nullptr ? clash.Fixed->Id : "";
}

std::vector<std::string> SplitOn(const std::string& text, const std::string& separator) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t end = text.find(separator); end != std::string::npos; end = text.find(separator, start)) {
        out.push_back(text.substr(start, end - start));
        start = end + separator.size();
    }
    out.push_back(text.substr(start));
    return out;
}

// The lines of one "## " section of the keyboard guide, without CR.
std::vector<std::string> GuideSection(const std::string& heading) {
    std::ifstream in(std::string(SMATCHET_TESTS_REPO_ROOT) + "/docs/guides/keyboard-shortcuts.md");
    REQUIRE(in.good());
    std::vector<std::string> lines;
    std::string line;
    bool inside = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.compare(0, 3, "## ") == 0) {
            inside = line == heading;
        } else if (inside) {
            lines.push_back(line);
        }
    }
    return lines;
}

} // namespace

TEST_CASE("Fixed keys: every combo the clash check is meant to read parses") {
    const smatchet::ui::FixedShortcutList list = smatchet::ui::FixedShortcuts();
    for (std::size_t i = 0; i < list.Count; ++i) {
        const smatchet::ui::FixedShortcut& f = list.Items[i];
        const std::string keys = f.ClashKeys != nullptr ? f.ClashKeys : f.Keys;
        if (keys.empty()) {
            continue;
        }
        CAPTURE(f.Id);
        CHECK(smatchet::ui::ParseFixedKeys(keys.c_str()).size() == SplitOn(keys, " / ").size());
    }
}

TEST_CASE("Fixed keys: a rebind onto one is reported, a shipped default is not") {
    CHECK(std::string(FixedIdFor(FixedRow("view.next", "Shift+Ctrl+V"))) == "text_paste_plain");
    CHECK(std::string(FixedIdFor(FixedRow("view.next", "Ctrl+Alt+Y"))).empty());

    Keybinding off = FixedRow("view.next", "Ctrl+Shift+V");
    off.Enabled = false;
    CHECK(std::string(FixedIdFor(off)).empty());

    // Ctrl+S saves the view by default and Save & Sync inside Preferences: shipped that way, another command is not.
    CHECK(std::string(FixedIdFor(FixedRow("view.save_active", "Ctrl+S"))).empty());
    CHECK_FALSE(std::string(FixedIdFor(FixedRow("view.next", "Ctrl+S"))).empty());

    // A dialog's keys matter only to a command that still runs while a dialog is up.
    CHECK(std::string(FixedIdFor(FixedRow("view.next", "Alt+M"))).empty());
    CHECK_FALSE(std::string(FixedIdFor(FixedRow("ui.zoom.in", "Alt+M"))).empty());
}

TEST_CASE("Keyboard guide: the Fixed keys table is the FixedShortcuts table") {
    std::vector<std::string> rows;
    for (const std::string& line : GuideSection("## Fixed keys")) {
        if (line.compare(0, 4, "### ") == 0) {
            break;
        }
        if (line.compare(0, 2, "| ") == 0 && line.compare(0, 8, "| Where ") != 0) {
            rows.push_back(line);
        }
    }
    const smatchet::ui::FixedShortcutList list = smatchet::ui::FixedShortcuts();
    REQUIRE(rows.size() == list.Count);
    for (std::size_t i = 0; i < list.Count; ++i) {
        const smatchet::ui::FixedShortcut& f = list.Items[i];
        std::string keys;
        for (const std::string& key : SplitOn(f.Keys, " / ")) {
            keys += (keys.empty() ? "`" : " / `") + key + "`";
        }
        CHECK(rows[i] ==
              std::string("| ") + smatchet::ui::FixedScopeName(f.Scope) + " | " + keys + " | " + f.Action + " |");
    }
}

TEST_CASE("Keyboard guide: the Default bindings table names every default combo") {
    const std::vector<std::string> lines = GuideSection("## Default bindings");
    for (const Keybinding& b : KeybindingsConfig::Defaults().Bindings) {
        // Tabs 2 to 7 are written as "Ctrl+1 ... Ctrl+8".
        if (b.CommandId == "pane.focus" && b.PrimaryHotkey() > "Ctrl+1" && b.PrimaryHotkey() < "Ctrl+8") {
            continue;
        }
        for (const std::string& combo : b.Hotkeys) {
            bool listed = false;
            for (const std::string& line : lines) {
                listed = listed || (line.find("`" + combo + "`") != std::string::npos &&
                                    line.find("`" + b.CommandId + "`") != std::string::npos);
            }
            CAPTURE(b.CommandId);
            CAPTURE(combo);
            CHECK(listed);
        }
    }
}
