#include "SmatchetHotkeyCapture.h"

#include "ConfigManager.h"        // TrackerConfig (mutated in Draw)
#include "SmatchetLocalization.h" // SmatchetLocalization::T
#include "Ui/FixedShortcutsPure.h"
#include "Ui/SmatchetToast.h" // SmatchetToastManager::SetUndoShortcutBlocker

#include "imgui.h"
#include "imgui_internal.h" // NavId / NavCursorVisible: Enter sets only when the keyboard is not on another button

#include <string>
#include <vector>

namespace smatchet {
namespace ui {

namespace {

// Scan the grammar's own bindable-key set (ImGuiHotkey.h BindableImGuiKeys) rather
// than a hand-written list here: every key it yields round-trips Stringify -> Parse,
// so a captured combo can always be stored and re-read. Deriving the set from the
// grammar is what lets '=', '-' and the keypad become capturable the moment the
// grammar learns them — a local copy would have silently kept rejecting them.
ImGuiKey FirstBindableKeyPressedThisFrame() {
    const std::vector<ImGuiKey>& bindable = BindableImGuiKeys();
    for (std::size_t i = 0; i < bindable.size(); ++i) {
        if (ImGui::IsKeyPressed(bindable[i], /*repeat*/ false)) {
            return bindable[i];
        }
    }
    return ImGuiKey_None;
}

// Frame stamp of the most recent frame any rebind control spent in capture mode.
int g_hotkeyCaptureArmedFrame = -10;

namespace {
// Every arm point: stamp the frame, and hold the toast's Ctrl+Z meanwhile (a Ctrl+Z pressed to bind it is the
// combo being captured, not an undo of the newest toast).
void MarkHotkeyCaptureArmed() {
    g_hotkeyCaptureArmedFrame = ImGui::GetFrameCount();
    SmatchetToastManager::SetUndoShortcutBlocker(&HotkeyCaptureArmedRecently);
}
} // namespace

// A combo whose keys plain typing can produce would fire mid-sentence (bind "K" and
// every k in a comment triggers the command). Shift does NOT count as a modifier here:
// Shift+letter types a capital, and dispatch (SmatchetUI::dispatchKeybindings) treats
// Shift-only combos as typing-unsafe for the same reason — capture and dispatch must
// agree or a combo captures cleanly yet never fires in editors. F1-F12 are allowed
// bare because they never collide with text entry.
bool HotkeyNeedsModifier(const ImGuiBugHotkey& hk) {
    if (hk.ctrl || hk.alt || hk.super) {
        return false;
    }
    return !(hk.key >= ImGuiKey_F1 && hk.key <= ImGuiKey_F12);
}

} // namespace

bool HotkeyCaptureArmedRecently() { return ImGui::GetFrameCount() - g_hotkeyCaptureArmedFrame <= 1; }

void NoteHotkeyCaptureArmed() { MarkHotkeyCaptureArmed(); }

bool CaptureImGuiHotkeyThisFrame(ImGuiBugHotkey& out) {
    const ImGuiIO& io = ImGui::GetIO();
    // Wheel is a continuous delta, not an IsKeyPressed edge — prefer it over a
    // simultaneous key so Ctrl+wheel rebinds cleanly during capture.
    if (io.MouseWheel > 0.0f || io.MouseWheel < 0.0f) {
        out = ImGuiBugHotkey{};
        out.ctrl = io.KeyCtrl;
        out.shift = io.KeyShift;
        out.alt = io.KeyAlt;
        out.super = io.KeySuper;
        out.key = ImGuiKey_MouseWheelY;
        out.wheelDir = (io.MouseWheel > 0.0f) ? 1 : -1;
        return true;
    }
    const ImGuiKey pressed = FirstBindableKeyPressedThisFrame();
    if (pressed == ImGuiKey_None) {
        return false;
    }
    out = ImGuiBugHotkey{};
    out.ctrl = io.KeyCtrl;
    out.shift = io.KeyShift;
    out.alt = io.KeyAlt;
    out.super = io.KeySuper;
    out.key = pressed;
    out.wheelDir = 0;
    return true;
}

// One rebind control captures at a time. The arm click below must clear a warning left over from
// a capture that ended OUTSIDE DrawHotkeyRebindControl (a tab switch clearing the caller's
// `capturing`); the quick-bind popup arms on open without that click, so it clears it itself.
static bool s_showNeedsModifierWarning = false;

bool DrawHotkeyRebindControl(const char* idSuffix, const std::string& display, bool& capturing, std::string& out,
                             const char* armLabel) {
    bool committed = false;
    if (!capturing) {
        // armLabel non-null: the label IS the arm button (combo chip / "+ Add"). Null:
        // the original display-text + "Click to rebind" pair, whose button label and id
        // must stay byte-identical — bucket-E addresses it by that exact string.
        if (armLabel == nullptr) {
            if (display.empty()) {
                ImGui::TextDisabled("%s", SmatchetLocalization::T("keybindings.editor.unbound", "(unbound)"));
            } else {
                ImGui::TextUnformatted(display.c_str());
            }
            ImGui::SameLine();
        }
        const std::string btnId =
            std::string(armLabel != nullptr
                            ? armLabel
                            : SmatchetLocalization::T("keybindings.editor.rebindButton", "Click to rebind")) +
            "##rebind" + (idSuffix != nullptr ? idSuffix : "");
        if (ImGui::SmallButton(btnId.c_str())) {
            capturing = true;
            // Stamp now: dispatchKeybindings runs before this widget next frame, and
            // HotkeyCaptureArmedRecently must suppress Ctrl+wheel zoom so capture
            // can read the delta (otherwise the zoom binding clears MouseWheel first).
            MarkHotkeyCaptureArmed();
            s_showNeedsModifierWarning = false; // fresh capture, fresh slate
        }
    } else {
        MarkHotkeyCaptureArmed();
        ImGui::TextColored(
            ImVec4(0.95f, 0.85f, 0.30f, 1.0f), "%s",
            SmatchetLocalization::T("keybindings.editor.capturing", "Press a key combo... (Esc to cancel)"));
        if (s_showNeedsModifierWarning) {
            ImGui::TextColored(
                ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "%s",
                SmatchetLocalization::T("keybindings.editor.needs_modifier",
                                        "Include Ctrl, Alt, or Win (Shift alone types text) - or an F-key alone."));
        }
        // Esc cancels without clobbering the existing combo; otherwise commit on the
        // first bindable key press.
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat*/ false)) {
            capturing = false;
            s_showNeedsModifierWarning = false;
        } else {
            ImGuiBugHotkey hk;
            const bool captured = CaptureImGuiHotkeyThisFrame(hk);
            if (captured && HotkeyNeedsModifier(hk)) {
                s_showNeedsModifierWarning = true; // reject; stay capturing (P2-M4)
            } else if (captured) {
                s_showNeedsModifierWarning = false;
                out = StringifyImGuiHotkey(hk);
                capturing = false;
                committed = true;
            }
        }
    }
    return committed;
}

std::string FindKeybindingConflict(const std::vector<Keybinding>& bindings, const std::string& candidateHotkey,
                                   const std::string& selfCommandId, const std::string& selfArgsJson,
                                   std::string* outArgsJson) {
    if (outArgsJson != nullptr) {
        outArgsJson->clear();
    }
    ImGuiBugHotkey cand;
    if (!ParseImGuiHotkey(candidateHotkey, cand)) {
        return std::string(); // unparseable candidate -> nothing to conflict against
    }
    for (const Keybinding& b : bindings) {
        if (b.CommandId == selfCommandId && b.ArgsJson == selfArgsJson) {
            continue; // the row being edited never conflicts with itself (nor its own aliases)
        }
        if (!b.Enabled) {
            continue; // disabled rows do not dispatch, so they can't collide
        }
        // Any ONE of an action's alternative combos colliding is a real conflict —
        // every combo in the set dispatches.
        for (std::size_t h = 0; h < b.Hotkeys.size(); ++h) {
            ImGuiBugHotkey existing;
            if (!ParseImGuiHotkey(b.Hotkeys[h], existing)) {
                continue;
            }
            if (SameCombo(existing, cand)) {
                if (outArgsJson != nullptr) {
                    *outArgsJson = b.ArgsJson;
                }
                return b.CommandId;
            }
        }
    }
    return std::string();
}

int RemoveComboFromOtherActions(std::vector<Keybinding>& bindings, const std::string& combo,
                                const std::string& selfCommandId, const std::string& selfArgsJson) {
    ImGuiBugHotkey cand;
    if (!ParseImGuiHotkey(combo, cand)) {
        return 0;
    }
    int removed = 0;
    for (Keybinding& b : bindings) {
        if (b.CommandId == selfCommandId && b.ArgsJson == selfArgsJson) {
            continue;
        }
        for (std::size_t h = b.Hotkeys.size(); h-- > 0;) {
            ImGuiBugHotkey existing;
            if (ParseImGuiHotkey(b.Hotkeys[h], existing) && SameCombo(existing, cand)) {
                b.Hotkeys.erase(b.Hotkeys.begin() + static_cast<std::ptrdiff_t>(h));
                ++removed;
            }
        }
    }
    return removed;
}

void ComputeKeybindingRowConflicts(const std::vector<Keybinding>& bindings,
                                   std::vector<std::string>& outConflictCommandIds,
                                   std::vector<std::string>& outOffendingCombos,
                                   std::vector<std::string>* outConflictArgsJson) {
    const std::size_t n = bindings.size();
    outConflictCommandIds.assign(n, std::string());
    outOffendingCombos.assign(n, std::string());
    if (outConflictArgsJson != nullptr) {
        outConflictArgsJson->assign(n, std::string());
    }

    // Parse every enabled row's combos exactly once. `specIndex` remembers which
    // Hotkeys entry each parsed struct came from, so the offending-combo report
    // names the user's spelling even when some of a row's combos failed to parse.
    struct ParsedRow {
        std::vector<ImGuiBugHotkey> combos;
        std::vector<std::size_t> specIndex;
    };
    std::vector<ParsedRow> parsed(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!bindings[i].Enabled) {
            continue; // a disabled action dispatches nothing: neither collides nor is collided with
        }
        for (std::size_t h = 0; h < bindings[i].Hotkeys.size(); ++h) {
            ImGuiBugHotkey hk;
            if (ParseImGuiHotkey(bindings[i].Hotkeys[h], hk)) {
                parsed[i].combos.push_back(hk);
                parsed[i].specIndex.push_back(h);
            }
        }
    }

    // Pairwise POD compares, preserving the per-row report order the old lookup had:
    // for each row, its FIRST offending combo (in Hotkeys order) against the FIRST
    // colliding action (in table order) wins.
    for (std::size_t i = 0; i < n; ++i) {
        bool found = false;
        for (std::size_t k = 0; !found && k < parsed[i].combos.size(); ++k) {
            for (std::size_t j = 0; !found && j < n; ++j) {
                if (j == i ||
                    (bindings[j].CommandId == bindings[i].CommandId && bindings[j].ArgsJson == bindings[i].ArgsJson)) {
                    continue; // a row never conflicts with itself (nor its own aliases)
                }
                for (std::size_t m = 0; m < parsed[j].combos.size(); ++m) {
                    if (SameCombo(parsed[i].combos[k], parsed[j].combos[m])) {
                        outConflictCommandIds[i] = bindings[j].CommandId;
                        if (outConflictArgsJson != nullptr) {
                            (*outConflictArgsJson)[i] = bindings[j].ArgsJson;
                        }
                        outOffendingCombos[i] = bindings[i].Hotkeys[parsed[i].specIndex[k]];
                        found = true;
                        break;
                    }
                }
            }
        }
    }
}

const char* FixedShortcutActionText(const FixedShortcut& fixed) {
    return SmatchetLocalization::T((std::string("keybindings.fixed.") + fixed.Id).c_str(), fixed.Action);
}

const char* FixedShortcutScopeText(FixedScope scope) {
    // In FixedScope order. A translation key of its own, so renaming a place in English keeps its translation.
    static const char* const kKeys[] = {
        "anywhere",      "text_field", "grid",          "preferences",     "views_dashboard", "scripts",     "annotate",
        "new_issue_row", "assistant",  "offline_queue", "command_palette", "lists",           "date_picker", "dialog"};
    static_assert(sizeof(kKeys) / sizeof(kKeys[0]) == static_cast<std::size_t>(FixedScope::Dialog) + 1U,
                  "one translation key per scope");
    const std::string key = std::string("keybindings.scope.") + kKeys[static_cast<std::size_t>(scope)];
    return SmatchetLocalization::T(key.c_str(), FixedScopeName(scope));
}

#if defined(SMATCHET_BUILD_UI_TESTS)
namespace {
int s_fixedKeyWarningCount = 0;
} // namespace
int FixedKeyWarningCountForTest() { return s_fixedKeyWarningCount; }
#endif

void DrawFixedKeyWarning(const Keybinding& row, bool wrap) {
    static const KeybindingsConfig kDefaults = KeybindingsConfig::Defaults();
    const FixedShortcutClash clash = FindFixedShortcutClash(row, kDefaults);
    if (clash.Fixed == nullptr) {
        return;
    }
#if defined(SMATCHET_BUILD_UI_TESTS)
    ++s_fixedKeyWarningCount;
#endif
    if (wrap) {
        ImGui::PushTextWrapPos(0.0f);
    }
    ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f), "%s %s %s (%s)", clash.Combo.c_str(),
                       SmatchetLocalization::T("keybindings.editor.fixedClash", "is also used by"),
                       FixedShortcutActionText(*clash.Fixed), FixedShortcutScopeText(clash.Fixed->Scope));
    if (wrap) {
        ImGui::PopTextWrapPos();
    }
}

void QuickBindPopup::Open(const std::string& commandId, const std::string& displayName, const std::string& argsJson) {
    commandId_ = commandId;
    displayName_ = displayName;
    argsJson_ = argsJson.empty() ? std::string("{}") : argsJson;
    pendingOpen_ = true;
    capturing_ = false;
    draft_.clear();
}

// Set / Replace: write the draft as the action's only combo and close. Replace first takes the combo
// off whichever other actions hold it, so the new binding is the only one that fires.
void QuickBindPopup::commit(TrackerConfig& cfg, bool replaceOthers) {
    if (replaceOthers) {
        RemoveComboFromOtherActions(cfg.Keybindings.Bindings, draft_, commandId_, argsJson_);
    }
    cfg.Keybindings.SetBindingHotkey(commandId_, argsJson_, draft_);
    ImGui::CloseCurrentPopup();
}

bool QuickBindPopup::drawConflictRow(TrackerConfig& cfg, bool armed) {
    const std::string conflict = FindKeybindingConflict(cfg.Keybindings.Bindings, draft_, commandId_, argsJson_);
    if (conflict.empty()) {
        return false;
    }
    bool replaced = false;
    ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f), "%s %s",
                       SmatchetLocalization::T("keybindings.quickbind.conflict", "Already bound to:"),
                       conflict.c_str());
    ImGui::SameLine();
    ImGui::BeginDisabled(armed);
    if (ImGui::SmallButton(SmatchetLocalization::T("keybindings.quickbind.replace", "Replace"))) {
        commit(cfg, true);
        replaced = true;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("keybindings.quickbind.replace_tip",
                                                        "Take this combo off the other action and set it here."));
    }
    return replaced;
}

bool QuickBindPopup::Draw(TrackerConfig& cfg) {
    const char* kPopupId = "###QuickBindPopup";
    if (pendingOpen_) {
        // Seed the draft from the action's current binding (empty if unbound).
        const int idx = cfg.Keybindings.FindBindingIndex(commandId_, argsJson_);
        draft_ = (idx >= 0) ? cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)].PrimaryHotkey() : std::string();
        // Armed on open: the user came here to press a combo (#77). Stamped now so the combo pressed
        // on the next frame reaches the capture instead of dispatching.
        capturing_ = true;
        s_showNeedsModifierWarning = false;
        MarkHotkeyCaptureArmed();
        ImGui::OpenPopup(kPopupId);
        pendingOpen_ = false;
    }

    bool changed = false;
    // Title carries the target command so the same popup id serves every button.
    const std::string title =
        std::string(SmatchetLocalization::T("keybindings.quickbind.title", "Set shortcut")) + kPopupId;
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(SmatchetLocalization::T("keybindings.quickbind.forCommand", "Shortcut for:"));
        ImGui::SameLine();
        ImGui::TextUnformatted(displayName_.empty() ? commandId_.c_str() : displayName_.c_str());
        ImGui::Separator();

        // Esc and Enter belong to the capture while it is armed: Esc cancels it, and a bare Enter is a
        // rejected key. Once it has ended, Enter sets and Esc closes.
        const bool wasCapturing = capturing_;
        const bool captured = DrawHotkeyRebindControl("quickbind", draft_, capturing_, draft_);
        const bool keysFree = !wasCapturing && !capturing_ && !captured && !ImGui::IsAnyItemActive();
        // While armed, the buttons that commit stay disabled: with the keyboard cursor showing, ImGui's
        // own navigation would otherwise press them on the very Enter / Space the capture rejects.
        const bool armed = wasCapturing || capturing_;

        // Conflict: Set keeps both bindings (both fire); Replace takes the combo off the other action.
        if (drawConflictRow(cfg, armed)) {
            changed = true;
        }
        Keybinding draftRow; // a fixed key is taken whether or not another action holds the combo
        draftRow.CommandId = commandId_;
        draftRow.ArgsJson = argsJson_;
        draftRow.Hotkeys.push_back(draft_);
        DrawFixedKeyWarning(draftRow, false);

        // "Set" replaces the whole combo set, so an action carrying alternatives must
        // say so before the user loses them here — the full editor is where a single
        // alias is added or dropped. Resolve the display FIRST: BoundHotkeyDisplayAll
        // skips disabled rows, so a disabled multi-combo action yields "" and the
        // size gate alone would print the label trailed by nothing.
        const int rowIdx = cfg.Keybindings.FindBindingIndex(commandId_, argsJson_);
        if (rowIdx >= 0 && cfg.Keybindings.Bindings[static_cast<std::size_t>(rowIdx)].Hotkeys.size() > 1U) {
            const std::string all = BoundHotkeyDisplayAll(cfg.Keybindings.Bindings, commandId_, argsJson_);
            if (!all.empty()) {
                ImGui::TextColored(ImVec4(0.75f, 0.75f, 0.75f, 1.0f), "%s %s",
                                   SmatchetLocalization::T("keybindings.quickbind.replacesAll",
                                                           "Set replaces every combo, currently:"),
                                   all.c_str());
            }
        }

        ImGui::Separator();
        const bool canSet = !draft_.empty() && !armed;
        if (!canSet) {
            ImGui::BeginDisabled(true);
        }
        const bool setClicked = ImGui::Button(SmatchetLocalization::T("keybindings.quickbind.set", "Set"));
        // Enter is Set unless the keyboard cursor is on another button (Clear, Cancel, Replace, rebind),
        // where ImGui's own Enter presses that button instead.
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        const bool navOnOther = g.NavCursorVisible && g.NavId != 0 && g.NavId != ImGui::GetItemID();
        if (setClicked ||
            (canSet && keysFree && !navOnOther &&
             (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))) {
            commit(cfg, false);
            changed = true;
        }
        if (canSet) {
            ImGui::SetItemDefaultFocus();
        }
        if (!canSet) {
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        // Clear stays clickable while armed for a mouse or touch user, who has no Esc to end the
        // capture; it is disabled only while the keyboard cursor shows and could press it.
        ImGui::BeginDisabled(armed && g.NavCursorVisible);
        if (ImGui::Button(SmatchetLocalization::T("keybindings.quickbind.clear", "Clear"))) {
            if (cfg.Keybindings.RemoveBinding(commandId_, argsJson_)) {
                changed = true;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(SmatchetLocalization::T("keybindings.quickbind.cancel", "Cancel")) ||
            (keysFree && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    return changed;
}

} // namespace ui
} // namespace smatchet
