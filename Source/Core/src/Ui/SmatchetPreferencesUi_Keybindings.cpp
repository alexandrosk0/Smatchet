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
#include "SmatchetLocalization.h"
#include "SmatchetToolbarUi_detail.h"
#include "SmatchetUI.h"
#include "SmatchetUiSession.h"
#include "TextMatchPure.h"
#include "Ui/PaneKeysPure.h"
#include "Ui/PreferencesFilter.h"
#include "Ui/SmatchetHotkeyCapture.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetTheme.h"

#include "imgui.h"

#include <cstddef>
#include <cstdio>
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

// The Shortcut cell for one action: a chip per alternative combo, then "+ Add".
// Each chip's LABEL is its own rebind button (click it to re-capture that slot in
// place), with an "x" beside it to drop the slot — so the one-click rebind the
// single-combo row always had survives, it just now exists once per combo.
// Returns true when the row's combo set changed this frame.
//
// `capturingKey` is the shared "which control holds capture" latch, scoped per SLOT
// (rowKey + unit separator + slot) because a row now hosts several capture controls.
// The warn-only conflict is PRECOMPUTED by the caller (ComputeKeybindingRowConflicts,
// once per frame for the whole table) — a per-row lookup here re-parsed every combo
// of every row for each visible row, each frame. Both strings empty = clean row.
bool DrawBindingCombosCell(Keybinding& b, const std::string& rowKey, std::string& capturingKey,
                           const std::string& offendingCombo, const std::string& conflictLabel) {
    bool mutated = false;

    // Deferred erase: dropping a chip mid-loop would invalidate both the iteration and
    // ImGui's id sequence for the rest of the row.
    int pendingRemove = -1;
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
            // Replace this slot, unless the captured combo already sits in another slot
            // of the same row — then collapse rather than duplicate.
            if (b.HasHotkey(out) && out != b.Hotkeys[h]) {
                pendingRemove = static_cast<int>(h);
            } else {
                b.Hotkeys[h] = out;
            }
            b.Enabled = true; // committing a combo re-enables a disabled row
            mutated = true;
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
        b.Hotkeys.erase(b.Hotkeys.begin() + static_cast<std::ptrdiff_t>(pendingRemove));
        // Slots are identified by INDEX, so an erase renumbers every chip after the
        // removed one. An armed capture on a later slot would silently re-target a
        // different combo, so drop it rather than let it land somewhere unexpected.
        capturingKey.clear();
        mutated = true;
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
        if (committed && b.AddHotkey(out)) {
            b.Enabled = true;
            mutated = true;
        }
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
// appended so the caller marks the table dirty. Mirrors the toolbar command picker
// (InputTextWithHint filter + scrollable child + Selectable). The popup must be drawn
// every frame (BeginPopup) for OpenPopup to keep it open.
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

    if (!ImGui::BeginPopup("###kbAddCommandPopup")) {
        return false;
    }
    static std::string addFilter;
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s", addFilter.c_str());
    ImGui::SetNextItemWidth(340.0f);
    if (ImGui::InputTextWithHint("###kbAddSearch",
                                 SmatchetLocalization::T("keybindings.editor.addSearchHint", "Search commands..."), buf,
                                 sizeof(buf))) {
        addFilter = buf;
    }
    const std::string addFilterLower = PreferencesFilter::ToLowerFold(addFilter);

    bool added = false;
    ImGui::BeginChild("###kbAddList", ImVec2(360.0f, 280.0f), true);
    const std::vector<smatchet::cmd::Command>& all = cachedAll;
    const smatchet::textmatch::Query addQuery = smatchet::textmatch::MakeQuery(addFilterLower);
    const std::vector<std::string> noCombos;
    bool anyShown = false;
    for (const smatchet::cmd::Command& c : all) {
        if (CommandHasRow(binds, c.Name)) {
            continue; // already listed in the table
        }
        const std::string label = !c.Summary.empty() ? c.Summary : c.Name;
        if (!RowMatchesFilter(addQuery, label, c.Name, noCombos)) {
            continue;
        }
        anyShown = true;
        ImGui::PushID(c.Name.c_str());
        if (ImGui::Selectable(label.c_str())) {
            Keybinding nb;
            nb.CommandId = c.Name;
            nb.Hotkeys.clear(); // unbound row — user captures the combo inline
            nb.ArgsJson = "{}";
            nb.Enabled = true;
            binds.push_back(nb);
            added = true;
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", c.Name.c_str());
        }
        ImGui::PopID();
        if (added) {
            break; // binds was mutated; stop iterating the now-stale-vs-row list
        }
    }
    if (!anyShown) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("keybindings.editor.addNoneLeft",
                                                          "All commands already have a shortcut row."));
    }
    ImGui::EndChild();
    ImGui::EndPopup();
    return added;
}

// Persistent across frames (single Preferences window): the search filter and the command
// key of the row currently capturing a combo (empty = none; at most one). File-scope so
// ResetKeybindingsCaptureState can abandon an armed capture from drawPreferencesWindow
// when the Keybindings page stops drawing — otherwise the state survives and re-arms
// that row when the page is reopened.
std::string s_kbFilter;
std::string s_kbCapturingKey;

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
        smatchet::ui::ComputeKeybindingRowConflicts(binds, conflictIds, offendingCombos);

        const smatchet::textmatch::Query query = smatchet::textmatch::MakeQuery(filterLower);
        for (std::size_t i = 0; i < binds.size(); ++i) {
            Keybinding& b = binds[i];
            const std::string label =
                CommandLabel(app, b.CommandId) + smatchet::ui::PaneFocusRowSuffix(b.CommandId, b.ArgsJson);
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
                conflictIds[i].empty() ? std::string() : CommandLabel(app, conflictIds[i]);
            if (DrawBindingCombosCell(b, rowKey, capturingKey, offendingCombos[i], conflictLabel)) {
                mutated = true;
            }

            ImGui::TableSetColumnIndex(2);
            if (ImGui::Checkbox(SmatchetLocalization::T("keybindings.editor.enabled", "On"), &b.Enabled)) {
                mutated = true;
            }
            ImGui::SameLine();
            const bool canClear = !b.Hotkeys.empty();
            if (!canClear) {
                ImGui::BeginDisabled(true);
            }
            if (ImGui::SmallButton(SmatchetLocalization::T("keybindings.editor.clear", "Clear"))) {
                b.Hotkeys.clear(); // keep the row listed (unbound) so it stays rebindable
                mutated = true;
            }
            if (!canClear) {
                ImGui::EndDisabled();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                // Clear drops EVERY combo — worth saying now that a row can hold several.
                ImGui::SetTooltip("%s", SmatchetLocalization::T("keybindings.editor.clearTooltip",
                                                                "Remove every combo for this action"));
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

// Shortcuts > System shortcuts body: the fixed, non-rebindable chords. Its own section now —
// the inner CollapsingHeader it used to carry is the PrefsSection header.
void DrawSystemShortcutsSectionBody() {
    DrawSystemShortcutRow(SmatchetLocalization::T("keybindings.system.zenToggle", "Toggle Zen mode"), "Ctrl+M, Z");
    DrawSystemShortcutRow(SmatchetLocalization::T("keybindings.system.zenExit", "Exit Zen mode"), "Esc Esc");
    DrawSystemShortcutRow(SmatchetLocalization::T("keybindings.system.paletteNav", "Command palette navigation"),
                          "Up / Down / Enter / Esc");
}

} // namespace

void DrawKeybindingsPreferencesTab(SmatchetUI& ui, IAppCommands& app, UiDrawSession& d) {
    bool bodyRan = false;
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
    }
    SmatchetPreferencesUiDetail::PrefsSection(d, "shortcuts.system", [&] {
        if (d.prefsFilter.ShowSetting("shortcuts.system.list")) {
            DrawSystemShortcutsSectionBody();
        }
    });
}

namespace SmatchetPreferencesUiDetail {
void ResetKeybindingsCaptureState() { s_kbCapturingKey.clear(); }

#if defined(SMATCHET_BUILD_UI_TESTS)
// Test seam: the combo-chip cell lives inside the docked Preferences window's clipped
// content region, where ItemClick is unreliable in the headless suite. Bucket-E hosts
// the real function in a floating replica window through this thin forwarder rather
// than reimplementing the chip layout in the test (which would then not be a test of
// this code at all). Same shape as the SmatchetUiTestMarkKeybindingsDirty seam.
bool DrawKeybindingCombosCellForTest(Keybinding& b, const std::string& rowKey, std::string& capturingKey) {
    // No conflict strings: the replica hosts a single synthetic row, and the conflict
    // hint is precomputed table-wide by the real editor (ComputeKeybindingRowConflicts).
    return DrawBindingCombosCell(b, rowKey, capturingKey, std::string(), std::string());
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
        if (RowMatchesFilter(query, CommandLabel(app, binds[i].CommandId), binds[i].CommandId, binds[i].Hotkeys)) {
            return true;
        }
    }
    return false;
}
} // namespace SmatchetPreferencesUiDetail
