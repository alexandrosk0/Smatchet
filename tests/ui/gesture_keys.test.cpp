// gesture_keys.test.cpp — bucket-E (ImGui Test Engine) coverage for the keyboard equivalents of pointer
// gestures (docs/plans/input-ux-w2-gesture-keys.md, audit § 4.6). Each case presses the real key through the
// live SmatchetUI::dispatchKeybindings -> command registry -> consumer chain; none calls a command or a
// handler directly.
//
//   A. CommandsRegisteredAndBound      the nine commands are registered and have a default binding.
//   B. ToolbarList_KeysMoveAndRemove   Alt+Down / Alt+Up (Alt held first, as a person presses it) reorder and
//                                      Delete removes in the Customize Toolbar list (#122), hosted from the real
//                                      SmatchetToolbarUi.
//   C. McpSplitter_KeysResize          Shift+Alt+Down / Shift+Alt+Up move the MCP panel's divider.
//   D. PanelResize_KeysNudgeAVisiblePanel  a rebound view.panel.grow / view.panel.shrink chord, naming whichever
//                                      edge panel is visible, resizes it (#138); seen through the panel state.
//   E. Calendar_KeysPickDay            PageDown then Enter picks the day a month on; T then Enter picks today
//                                      (#44), through the real RenderGenericDatePicker.
//   F. PathRemaps_AddFocusesAndEnter   Add path remap puts the caret in the new row; Enter in the last filled
//                                      "to" adds the next row and focuses it (#130).
//   G. ReadOnlyText_CtrlAFromFocus     Ctrl+A selects a keyboard-focused run with the mouse elsewhere (#12).
//   H. TableColumn_KeysResizeFocused   Shift+Alt+= / Shift+Alt+- resize the column whose header or cell has the
//                                      keyboard, and nothing when that is outside the table or in a fixed column.
//      TableColumn_LastOfFillingTable  the same in a scrolling table with a stretch column, the last column included.
//      TableColumn_RowWiderThanTheView  a spanning row in a table that scrolls sideways.
//      TableColumn_PerformanceWindow   the same on the Performance window's own table.
//
// Each case puts back what it touched (bindings, collapsed panel, config value, the toolbar modal), red or green,
// through a scope guard, so a sibling case starts from the same state; the panel case's grow and shrink net to zero,
// and a red case between them can leave the panel one step larger. Mutation check (recorded in the plan's
// Verification): reverting the consumer's take, the command's post, the default binding or the focus branch turns
// the matching case red. Cases C and D are not checked yet: see the
// backlog entry debt/2026-11-22-gesture-keys-deferred.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "SmatchetDockNodeIds.h"
#include "SmatchetLocalization.h"
#include "SmatchetUI.h" // SmatchetUI_ResetLayoutToDefault
#include "SmatchetUiSession.h"
#include "Tracker/TrackerDateTimeFieldEditor.h"
#include "Tracker/TrackerDateTimePure.h"
#include "Ui/SmatchetBottomPanelDrag.h"
#include "Ui/SmatchetMcpServerUi.h"
#include "Ui/GestureKeys.h"
#include "Ui/SmatchetToolbarUi.h"
#include "Ui/SelectableTextRun.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"
#include "imgui_te_utils.h" // TableGetHeaderID

#include <nlohmann/json.hpp>

#include <cstdio>
#include <functional>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

// Seams in Ui/AnnotateAnalysisUi_Preferences.cpp (SMATCHET_BUILD_UI_TESTS only).
extern "C" void SmatchetUiTestDrawAnnotatePathRemaps();
extern "C" void SmatchetUiTestAnnotateRemapsBegin();
extern "C" void SmatchetUiTestAnnotateRemapsEnd();
extern "C" int SmatchetUiTestAnnotateRemapCount();
extern "C" const char* SmatchetUiTestAnnotateRemapFrom(int i);
extern "C" const char* SmatchetUiTestAnnotateRemapTo(int i);
extern "C" const char* SmatchetUiTestAnnotateRemapPreview();

namespace {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

// Runs `fn` when the case ends, however it ends. IM_CHECK* return from the test body on failure, so cleanup placed
// after a check would be skipped by a red case, and what it leaves behind (a modal in ImGui's popup stack, a rebound
// chord, a grown panel) would turn the cases after it red for a reason of their own.
struct ScopeExit {
    std::function<void()> Fn;
    explicit ScopeExit(std::function<void()> fn) : Fn(std::move(fn)) {}
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ~ScopeExit() {
        if (Fn) {
            Fn();
        }
    }
};

AppController* ArmApp(ImGuiTestContext* ctx) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
    }
    return app;
}

// Rebinds `commandId` (args "{}" unless given) onto `chord` and waits for the dispatch cache to pick it up.
void Rebind(ImGuiTestContext* ctx, const char* commandId, const char* argsJson, const char* chord) {
    g_ui.cfg.Keybindings.SetBindingHotkey(commandId, argsJson, chord);
    SmatchetUiTestMarkKeybindingsDirty();
    ctx->Yield(2);
}

// Presses `key` with Alt already held, the way a person does. The test engine would otherwise deliver Alt and the
// arrow in one frame, and ImGui's Alt-release menu-layer toggle (NavUpdateWindowing) then moves focus off the list
// on the next frame; an Alt that was down first cancels that toggle.
void PressWithAltHeld(ImGuiTestContext* ctx, ImGuiKey key) {
    ctx->KeyDown(ImGuiMod_Alt);
    ctx->Yield();
    ctx->KeyPress(key);
    ctx->Yield(2);
    ctx->KeyUp(ImGuiMod_Alt);
}

// --- A: registered and bound ------------------------------------------------------------------------------

const char* const kGestureCommands[] = {"ui.list.move_up",   "ui.list.move_down",    "ui.list.remove",
                                        "ui.splitter.grow",  "ui.splitter.shrink",   "view.panel.grow",
                                        "view.panel.shrink", "ui.table.column_grow", "ui.table.column_shrink"};

void RegisterCommandsRegisteredAndBound(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "CommandsRegisteredAndBound");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = ArmApp(ctx);
        if (app == nullptr) {
            return;
        }
        for (const char* id : kGestureCommands) {
            IM_CHECK_NO_RET(app->Commands().HasExact(id));
            // A binding row exists and is enabled, so the key does something out of the box.
            const int idx = g_ui.cfg.Keybindings.FindBindingIndex(id, "{}");
            IM_CHECK_NO_RET(idx >= 0);
            if (idx >= 0) {
                const Keybinding& b = g_ui.cfg.Keybindings.Bindings[static_cast<std::size_t>(idx)];
                IM_CHECK_NO_RET(b.Enabled);
                IM_CHECK_NO_RET(!b.PrimaryHotkey().empty());
            }
        }
        const int up = g_ui.cfg.Keybindings.FindBindingIndex("ui.list.move_up", "{}");
        if (up >= 0) {
            IM_CHECK_STR_EQ(g_ui.cfg.Keybindings.Bindings[static_cast<std::size_t>(up)].PrimaryHotkey().c_str(),
                            "Alt+Up");
        }
    };
}

// --- B: the toolbar editor list -----------------------------------------------------------------------------

struct ToolbarHost {
    SmatchetToolbarUi toolbar;
    TrackerConfig cfg;
    AppController* app = nullptr;
    bool armed = false;
};
ToolbarHost g_toolbarHost;

const char* ToolbarTitleRef() {
    return SmatchetLocalization::WindowTitle("toolbar.editor.title", "Customize Toolbar", "SmatchetToolbarEditor");
}

std::string Tips(const ToolbarHost& h) {
    std::string out;
    for (const ToolbarButton& b : h.toolbar.EditorButtonsForTest()) {
        out += b.Tooltip;
    }
    return out;
}

void SubmitToolbarHost(ImGuiTestContext*) {
    if (!g_toolbarHost.armed || g_toolbarHost.app == nullptr) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(700.0f, 560.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::GestureToolbarHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        g_toolbarHost.toolbar.DrawEditorOnlyForTest(*g_toolbarHost.app, g_toolbarHost.cfg);
    }
    ImGui::End();
}

void RegisterToolbarListKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "ToolbarList_KeysMoveAndRemove");
    t->GuiFunc = SubmitToolbarHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = ArmApp(ctx);
        if (app == nullptr) {
            return;
        }
        ToolbarHost& h = g_toolbarHost;
        h.app = app;
        h.cfg = TrackerConfig();
        h.cfg.Toolbar.Buttons.clear();
        for (const char* tip : {"A", "B", "C"}) {
            ToolbarButton b;
            b.Kind = ToolbarButtonKind::Command;
            b.CommandId = "app.about.open";
            b.Tooltip = tip;
            h.cfg.Toolbar.Buttons.push_back(b);
        }
        h.armed = true;
        // A red case must not leave the modal behind: an undrawn modal in the popup stack keeps blocking, and mutes
        // the app-wide shortcuts, for every case that follows.
        ScopeExit cleanup([] {
            g_toolbarHost.armed = false;
            ImGui::ClosePopupsOverWindow(nullptr, false);
        });
        h.toolbar.OpenEditor();
        ctx->Yield(3);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "ABC");

        const std::string modalRef = std::string("//") + ToolbarTitleRef();
        ctx->SetRef(modalRef.c_str());
        ctx->ItemClick("**/$$0/###row"); // select the first row; the list now has the keyboard
        ctx->Yield(2);
        IM_CHECK_EQ(h.toolbar.EditorSelectedForTest(), 0);

        PressWithAltHeld(ctx, ImGuiKey_DownArrow);
        YieldUntil(ctx, [&] { return Tips(h) == "BAC"; }, 20);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "BAC");
        IM_CHECK_EQ(h.toolbar.EditorSelectedForTest(), 1);

        PressWithAltHeld(ctx, ImGuiKey_UpArrow);
        YieldUntil(ctx, [&] { return Tips(h) == "ABC"; }, 20);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "ABC");
        IM_CHECK_EQ(h.toolbar.EditorSelectedForTest(), 0);

        // The keys act on the selected row, as the Up / Down / Delete buttons do: select the middle row, remove it.
        ctx->ItemClick("**/$$1/###row");
        ctx->Yield(2);
        IM_CHECK_EQ(h.toolbar.EditorSelectedForTest(), 1);
        ctx->KeyPress(ImGuiKey_Delete);
        YieldUntil(ctx, [&] { return Tips(h) == "AC"; }, 20);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "AC");

        // Undo delete puts the row back where it was and selects it, once.
        ctx->ItemClick("Undo delete");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "ABC");
        IM_CHECK_EQ(h.toolbar.EditorSelectedForTest(), 1);
        IM_CHECK(!ctx->ItemExists("Undo delete"));

        // A new button goes in after the selected one, not at the end.
        ctx->ItemClick("Add separator");
        ctx->Yield(2);
        IM_CHECK_EQ(h.toolbar.EditorSelectedForTest(), 2);
        IM_CHECK_EQ(static_cast<int>(h.toolbar.EditorButtonsForTest().size()), 4);
        IM_CHECK(h.toolbar.EditorButtonsForTest()[2].Kind == ToolbarButtonKind::Separator);
        ctx->ItemClick("Delete");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "ABC");

        // Picking the command of a new button names it, in place of the "New button" placeholder.
        ctx->ItemClick("Add command");
        ctx->Yield(4); // the picker opens with the caret in its filter
        ctx->KeyCharsReplace("app.about.open");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        const int added = h.toolbar.EditorSelectedForTest();
        IM_CHECK_STR_EQ(h.toolbar.EditorButtonsForTest()[static_cast<std::size_t>(added)].CommandId.c_str(),
                        "app.about.open");
        IM_CHECK_STR_NE(h.toolbar.EditorButtonsForTest()[static_cast<std::size_t>(added)].Tooltip.c_str(),
                        "New button");
        ctx->ItemClick("Delete");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "ABC");
        ctx->ItemClick("**/$$1/###row");
        ctx->KeyPress(ImGuiKey_Delete);
        YieldUntil(ctx, [&] { return Tips(h) == "AC"; }, 20);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "AC");

        // Alt+Up on the first row has nowhere to go: nothing moves, nothing throws.
        ctx->ItemClick("**/$$0/###row");
        ctx->Yield(2);
        PressWithAltHeld(ctx, ImGuiKey_UpArrow);
        ctx->Yield(4);
        IM_CHECK_STR_EQ(Tips(h).c_str(), "AC");

        h.armed = false;
        ctx->Yield(2);
        ImGui::ClosePopupsOverWindow(nullptr, false); // the modal belongs to this test's host; close it
        ctx->Yield();
    };
}

// --- C: the MCP panel's splitter ----------------------------------------------------------------------------

#if defined(SMATCHET_WITH_MCP)
bool g_mcpHostArmed = false;
AppController* g_mcpApp = nullptr;

void SubmitMcpHost(ImGuiTestContext*) {
    if (!g_mcpHostArmed || g_mcpApp == nullptr) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(640.0f, 900.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::GestureMcpHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        SmatchetDrawMcpServerPanel(*g_mcpApp, g_ui.cfg, g_ui);
    }
    ImGui::End();
}

void RegisterMcpSplitterKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "McpSplitter_KeysResize");
    t->GuiFunc = SubmitMcpHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = ArmApp(ctx);
        if (app == nullptr) {
            return;
        }
        const float original = g_ui.cfg.McpServerInfoPanelHeightPx;
        ScopeExit cleanup([original] {
            g_mcpHostArmed = false;
            g_ui.cfg.McpServerInfoPanelHeightPx = original;
        });
        g_ui.cfg.McpServerInfoPanelHeightPx = 300.0f; // a size well inside the clamp, so a step is not clamped away
        g_mcpApp = app;
        g_mcpHostArmed = true;
        ctx->Yield(3);
        ctx->WindowFocus("//SmatchetTest::GestureMcpHost");
        ctx->Yield(2);

        const float before = g_ui.cfg.McpServerInfoPanelHeightPx;
        ctx->KeyPress(ImGuiMod_Shift | ImGuiMod_Alt | ImGuiKey_DownArrow);
        YieldUntil(ctx, [&] { return g_ui.cfg.McpServerInfoPanelHeightPx > before + 1.0f; }, 20);
        const float grown = g_ui.cfg.McpServerInfoPanelHeightPx;
        IM_CHECK_GT(grown, before + 1.0f);

        ctx->KeyPress(ImGuiMod_Shift | ImGuiMod_Alt | ImGuiKey_UpArrow);
        YieldUntil(ctx, [&] { return g_ui.cfg.McpServerInfoPanelHeightPx < grown - 1.0f; }, 20);
        IM_CHECK_LT(g_ui.cfg.McpServerInfoPanelHeightPx, grown - 1.0f);

        g_mcpHostArmed = false;
        g_ui.cfg.McpServerInfoPanelHeightPx = original;
        ctx->Yield(2);
    };
}
#endif // SMATCHET_WITH_MCP

// --- D: the edge panels ---------------------------------------------------------------------------------------

// The four per-panel drag states the nudge writes. A nudge sets pendingExtent (the extent asked for) the frame it
// runs, so a key press that reached NudgePanelExtent shows up there without depending on dock geometry.
struct PanelStateSnapshot {
    float pending[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

EdgePanelDragState* const* PanelStates() {
    static EdgePanelDragState* const kStates[4] = {&g_ui.bottomPanelDrag, &g_ui.viewsColumnDrag,
                                                   &g_ui.primarySideBarDrag, &g_ui.secondarySideBarDrag};
    return kStates;
}

PanelStateSnapshot SnapshotPanelStates() {
    PanelStateSnapshot snap;
    for (int i = 0; i < 4; ++i) {
        snap.pending[i] = PanelStates()[i]->pendingExtent;
    }
    return snap;
}

// The index of the first state whose pendingExtent differs from `before`, or -1.
int ChangedPanelState(const PanelStateSnapshot& before) {
    for (int i = 0; i < 4; ++i) {
        if (PanelStates()[i]->pendingExtent != before.pending[i]) {
            return i;
        }
    }
    return -1;
}

// The edge panel to resize: whichever one is on screen. Which are open depends on the layout the earlier cases left
// behind, and the nudge does the same thing for each, so the case does not hang on one of them.
const char* FirstVisiblePanelName() {
    if (SmatchetBottomPanelDrag::IsPanelVisible()) {
        return "bottom";
    }
    if (SmatchetBottomPanelDrag::IsSideBarVisible(SmatchetBottomPanelDrag::SideBar::Primary)) {
        return "primary";
    }
    if (SmatchetBottomPanelDrag::IsSideBarVisible(SmatchetBottomPanelDrag::SideBar::Secondary)) {
        return "secondary";
    }
    return nullptr;
}

void RegisterPanelResizeKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "PanelResize_KeysNudgeAVisiblePanel");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = ArmApp(ctx);
        if (app == nullptr) {
            return;
        }
        // A popup an earlier case left open would mute the chord (view.panel.* does not run under a modal).
        ctx->PopupCloseAll();
        const KeybindingsConfig originalBindings = g_ui.cfg.Keybindings;
        const bool bottomWasVisible = SmatchetBottomPanelDrag::IsPanelVisible();
        bool expandedBottom = false;
        ScopeExit cleanup([&] {
            if (expandedBottom && !bottomWasVisible) {
                SmatchetBottomPanelDrag::Collapse(g_ui);
            }
            g_ui.cfg.Keybindings = originalBindings;
            SmatchetUiTestMarkKeybindingsDirty();
        });
        const char* panel = FirstVisiblePanelName();
        if (panel == nullptr) {
            SmatchetBottomPanelDrag::Expand(g_ui, 0.0f);
            expandedBottom = true;
            YieldUntil(ctx, [&] { return FirstVisiblePanelName() != nullptr; }, 120);
            panel = FirstVisiblePanelName();
        }
        if (panel == nullptr && ImGui::DockBuilderGetNode(SmatchetDockNodeIds::kBottomPanel) == nullptr) {
            // An earlier docking case in the full suite can leave a layout without the canonical bottom node, and
            // Expand has nothing to open then. Rebuild the default layout (as Windows > Reset Layout does) and open
            // the panel again. The healed default layout is kept: an ini restore would only half undo the reset
            // (it also resets show-flags and panel state), and later cases are better off on the default layout.
            ctx->LogInfo("no bottom dock node: resetting the layout to the default");
            SmatchetUI_ResetLayoutToDefault(g_ui);
            YieldUntil(
                ctx, [&] { return ImGui::DockBuilderGetNode(SmatchetDockNodeIds::kBottomPanel) != nullptr; }, 120);
            SmatchetBottomPanelDrag::Expand(g_ui, 0.0f);
            YieldUntil(ctx, [&] { return FirstVisiblePanelName() != nullptr; }, 120);
            panel = FirstVisiblePanelName();
        }
        if (panel == nullptr) {
            const ImGuiDockNode* node = ImGui::DockBuilderGetNode(SmatchetDockNodeIds::kBottomPanel);
            const bool realized = node != nullptr && node->ParentNode != nullptr && node->HostWindow != nullptr;
            ctx->LogInfo(
                "no edge panel is visible: bottom node=%d parent=%d isVisible=%d windows=%d realized=%d showLog=%d",
                node != nullptr ? 1 : 0, (node != nullptr && node->ParentNode != nullptr) ? 1 : 0,
                (node != nullptr && node->IsVisible) ? 1 : 0, node != nullptr ? node->Windows.Size : -1,
                realized ? 1 : 0, g_ui.showLogWindow ? 1 : 0);
            IM_CHECK(false);
            return;
        }
        ctx->LogInfo("resizing the %s panel", panel);

        // The chords name the panel, so the case does not depend on what the test engine focused last, and rebinding
        // them is part of what it proves.
        const std::string args = std::string("{\"panel\":\"") + panel + "\"}";
        Rebind(ctx, "view.panel.grow", args.c_str(), "Ctrl+Alt+Shift+9");
        Rebind(ctx, "view.panel.shrink", args.c_str(), "Ctrl+Alt+Shift+8");
        ctx->Yield(4);

        const PanelStateSnapshot beforeGrow = SnapshotPanelStates();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiMod_Shift | ImGuiKey_9);
        int which = -1;
        YieldUntil(ctx, [&] { return (which = ChangedPanelState(beforeGrow)) >= 0; }, 30);
        IM_CHECK_GE(which, 0);
        if (which >= 0) {
            const float grown = PanelStates()[which]->pendingExtent;
            ctx->Yield(8); // let the extent land, so the shrink steps from the new size
            const PanelStateSnapshot beforeShrink = SnapshotPanelStates();
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiMod_Shift | ImGuiKey_8);
            YieldUntil(ctx, [&] { return PanelStates()[which]->pendingExtent != beforeShrink.pending[which]; }, 30);
            IM_CHECK_LT(PanelStates()[which]->pendingExtent, grown - 1.0f);
        }

        ctx->Yield(2);
    };
}

// Until a tracker has answered once, the first-run lock opens Preferences in the bottom panel again and again.
class PastFirstRun {
  public:
    PastFirstRun() : reachable_(g_ui.cfg.BackendHasBeenReachable) { g_ui.cfg.BackendHasBeenReachable = true; }
    PastFirstRun(const PastFirstRun&) = delete;
    PastFirstRun& operator=(const PastFirstRun&) = delete;
    ~PastFirstRun() { g_ui.cfg.BackendHasBeenReachable = reachable_; }

  private:
    bool reachable_;
};

// For a failed run: the windows that hold a dock node (one can keep a hidden panel open) and the floating ones (one can
// lie over the line).
void LogWindowsAtTheEdges(ImGuiTestContext* ctx) {
    for (const ImGuiWindow* w : ctx->UiContext->Windows) {
        if (w->DockNode != nullptr) {
            ctx->LogError("docked: '%s' in node 0x%08X (active %d, hidden %d)", w->Name, w->DockNode->ID,
                          static_cast<int>(w->WasActive), static_cast<int>(w->Hidden));
        } else if (w->WasActive && !w->Hidden && w->RootWindow == w) {
            const ImRect& r = w->OuterRectClipped;
            ctx->LogError("floating: '%s' at %.0f,%.0f to %.0f,%.0f", w->Name, r.Min.x, r.Min.y, r.Max.x, r.Max.y);
        }
    }
}

// A hidden bottom panel leaves a thin line on its edge, without the mouse near it; the shown panel has none.
void RegisterHiddenPanelCue(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "HiddenPanel_LeavesALineOnItsEdge");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (ArmApp(ctx) == nullptr) {
            return;
        }
        const PastFirstRun pastFirstRun;
        ctx->PopupCloseAll();
        ctx->MouseMoveToPos(ImGui::GetMainViewport()->GetCenter());
        using namespace SmatchetBottomPanelDrag;
        const bool wasVisible = IsPanelVisible();
        if (!wasVisible) {
            Expand(g_ui, 0.0f);
            YieldUntil(ctx, [] { return IsPanelVisible(); }, 120);
        }
        if (!IsPanelVisible()) {
            ctx->LogInfo("SKIP: this layout has no bottom panel to hide");
            return;
        }
        ctx->Yield(3);
        IM_CHECK_NO_RET(!RevealCueShownForTest("BottomPanel"));
        Collapse(g_ui);
        const bool cueShown = YieldUntil(ctx, [] { return RevealCueShownForTest("BottomPanel"); }, 60);
        if (!cueShown) {
            LogWindowsAtTheEdges(ctx);
        }
        IM_CHECK_NO_RET(cueShown);
        if (wasVisible) {
            Expand(g_ui, 0.0f);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !RevealCueShownForTest("BottomPanel"); }, 120));
        }
    };
}

bool g_edgeCoverArmed = false;

// A floating window over the middle of the right edge, where the line of a hidden side panel is.
void SubmitEdgeCover(ImGuiTestContext*) {
    if (!g_edgeCoverArmed) {
        return;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x - 100.0f, vp->GetCenter().y - 40.0f));
    ImGui::SetNextWindowSize(ImVec2(100.0f, 80.0f));
    ImGui::Begin("SmatchetTest::EdgeCover", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::End();
}

// Both hidden: whatever lies over an end of the side line (the bottom panel's own strip, a first-run banner) only cuts
// it short.
void RegisterHiddenSideAndBottomCue(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "HiddenSideAndBottom_BothLeaveALine");
    t->GuiFunc = SubmitEdgeCover;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* const app = ArmApp(ctx);
        if (app == nullptr) {
            return;
        }
        const PastFirstRun pastFirstRun;
        ctx->PopupCloseAll();
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->MouseMoveToPos(ImGui::GetMainViewport()->GetCenter());
        using namespace SmatchetBottomPanelDrag;
        const bool bottomWas = IsPanelVisible();
        const bool sideWas = IsSideBarVisible(SideBar::Primary);
        if (!sideWas) {
            ExpandSideBar(g_ui, SideBar::Primary);
            IM_CHECK(YieldUntil(ctx, [] { return IsSideBarVisible(SideBar::Primary); }, 120));
        }
        CollapseSideBar(g_ui, SideBar::Primary);
        if (bottomWas) {
            Collapse(g_ui);
        }
        const bool bottom = YieldUntil(ctx, [] { return RevealCueShownForTest("BottomPanel"); }, 60);
        // The two left-over columns can end at the same edge; the one hidden last draws the line for both.
        const bool side = YieldUntil(
            ctx, [] { return RevealCueShownForTest("ViewsColumn") || RevealCueShownForTest("PrimarySideBar"); }, 60);
        if (!bottom || !side) {
            LogWindowsAtTheEdges(ctx);
        }
        IM_CHECK_NO_RET(bottom);
        IM_CHECK_NO_RET(side);
        // A window over the middle of the line hides that part of it and no more.
        const char* const panel = RevealCueShownForTest("ViewsColumn") ? "ViewsColumn" : "PrimarySideBar";
        const float middle = ImGui::GetMainViewport()->GetCenter().y;
        IM_CHECK_NO_RET(RevealCueShownAtForTest(panel, middle));
        g_edgeCoverArmed = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(!RevealCueShownAtForTest(panel, middle));
        IM_CHECK_NO_RET(RevealCueShownAtForTest(panel, middle - 60.0f));
        IM_CHECK_NO_RET(RevealCueShownAtForTest(panel, middle + 60.0f));
        g_edgeCoverArmed = false;
        ctx->Yield(2);
        if (sideWas) {
            ExpandSideBar(g_ui, SideBar::Primary);
        }
        if (bottomWas) {
            Expand(g_ui, 0.0f);
        }
        ctx->Yield(5);
    };
}

bool g_panelHostArmed = false;
AppController* g_panelApp = nullptr;
// Set by the test, taken on the UI thread by the GuiFunc: the command hops to the UI thread, so it must not be
// dispatched from the test-engine coroutine thread, which would block waiting on a main thread that waits on it.
bool g_panelDispatchRequested = false;
bool g_panelDispatchDone = false;
smatchet::cmd::CommandResult g_panelGrow;
smatchet::cmd::CommandResult g_panelShrink;

void SubmitPanelHost(ImGuiTestContext*) {
    if (!g_panelHostArmed) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(240.0f, 80.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::GesturePanelHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("outside every panel");
        // Dispatched while this window holds the keyboard, from the UI thread (where this GuiFunc runs).
        if (g_panelDispatchRequested && g_panelApp != nullptr &&
            ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
            g_panelDispatchRequested = false;
            smatchet::cmd::CommandContext cc;
            cc.ScenarioHost = g_panelApp;
            cc.Threading = g_panelApp;
            cc.Source = smatchet::cmd::CommandSource::Internal;
            g_panelGrow = g_panelApp->Commands().Dispatch("view.panel.grow", nlohmann::json::object(), cc);
            g_panelShrink =
                g_panelApp->Commands().Dispatch("view.panel.shrink", nlohmann::json{{"panel", "focused"}}, cc);
            g_panelDispatchDone = true;
        }
    }
    ImGui::End();
}

// The default chord with the keyboard outside every panel (the grid, a dialog): nothing to resize is the
// normal case, so the command succeeds with resized:false rather than failing on every press and key repeat.
void RegisterPanelResizeFocusedNoPanel(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "PanelResize_FocusedWithNoPanelIsNotAnError");
    t->GuiFunc = SubmitPanelHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = ArmApp(ctx);
        if (app == nullptr) {
            return;
        }
        g_panelApp = app;
        g_panelDispatchDone = false;
        ScopeExit cleanup([] {
            g_panelHostArmed = false;
            g_panelDispatchRequested = false;
            g_panelApp = nullptr;
        });
        g_panelHostArmed = true;
        ctx->Yield(3);
        ctx->WindowFocus("//SmatchetTest::GesturePanelHost");
        ctx->Yield(2);

        const PanelStateSnapshot before = SnapshotPanelStates();
        g_panelDispatchRequested = true;
        const bool done = YieldUntil(ctx, [] { return g_panelDispatchDone; }, 60);
        IM_CHECK(done);
        if (done) {
            IM_CHECK(g_panelGrow.Ok);
            IM_CHECK(g_panelShrink.Ok);
            IM_CHECK(g_panelGrow.Data != nullptr && g_panelGrow.Data->is_object() &&
                     g_panelGrow.Data->value("resized", true) == false);
            IM_CHECK(g_panelShrink.Data != nullptr && g_panelShrink.Data->is_object() &&
                     g_panelShrink.Data->value("resized", true) == false);
        }
        ctx->Yield(4);
        IM_CHECK_EQ(ChangedPanelState(before), -1); // no panel was asked to resize

        g_panelHostArmed = false;
        g_panelDispatchRequested = false;
        g_panelApp = nullptr;
        ctx->Yield(2);
    };
}

// --- E: the calendar ----------------------------------------------------------------------------------------

std::string g_calendarValue;

void SubmitCalendarHost(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(420.0f, 120.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::GestureCalendarHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        TrackerDateTimeFieldEditor::RenderGenericDatePicker("##GestureCal", g_calendarValue, /*isDateTime=*/false,
                                                            340.0f);
    }
    ImGui::End();
}

void OpenCalendar(ImGuiTestContext* ctx) {
    ctx->SetRef("//SmatchetTest::GestureCalendarHost");
    ctx->ItemClick("**/📅");
    ctx->Yield(3);
}

void RegisterCalendarKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "Calendar_KeysPickDay");
    t->GuiFunc = SubmitCalendarHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_calendarValue = "2026-11-16";
        ctx->Yield(3);

        // PageDown moves the day a month on; Enter picks the focused day.
        OpenCalendar(ctx);
        ctx->KeyPress(ImGuiKey_PageDown);
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Enter);
        YieldUntil(ctx, [] { return g_calendarValue != "2026-11-16"; }, 30);
        IM_CHECK_EQ(g_calendarValue.compare(0, 10, "2026-12-16"), 0);

        // Shift+PageUp moves a year back.
        OpenCalendar(ctx);
        ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_PageUp);
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Enter);
        YieldUntil(ctx, [] { return g_calendarValue.compare(0, 10, "2026-12-16") != 0; }, 30);
        IM_CHECK_EQ(g_calendarValue.compare(0, 10, "2025-12-16"), 0);

        // T goes to today, whatever the month on show.
        int ty = 0;
        int tm = 0;
        int td = 0;
        IM_CHECK_NO_RET(TrackerDateTimePure::TodayLocalDate(ty, tm, td));
        OpenCalendar(ctx);
        ctx->KeyPress(ImGuiKey_T);
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Enter);
        char want[16];
        std::snprintf(want, sizeof(want), "%04d-%02d-%02d", ty, tm, td);
        YieldUntil(ctx, [&] { return g_calendarValue.compare(0, 10, "2025-12-16") != 0; }, 30);
        IM_CHECK_EQ(g_calendarValue.compare(0, 10, want), 0);
    };
}

// --- F: path remaps -----------------------------------------------------------------------------------------

void SubmitRemapHost(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(640.0f, 220.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::GestureRemapHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        SmatchetUiTestDrawAnnotatePathRemaps();
    }
    ImGui::End();
}

void RegisterPathRemapKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "PathRemaps_AddFocusesAndEnterAddsNext");
    t->GuiFunc = SubmitRemapHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetUiTestAnnotateRemapsBegin();
        ScopeExit cleanup([] { SmatchetUiTestAnnotateRemapsEnd(); }); // puts the user's rules back, red or green
        ctx->Yield(3);
        ctx->SetRef("//SmatchetTest::GestureRemapHost");

        ctx->ItemClick("Add path remap");
        ctx->Yield(3);
        IM_CHECK_EQ(SmatchetUiTestAnnotateRemapCount(), 1);
        // The caret is already in the new row's "from": typing needs no click.
        IM_CHECK_EQ(GImGui->ActiveId, ctx->ItemInfo("$$0/from").ID);
        ctx->KeyChars(" C:/src ");
        ctx->KeyPress(ImGuiKey_Tab); // to the "to" field
        ctx->KeyChars("D:/dst ");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        // Edge spaces are trimmed on commit (#131), so the stored rule is the one that applies.
        IM_CHECK_STR_EQ(SmatchetUiTestAnnotateRemapFrom(0), "C:/src");
        IM_CHECK_STR_EQ(SmatchetUiTestAnnotateRemapTo(0), "D:/dst");

        // Enter in the last row's filled "to" added the next rule and put the caret in its "from".
        IM_CHECK_EQ(SmatchetUiTestAnnotateRemapCount(), 2);
        IM_CHECK_EQ(GImGui->ActiveId, ctx->ItemInfo("$$1/from").ID);

        // An empty last row does not breed more: Enter in its empty "to" adds nothing.
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(SmatchetUiTestAnnotateRemapCount(), 2);

        // Preview: a sample path shows what the rules make of it, and a path no rule changes says so.
        IM_CHECK_STR_EQ(SmatchetUiTestAnnotateRemapPreview(), "");
        ctx->ItemInputValue("Preview", "c:\\src\\game\\a.cpp");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(SmatchetUiTestAnnotateRemapPreview(), "-> D:/dst\\game\\a.cpp");
        ctx->ItemInputValue("Preview", "   c:/src/x.cpp "); // indented, as pasted from a log
        ctx->Yield(2);
        IM_CHECK_STR_EQ(SmatchetUiTestAnnotateRemapPreview(), "-> D:/dst/x.cpp");
        ctx->ItemInputValue("Preview", "E:/other/a.cpp");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(SmatchetUiTestAnnotateRemapPreview(), "No rule changes this path.");

        // Remove has a one-step undo that puts the rule back on its row.
        ctx->ItemClick("$$0/Remove");
        ctx->Yield(2);
        IM_CHECK_EQ(SmatchetUiTestAnnotateRemapCount(), 1);
        ctx->ItemClick("Undo remove");
        ctx->Yield(2);
        IM_CHECK_EQ(SmatchetUiTestAnnotateRemapCount(), 2);
        IM_CHECK_STR_EQ(SmatchetUiTestAnnotateRemapFrom(0), "C:/src");
        IM_CHECK(!ctx->ItemExists("Undo remove"));

        ctx->Yield(2);
    };
}

// --- G: read-only text --------------------------------------------------------------------------------------

SelectableText::Context* g_runCtx = nullptr;
const char* const kRunText = "read only text run";

void SubmitRunHost(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(360.0f, 120.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::GestureRunHost", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        SelectableText::Context& run = SelectableText::Begin("##GestureRun");
        g_runCtx = &run;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::TextUnformatted(kRunText);
        const float width = ImGui::CalcTextSize(kRunText).x;
        SelectableText::RegisterSegment(run, kRunText, kRunText + std::strlen(kRunText), pos,
                                        ImGui::GetTextLineHeight(), ImGui::GetFont(), width);
        SelectableText::End(run);
    }
    ImGui::End();
}

void RegisterReadOnlyTextSelectAll(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "ReadOnlyText_CtrlAFromFocus");
    t->GuiFunc = SubmitRunHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ctx->Yield(3);
        ImGuiWindow* host = ImGui::FindWindowByName("SmatchetTest::GestureRunHost");
        IM_CHECK_NO_RET(host != nullptr);
        IM_CHECK_NO_RET(g_runCtx != nullptr);
        if (host == nullptr || g_runCtx == nullptr) {
            return;
        }
        // A click on the run gives it the keyboard; then the pointer leaves the window altogether.
        const ImVec2 inRun(host->InnerRect.Min.x + 24.0f, host->InnerRect.Min.y + 14.0f);
        ctx->MouseMoveToPos(inRun);
        ctx->MouseClick(0);
        ctx->Yield(2);
        ctx->MouseMoveToPos(ImVec2(host->Pos.x + host->Size.x + 80.0f, host->Pos.y + host->Size.y + 80.0f));
        ctx->Yield(2);
        IM_CHECK(!ImGui::IsMouseHoveringRect(host->Pos, host->Pos + host->Size, false));

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->Yield(2);
        IM_CHECK(SelectableText::HasSelection(*g_runCtx));
        IM_CHECK_STR_EQ(SelectableText::GetSelectedText(*g_runCtx).c_str(), kRunText);
    };
}

char g_runOtherText[32] = "";

// The run's window with a button and a text field under the run, and a second window beside it.
void SubmitRunAndOtherHost(ImGuiTestContext*) {
    ImGui::SetNextWindowPos(ImVec2(80.0f, 120.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(360.0f, 200.0f), ImGuiCond_Always);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("SmatchetTest::RunHost2", nullptr, flags)) {
        SelectableText::Context& run = SelectableText::Begin("##GestureRun2");
        g_runCtx = &run;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::TextUnformatted(kRunText);
        SelectableText::RegisterSegment(run, kRunText, kRunText + std::strlen(kRunText), pos,
                                        ImGui::GetTextLineHeight(), ImGui::GetFont(), ImGui::CalcTextSize(kRunText).x);
        SelectableText::End(run);
        ImGui::Button("In window");
        ImGui::InputText("Field", g_runOtherText, sizeof(g_runOtherText));
        char fixed[] = "fixed text";
        ImGui::InputText("Read-only", fixed, sizeof(fixed), ImGuiInputTextFlags_ReadOnly);
    }
    ImGui::End();
    ImGui::SetNextWindowPos(ImVec2(520.0f, 120.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(260.0f, 200.0f), ImGuiCond_Always);
    if (ImGui::Begin("SmatchetTest::RunOther", nullptr, flags)) {
        ImGui::Button("Elsewhere");
    }
    ImGui::End();
}

// GestureKeys/ReadOnlyTextLeavesKeysToTheirOwner (#3183, #3218): a run copies and selects all only while its window has
// the keyboard and no text field is being typed in. Otherwise Ctrl+C put an old selection of the chat over the cells
// the grid had just copied, and Ctrl+A in the grid also selected the chat under the mouse.
void RegisterReadOnlyTextKeyOwner(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "ReadOnlyTextLeavesKeysToTheirOwner");
    t->GuiFunc = SubmitRunAndOtherHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const char* const kSentinel = "copied elsewhere";
        g_runCtx = nullptr;
        ctx->Yield(3);
        ImGuiWindow* host = ImGui::FindWindowByName("SmatchetTest::RunHost2");
        IM_CHECK(host != nullptr && g_runCtx != nullptr);
        const auto overRun = [&] {
            const SelectableText::Segment& seg = g_runCtx->segments.front();
            ctx->MouseMoveToPos(ImVec2(seg.pos.x + 20.0f, seg.pos.y + seg.lineH * 0.5f));
            ctx->Yield(2);
        };
        const auto selected = [] { return SelectableText::HasSelection(*g_runCtx); };
        const auto copied = [&] {
            ImGui::SetClipboardText(kSentinel);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
            ctx->Yield(2);
            return std::string(ImGui::GetClipboardText());
        };
        const auto selectAll = [&] {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->Yield(2);
        };

        // Selected and copied while the run has the keyboard.
        overRun();
        ctx->MouseClick(0);
        selectAll();
        IM_CHECK(selected());
        IM_CHECK_STR_EQ(copied().c_str(), kRunText);

        // Another window has the keyboard: the selection stays, and Ctrl+C is that window's.
        ctx->WindowFocus("//SmatchetTest::RunOther");
        ctx->Yield(2);
        IM_CHECK(selected());
        IM_CHECK_STR_EQ(copied().c_str(), kSentinel);

        // The run's window has it, on another item: still the last run used, so it copies.
        ctx->NavMoveTo("//SmatchetTest::RunHost2/In window");
        ctx->Yield(2);
        IM_CHECK(selected());
        IM_CHECK_STR_EQ(copied().c_str(), kRunText);

        // A press on the window's own frame (its title bar, a scrollbar) keeps it.
        ctx->MouseMoveToPos(ImVec2(host->Pos.x + 150.0f, host->Pos.y + host->TitleBarHeight * 0.5f));
        ctx->MouseClick(0);
        ctx->Yield(2);
        IM_CHECK(selected());

        // A click elsewhere drops the selection: in another window, and beside the run in its own.
        ctx->ItemClick("//SmatchetTest::RunOther/Elsewhere");
        ctx->Yield(2);
        IM_CHECK(!selected());
        overRun();
        ctx->MouseClick(0);
        selectAll();
        IM_CHECK(selected());
        ctx->ItemClick("//SmatchetTest::RunHost2/In window");
        ctx->Yield(2);
        IM_CHECK(!selected());

        // Hovered while its window has the keyboard: Ctrl+A selects it, and Ctrl+C copies it.
        overRun();
        selectAll();
        IM_CHECK(selected());
        IM_CHECK_STR_EQ(copied().c_str(), kRunText);

        // Hovered while another window has the keyboard: Ctrl+A is that window's.
        ctx->ItemClick("//SmatchetTest::RunOther/Elsewhere");
        overRun();
        selectAll();
        IM_CHECK(!selected());

        // Hovered while a text field of its own window is typed in: both keys are the field's.
        ctx->ItemClick("//SmatchetTest::RunHost2/Field");
        ctx->KeyCharsReplace("typed");
        overRun();
        IM_CHECK(ImGui::GetIO().WantTextInput);
        selectAll();
        IM_CHECK(!selected());
        IM_CHECK_STR_EQ(copied().c_str(), "typed");
        ctx->KeyPress(ImGuiKey_Escape);

        // A read-only field takes no text input, yet the keys are its own as well.
        ctx->ItemClick("//SmatchetTest::RunHost2/Read-only");
        overRun();
        IM_CHECK(!ImGui::GetIO().WantTextInput);
        selectAll();
        IM_CHECK(!selected());
        IM_CHECK_STR_EQ(copied().c_str(), "fixed text");
        ctx->KeyPress(ImGuiKey_Escape);

        // The context menu's Copy: the click on it is not a click outside the run.
        overRun();
        ctx->MouseClick(0);
        selectAll();
        ctx->MouseClick(1);
        ctx->Yield(2);
        ImGui::SetClipboardText(kSentinel);
        ctx->ItemClick("//$FOCUSED/Copy");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(ImGui::GetClipboardText(), kRunText);
        IM_CHECK(selected());
    };
}

// --- H: a read-only table's columns ------------------------------------------------------------------------------

constexpr const char* kTableWindow = "SmatchetTest::GestureTableHost";
bool g_tableHostArmed = false;
float g_tableWidths[3] = {0.0f, 0.0f, 0.0f};

void SubmitTableHost(ImGuiTestContext* ctx) {
    IM_UNUSED(ctx);
    if (!g_tableHostArmed) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(700.0f, 460.0f), ImGuiCond_Always);
    if (ImGui::Begin(kTableWindow, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking)) {
        ImGui::Button("Outside");
        const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable |
                                      ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit;
        if (ImGui::BeginTable("gesture_tbl", 3, flags)) {
            ImGui::TableSetupColumn("First", ImGuiTableColumnFlags_WidthFixed, 120.0f);
            ImGui::TableSetupColumn("Second", ImGuiTableColumnFlags_WidthFixed, 150.0f);
            ImGui::TableSetupColumn("Locked", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, 90.0f);
            ImGui::TableHeadersRow();
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Selectable("cell one");
            ImGui::TableSetColumnIndex(1);
            ImGui::Selectable("cell two");
            for (int i = 0; i < 3; ++i) {
                g_tableWidths[i] = ImGui::GetCurrentContext()->CurrentTable->Columns[i].WidthGiven;
            }
            ImGui::EndTable();
            smatchet::ui::ResizeTableColumnFromKeys("gesture_tbl");
        }
        // The shape most product tables have: scrolling rows, a stretch column, a fixed last one.
        if (ImGui::BeginTable("gesture_fill_tbl", 3,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_NoSavedSettings |
                                  ImGuiTableFlags_ScrollY,
                              ImVec2(0.0f, 120.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Id", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("Text", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Last", ImGuiTableColumnFlags_WidthFixed, 140.0f);
            ImGui::TableHeadersRow();
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(2);
            ImGui::Selectable("fill last");
            ImGui::EndTable();
            smatchet::ui::ResizeTableColumnFromKeys("gesture_fill_tbl");
        }
        // The offline queue's shape in a narrow pane: columns wider than the view, rows that span them all.
        if (ImGui::BeginTable("gesture_wide_tbl", 3,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_NoSavedSettings |
                                  ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY,
                              ImVec2(0.0f, 120.0f))) {
            ImGui::TableSetupColumn("Wide A", ImGuiTableColumnFlags_WidthFixed, 500.0f);
            ImGui::TableSetupColumn("Wide B", ImGuiTableColumnFlags_WidthFixed, 900.0f);
            ImGui::TableSetupColumn("Wide C", ImGuiTableColumnFlags_WidthFixed, 900.0f);
            ImGui::TableHeadersRow();
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Selectable("wide row", false, ImGuiSelectableFlags_SpanAllColumns);
            ImGui::EndTable();
            smatchet::ui::ResizeTableColumnFromKeys("gesture_wide_tbl");
        }
    }
    ImGui::End();
}

void RegisterTableColumnKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "TableColumn_KeysResizeFocused");
    t->GuiFunc = SubmitTableHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (ArmApp(ctx) == nullptr) {
            return;
        }
        ScopeExit cleanup([] { g_tableHostArmed = false; });
        g_tableHostArmed = true;
        ctx->Yield(3);
        ctx->SetRef(kTableWindow);
        const ImGuiKeyChord wider = ImGuiMod_Shift | ImGuiMod_Alt | ImGuiKey_Equal;
        const ImGuiKeyChord narrower = ImGuiMod_Shift | ImGuiMod_Alt | ImGuiKey_Minus;

        const auto header = [ctx](const char* column) {
            return TableGetHeaderID(ImGui::TableFindByID(ctx->GetID("gesture_tbl")), column);
        };

        // A cell: its own column moves, the others keep their width.
        ctx->NavMoveTo("**/cell two");
        const float first = g_tableWidths[0];
        const float second = g_tableWidths[1];
        ctx->KeyPress(wider);
        ctx->Yield(3);
        IM_CHECK_GT(g_tableWidths[1], second + 1.0f);
        IM_CHECK_EQ(g_tableWidths[0], first);

        // A header: one step in, one step back.
        ctx->NavMoveTo(header("First"));
        ctx->KeyPress(wider);
        ctx->Yield(3);
        IM_CHECK_GT(g_tableWidths[0], first + 1.0f);
        ctx->KeyPress(narrower);
        ctx->Yield(3);
        IM_CHECK_EQ(g_tableWidths[0], first);

        // A column that cannot be dragged, and an item outside the table: nothing moves.
        const float grown = g_tableWidths[1];
        ctx->NavMoveTo(header("Locked"));
        ctx->KeyPress(wider);
        ctx->Yield(3);
        ctx->NavMoveTo("Outside");
        ctx->KeyPress(wider);
        ctx->Yield(3);
        IM_CHECK_EQ(g_tableWidths[0], first);
        IM_CHECK_EQ(g_tableWidths[1], grown);
        IM_CHECK_EQ(g_tableWidths[2], 90.0f);
    };
}

// Moves the keyboard to `item`, which is in column `n` of `table`, and presses wider, then narrower: the column
// grows, then goes back to where it was.
void CheckGrowsAndShrinksBack(ImGuiTestContext* ctx, ImGuiTable* table, int n, ImGuiTestRef item) {
    ctx->NavMoveTo(item);
    const float before = table->Columns[n].WidthGiven;
    ctx->KeyPress(ImGuiMod_Shift | ImGuiMod_Alt | ImGuiKey_Equal);
    ctx->Yield(3);
    IM_CHECK_GT(table->Columns[n].WidthGiven, before + 8.0f);
    ctx->KeyPress(ImGuiMod_Shift | ImGuiMod_Alt | ImGuiKey_Minus);
    ctx->Yield(3);
    IM_CHECK_LE(ImFabs(table->Columns[n].WidthGiven - before), 2.0f); // widths are rounded to whole pixels
}

void RegisterTableLastColumnKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "TableColumn_LastOfFillingTable");
    t->GuiFunc = SubmitTableHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (ArmApp(ctx) == nullptr) {
            return;
        }
        ScopeExit cleanup([] { g_tableHostArmed = false; });
        g_tableHostArmed = true;
        ctx->Yield(3);
        ctx->SetRef(kTableWindow);
        ImGuiTable* table = ImGui::TableFindByID(ctx->GetID("gesture_fill_tbl"));
        IM_CHECK(table != nullptr);
        CheckGrowsAndShrinksBack(ctx, table, 2, "**/fill last");
        CheckGrowsAndShrinksBack(ctx, table, 2, TableGetHeaderID(table, "Last"));
        CheckGrowsAndShrinksBack(ctx, table, 1, TableGetHeaderID(table, "Text"));
        CheckGrowsAndShrinksBack(ctx, table, 0, TableGetHeaderID(table, "Id"));
    };
}

// A row wider than the view has its middle out of sight. The first column in view is the one that moves.
void RegisterTableWideRowKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "TableColumn_RowWiderThanTheView");
    t->GuiFunc = SubmitTableHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (ArmApp(ctx) == nullptr) {
            return;
        }
        ScopeExit cleanup([] { g_tableHostArmed = false; });
        g_tableHostArmed = true;
        ctx->Yield(3);
        ctx->SetRef(kTableWindow);
        ImGuiTable* table = ImGui::TableFindByID(ctx->GetID("gesture_wide_tbl"));
        IM_CHECK(table != nullptr);
        CheckGrowsAndShrinksBack(ctx, table, 0, "**/wide row");

        ImGui::SetScrollX(table->InnerWindow, 700.0f);
        ctx->Yield(3);
        IM_CHECK_GT(table->InnerWindow->Scroll.x, 600.0f);
        const float hidden = table->Columns[0].WidthGiven;
        const float inView = table->Columns[1].WidthGiven;
        ctx->KeyPress(ImGuiMod_Shift | ImGuiMod_Alt | ImGuiKey_Equal);
        ctx->Yield(3);
        IM_CHECK_EQ(table->Columns[0].WidthGiven, hidden);
        IM_CHECK_GT(table->Columns[1].WidthGiven, inView + 8.0f);
    };
}

// A table the app ships, through the window it is in.
void RegisterPerformanceTableKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GestureKeys", "TableColumn_PerformanceWindow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (ArmApp(ctx) == nullptr) {
            return;
        }
        const bool shown = g_ui.showPerformance;
        ScopeExit cleanup([shown] { g_ui.showPerformance = shown; });
        g_ui.showPerformance = true;
        g_ui.requestPerformanceFocus = true;
        const auto table = [ctx] {
            return ImGui::TableFindByID(ctx->GetID("//Performance/PerformanceTabs/CPU/UiPerfTable"));
        };
        IM_CHECK(YieldUntil(ctx, [&] { return table() != nullptr; }));
        ctx->Yield(3);
        CheckGrowsAndShrinksBack(ctx, table(), 0, TableGetHeaderID(table(), "Scope"));
        CheckGrowsAndShrinksBack(ctx, table(), 6, TableGetHeaderID(table(), "Total Calls"));
    };
}

} // namespace

extern "C" void SmatchetRegisterGestureKeysTests(ImGuiTestEngine* engine) {
    RegisterCommandsRegisteredAndBound(engine);
    RegisterToolbarListKeys(engine);
#if defined(SMATCHET_WITH_MCP)
    RegisterMcpSplitterKeys(engine);
#endif
    RegisterPanelResizeKeys(engine);
    RegisterHiddenPanelCue(engine);
    RegisterHiddenSideAndBottomCue(engine);
    RegisterPanelResizeFocusedNoPanel(engine);
    RegisterCalendarKeys(engine);
    RegisterPathRemapKeys(engine);
    RegisterReadOnlyTextSelectAll(engine);
    RegisterReadOnlyTextKeyOwner(engine);
    RegisterTableColumnKeys(engine);
    RegisterTableLastColumnKeys(engine);
    RegisterTableWideRowKeys(engine);
    RegisterPerformanceTableKeys(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
