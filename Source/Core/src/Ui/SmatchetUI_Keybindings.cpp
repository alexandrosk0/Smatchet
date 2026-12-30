// SmatchetUI_Keybindings.cpp — the rebindable keyboard shortcuts: the parsed-binding cache, the per-frame dispatch
// and the "Set shortcut" popup. A SmatchetUI.cpp companion.

#include "SmatchetUI_Internal.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of SmatchetUI.cpp, a companion TU whose shortcut dispatch and quick-bind popup call AppController methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "Commands/CommandPaletteUi.h"
#include "Commands/CommandRegistry.h"
#include "ConfigSaveWorker.h"
#include "ImGuiHotkey.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "Ui/ActionKeysPure.h"
#include "Ui/PaneKeysPure.h"
#include "Ui/SmatchetComposerAssist.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetScriptsKeyboard.h"

#include <atomic>
#include <cstddef>
#include <string>
#include <utility>

#if defined(SMATCHET_BUILD_UI_TESTS)
// Test seam: a bucket-E test that programmatically rebinds a hotkey needs to trigger the
// dispatch-cache rebuild (MarkKeybindingsDirty), which no other accessor reaches on the live
// SmatchetUI. The shim sets a process-global REQUEST FLAG rather than caching a SmatchetUI* — the
// live instance consumes it at the top of its next dispatchKeybindings and marks itself dirty, so
// there is no cached instance pointer to dangle if the UI object is torn down between calls. This is
// the rebind→dirty→rebuild→fire seam that was the keybindings-editor residue; compiled out entirely
// in ship builds (zero cost).
namespace {
std::atomic<bool> g_uiTestKeybindingsDirtyRequest{false};
} // namespace
extern "C" void SmatchetUiTestMarkKeybindingsDirty() {
    g_uiTestKeybindingsDirtyRequest.store(true, std::memory_order_release);
}
#endif

// Rebuilds keybindingCache_ from cfg.Keybindings: parses each enabled binding's hotkey
// strings once, drops disabled / unparseable entries, and keeps ArgsJson as text (parsed
// lazily at dispatch — only when a hotkey actually fires). Cleared + rebuilt whenever
// keybindingCacheDirty_ is set: once after config load (drawInitConfigOnce) and on any
// future editor save. Runs on the UI thread.
//
// A binding's alternative combos are FLATTENED into one cache entry each (all tagged
// with the binding's index) so the per-frame loop stays flat; an unparseable combo is
// skipped individually, leaving its siblings live.
void SmatchetUI::rebuildKeybindingCache(UiDrawSession& d) {
    keybindingCache_.clear();
    size_t comboCount = 0;
    for (size_t i = 0; i < d.cfg.Keybindings.Bindings.size(); ++i) {
        comboCount += d.cfg.Keybindings.Bindings[i].Hotkeys.size();
    }
    keybindingCache_.reserve(comboCount);
    actionLastFiredFrame_.assign(d.cfg.Keybindings.Bindings.size(), -1);
    for (size_t i = 0; i < d.cfg.Keybindings.Bindings.size(); ++i) {
        const Keybinding& b = d.cfg.Keybindings.Bindings[i];
        if (!b.Enabled) {
            continue;
        }
        for (size_t h = 0; h < b.Hotkeys.size(); ++h) {
            smatchet::ui::ImGuiBugHotkey hk;
            if (!smatchet::ui::ParseImGuiHotkey(b.Hotkeys[h], hk)) {
                LOG_WARN("Keybindings: skipping unparseable hotkey \"%s\" for command \"%s\".", b.Hotkeys[h].c_str(),
                         b.CommandId.c_str());
                continue;
            }
            ParsedKeybinding pk;
            pk.hk = hk;
            pk.commandId = b.CommandId;
            pk.argsJson = b.ArgsJson;
            pk.actionIndex = static_cast<int>(i);
            pk.repeats = b.CommandId == "ui.list.move_up" || b.CommandId == "ui.list.move_down";
            keybindingCache_.push_back(std::move(pk));
        }
    }
    keybindingCacheDirty_ = false;
}

// Per-frame rebindable keyboard-shortcut dispatch. Replaces the former hardcoded
// handleViewKeyboardShortcuts / handlePanelVisibilityShortcuts / handleViewRevealShortcuts
// plus the inline dock-debug (Ctrl+Alt+D), F11, palette-toggle (Ctrl+Shift+P), and
// bug-report polls. Lazily rebuilds the parse cache, then matches each binding against the
// current ImGui input and routes a match through the command registry. The
// ui.command_palette pseudo-binding is handled inline and drives the palette open/close
// directly (the palette is a UI widget, not a registry command); BindingYields gates it, like
// every key that needs a tracker. Runs on the UI thread, before any sub-window draws.
namespace {
// Adds this frame's wheel delta to `accum` once (for the first wheel binding that matches) and
// reports whether a whole notch in `wheelDir`'s direction is available. A touchpad sends many small
// deltas per gesture; firing on each one's sign would zoom many steps per gesture.
bool WheelNotchReady(float& accum, bool& accumulatedThisFrame, float wheelDelta, int wheelDir) {
    if (!accumulatedThisFrame) {
        if (accum != 0.0f && (accum > 0.0f) != (wheelDelta > 0.0f)) {
            accum = 0.0f; // the direction flipped: start a new notch
        }
        accum += wheelDelta;
        accumulatedThisFrame = true;
    }
    return wheelDir > 0 ? accum >= 1.0f : accum <= -1.0f;
}

// True when a tab key (Ui/PaneKeysPure.h) must not run this frame. Ctrl+W must not close a tab mid-edit,
// or one the user cannot see because Preferences, the Log or the Assistant has the keyboard: a grid pane
// window had it on the last frame when lastPaneFocusReport names a pane. Closing the only tab is refused
// here with a notice, instead of the silent error result pane.close gives a CLI caller.
bool TabKeySuppressed(const UiDrawSession& d, const ImGuiIO& io, const std::string& commandId) {
    const bool desktop = d.effectiveUiMode != EffectiveUiMode::Mobile && !d.mobileDockSeeded;
    if (!smatchet::ui::PaneKeyAllowed(commandId.c_str(), io.WantTextInput, !d.lastPaneFocusReport.empty(), desktop)) {
        return true;
    }
    if (commandId == "pane.close" && d.gridPanes.size() <= 1) {
        const std::string title = SmatchetLocalization::T("tabs.only_one.title", "Tab not closed");
        const std::string body = SmatchetLocalization::T("tabs.only_one.body", "This is the only tab.");
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        if (!toasts.HasLive(title, body)) {
            toasts.Push(title, body, ToastType::Info, 2500);
        }
        return true;
    }
    return false;
}

// Where the keyboard was, for the app-wide action keys (Ui/ActionKeysPure.h). Every window stamp is from the
// last frame a window drew, since dispatch runs before any window does.
smatchet::ui::ActionKeyContext BuildActionKeyContext(const UiDrawSession& d, const ImGuiIO& io, int frame) {
    smatchet::ui::ActionKeyContext at;
    at.scriptsHasKeyboard = d.scriptsKeyboard.HeldAt(frame);
    at.typing = io.WantTextInput || at.scriptsHasKeyboard;
    const bool desktop = d.effectiveUiMode != EffectiveUiMode::Mobile && !d.mobileDockSeeded;
    // lastPaneFocusReport is written only by the desktop pane host, so in the mobile shell it is stale.
    at.focusedPaneHasKeyboard = desktop && !d.lastPaneFocusReport.empty() && d.lastPaneFocusReport == d.focusedPaneId;
    at.viewUnsaved = d.viewsDirty;
    at.viewsDashboardHasKeyboard = d.viewsDashboardKeyboard.HeldAt(frame);
    return at;
}

// One frame older: a request the window that owns its action never consumed (that window is not drawn) dies.
void CountDownActionRequests(UiDrawSession& d) {
    for (int* frames : {&d.viewSaveRequestFrames, &d.viewSaveAsRequestFrames, &d.viewsDashboardNewRequestFrames,
                        &d.viewsDashboardApplyRequestFrames}) {
        if (*frames > 0) {
            --*frames;
        }
    }
}

bool IsPlainF5(const smatchet::ui::ImGuiBugHotkey& hk) {
    return hk.key == ImGuiKey_F5 && !hk.ctrl && !hk.shift && !hk.alt && !hk.super;
}

bool IsCtrlShiftV(const smatchet::ui::ImGuiBugHotkey& hk) {
    return hk.key == ImGuiKey_V && hk.ctrl && hk.shift && !hk.alt && !hk.super;
}

// Whether a matched binding leaves this press to something else: a tab key or an action key outside the place
// it acts in (Ui/PaneKeysPure.h, Ui/ActionKeysPure.h), a key whose menu item is greyed out because no tracker
// connection has worked yet, Ctrl+Shift+V pasting into a text field, or Ctrl+B / Ctrl+I in a description box.
bool BindingYields(const UiDrawSession& d, const ImGuiIO& io, const std::string& commandId, const std::string& argsJson,
                   const smatchet::ui::ImGuiBugHotkey& hk, const smatchet::ui::ActionKeyContext& actionAt,
                   bool pasteAsPlain) {
    return TabKeySuppressed(d, io, commandId) ||
           (!d.cfg.BackendHasBeenReachable && smatchet::ui::KeyNeedsTracker(commandId, argsJson)) ||
           !smatchet::ui::ActionKeyAllowed(commandId.c_str(), IsPlainF5(hk), actionAt) ||
           (pasteAsPlain && IsCtrlShiftV(hk)) ||
           smatchet::ui::FormatsText(smatchet::ui::composer::AnyBoxHasCaret(), hk.ctrl, hk.shift, hk.alt, hk.super,
                                     hk.key == ImGuiKey_B || hk.key == ImGuiKey_I);
}
} // namespace

namespace smatchet {
namespace ui {
void NoteScriptsWindowKeyboard() { g_ui.scriptsKeyboard.Note(::ImGui::GetFrameCount()); }
} // namespace ui
} // namespace smatchet

// A bare shortcut on a character key ("/") also queues its character; note the key so that character is dropped.
// ImGui's own table of character keys leaves out the backslash. With a popup open the grid reads no text, and the
// popup's own filter may want the character.
static void ArmSpentShortcutKey(smatchet::ui::SpentTypedKey& spent, ImGuiKey key, bool typingSafe) {
    if (!typingSafe && ::ImGui::IsNamedKey(key) &&
        (key == ImGuiKey_Backslash || GImGui->KeysMayBeCharInput.TestBit(key)) &&
        !::ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        spent.Arm(key);
    }
}

// Once a frame, after the shortcuts ran: the character of a press a shortcut took must not start an edit in the grid's
// active cell (#3182).
static void DropSpentShortcutCharacter(smatchet::ui::SpentTypedKey& spent) {
    if (spent.Armed()) {
        ImVector<ImWchar>& queued = ::ImGui::GetIO().InputQueueCharacters;
        queued.resize(spent.TakeFrom(queued.Data, queued.Size, ::ImGui::IsKeyDown(static_cast<ImGuiKey>(spent.Key()))));
    }
}

void SmatchetUI::dispatchKeybindings(AppController& app, UiDrawSession& d) {
#if defined(SMATCHET_BUILD_UI_TESTS)
    // Consume a pending rebuild request from the keybindings rebind test seam (flag, not a cached
    // instance pointer — nothing to dangle). Runs before the dirty-check so the rebuild lands this
    // same frame.
    if (g_uiTestKeybindingsDirtyRequest.exchange(false, std::memory_order_acq_rel)) {
        MarkKeybindingsDirty();
    }
#endif
    if (keybindingCacheDirty_) {
        rebuildKeybindingCache(d);
    }
    const ImGuiIO& io = ::ImGui::GetIO();
    CountDownActionRequests(d);
    // P2-M4: while a rebind control is capturing, the combo being pressed is INPUT to
    // the capture, not a command — without this, pressing a combo during capture also
    // executes its old binding on the same frame.
    if (smatchet::ui::HotkeyCaptureArmedRecently()) {
        return;
    }
    const int frame = ::ImGui::GetFrameCount();
    const bool modalUp = smatchet::ui::AnyModalDialogOpen();
    const smatchet::ui::ActionKeyContext actionAt = BuildActionKeyContext(d, io, frame);
    // Ctrl+Shift+V over a text field is "paste as plain text", as in a browser (audit #150): no binding on that
    // chord runs, and after the loop the field is shown Ctrl+V.
    const bool pasteAsPlain = smatchet::ui::PastesAsPlainText(actionAt.typing, io.KeyCtrl, io.KeyShift, io.KeyAlt,
                                                              io.KeySuper, ::ImGui::IsKeyDown(ImGuiKey_V));
    bool consumedWheel = false;
    bool wheelAccumulated = false;
    bool wheelFired = false;
    for (size_t i = 0; i < keybindingCache_.size(); ++i) {
        const ParsedKeybinding& pk = keybindingCache_[i];
        if (!smatchet::ui::MatchHotkey(io, pk.hk, pk.repeats)) {
            continue;
        }
        // Audit #88: nothing runs behind a modal dialog. A command there could change or remove what the
        // dialog asks about (Discard changes? with its pending view), or open the palette over it. Only zoom,
        // fullscreen and the focus-scoped list / splitter keys pass (GlobalShortcutAllowedUnderModal). Checked
        // first: a muted wheel combo leaves the wheel to the dialog, and a muted combo does not count as this
        // frame's firing of its action in the alias de-dup.
        if (modalUp && !smatchet::dialogkeys::GlobalShortcutAllowedUnderModal(pk.commandId.c_str())) {
            continue;
        }
        // Wheel bindings own the delta for this frame — mark now, clear after the
        // loop so every wheel binding can MatchHotkey against the live sign (Up vs
        // Down and distinct actions on the same notch). Clear below so ImGui / grid /
        // tooltip scroll do not also run (browser-like Ctrl+wheel = zoom only).
        if (pk.hk.wheelDir != 0) {
            consumedWheel = true;
            if (!WheelNotchReady(wheelBindingAccum_, wheelAccumulated, io.MouseWheel, pk.hk.wheelDir)) {
                continue;
            }
            wheelFired = true;
        }
        // P2-M4: combos that plain typing can produce (no Ctrl/Alt/Win, non-F-key —
        // e.g. a legacy bare "K" binding) must not fire while a text field is active.
        const bool typingSafe =
            pk.hk.ctrl || pk.hk.alt || pk.hk.super || (pk.hk.key >= ImGuiKey_F1 && pk.hk.key <= ImGuiKey_F12);
        // actionAt.typing, not io.WantTextInput alone: the Scripts editor has the caret without setting it, and a
        // ? typed there must not open the shortcut list.
        if (!typingSafe && actionAt.typing) {
            continue;
        }
        if (BindingYields(d, io, pk.commandId, pk.argsJson, pk.hk, actionAt, pasteAsPlain)) {
            continue;
        }
        // Alias de-dup: an action's alternative combos are separate cache entries and
        // two of them can match in the same frame (Ctrl held while both '=' and the
        // keypad '+' arrive), which would otherwise zoom twice. Fire each action at
        // most once per frame; distinct actions on one keystroke still all fire, since
        // the loop deliberately does not break. Ahead of the palette pseudo-binding so
        // that cannot double-toggle either.
        if (pk.actionIndex >= 0 && pk.actionIndex < static_cast<int>(actionLastFiredFrame_.size())) {
            const std::size_t ai = static_cast<std::size_t>(pk.actionIndex);
            if (actionLastFiredFrame_[ai] == frame) {
                continue;
            }
            actionLastFiredFrame_[ai] = frame;
        }
        ArmSpentShortcutKey(spentTypedKey_, pk.hk.key, typingSafe);
        // Pseudo-binding: the command palette is a UI widget, not a registry command.
        // Toggle it directly (BindingYields has checked the tracker flag).
        if (pk.commandId == "ui.command_palette") {
            if (commandPalette_.IsOpen()) {
                commandPalette_.Close();
            } else {
                commandPalette_.Open();
            }
            continue;
        }
        if (toolbar_.RunUiAction(pk.commandId)) {
            continue;
        }
        // Args that are not a JSON object are refused with a notice, the same as on a toolbar button: a
        // shortcut set from a button carries that button's args.
        smatchet::ui::DispatchCommandWithArgsText(app, pk.commandId, pk.argsJson,
                                                  smatchet::ui::ArgsTextOrigin::Shortcut);
    }
    DropSpentShortcutCharacter(spentTypedKey_);
    if (!consumedWheel && io.MouseWheel != 0.0f) {
        // A wheel event no binding claimed (the modifier was released): a later gesture starts from
        // zero. Frames with no wheel event leave the sum alone: touchpad deltas arrive less often
        // than frames, so resetting on every quiet frame would never let them add up to a notch.
        wheelBindingAccum_ = 0.0f;
    } else if (wheelFired) {
        wheelBindingAccum_ += wheelBindingAccum_ > 0.0f ? -1.0f : 1.0f; // one notch spent
    }
    if (consumedWheel) {
        ::ImGuiIO& mutIo = ::ImGui::GetIO();
        mutIo.MouseWheel = 0.0f;
        mutIo.MouseWheelH = 0.0f;
    }
    if (pasteAsPlain) {
        // Every frame the chord is down, key repeat included: Dear ImGui's InputText reads io.KeyMods and the
        // script editor reads io.KeyShift, and both then see Ctrl+V. EndFrame puts Shift back.
        ::ImGuiIO& mutIo = ::ImGui::GetIO();
        mutIo.KeyMods &= ~ImGuiMod_Shift;
        mutIo.KeyShift = false;
        shiftHiddenForPaste_ = true;
    }
}

// Drives the shared "Set shortcut…" quick-bind modal for the toolbar + command-palette
// right-click entry points. Each owner (toolbar_, commandPalette_) latches a one-shot
// request id we poll-and-clear here; a non-empty id opens the modal seeded with the
// command's registry Summary as the human label. A committed rebind marks the dispatch
// cache dirty + arms the debounced ConfigManager::Save via the config-save worker.
// Polled late in Draw (after both owners drew this frame) so a same-frame request opens
// same-frame. This TU's `#define ImGui` does not reach the popup — it draws via the
// shared smatchet::ui widget, which uses raw ImGui.
void SmatchetUI::drawQuickBindPopup(AppController& app, UiDrawSession& d) {
    // argsJson defaults to "{}"; the toolbar overwrites it with the clicked button's real args
    // so a parametrized button binds its (commandId, args) identity, not the default variant.
    // Command-palette rows are bare commands, so that path keeps the "{}" default.
    std::string argsJson = "{}";
    std::string cmdId = toolbar_.TakeQuickBindRequest(argsJson);
    if (cmdId.empty()) {
        cmdId = commandPalette_.TakeQuickBindRequest();
    }
    if (!cmdId.empty()) {
        std::string label = cmdId;
        const smatchet::cmd::Command* c = app.Commands().FindLocked(cmdId);
        if (c != nullptr && !c->Summary.empty()) {
            label = c->Summary;
        }
        quickBind_.Open(cmdId, label, argsJson);
    }
    if (quickBind_.Draw(d.cfg)) {
        MarkKeybindingsDirty();
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    }
}
