// Keybinding-table serialization + the built-in default shortcut set. The defaults
// reproduce the shortcuts that were hardcoded across SmatchetUI / CommandPaletteUi /
// the bug-report poll before the rebindable registry landed. See
// docs/plans/shipped/keyboard-shortcuts-rebindable.md.

#include "KeybindingsConfig.h"

#include "Json/BoundedJsonParse.h"
#include "Logger.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <initializer_list>

namespace {

Keybinding MakeBindingMulti(std::initializer_list<const char*> hotkeys, const char* commandId, const char* argsJson) {
    Keybinding b;
    for (const char* h : hotkeys) {
        b.AddHotkey(h);
    }
    b.CommandId = commandId;
    b.ArgsJson = argsJson;
    b.Enabled = true;
    return b;
}

// Single-combo convenience — one body, so the multi-combo rows below cannot drift
// from the single-combo ones.
Keybinding MakeBinding(const char* hotkey, const char* commandId, const char* argsJson) {
    return MakeBindingMulti({hotkey}, commandId, argsJson);
}

// Find-or-append the (commandId, argsJson) row and return its index. Enabled on
// create; the callers own the combo-set semantics (replace vs append).
int UpsertBindingRow(KeybindingsConfig& cfg, const std::string& commandId, const std::string& argsJson) {
    const int existing = cfg.FindBindingIndex(commandId, argsJson);
    if (existing >= 0) {
        return existing;
    }
    Keybinding b;
    b.CommandId = commandId;
    b.ArgsJson = argsJson;
    b.Enabled = true;
    cfg.Bindings.push_back(b);
    return static_cast<int>(cfg.Bindings.size()) - 1;
}

} // namespace

std::string Keybinding::PrimaryHotkey() const { return Hotkeys.empty() ? std::string() : Hotkeys.front(); }

bool Keybinding::HasHotkey(const std::string& hotkey) const {
    for (std::size_t i = 0; i < Hotkeys.size(); ++i) {
        if (Hotkeys[i] == hotkey) {
            return true;
        }
    }
    return false;
}

bool Keybinding::AddHotkey(const std::string& hotkey) {
    if (hotkey.empty() || HasHotkey(hotkey)) {
        return false;
    }
    Hotkeys.push_back(hotkey);
    return true;
}

bool Keybinding::RemoveHotkey(const std::string& hotkey) {
    for (std::size_t i = 0; i < Hotkeys.size(); ++i) {
        if (Hotkeys[i] == hotkey) {
            Hotkeys.erase(Hotkeys.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

void to_json(nlohmann::json& j, const Keybinding& b) {
    j = nlohmann::json::object();
    j["command_id"] = b.CommandId;
    // Legacy single-combo field, still written for DOWNGRADE safety: one config file
    // can be shared by builds of different ages (standalone vs Unreal-embedded), and
    // a build that predates the alias list reads this and gets a working primary
    // combo instead of an unbound action. Redundant with hotkeys[0]; the reader
    // de-dups. Accepted caveat: an OLD build that saves drops the hotkeys array.
    j["hotkey"] = b.PrimaryHotkey();
    j["hotkeys"] = b.Hotkeys;
    j["args_json"] = b.ArgsJson;
    j["enabled"] = b.Enabled;
}

void from_json(const nlohmann::json& j, Keybinding& b) {
    b.CommandId = j.value("command_id", std::string());
    b.Hotkeys.clear();
    if (j.contains("hotkeys") && j["hotkeys"].is_array()) {
        for (const auto& h : j["hotkeys"]) {
            if (!h.is_string()) {
                continue; // tolerate a hand-edited stray; keep the rest of the set
            }
            b.AddHotkey(h.get<std::string>()); // skips empty + duplicate
        }
    }
    // The legacy single-combo field is read AFTER the list, so a config written by a
    // current build round-trips to a no-op (hotkey == hotkeys[0], de-duped by
    // AddHotkey) while a pre-alias config (hotkey only) yields a one-combo set. A
    // wrong JSON type here still throws, and the caller's try/catch skips just this
    // binding — that malformed-entry contract is unchanged.
    b.AddHotkey(j.value("hotkey", std::string()));
    b.ArgsJson = j.value("args_json", std::string("{}"));
    b.Enabled = j.value("enabled", true);
}

void to_json(nlohmann::json& j, const KeybindingsConfig& c) {
    j = nlohmann::json::object();
    j["bindings"] = c.Bindings;
}

void from_json(const nlohmann::json& j, KeybindingsConfig& c) {
    c.Bindings.clear();
    if (j.contains("bindings") && j["bindings"].is_array()) {
        for (const auto& item : j["bindings"]) {
            if (!item.is_object()) {
                continue;
            }
            try {
                c.Bindings.push_back(item.get<Keybinding>());
            } catch (const std::exception& ex) {
                // Skip a malformed binding, keep the rest of the table.
                LOG_WARN("KeybindingsConfig::from_json: skipping malformed keybinding: %s", ex.what());
            }
        }
    }
}

namespace {

// The one binding a display surface should render for an action. `matchArgs` picks
// the rule: false = command-id only, preferring the default-args ("{}") row and
// falling back to any (BoundHotkeyDisplay); true = semantic, order-independent args
// equality, needed when one command id carries several distinct-args bindings on
// distinct keys (BoundHotkeyDisplayForArgs / ...All). Sharing one body keeps the
// args parsing in a single place instead of once per display helper.
const Keybinding* FindDisplayBinding(const std::vector<Keybinding>& bindings, const std::string& commandId,
                                     const std::string& argsJson, bool matchArgs) {
    // Semantic (order-independent) args comparison via nlohmann ==. The args come from the
    // user-editable keybindings file, so parse bounded (depth / size capped, never throws) and
    // treat anything unparsable as empty args.
    nlohmann::json want;
    if (matchArgs) {
        want = smatchet::json_safe::ParseBoundedOrDiscarded(argsJson.empty() ? "{}" : argsJson);
        if (want.is_discarded()) {
            want = nlohmann::json::object();
        }
    }
    const Keybinding* fallback = nullptr;
    for (const Keybinding& b : bindings) {
        if (b.CommandId != commandId || !b.Enabled || b.Hotkeys.empty()) {
            continue;
        }
        if (!matchArgs) {
            if (b.ArgsJson == "{}" || b.ArgsJson.empty()) {
                return &b; // exact default-args match wins
            }
            if (fallback == nullptr) {
                fallback = &b;
            }
            continue;
        }
        nlohmann::json have = smatchet::json_safe::ParseBoundedOrDiscarded(b.ArgsJson.empty() ? "{}" : b.ArgsJson);
        if (have.is_discarded()) {
            have = nlohmann::json::object();
        }
        if (have == want) {
            return &b;
        }
    }
    return fallback;
}

} // namespace

std::string BoundHotkeyDisplay(const std::vector<Keybinding>& bindings, const std::string& commandId) {
    const Keybinding* b = FindDisplayBinding(bindings, commandId, "{}", /*matchArgs*/ false);
    return b != nullptr ? b->PrimaryHotkey() : std::string();
}

std::string BoundHotkeyDisplayAll(const std::vector<Keybinding>& bindings, const std::string& commandId,
                                  const std::string& argsJson, const char* sep) {
    const Keybinding* b = FindDisplayBinding(bindings, commandId, argsJson, /*matchArgs*/ true);
    if (b == nullptr) {
        return std::string();
    }
    std::string out;
    for (std::size_t i = 0; i < b->Hotkeys.size(); ++i) {
        if (i != 0U) {
            out += (sep != nullptr ? sep : " / ");
        }
        out += b->Hotkeys[i];
    }
    return out;
}

std::string BoundHotkeyDisplayForArgs(const std::vector<Keybinding>& bindings, const std::string& commandId,
                                      const std::string& argsJson) {
    const Keybinding* b = FindDisplayBinding(bindings, commandId, argsJson, /*matchArgs*/ true);
    if (b != nullptr) {
        return b->PrimaryHotkey();
    }
    return std::string();
}

int KeybindingsConfig::FindBindingIndex(const std::string& commandId, const std::string& argsJson) const {
    for (std::size_t i = 0; i < Bindings.size(); ++i) {
        if (Bindings[i].CommandId == commandId && Bindings[i].ArgsJson == argsJson) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int KeybindingsConfig::SetBindingHotkey(const std::string& commandId, const std::string& argsJson,
                                        const std::string& hotkey) {
    const int idx = UpsertBindingRow(*this, commandId, argsJson);
    Keybinding& row = Bindings[static_cast<std::size_t>(idx)];
    // REPLACE-ALL, not append: "this action's shortcut is now X" drops any
    // alternatives (see the header). AddBindingHotkey is the additive door.
    row.Hotkeys.clear();
    row.AddHotkey(hotkey); // no-op for an empty hotkey -> an unbound-but-listed row
    row.Enabled = true;
    return idx;
}

int KeybindingsConfig::AddBindingHotkey(const std::string& commandId, const std::string& argsJson,
                                        const std::string& hotkey) {
    if (hotkey.empty()) {
        return -1;
    }
    const int idx = UpsertBindingRow(*this, commandId, argsJson);
    Keybinding& row = Bindings[static_cast<std::size_t>(idx)];
    row.AddHotkey(hotkey); // dedups
    row.Enabled = true;    // adding a combo re-enables a disabled action
    return idx;
}

bool KeybindingsConfig::RemoveBindingHotkey(const std::string& commandId, const std::string& argsJson,
                                            const std::string& hotkey) {
    const int idx = FindBindingIndex(commandId, argsJson);
    if (idx < 0) {
        return false;
    }
    // The row survives an emptied combo set on purpose: an unbound row stays visible
    // and rebindable in the editor, matching what "Clear" has always done.
    return Bindings[static_cast<std::size_t>(idx)].RemoveHotkey(hotkey);
}

bool KeybindingsConfig::RemoveBinding(const std::string& commandId, const std::string& argsJson) {
    int idx = FindBindingIndex(commandId, argsJson);
    if (idx < 0) {
        return false;
    }
    Bindings.erase(Bindings.begin() + idx);
    return true;
}

const Keybinding* FindDefaultBinding(const std::string& commandId, const std::string& argsJson) {
    static const KeybindingsConfig s_defaults = KeybindingsConfig::Defaults();
    const int idx = s_defaults.FindBindingIndex(commandId, argsJson);
    return idx < 0 ? nullptr : &s_defaults.Bindings[static_cast<std::size_t>(idx)];
}

bool KeybindingDiffersFromDefault(const Keybinding& b) {
    const Keybinding* def = FindDefaultBinding(b.CommandId, b.ArgsJson);
    if (def == nullptr) {
        return false;
    }
    if (def->Enabled != b.Enabled || def->Hotkeys.size() != b.Hotkeys.size()) {
        return true;
    }
    for (std::size_t i = 0; i < b.Hotkeys.size(); ++i) {
        if (!def->HasHotkey(b.Hotkeys[i])) {
            return true;
        }
    }
    return false;
}

bool ResetKeybindingToDefault(Keybinding& b) {
    const Keybinding* def = FindDefaultBinding(b.CommandId, b.ArgsJson);
    if (def == nullptr) {
        return false;
    }
    b.Hotkeys = def->Hotkeys;
    b.Enabled = def->Enabled;
    return true;
}

bool RestoreRemovedHotkeys(Keybinding& b, const std::vector<std::string>& before,
                           const std::vector<std::string>& after) {
    if (b.Hotkeys == after) {
        const bool changed = b.Hotkeys != before;
        b.Hotkeys = before;
        return changed;
    }
    bool changed = false;
    for (std::size_t i = 0; i < before.size(); ++i) {
        bool wasRemoved = true;
        for (std::size_t j = 0; j < after.size() && wasRemoved; ++j) {
            wasRemoved = after[j] != before[i];
        }
        if (wasRemoved && b.AddHotkey(before[i])) {
            changed = true;
        }
    }
    return changed;
}

KeybindingsConfig KeybindingsConfig::Defaults() {
    KeybindingsConfig c;
    // Panel visibility — toggle persisted cfg slots (was: handlePanelVisibilityShortcuts).
    c.Bindings.push_back(MakeBinding("Ctrl+B", "view.sidebar.primary", "{\"action\":\"toggle\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Alt+B", "view.sidebar.secondary", "{\"action\":\"toggle\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+J", "view.panel.bottom", "{\"action\":\"toggle\"}"));
    // View reveal — open + focus (was: handleViewRevealShortcuts; show, not toggle).
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+A", "view.assistant", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+F", "view.toggle.performance", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+D", "view.toggle.plan_doc_viewer", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+I", "view.toggle.bulk_import", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+X", "view.toggle.bulk_export", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+K", "view.toggle.mcp_server", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+L", "view.toggle.scripts", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+,", "view.toggle.preferences", "{\"action\":\"show\"}"));
    // App-level chrome (was: drawChromeAndModeToggles / F11 / Ctrl+Shift+P / bug poll).
    c.Bindings.push_back(MakeBinding("Ctrl+Alt+D", "app.dock_debug.toggle", "{}"));
    c.Bindings.push_back(MakeBinding("F11", "app.fullscreen.toggle", "{}"));
    c.Bindings.push_back(MakeBindingMulti({"Ctrl+Shift+P", "Ctrl+K"}, "ui.command_palette", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+B", "app.bug_report.open", "{}"));
    // Menu-bar shortcuts that previously had hints but no working binding
    // (docs/plans/keybindings-menu-shortcuts-fix.md). Zoom + open-view +
    // clear-selection are app-global registry commands (BuiltinCommands_Ui.cpp).
    // Zoom carries alias combos because one intent has several physical spellings.
    // "Ctrl and +" is Ctrl+Shift+= on a US layout (the '+' character is the shifted
    // '='), which the exact-modifier matcher treats as a different keystroke from
    // Ctrl+=; the keypad variants are layout-independent and cover the other habit.
    // Specs are the CANONICAL StringifyImGuiHotkey forms — "Ctrl++" parses to the
    // same combo but canonicalises to "Ctrl+Shift+=", so storing it would break the
    // round-trip fixed point.
    c.Bindings.push_back(
        MakeBindingMulti({"Ctrl+=", "Ctrl+Shift+=", "Ctrl+NumAdd", "Ctrl+MouseWheelUp"}, "ui.zoom.in", "{}"));
    c.Bindings.push_back(MakeBindingMulti({"Ctrl+-", "Ctrl+NumSubtract", "Ctrl+MouseWheelDown"}, "ui.zoom.out", "{}"));
    c.Bindings.push_back(MakeBindingMulti({"Ctrl+0", "Ctrl+Num0"}, "ui.zoom.reset", "{}"));
    // ui.open_view has no default key: Ctrl+Shift+V is "paste as plain text" in every text field, as in a browser.
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+G", "grid.clear_selection", "{}"));
    // Jump into the focused pane's issue search box. The bare "/" is held back while a text
    // field is active (SmatchetUI::dispatchKeybindings' typing gate), so it never eats a typed
    // slash; Ctrl+F works from anywhere.
    c.Bindings.push_back(MakeBindingMulti({"Ctrl+F", "/"}, "grid.search.focus", "{}"));
    // View reveals. "Open Project View" and "Views Dashboard" share the
    // views_dashboard command but bind distinct keys via distinct args (matched
    // semantically by BoundHotkeyDisplayForArgs).
    c.Bindings.push_back(
        MakeBinding("Ctrl+O", "view.toggle.views_dashboard", "{\"action\":\"show\",\"via\":\"open_project_view\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+E", "view.toggle.views_dashboard", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+U", "view.toggle.log", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+M", "view.toggle.backend_audit", "{\"action\":\"show\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+N", "view.toggle.source_annotate", "{\"action\":\"toggle\"}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+Y", "view.toggle.notifications", "{\"action\":\"show\"}"));
    // Quick-create issue popup (docs/plans/quick-create-issue-unreal-context.md). Ctrl+Shift+J is
    // NOT used here on purpose — the Unreal host reserves it for the overlay visibility toggle.
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+T", "issue.quick_create.open", "{}"));
    // Keyboard equivalents for pointer gestures (docs/plans/input-ux-w2-gesture-keys.md). The list and
    // splitter commands act only on the focused widget. Delete is a bare key, so dispatchKeybindings skips it
    // while a text field has the caret. The splitter's two combos follow the arrow the divider moves along.
    c.Bindings.push_back(MakeBinding("Alt+Up", "ui.list.move_up", "{}"));
    c.Bindings.push_back(MakeBinding("Alt+Down", "ui.list.move_down", "{}"));
    c.Bindings.push_back(MakeBinding("Delete", "ui.list.remove", "{}"));
    c.Bindings.push_back(MakeBindingMulti({"Shift+Alt+Down", "Shift+Alt+Right"}, "ui.splitter.grow", "{}"));
    c.Bindings.push_back(MakeBindingMulti({"Shift+Alt+Up", "Shift+Alt+Left"}, "ui.splitter.shrink", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Alt+PageUp", "view.panel.grow", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Alt+PageDown", "view.panel.shrink", "{}"));
    // Primary actions that had no key (INPUT_UX_AUDIT.md § 4.4). The settings search sits next to
    // Ctrl+, (Preferences); the view keys are the tab-switch chords browsers and editors use. Seeded
    // into older configs once by migrated_action_keys_v1 (ConfigManager_Load.cpp).
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+,", "preferences.search.focus", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+PageDown", "view.next", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+PageUp", "view.previous", "{}"));
    // Tab keys (INPUT_UX_AUDIT.md #143-#145), seeded into older configs by migrated_tab_keys_v1. "Close view"
    // means close the focused grid pane, never delete a saved view; dispatchKeybindings runs pane.close only
    // when a pane window has the keyboard and no text field has the caret (Ui/PaneKeysPure.h). Ctrl+Tab is
    // free for these because the host turns off Dear ImGui's window switcher (SmatchetImGuiHost.cpp).
    // Ctrl+PageUp and Ctrl+PageDown stay on saved views above (#65). pane.reopen has no default key:
    // Ctrl+Shift+T is Quick Create.
    c.Bindings.push_back(MakeBindingMulti({"Ctrl+W", "Ctrl+F4"}, "pane.close", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+T", "pane.new", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Tab", "pane.next", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+Tab", "pane.prev", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+1", "pane.focus", "{\"index\":1}"));
    c.Bindings.push_back(MakeBinding("Ctrl+2", "pane.focus", "{\"index\":2}"));
    c.Bindings.push_back(MakeBinding("Ctrl+3", "pane.focus", "{\"index\":3}"));
    c.Bindings.push_back(MakeBinding("Ctrl+4", "pane.focus", "{\"index\":4}"));
    c.Bindings.push_back(MakeBinding("Ctrl+5", "pane.focus", "{\"index\":5}"));
    c.Bindings.push_back(MakeBinding("Ctrl+6", "pane.focus", "{\"index\":6}"));
    c.Bindings.push_back(MakeBinding("Ctrl+7", "pane.focus", "{\"index\":7}"));
    c.Bindings.push_back(MakeBinding("Ctrl+8", "pane.focus", "{\"index\":8}"));
    c.Bindings.push_back(MakeBinding("Ctrl+9", "pane.focus", "{\"last\":true}"));
    // Grid columns and sort rules from the keyboard (docs/plans/input-ux-w4-keyboard-remainders.md). The
    // column keys act on the active cell's column; the grid's cursor keys ignore every Alt chord. Seeded into
    // older configs once by migrated_grid_column_keys_v1.
    c.Bindings.push_back(MakeBinding("Alt+Left", "grid.column.move_left", "{}"));
    c.Bindings.push_back(MakeBinding("Alt+Right", "grid.column.move_right", "{}"));
    c.Bindings.push_back(MakeBinding("Alt+-", "grid.column.narrow", "{}"));
    c.Bindings.push_back(MakeBinding("Alt+=", "grid.column.widen", "{}"));
    c.Bindings.push_back(MakeBinding("Shift+Alt+S", "grid.sort.edit", "{}"));
    // The focused column of a read-only table (audit log, offline queue, Annotate...): the grid's two keys with
    // Shift, the modifier the other focus-scoped keys use. Seeded once by migrated_table_column_keys_v1.
    c.Bindings.push_back(MakeBinding("Shift+Alt+=", "ui.table.column_grow", "{}"));
    c.Bindings.push_back(MakeBinding("Shift+Alt+-", "ui.table.column_shrink", "{}"));
    // App-wide action keys (INPUT_UX_AUDIT.md #147-#151, #157), seeded into older configs by
    // migrated_global_keys_v1. Refresh follows the browser: F5 / Ctrl+R re-download what changed, Ctrl+Shift+R /
    // Ctrl+F5 re-download everything. The save keys act only while a grid pane has the keyboard and its
    // unsaved-query strip shows, the Views dashboard keys only while that window has it
    // (Ui/ActionKeysPure.h, applied in SmatchetUI::dispatchKeybindings). Ctrl+N moved from the Views
    // dashboard's fixed "new view" to Alt+N: Ctrl+N is "new issue" everywhere now.
    c.Bindings.push_back(MakeBindingMulti({"F5", "Ctrl+R"}, "view.refresh_active", "{}"));
    c.Bindings.push_back(MakeBindingMulti({"Ctrl+Shift+R", "Ctrl+F5"}, "view.refresh_active", "{\"full\":true}"));
    c.Bindings.push_back(MakeBinding("Ctrl+N", "issue.new_draft", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+S", "view.save_active", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Shift+S", "view.save_as_new", "{}"));
    c.Bindings.push_back(MakeBinding("Alt+N", "view.dashboard.new_view", "{}"));
    c.Bindings.push_back(MakeBinding("Ctrl+Enter", "view.dashboard.apply", "{}"));
    // The shortcut list (INPUT_UX_AUDIT.md #158): F1, and "?" while no text field has the caret. Seeded into older
    // configs once by migrated_shortcuts_help_v1.
    c.Bindings.push_back(MakeBindingMulti({"F1", "Shift+/"}, "app.shortcuts.open", "{}"));
    return c;
}

namespace {

bool SameIdentity(const Keybinding& a, const Keybinding& b) {
    return a.CommandId == b.CommandId && a.ArgsJson == b.ArgsJson;
}

// Index of an enabled row of another identity than kb.Bindings[self] that holds `hotkey` as a combo
// its own default row does not carry, or -1. A holder whose default row carries the chord cannot
// be told apart from a seed, so it never counts.
int FindNonDefaultHolder(const KeybindingsConfig& kb, std::size_t self, const KeybindingsConfig& defaults,
                         const std::string& hotkey) {
    const Keybinding& row = kb.Bindings[self];
    for (std::size_t j = 0; j < kb.Bindings.size(); ++j) {
        const Keybinding& other = kb.Bindings[j];
        if (j == self || !other.Enabled || SameIdentity(other, row) || !other.HasHotkey(hotkey)) {
            continue;
        }
        const int dj = defaults.FindBindingIndex(other.CommandId, other.ArgsJson);
        if (dj >= 0 && defaults.Bindings[static_cast<std::size_t>(dj)].HasHotkey(hotkey)) {
            continue;
        }
        return static_cast<int>(j);
    }
    return -1;
}

// Removes from kb.Bindings[i] each of its default combos that a non-default holder also has.
// Never changes the size of kb.Bindings. Returns the number of combos removed.
int RepairRowCollisions(KeybindingsConfig& kb, std::size_t i, const KeybindingsConfig& defaults,
                        std::vector<KeybindingChordRemoval>* outRemovals) {
    const int di = defaults.FindBindingIndex(kb.Bindings[i].CommandId, kb.Bindings[i].ArgsJson);
    if (di < 0) {
        return 0;
    }
    const Keybinding& def = defaults.Bindings[static_cast<std::size_t>(di)];
    const std::vector<std::string> combos = kb.Bindings[i].Hotkeys; // copy: the loop removes from the row
    int removed = 0;
    for (const std::string& hotkey : combos) {
        if (!def.HasHotkey(hotkey)) {
            continue; // a combo the user gave this row: theirs to keep
        }
        const int holder = FindNonDefaultHolder(kb, i, defaults, hotkey);
        if (holder < 0 || !kb.Bindings[i].RemoveHotkey(hotkey)) {
            continue;
        }
        ++removed;
        if (outRemovals != nullptr) {
            KeybindingChordRemoval r;
            r.Hotkey = hotkey;
            r.CommandId = kb.Bindings[i].CommandId;
            r.ArgsJson = kb.Bindings[i].ArgsJson;
            r.HolderCommandId = kb.Bindings[static_cast<std::size_t>(holder)].CommandId;
            outRemovals->push_back(r);
        }
    }
    return removed;
}

} // namespace

int RepairSeededChordCollisions(KeybindingsConfig& kb, const KeybindingsConfig& defaults,
                                const std::vector<std::string>& eligibleCommandIds,
                                std::vector<KeybindingChordRemoval>* outRemovals) {
    int removed = 0;
    std::vector<bool> emptied(kb.Bindings.size(), false);
    for (std::size_t i = 0; i < kb.Bindings.size(); ++i) {
        const Keybinding& row = kb.Bindings[i];
        if (!row.Enabled || row.Hotkeys.empty() ||
            std::find(eligibleCommandIds.begin(), eligibleCommandIds.end(), row.CommandId) ==
                eligibleCommandIds.end()) {
            continue;
        }
        const std::size_t firstRemoval = outRemovals != nullptr ? outRemovals->size() : 0U;
        const int n = RepairRowCollisions(kb, i, defaults, outRemovals);
        removed += n;
        if (n > 0 && kb.Bindings[i].Hotkeys.empty()) {
            emptied[i] = true;
            if (outRemovals != nullptr) {
                for (std::size_t k = firstRemoval; k < outRemovals->size(); ++k) {
                    (*outRemovals)[k].RowErased = true;
                }
            }
        }
    }
    for (std::size_t i = kb.Bindings.size(); i-- > 0;) {
        if (emptied[i]) {
            kb.Bindings.erase(kb.Bindings.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    return removed;
}
