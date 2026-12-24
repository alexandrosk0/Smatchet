// Preferences "Keyboard Shortcuts" tab — the visible editor for the rebindable
// global shortcut table (cfg.Keybindings). Lists every binding with a searchable
// filter, an inline capture-to-rebind control (shared smatchet::ui widget), a
// per-row conflict warning (warn-only, single-combo policy), enable/clear, and a
// reset-to-defaults. A read-only section lists the special-cased system shortcuts
// that stay non-rebindable (Zen chord, palette nav). Mutations mark the dispatch
// cache dirty + arm the debounced ConfigManager::Save via MarkPrefsDirty.
// See docs/plans/shipped/keyboard-shortcuts-rebindable.md (item 10).
// Localization idiom: this TU uses plain ImGui + explicit SmatchetLocalization::T()
// (NOT the `#define ImGui SmatchetLocalizedImGui` macro the other prefs TUs use) so
// it can include the shared capture header (which pulls imgui.h) without tripping the
// macro-ordering trap, matching SmatchetHotkeyCapture.cpp.

#include "SmatchetPreferencesUi_detail.h"

// fan-in Phase 6 T3: this tab only reads the command registry — IAppCommands suffices.
#include "Interfaces/IAppCommands.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Config/KeybindingsConfig.h"
#include "ConfigManager.h"
#include "FilterDropdown.h"
#include "SmatchetLocalization.h"
#include "SmatchetToolbarUi_detail.h"
#include "SmatchetUI.h"
#include "SmatchetUiSession.h"
#include "TextMatchPure.h"
#include "Ui/ActionKeysPure.h"
#include "Ui/PaneKeysPure.h"
#include "Ui/PreferencesFilter.h"
#include "Ui/SmatchetHotkeyCapture.h"
#include "Ui/SmatchetPrefsSearchFocus.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetTheme.h"
#include "SmatchetToast.h"

#include "imgui.h"

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace {

// Human label for a command id: the registry Summary (verb-first one-liner) when the
// id resolves, else the raw id (pseudo-bindings like "ui.command_palette" are not in
// the registry). FindLocked's pointer is invalidated by a concurrent Register, so the
// Summary is copied into the returned string immediately.
std::string CommandLabel(IAppCommands& app, const std::string& commandId) {
    const smatchet::cmd::Command* c = app.Commands().FindLocked(commandId);
    if (c != nullptr && !c->Summary.empty()) {
        return c->Summary;
    }
    return commandId;
}

// The label a row shows, searches by and is named by in a conflict: the command's summary plus what tells rows of
// one command apart.
std::string RowLabel(IAppCommands& app, const std::string& commandId, const std::string& argsJson) {
    return CommandLabel(app, commandId) + smatchet::ui::KeybindingRowSuffix(commandId, argsJson);
}

// True when `word` (folded) occurs, through the fold, in any of `texts`.
bool WordInAny(const std::string& word, const std::string* const* texts, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        if (smatchet::textmatch::FindFolded(*texts[i], word) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// A row matches when every word of the filter (split once per frame by the caller) occurs in the action label, the
// command id or ANY of its combos, in any order — the shared matcher's exact words (TextMatchPure.h), like the settings
// search above this table. An empty filter matches everything. The haystacks are compared through the fold as they are
// read, so no folded copy is made per row.
bool RowMatchesFilter(const smatchet::textmatch::Query& query, const std::string& label, const std::string& commandId,
                      const std::vector<std::string>& hotkeys) {
    for (const std::string& word : query.WordsUtf8) {
        const std::string* fixed[] = {&label, &commandId};
        if (WordInAny(word, fixed, 2)) {
            continue;
        }
        bool inCombo = false;
        for (std::size_t i = 0; i < hotkeys.size() && !inCombo; ++i) {
            inCombo = smatchet::textmatch::FindFolded(hotkeys[i], word) != std::string::npos;
        }
        if (!inCombo) {
            return false;
        }
    }
    return true;
}

// A captured combo another action already uses waits here for the user's choice (INPUT_UX_AUDIT #78) instead
// of being written first and warned about after. One at a time: the slot it was captured into, the combo and
// the action that holds it.
struct PendingComboConflict {
    std::string rowKey;    // empty = nothing pending
    int slot = -1;         // the chip it replaces, or -1 for "+ Add"
    std::string combo;     // the captured combo
    std::string otherId;   // CommandId of the action already using it
    std::string otherArgs; // and its ArgsJson: rows can share a CommandId
};
PendingComboConflict s_kbPendingConflict;
// Which capture control holds capture in the Keybindings editor (rowKey + unit separator + slot); see
// ResetKeybindingsCaptureState.
std::string s_kbCapturingKey;

// Clear and the per-row Reset change how many combos a row holds. Slots are identified by index, so an armed
// capture on this row (or a pending question about one of its slots) would land on a different combo: drop both,
// as the chip "x" does.
void DropRowCaptureState(const std::string& rowKey, std::string& capturingKey) {
    if (capturingKey.compare(0, rowKey.size() + 1, rowKey + "\x1f") == 0) {
        capturingKey.clear();
    }
    if (s_kbPendingConflict.rowKey == rowKey) {
        s_kbPendingConflict = PendingComboConflict{};
    }
}

// An explicit "x" on a chip, reported to the caller for its Undo toast. The collapse of a duplicate combo is
// not a user removal and reports nothing.
struct ComboCellRemoval {
    bool happened = false;
    std::vector<std::string> before;
};

// Writes `combo` into slot `slot` of `b` (or appends it for slot -1), collapsing a combo the row already has in
// another slot rather than duplicating it. Returns true when the row changed.
bool ApplyCapturedCombo(Keybinding& b, int slot, const std::string& combo) {
    if (combo.empty()) {
        return false;
    }
    if (slot < 0 || static_cast<std::size_t>(slot) >= b.Hotkeys.size()) {
        const bool grew = b.AddHotkey(combo);
        b.Enabled = b.Enabled || grew;
        return grew;
    }
    const std::size_t h = static_cast<std::size_t>(slot);
    if (b.HasHotkey(combo) && combo != b.Hotkeys[h]) {
        b.Hotkeys.erase(b.Hotkeys.begin() + static_cast<std::ptrdiff_t>(h));
    } else {
        b.Hotkeys[h] = combo;
    }
    b.Enabled = true; // committing a combo re-enables a disabled row
    return true;
}

// The inline "<combo> is used by <X>. Replace / Keep both / Cancel" row under a cell whose capture hit another
// action. Replace takes the combo off every other action; Keep both writes it anyway (both then fire, and the
// table-wide conflict line says so). Both drop an armed capture: Replace can shorten the row it is armed on, and
// slots are identified by index. Returns true when the bindings changed.
bool DrawPendingConflictRow(Keybinding& b, std::vector<Keybinding>* table, const std::string& otherLabel,
                            std::string& capturingKey) {
    PendingComboConflict& p = s_kbPendingConflict;
    ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().WarningText);
    ImGui::TextWrapped("%s", SmatchetLocalization::Format("keybindings.editor.conflictAsk", "%s is used by %s.",
                                                          p.combo.c_str(), otherLabel.c_str()));
    ImGui::PopStyleColor();
    bool mutated = false;
    if (ImGui::SmallButton(
            SmatchetLocalization::T("keybindings.editor.conflictReplace", "Replace###kbConflictReplace"))) {
        mutated = ApplyCapturedCombo(b, p.slot, p.combo);
        if (table != nullptr) {
            mutated =
                smatchet::ui::RemoveComboFromOtherActions(*table, p.combo, b.CommandId, b.ArgsJson) > 0 || mutated;
        }
        capturingKey.clear();
        p = PendingComboConflict{};
    } else {
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", SmatchetLocalization::T("keybindings.editor.conflictReplaceTip",
                                                            "Use it here and take it off the other action"));
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(
                SmatchetLocalization::T("keybindings.editor.conflictKeepBoth", "Keep both###kbConflictKeepBoth"))) {
            mutated = ApplyCapturedCombo(b, p.slot, p.combo);
            capturingKey.clear();
            p = PendingComboConflict{};
        } else {
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", SmatchetLocalization::T("keybindings.editor.conflictKeepBothTip",
                                                                "Both actions run on this combo"));
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(
                    SmatchetLocalization::T("keybindings.editor.conflictCancel", "Cancel###kbConflictCancel"))) {
                p = PendingComboConflict{};
            }
        }
    }
    return mutated;
}

// The Shortcut cell for one action: a chip per alternative combo, then "+ Add".
// Each chip's LABEL is its own rebind button (click it to re-capture that slot in
// place), with an "x" beside it to drop the slot — so the one-click rebind the
// single-combo row always had survives, it just now exists once per combo.
// Returns true when the row's combo set changed this frame.
//
// `capturingKey` is the shared "which control holds capture" latch, scoped per SLOT
// (rowKey + unit separator + slot) because a row now hosts several capture controls.
// `table` (when given) is the whole binding table: a captured combo another action uses is held for the
// user's choice instead of written (#78), and Replace edits the other rows. `app` names that action; null
// shows its command id. The warn-only conflict line is PRECOMPUTED by the caller
// (ComputeKeybindingRowConflicts, once per frame for the whole table) — a per-row lookup here re-parsed
// every combo of every row for each visible row, each frame. Both strings empty = clean row.
bool DrawBindingCombosCell(Keybinding& b, const std::string& rowKey, std::string& capturingKey,
                           std::vector<Keybinding>* table, IAppCommands* app, const std::string& offendingCombo,
                           const std::string& conflictLabel, ComboCellRemoval* removal) {
    bool mutated = false;
    // A capture that hits another action parks here instead of being written.
    const auto commitOrHold = [&](int slot, const std::string& combo) {
        std::string otherArgs;
        const std::string other =
            table != nullptr ? smatchet::ui::FindKeybindingConflict(*table, combo, b.CommandId, b.ArgsJson, &otherArgs)
                             : std::string();
        // A combo the row already has is no new clash, unless the row is off: committing to a chip turns it on.
        if (!other.empty() && (!b.HasHotkey(combo) || (!b.Enabled && slot >= 0))) {
            s_kbPendingConflict.rowKey = rowKey;
            s_kbPendingConflict.slot = slot;
            s_kbPendingConflict.combo = combo;
            s_kbPendingConflict.otherId = other;
            s_kbPendingConflict.otherArgs = otherArgs;
            return;
        }
        if (s_kbPendingConflict.rowKey == rowKey) {
            s_kbPendingConflict = PendingComboConflict{}; // a fresh capture replaces the question
        }
        mutated = ApplyCapturedCombo(b, slot, combo) || mutated;
    };

    // Deferred erase: dropping a chip mid-loop would invalidate both the iteration and
    // ImGui's id sequence for the rest of the row.
    int pendingRemove = -1;
    std::string pendingCommit;
    int pendingCommitSlot = -1;
    for (std::size_t h = 0; h < b.Hotkeys.size(); ++h) {
        ImGui::PushID(static_cast<int>(h));
        const std::string slotKey = rowKey + "\x1f" + std::to_string(static_cast<unsigned long long>(h));
        bool capturing = (capturingKey == slotKey);
        std::string out = b.Hotkeys[h];
        const bool committed =
            smatchet::ui::DrawHotkeyRebindControl("kbchip", b.Hotkeys[h], capturing, out, b.Hotkeys[h].c_str());
        if (capturing) {
            capturingKey = slotKey; // this slot armed/holds capture
        } else if (capturingKey == slotKey) {
            capturingKey.clear(); // it just cancelled/committed
        }
        if (committed && !out.empty()) {
            // Applied after the loop: a collapse erases a slot, and the loop is still walking them.
            pendingCommit = out;
            pendingCommitSlot = static_cast<int>(h);
        }
        if (!capturing) {
            ImGui::SameLine();
            if (ImGui::SmallButton("x###kbDropCombo")) {
                pendingRemove = static_cast<int>(h);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", SmatchetLocalization::T("keybindings.editor.removeCombo", "Remove this combo"));
            }
            ImGui::SameLine(); // next chip (or "+ Add") continues the row
        }
        ImGui::PopID();
    }
    if (pendingRemove >= 0) {
        if (removal != nullptr) {
            removal->happened = true;
            removal->before = b.Hotkeys;
        }
        b.Hotkeys.erase(b.Hotkeys.begin() + static_cast<std::ptrdiff_t>(pendingRemove));
        // Slots are identified by INDEX, so an erase renumbers every chip after the
        // removed one. An armed capture on a later slot would silently re-target a
        // different combo, so drop it rather than let it land somewhere unexpected,
        // and the same for a question about one of this row's slots.
        capturingKey.clear();
        if (s_kbPendingConflict.rowKey == rowKey) {
            s_kbPendingConflict = PendingComboConflict{};
        }
        mutated = true;
    } else if (!pendingCommit.empty()) {
        commitOrHold(pendingCommitSlot, pendingCommit);
    }

    // "+ Add" — an extra alternative for this action; the same capture control, armed
    // from a labelled button instead of an existing combo.
    {
        const std::string addKey = rowKey + "\x1f"
                                            "add";
        bool capturing = (capturingKey == addKey);
        std::string out;
        // "###" makes the button's ImGui id locale-stable ("kbAddCombo") while the
        // visible label stays the localized "+ Add" — bucket-E addresses the id.
        const bool committed =
            smatchet::ui::DrawHotkeyRebindControl("###kbAddCombo", std::string(), capturing, out,
                                                  SmatchetLocalization::T("keybindings.editor.addCombo", "+ Add"));
        if (capturing) {
            capturingKey = addKey;
        } else if (capturingKey == addKey) {
            capturingKey.clear();
        }
        if (committed && !out.empty()) {
            commitOrHold(-1, out);
        }
    }

    if (s_kbPendingConflict.rowKey == rowKey) {
        const std::string otherLabel =
            app != nullptr
                ? RowLabel(*app, s_kbPendingConflict.otherId, s_kbPendingConflict.otherArgs)
                : s_kbPendingConflict.otherId +
                      smatchet::ui::KeybindingRowSuffix(s_kbPendingConflict.otherId, s_kbPendingConflict.otherArgs);
        mutated = DrawPendingConflictRow(b, table, otherLabel, capturingKey) || mutated;
    }

    // Warn-only conflict, naming WHICH combo collides — with several combos on a row,
    // flagging the row alone would not say where to look.
    if (!conflictLabel.empty()) {
        ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f), "%s %s %s", offendingCombo.c_str(),
                           SmatchetLocalization::T("keybindings.editor.conflict", "conflicts with"),
                           conflictLabel.c_str());
    }
    return mutated;
}

// "Shortcut cleared" with Undo, for Clear and a chip's "x" (#78). The undo finds the row again by its action key
// and puts the combos back (RestoreRemovedHotkeys); a row deleted meanwhile is left alone.
void PushShortcutRemovedUndo(SmatchetUI& ui, UiDrawSession& d, const Keybinding& row,
                             const std::vector<std::string>& before) {
    SmatchetUI* const uiPtr = &ui;
    UiDrawSession* const dp = &d;
    const std::string commandId = row.CommandId;
    const std::string argsJson = row.ArgsJson;
    const std::vector<std::string> after = row.Hotkeys;
    SmatchetToastManager::Instance().PushUndoable(
        SmatchetLocalization::T("keybindings.editor.clearedToast", "Shortcut cleared"),
        before.size() - after.size() > 1U
            ? SmatchetLocalization::T("keybindings.editor.clearedToastAll", "Every combo for this action was removed.")
            : SmatchetLocalization::T("keybindings.editor.clearedToastOne", "The combo was removed."),
        8000,
        [uiPtr, dp, commandId, argsJson, before, after]() {
            const int idx = dp->cfg.Keybindings.FindBindingIndex(commandId, argsJson);
            if (idx < 0) {
                return;
            }
            if (RestoreRemovedHotkeys(dp->cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)], before, after)) {
                // The restore re-inserts chips at their old slots: an armed slot capture or a pending question
                // on this row would now point at a different combo.
                DropRowCaptureState(commandId + "\x1f" + argsJson, s_kbCapturingKey);
                uiPtr->MarkKeybindingsDirty();
                MarkPrefsDirty(*dp);
                dp->prefsKeybindRowsMatchDirty = true;
            }
        },
        std::function<void()>());
}

// "Reset all to defaults" + its confirm modal. P2-M5: this tab autosaves (debounced
// ~100 ms), so an unconfirmed reset makes the loss of every custom shortcut permanent
// almost immediately. Returns true when the reset was confirmed this frame.
bool DrawResetDefaultsConfirm(UiDrawSession& d, std::string& capturingKey) {
    bool reset = false;
    if (ImGui::Button(SmatchetLocalization::T("keybindings.editor.resetDefaults", "Reset all to defaults"))) {
        ImGui::OpenPopup("Reset keyboard shortcuts?###KbResetConfirm");
    }
    // Keys: smatchet::ui::ConfirmFooter. Destructive (custom bindings are lost at once), so "Keep my
    // shortcuts" takes the keyboard on open and Enter keeps them.
    static smatchet::ui::DialogScopeState s_resetDialog;
    if (smatchet::ui::BeginDialog(s_resetDialog, "Reset keyboard shortcuts?###KbResetConfirm", nullptr,
                                  ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped(
            "%s", SmatchetLocalization::Format("keybindings.editor.resetConfirm",
                                               "Replace all %d shortcuts with the defaults? Custom bindings are "
                                               "lost immediately (shortcuts save automatically).",
                                               static_cast<int>(d.cfg.Keybindings.Bindings.size())));
        ImGui::Spacing();
        const smatchet::ui::ConfirmFooterSpec spec = smatchet::ui::DestructiveFooter(
            SmatchetLocalization::T("keybindings.editor.resetConfirmYes", "Reset to defaults"),
            SmatchetLocalization::T("keybindings.editor.resetConfirmNo", "Keep my shortcuts"));
        if (smatchet::ui::ConfirmFooter(s_resetDialog, spec) == smatchet::dialogkeys::ConfirmPick::Primary) {
            d.cfg.Keybindings = KeybindingsConfig::Defaults();
            capturingKey.clear();
            s_kbPendingConflict = PendingComboConflict{};
            reset = true;
            ImGui::CloseCurrentPopup();
        }
        smatchet::ui::EndDialog(s_resetDialog);
    }
    return reset;
}

void DrawSystemShortcutRow(const char* label, const char* combo) {
    ImGui::Bullet();
    ImGui::TextUnformatted(label);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", combo);
}

// A row added here carries no args and this editor cannot add any, so such a command would be refused on every press.
bool NeedsArgs(const smatchet::cmd::Command& c) {
    return std::any_of(c.Params.begin(), c.Params.end(), [](const smatchet::cmd::ParamSpec& p) { return p.Required; });
}

// True when any binding row already targets `commandId` (any args). Used to hide
// already-listed commands from the "Add shortcut for a command..." picker.
bool CommandHasRow(const std::vector<Keybinding>& binds, const std::string& commandId) {
    for (const Keybinding& b : binds) {
        if (b.CommandId == commandId) {
            return true;
        }
    }
    return false;
}

// "Add shortcut for a command..." popup: a filterable list of every registry command
// that has no row yet. Picking one appends an unbound+enabled row (the user then
// captures a combo into it via the inline rebind control). Returns true if a row was
// appended so the caller marks the table dirty. The popup must be drawn every frame
// (BeginPopup) for OpenPopup to keep it open.
bool DrawAddCommandPopup(IAppCommands& app, std::vector<Keybinding>& binds) {
    // Snapshot the full command registry ONCE per popup-open, not every frame the popup is drawn:
    // App.Commands().All() copies the whole command vector, and BeginPopup returns true on every
    // frame while open. We detect the closed->open transition (prevOpen latch) and refresh the
    // cached snapshot only then; the per-row CommandHasRow(binds) filter still runs live (binds
    // only changes on a pick, which closes the popup). The cache is cleared on close so a reopened
    // popup re-snapshots any commands registered in the interim.
    static std::vector<smatchet::cmd::Command> cachedAll;
    static bool prevOpen = false;
    const bool isOpen = ImGui::IsPopupOpen("###kbAddCommandPopup");
    if (isOpen && !prevOpen) {
        cachedAll = app.Commands().All();
    } else if (!isOpen && prevOpen) {
        cachedAll.clear();
        cachedAll.shrink_to_fit();
    }
    prevOpen = isOpen;

    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetFontSize() * 28.0f, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::BeginPopup("###kbAddCommandPopup")) {
        return false;
    }
    // The commands with no row yet, in the shared filter list: type to find, Up / Down, Enter.
    std::vector<smatchet::dropdown::Item> items;
    items.reserve(cachedAll.size());
    for (const smatchet::cmd::Command& c : cachedAll) {
        if (CommandHasRow(binds, c.Name) || NeedsArgs(c)) {
            continue; // already listed in the table, or a shortcut with no args could never run it
        }
        smatchet::dropdown::Item item;
        item.Id = c.Name.c_str();
        item.Label = !c.Summary.empty() ? c.Summary.c_str() : c.Name.c_str();
        item.Secondary = c.Name.c_str();
        items.push_back(item);
    }
    smatchet::dropdown::Options options;
    options.Hint = SmatchetLocalization::T("keybindings.editor.addSearchHint", "Search commands...");
    options.EmptyText =
        SmatchetLocalization::T("keybindings.editor.addNoneLeft", "All commands already have a shortcut row.");
    const smatchet::dropdown::Event event = smatchet::dropdown::DrawBody(items, options);
    const bool added = event.Kind == smatchet::dropdown::EventKind::Picked;
    if (added) {
        Keybinding nb;
        nb.CommandId = event.Id;
        nb.Hotkeys.clear(); // unbound row — user captures the combo inline
        nb.ArgsJson = "{}";
        nb.Enabled = true;
        binds.push_back(nb);
    }
    ImGui::EndPopup();
    return added;
}

// Persistent across frames (single Preferences window): the search filter and the command
// key of the row currently capturing a combo (empty = none; at most one). File-scope so
// ResetKeybindingsCaptureState can abandon an armed capture from drawPreferencesWindow
// when the Keybindings page stops drawing — otherwise the state survives and re-arms
// that row when the page is reopened.
std::string s_kbFilter;

// "Back to the default: <combos>" for the per-row Reset tooltip.
std::string FormatDefaultCombos(const Keybinding& b) {
    const Keybinding* def = FindDefaultBinding(b.CommandId, b.ArgsJson);
    std::string combos;
    if (def != nullptr) {
        for (std::size_t k = 0; k < def->Hotkeys.size(); ++k) {
            combos += (k == 0 ? "" : " / ") + def->Hotkeys[k];
        }
    }
    return combos.empty() ? std::string("(none)") : combos;
}

// Column 2 of a binding row: the On checkbox, Clear (with Undo), and the per-row Reset shown only where the row has
// drifted from its built-in default (#78), so restoring one shortcut no longer means resetting all of them. Returns
// true when the row changed.
bool DrawBindingRowActions(SmatchetUI& ui, UiDrawSession& d, Keybinding& b, const std::string& rowKey,
                           std::string& capturingKey) {
    bool mutated = false;
    if (ImGui::Checkbox(SmatchetLocalization::T("keybindings.editor.enabled", "On"), &b.Enabled)) {
        mutated = true;
    }
    ImGui::SameLine();
    const bool canClear = !b.Hotkeys.empty();
    if (!canClear) {
        ImGui::BeginDisabled(true);
    }
    if (ImGui::SmallButton(SmatchetLocalization::T("keybindings.editor.clear", "Clear"))) {
        const std::vector<std::string> before = b.Hotkeys;
        b.Hotkeys.clear(); // keep the row listed (unbound) so it stays rebindable
        DropRowCaptureState(rowKey, capturingKey);
        mutated = true;
        PushShortcutRemovedUndo(ui, d, b, before);
    }
    if (!canClear) {
        ImGui::EndDisabled();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        // Clear drops EVERY combo — worth saying now that a row can hold several.
        ImGui::SetTooltip(
            "%s", SmatchetLocalization::T("keybindings.editor.clearTooltip", "Remove every combo for this action"));
    }
    if (!KeybindingDiffersFromDefault(b)) {
        return mutated;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(SmatchetLocalization::T("keybindings.editor.resetRow", "Reset###kbResetRow"))) {
        ResetKeybindingToDefault(b);
        DropRowCaptureState(rowKey, capturingKey);
        mutated = true;
    }
    if (ImGui::IsItemHovered()) {
        const std::string combos = FormatDefaultCombos(b);
        ImGui::SetTooltip("%s", SmatchetLocalization::Format("keybindings.editor.resetRowTooltip",
                                                             "Back to the default: %s", combos.c_str()));
    }
    return mutated;
}

void DrawKeybindingsSectionBody(SmatchetUI& ui, IAppCommands& app, UiDrawSession& d) {
    std::string& filter = s_kbFilter;
    std::string& capturingKey = s_kbCapturingKey;

    // Intro is section chrome — no descriptor row of its own, so it drops out of a
    // narrowed pane.
    const bool globalActive = d.prefsFilter.Active();
    if (!globalActive) {
        ImGui::TextWrapped("%s",
                           SmatchetLocalization::T("keybindings.editor.intro",
                                                   "Rebind in-app keyboard shortcuts. Click a shortcut to capture a "
                                                   "new key combo (Esc cancels). Changes save automatically."));
        ImGui::Spacing();
    }

    // The rows are dynamic command entries with no descriptors of their own, so this
    // table keeps a local filter box. While the global Preferences query is active it
    // takes the row filter over and the local box is hidden — two live filters over
    // one table is a trap.
    if (!globalActive) {
        char searchBuf[160];
        std::snprintf(searchBuf, sizeof(searchBuf), "%s", filter.c_str());
        ImGui::SetNextItemWidth(280.0f);
        if (smatchet::ui::TakeShortcutFilterFocusRequest()) {
            ImGui::SetKeyboardFocusHere();
        }
        if (ImGui::InputTextWithHint("###kbSearch",
                                     SmatchetLocalization::T("keybindings.editor.searchHint", "Filter shortcuts..."),
                                     searchBuf, sizeof(searchBuf))) {
            filter = searchBuf;
        }
    }
    std::string filterLower = PreferencesFilter::ToLowerFold(globalActive ? std::string(d.prefsSearchBuf) : filter);

    bool mutated = false;

    std::vector<Keybinding>& binds = d.cfg.Keybindings.Bindings;

    // A global query that reached this section matched the *section* descriptor
    // ("keyboard shortcut hotkey ...") — narrowing the rows by that same word would
    // empty the table. Forward it to the rows only when it actually hits one; the
    // scan already ran this frame in drawPreferencesWindow (the nav rail needs the
    // same answer), so read its result rather than repeating it.
    if (globalActive && !d.prefsKeybindRowsMatchQuery) {
        filterLower.clear();
    }
    const ImGuiTableFlags tflags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                   ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
    if (ImGui::BeginTable("###kbTable", 3, tflags, ImVec2(0.0f, 320.0f))) {
        ImGui::TableSetupColumn(SmatchetLocalization::T("keybindings.editor.colCommand", "Action"),
                                ImGuiTableColumnFlags_WidthStretch, 0.45f);
        ImGui::TableSetupColumn(SmatchetLocalization::T("keybindings.editor.colShortcut", "Shortcut"),
                                ImGuiTableColumnFlags_WidthStretch, 0.40f);
        ImGui::TableSetupColumn(SmatchetLocalization::T("keybindings.editor.colActions", ""),
                                ImGuiTableColumnFlags_WidthStretch, 0.15f);
        ImGui::TableHeadersRow();

        // One conflict pass for the whole table this frame — each combo is parsed
        // once, and the rows below just render their precomputed result.
        std::vector<std::string> conflictIds;
        std::vector<std::string> offendingCombos;
        std::vector<std::string> conflictArgs;
        smatchet::ui::ComputeKeybindingRowConflicts(binds, conflictIds, offendingCombos, &conflictArgs);

        const smatchet::textmatch::Query query = smatchet::textmatch::MakeQuery(filterLower);
        for (std::size_t i = 0; i < binds.size(); ++i) {
            Keybinding& b = binds[i];
            const std::string label = RowLabel(app, b.CommandId, b.ArgsJson);
            if (!RowMatchesFilter(query, label, b.CommandId, b.Hotkeys)) {
                continue;
            }
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            // A shortcut whose args would not run is refused on every press. Its row says so, in words and
            // in the error colour, so it can be told from a working shortcut for the same command. The
            // words come before the command name: in a narrow window the column cuts off its end, and
            // that must be the name, not the words.
            if (!smatchet::toolbar_editor::ArgsTextRuns(b.ArgsJson)) {
                ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
                ImGui::TextUnformatted(SmatchetLocalization::T("toolbar.editor.row_bad_args", "(args not valid)"));
                ImGui::PopStyleColor();
                ImGui::SameLine();
            }
            ImGui::TextUnformatted(label.c_str());
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", b.CommandId.c_str());
            }

            ImGui::TableSetColumnIndex(1);
            const std::string rowKey = b.CommandId + "\x1f" + b.ArgsJson;
            const std::string conflictLabel =
                conflictIds[i].empty() ? std::string() : RowLabel(app, conflictIds[i], conflictArgs[i]);
            ComboCellRemoval removal;
            if (DrawBindingCombosCell(b, rowKey, capturingKey, &binds, &app, offendingCombos[i], conflictLabel,
                                      &removal)) {
                mutated = true;
            }
            if (removal.happened) {
                PushShortcutRemovedUndo(ui, d, b, removal.before);
            }
            smatchet::ui::DrawFixedKeyWarning(b, true);

            ImGui::TableSetColumnIndex(2);
            if (DrawBindingRowActions(ui, d, b, rowKey, capturingKey)) {
                mutated = true;
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    if (DrawResetDefaultsConfirm(d, capturingKey)) {
        mutated = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("keybindings.editor.addCommand", "Add shortcut for a command..."))) {
        ImGui::OpenPopup("###kbAddCommandPopup");
    }
    if (DrawAddCommandPopup(app, binds)) {
        mutated = true;
    }

    if (mutated) {
        ui.MarkKeybindingsDirty();
        MarkPrefsDirty(d);
        // Bindings changed under an active query: the cached "any row matches"
        // answer in drawPreferencesWindow may now be stale (e.g. the last matching
        // hotkey was just cleared). Force a rescan next frame.
        d.prefsKeybindRowsMatchDirty = true;
    }
}

#if defined(SMATCHET_BUILD_UI_TESTS)
int s_systemShortcutLines = 0; // headings and rows drawn, for SystemShortcutLinesDrawnForTest
#endif

// Shortcuts > System shortcuts body: every fixed, non-rebindable key (Config/FixedShortcuts.h) under its place.
void DrawSystemShortcutsSectionBody() {
    const smatchet::ui::FixedShortcutList fixed = smatchet::ui::FixedShortcuts();
    for (std::size_t i = 0; i < fixed.Count; ++i) {
        const smatchet::ui::FixedShortcut& row = fixed.Items[i];
        if (i == 0 || row.Scope != fixed.Items[i - 1].Scope) {
            ImGui::SeparatorText(smatchet::ui::FixedShortcutScopeText(row.Scope));
#if defined(SMATCHET_BUILD_UI_TESTS)
            ++s_systemShortcutLines;
#endif
        }
        DrawSystemShortcutRow(smatchet::ui::FixedShortcutActionText(row), row.Keys);
#if defined(SMATCHET_BUILD_UI_TESTS)
        ++s_systemShortcutLines;
#endif
    }
}

} // namespace

void DrawKeybindingsPreferencesTab(SmatchetUI& ui, IAppCommands& app, UiDrawSession& d) {
    bool bodyRan = false;
    // F1 / "?" put the caret in the filter box, so its section has to be open (OpenShortcutEditor).
    if (smatchet::ui::ShortcutFilterFocusPending()) {
        SmatchetPreferencesUiDetail::ExpandPrefsSection(d, "shortcuts.keyboard");
    }
    SmatchetPreferencesUiDetail::PrefsSection(d, "shortcuts.keyboard", [&] {
        // One descriptor covers the whole table (its rows are dynamic command
        // entries); gated at the call site because the body owns capture state.
        if (!d.prefsFilter.ShowSetting("shortcuts.keyboard.bindings")) {
            return;
        }
        bodyRan = true;
        DrawKeybindingsSectionBody(ui, app, d);
    });
    if (!bodyRan) {
        // Section collapsed (or filtered out) mid-capture — drop the armed row, matching
        // the old inactive-tab early-return semantics.
        s_kbCapturingKey.clear();
        s_kbPendingConflict = PendingComboConflict{};
    }
    SmatchetPreferencesUiDetail::PrefsSection(d, "shortcuts.system", [&] {
        if (d.prefsFilter.ShowSetting("shortcuts.system.list")) {
            DrawSystemShortcutsSectionBody();
        }
    });
}

namespace SmatchetPreferencesUiDetail {
void ResetKeybindingsCaptureState() {
    s_kbCapturingKey.clear();
    s_kbPendingConflict = PendingComboConflict{};
}

#if defined(SMATCHET_BUILD_UI_TESTS)
int SystemShortcutLinesDrawnForTest() { return s_systemShortcutLines; }

// Test seam: the combo-chip cell lives inside the docked Preferences window's clipped
// content region, where ItemClick is unreliable in the headless suite. Bucket-E hosts
// the real function in a floating replica window through this thin forwarder rather
// than reimplementing the chip layout in the test (which would then not be a test of
// this code at all). Same shape as the SmatchetUiTestMarkKeybindingsDirty seam.
bool DrawKeybindingCombosCellForTest(Keybinding& b, const std::string& rowKey, std::string& capturingKey,
                                     std::vector<Keybinding>* table) {
    // No conflict strings: the replica hosts a synthetic row, and the conflict hint is precomputed table-wide
    // by the real editor (ComputeKeybindingRowConflicts). `table` (when given, and holding `b`) drives the
    // capture-time conflict question.
    return DrawBindingCombosCell(b, rowKey, capturingKey, table, nullptr, std::string(), std::string(), nullptr);
}
#endif

bool AnyKeybindingRowMatchesQuery(IAppCommands& app, UiDrawSession& d) {
    if (!d.prefsFilter.Active()) {
        return false;
    }
    const smatchet::textmatch::Query query =
        smatchet::textmatch::MakeQuery(PreferencesFilter::ToLowerFold(std::string(d.prefsSearchBuf)));
    const std::vector<Keybinding>& binds = d.cfg.Keybindings.Bindings;
    for (std::size_t i = 0; i < binds.size(); ++i) {
        if (RowMatchesFilter(query, RowLabel(app, binds[i].CommandId, binds[i].ArgsJson), binds[i].CommandId,
                             binds[i].Hotkeys)) {
            return true;
        }
    }
    return false;
}
} // namespace SmatchetPreferencesUiDetail
