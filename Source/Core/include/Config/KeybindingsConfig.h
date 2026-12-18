#ifndef SMATCHET_CONFIG_KEYBINDINGS_CONFIG_H
#define SMATCHET_CONFIG_KEYBINDINGS_CONFIG_H

// Data model for the rebindable global keyboard-shortcut table. Each binding maps
// a hotkey spec ("Ctrl+Shift+F") to a command id + JSON args, dispatched through the
// unified command registry. See docs/plans/shipped/keyboard-shortcuts-rebindable.md.
// Header-cost discipline (mirrors ConfigManager.h / ToolbarConfig.h): this header
// pulls only <nlohmann/json_fwd.hpp>. Command arguments are stored as a JSON *string*
// (ArgsJson), parsed at dispatch, so no TU including this header pays the full
// json.hpp parse cost. Friend to_json/from_json bodies live in
// Source/Core/src/Config/KeybindingsConfig.cpp and are found via ADL.

#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

/** One rebindable shortcut: a set of ALTERNATIVE hotkey specs bound to a command +
    args. Any one of the combos fires the action — they are aliases, not a chord
    sequence. Several combos exist because one keystroke can have several physical
    spellings (Ctrl+= vs the shifted Ctrl+Shift+= vs the layout-independent keypad
    Ctrl+NumAdd all mean "zoom in") and because a user may simply prefer a second
    key. See docs/plans/keybindings-multi-combo.md. */
struct Keybinding {
    std::string CommandId;            // command registry id, e.g. "view.toggle.performance"
    std::vector<std::string> Hotkeys; // human specs, e.g. {"Ctrl+=", "Ctrl+Shift+="} (ParseImGuiHotkey grammar)
    std::string ArgsJson = "{}";      // command args as JSON text; parsed at dispatch
    bool Enabled = true;              // disabled bindings are skipped (kept so the editor can re-enable)

    /** First combo, or "" when unbound. The single-string view that menus, palette
        rows and toolbar tooltips render — a narrow shortcut column cannot hold a
        list, and "the canonical way to invoke this" is what an editor shows. */
    std::string PrimaryHotkey() const;

    /** True when `hotkey` is already in the set (exact string compare — callers pass
        canonical StringifyImGuiHotkey output, so string equality is combo equality). */
    bool HasHotkey(const std::string& hotkey) const;

    /** Append `hotkey` unless it is empty or already present. Returns true when the
        set actually grew. */
    bool AddHotkey(const std::string& hotkey);

    /** Erase the first exact match. Returns true when one was erased. */
    bool RemoveHotkey(const std::string& hotkey);

    // Bodies in KeybindingsConfig.cpp — declaration suffices for ADL at call sites.
    friend void to_json(nlohmann::json& j, const Keybinding& b);
    friend void from_json(const nlohmann::json& j, Keybinding& b);
};

/** The global keybinding table. */
struct KeybindingsConfig {
    std::vector<Keybinding> Bindings;

    /** Built-in shortcut set seeded into fresh configs (parity with the pre-registry
        hardcoded shortcuts). */
    static KeybindingsConfig Defaults();

    /** Index of the first binding for (commandId, argsJson), or -1 if none. The
        (commandId, argsJson) pair is the action key — the same command with
        different args (e.g. sidebar toggle vs show) is a distinct binding. Pure;
        no ImGui dependency, so the editor + the toolbar/palette quick-bind both
        share it and it is bucket-A testable. */
    int FindBindingIndex(const std::string& commandId, const std::string& argsJson) const;

    /** Upsert the hotkey for (commandId, argsJson): mutate the existing binding if
        present (re-enabling it), else append a fresh one. Returns the affected
        index. An empty hotkey is allowed (an "unbound but listed" row).

        REPLACE-ALL: the action's combo set becomes exactly {hotkey}, dropping any
        alternatives. That is what every caller means by "this action's shortcut is
        now X" (the quick-bind popup, the config migrations). Use AddBindingHotkey
        to add an alternative instead of replacing the set. */
    int SetBindingHotkey(const std::string& commandId, const std::string& argsJson, const std::string& hotkey);

    /** Add `hotkey` as an ALTERNATIVE combo for (commandId, argsJson): upsert the
        row, append the combo if absent, and re-enable it. Returns the affected
        index, or -1 when `hotkey` is empty. */
    int AddBindingHotkey(const std::string& commandId, const std::string& argsJson, const std::string& hotkey);

    /** Drop one alternative combo from (commandId, argsJson). The row itself stays
        listed even when its last combo goes, so it remains visible and rebindable in
        the editor. Returns true when a combo was erased. */
    bool RemoveBindingHotkey(const std::string& commandId, const std::string& argsJson, const std::string& hotkey);

    /** Remove the first binding for (commandId, argsJson). Returns true if one was
        erased. */
    bool RemoveBinding(const std::string& commandId, const std::string& argsJson);

    friend void to_json(nlohmann::json& j, const KeybindingsConfig& c);
    friend void from_json(const nlohmann::json& j, KeybindingsConfig& c);
};

/** The built-in binding for (commandId, argsJson) in KeybindingsConfig::Defaults(), or null when
    the action has no default (a row the user added). The defaults table is built once and kept,
    so the editor can ask this for every visible row each frame. Pure; no ImGui. */
const Keybinding* FindDefaultBinding(const std::string& commandId, const std::string& argsJson);

/** True when `b` has a built-in default and its combos (as a set, order ignored) or its On flag
    differ from it: the Preferences shortcut editor shows a per-row Reset only then
    (INPUT_UX_AUDIT #78). False for a row with no default. */
bool KeybindingDiffersFromDefault(const Keybinding& b);

/** Put the default combos and On flag back on `b`. False (and `b` untouched) when the action has
    no default. */
bool ResetKeybindingToDefault(Keybinding& b);

/** Undo of a Clear or an "x" in the shortcut editor: `before` and `after` are the row's combos
    around the removal. When the row still holds exactly `after`, `before` comes back whole, order
    included. When it changed since, the removed combos are added back at the end, skipping any it
    already has. Returns true when the row changed. */
bool RestoreRemovedHotkeys(Keybinding& b, const std::vector<std::string>& before,
                           const std::vector<std::string>& after);

/** Display hotkey to surface for a command id on menus / tooltips / palette rows:
    the PrimaryHotkey of the first enabled, bound binding for commandId, preferring
    the default-args ("{}") binding, else any. Empty string when unbound. Pure (no
    ImGui) so the palette rows, toolbar tooltips, and menu shortcut hints all share
    one lookup (DRY / Pillar 5) and it is bucket-A testable.

    Returns ONE combo even when the action has several — menu and palette shortcut
    columns are too narrow for a list. Use BoundHotkeyDisplayAll on roomy surfaces. */
std::string BoundHotkeyDisplay(const std::vector<Keybinding>& bindings, const std::string& commandId);

/** Args-aware variant of BoundHotkeyDisplay: the hotkey bound to (commandId, args)
    where `argsJson` is matched by JSON *semantic* equality (key order independent),
    not string equality. Needed when one command id carries several distinct-args
    bindings to distinct keys (e.g. view.toggle.views_dashboard for both "Open
    Project View" and "Views Dashboard"). Empty/"{}" argsJson matches a binding
    with empty/"{}" args. Pure; no ImGui. Empty string when unbound. */
std::string BoundHotkeyDisplayForArgs(const std::vector<Keybinding>& bindings, const std::string& commandId,
                                      const std::string& argsJson);

/** Every combo bound to (commandId, argsJson), joined by `sep` — e.g.
    "Ctrl+= / Ctrl+Shift+= / Ctrl+NumAdd". For surfaces with room to show the whole
    alias set (toolbar hover tooltip, the quick-bind popup's "also bound" line);
    narrow surfaces use BoundHotkeyDisplay* instead. Same enabled/args-matching
    rules as BoundHotkeyDisplayForArgs. Empty string when unbound. Pure; no ImGui. */
std::string BoundHotkeyDisplayAll(const std::vector<Keybinding>& bindings, const std::string& commandId,
                                  const std::string& argsJson, const char* sep = " / ");

/** One combo RepairSeededChordCollisions took off a row. */
struct KeybindingChordRemoval {
    std::string Hotkey;          // the combo removed
    std::string CommandId;       // the row it was removed from
    std::string ArgsJson;        // that row's args
    std::string HolderCommandId; // the command that keeps it
    bool RowErased = false;      // the row had no combo left and was erased
};

/** Repair for tables written by the keybinding seed / widen migrations before they skipped a
    chord another command already held: those passes could put one of a row's DEFAULT combos on
    it while another enabled command held the same chord, so one key press ran both.

    For every enabled row whose CommandId is in `eligibleCommandIds` and whose (CommandId, ArgsJson)
    has a row in `defaults`, a combo is removed when it is one of that default row's combos AND an
    enabled row of another (CommandId, ArgsJson) holds it as a NON-default combo (not one of that
    row's own defaults, or it has no default row). The non-default holder is taken to be the user's
    choice: it keeps the chord and is never changed, and no row is disabled. A deliberate double
    binding the user made after the seed has the same shape and is resolved the same way. Two rows
    holding the chord as their own defaults (which Defaults() never does) or as non-defaults (a
    user-vs-user conflict) are left alone. A row this call empties is erased; a row that was already
    empty is kept (an empty row is a deliberate "cleared").

    This removes only the colliding combos; it does not reproduce what the fixed migrations would
    have seeded (a zoom row keeps aliases a fixed widening would have skipped). Combos compare as
    exact strings (the HasHotkey contract), so a hand-edited non-canonical spelling of the same
    chord ("Ctrl++" for "Ctrl+Shift+=") is not seen as a collision; dispatch parses both and still
    fires both rows. Pure, no ImGui. Running it again on its own output removes nothing. Returns the
    number of combos removed; each removal is appended to `outRemovals` when it is non-null. */
int RepairSeededChordCollisions(KeybindingsConfig& kb, const KeybindingsConfig& defaults,
                                const std::vector<std::string>& eligibleCommandIds,
                                std::vector<KeybindingChordRemoval>* outRemovals);

#endif // SMATCHET_CONFIG_KEYBINDINGS_CONFIG_H
