// window_expand.test.cpp — bucket-E coverage of the per-window Expand / Minimize
// control (Source/Core/src/Ui/SmatchetWindowExpand.cpp). Bucket-A
// (tests/Core/WindowExpand.test.cpp) already pins the pure state machine; what
// only a live ImGui frame loop can prove is the GEOMETRY half:
//
//   * expanding really pins the window over the viewport WORK AREA — the rect
//     below the main menu bar and above the status bar — undocked and drawn on
//     top of the dock host it covers.
//   * minimizing really puts it back in the dock node / floating rect it left.
//   * expanding a SECOND window hands the fullscreen slot over and drops the
//     first back where it was.
//   * closing a window while it is expanded self-heals, and reopening it lands
//     in its old slot rather than fullscreen.
//   * the main grid pane expands too, and grows the title bar it normally
//     suppresses so the minimize half has somewhere to live.
//
// This is the coverage that keeps the feature out of the visual-validation
// user-pause (AGENTS.md § Autonomous ship-loop default, exception 5).
//
// Driving the toggle: most cases drive SmatchetWindowExpand::ToggleWindow(),
// the same entry point both click handlers funnel into. Three cases click the
// real widget instead. Neither face is reachable by name-path: both are manual
// buttons placed at an absolute screen pos, and the docked one is submitted
// into the dock node's HOST window. Both are addressed by id instead —
// ImHashStr(label, 0, seed), seeded by the window id when floating and by the
// node id (PushOverrideID) when docked.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Logger.h" // splitter-drag case reports its phases to the app log
#include "SmatchetDockNodeIds.h"
#include "SmatchetUI.h" // selectDockedTab — SetNextWindowFocus cannot raise a docked tab (imgui#2304)
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName, ImFabs, g.Windows display order
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

// g_ui — the shared bag of UI-thread visibility flags, flipped by
// ViewToggleCommands.cpp for the same windows the Windows menu opens.
extern UiDrawSession g_ui;

namespace {

const char* const kLogWindow = "Log";
const char* const kAuditWindow = "Backend Audit";
// Views' visible label carries the backend name, so it is addressed by its
// ###-suffix id (ImHashStr restarts the hash there, so this resolves).
const char* const kViewsWindow = "###SmatchetViewsDashboard";
// The bootstrap grid pane keeps the legacy window name (SmatchetActiveProjectGridUi.cpp).
const char* const kMainPane = "Smatchet - Active Project";
// Must match SmatchetWindowExpand.cpp's kToggleLabel.
const char* const kToggleLabel = "##SmatchetWindowExpandToggle";

// The control's ImGuiID. "##" keeps the id RELATIVE, so it is the seed that
// separates one instance from the next: the window id on the floating path, the
// dock node id (PushOverrideID) on the docked one.
ImGuiID ToggleIdSeededBy(ImGuiID seed) { return ImHashStr(kToggleLabel, 0, seed); }

// Pixel slack for the fullscreen / restore rect compares. ImGui rounds window
// rects, and a re-docked window's size is the node's, not the replayed float.
const float kRectEpsilon = 1.5f;

// Upper bound, in frames, on each wait for a dock layout to settle. Waits end as soon as
// their condition holds; the bound only caps a splitter that legitimately never moves.
const int kSettleFrames = 20;

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

// Placement snapshot mirroring SmatchetWindowExpand's own CapturePlacement:
// DockNode (not DockId) is the live-docked test, because DockId lingers on a
// window the user floated.
struct Placement {
    bool live;
    unsigned int dockId;
    ImVec2 pos;
    ImVec2 size;

    Placement() : live(false), dockId(0u), pos(0.0f, 0.0f), size(0.0f, 0.0f) {}
};

Placement Capture(const char* title) {
    Placement out;
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    if (win == nullptr || !win->Active) {
        return out;
    }
    out.live = true;
    out.dockId = (win->DockNode != nullptr) ? static_cast<unsigned int>(win->DockNode->ID) : 0u;
    out.pos = win->Pos;
    out.size = win->SizeFull;
    return out;
}

// The expanded contract: undocked and flush with the viewport WORK area (which
// BeginViewportSideBar already shrank past the menu bar and the status bar).
bool CoversWorkArea(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    if (win == nullptr || !win->Active || win->DockNode != nullptr) {
        return false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    return ImFabs(win->Pos.x - vp->WorkPos.x) <= kRectEpsilon && ImFabs(win->Pos.y - vp->WorkPos.y) <= kRectEpsilon &&
           ImFabs(win->SizeFull.x - vp->WorkSize.x) <= kRectEpsilon &&
           ImFabs(win->SizeFull.y - vp->WorkSize.y) <= kRectEpsilon;
}

bool MatchesWorkArea(const ImVec2& pos, const ImVec2& size) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    return ImFabs(pos.x - vp->WorkPos.x) <= kRectEpsilon && ImFabs(pos.y - vp->WorkPos.y) <= kRectEpsilon &&
           ImFabs(size.x - vp->WorkSize.x) <= kRectEpsilon && ImFabs(size.y - vp->WorkSize.y) <= kRectEpsilon;
}

// The footprint the USER sees, dock-state agnostic. CoversWorkArea requires
// UNDOCKED, so a botched restore that docks into a node ImGui invents from a
// dead id already clears it — while the window still covers the whole screen,
// which is exactly the "minimize does nothing" report. A docked window's outer
// rect is its NODE's (its own is inset by the tab bar), so compare that.
bool FootprintCoversWorkArea(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    if (win == nullptr || !win->Active) {
        return false;
    }
    if (MatchesWorkArea(win->Pos, win->SizeFull)) {
        return true;
    }
    // Its node too — a docked window is inset by the tab bar, so the node is the
    // rect the user sees. (An invented node can also sit un-laid-out at 0x0 while
    // the window itself still paints over everything, hence checking both.)
    return win->DockNode != nullptr && MatchesWorkArea(win->DockNode->Pos, win->DockNode->Size);
}

bool PlacementRestored(const char* title, const Placement& before) {
    const Placement now = Capture(title);
    if (!now.live || now.dockId != before.dockId) {
        return false;
    }
    if (before.dockId != 0u) {
        // Re-docked into the same node — the node owns pos/size from here.
        return true;
    }
    return ImFabs(now.pos.x - before.pos.x) <= kRectEpsilon && ImFabs(now.pos.y - before.pos.y) <= kRectEpsilon &&
           ImFabs(now.size.x - before.size.x) <= kRectEpsilon && ImFabs(now.size.y - before.size.y) <= kRectEpsilon;
}

// g.Windows is sorted back-to-front each frame, so a higher index draws on top.
int DisplayIndex(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    if (win == nullptr) {
        return -1;
    }
    ImGuiContext& g = *GImGui;
    for (int i = 0; i < g.Windows.Size; ++i) {
        if (g.Windows[i] == win) {
            return i;
        }
    }
    return -1;
}

// Opens a docked top-level window the way the Windows menu does: flip the
// visibility flag and re-arm the focus request every frame until the tab
// activates (an inactive dock tab's Begin() returns false, so the window never
// becomes live). Returns false if it never came up.
bool OpenWindow(ImGuiTestContext* ctx, bool UiDrawSession::* openFlag, bool UiDrawSession::* focusFlag,
                const char* title) {
    g_ui.*openFlag = true;
    return YieldUntil(ctx, [&] {
        g_ui.*focusFlag = true;
        return WindowIsLive(title);
    });
}

// Restores the visibility flags this suite flips, and — if a check failed
// mid-test and left a window pinned fullscreen — minimizes whatever is still
// expanded so the next test (and the dev's own session) starts clean.
struct WindowExpandSessionGuard {
    bool showLog;
    bool showAudit;
    bool showViews;
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    // UiDrawSession only declares the Lua flags under this feature guard, so a
    // Lua-OFF bucket-E configure would fail to compile the whole suite — not just
    // the Scripting case — if the snapshot referenced them unconditionally.
    bool showScripting;
#endif

    WindowExpandSessionGuard()
        : showLog(g_ui.showLogWindow), showAudit(g_ui.showAuditTrail), showViews(g_ui.showViewsDashboard)
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
          ,
          showScripting(g_ui.showLuaAutomationWindow)
#endif
    {
    }

    ~WindowExpandSessionGuard() {
        const unsigned int expanded = g_ui.windowExpand.ExpandedId;
        if (expanded != 0u) {
            // Same id as the current expansion ⇒ ApplyToggle takes its minimize
            // branch, which arms the restore replay; the placement argument is
            // unused on that path.
            const SmatchetWindowExpand::WindowExpandSaved unused;
            SmatchetWindowExpand::detail::ApplyToggle(g_ui.windowExpand, expanded, unused);
        }
        g_ui.showLogWindow = showLog;
        g_ui.showAuditTrail = showAudit;
        // Every flag this suite can flip, not just the ones the oldest cases used:
        // the splitter case opens Views, and it is registered FIRST, so a missing
        // restore here leaks a visible dashboard into every later case and into the
        // dev's own config.
        g_ui.showViewsDashboard = showViews;
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        g_ui.showLuaAutomationWindow = showScripting;
#endif
    }
};

const AppController* BootedAppOrSkip(ImGuiTestContext* ctx) {
    const AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo(
            "SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted under UiTestScenario");
    }
    return app;
}

// --- expand → fullscreen → minimize → back where it was -------------------
void RegisterExpandThenMinimize(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "ExpandCoversWorkAreaThenMinimizeRestores");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        const bool opened = OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        IM_CHECK_NO_RET(opened);
        if (!opened) {
            return;
        }
        const Placement before = Capture(kLogWindow);
        IM_CHECK_NO_RET(before.live);
        IM_CHECK_NO_RET(!CoversWorkArea(kLogWindow));

        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        const bool expanded = YieldUntil(ctx, [&] { return CoversWorkArea(kLogWindow); });
        IM_CHECK_NO_RET(expanded);
        IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId != 0u);

        // Fullscreen means ON TOP of the dock host it covers, not merely the
        // same size as it. Only asserted when the grid pane is up in this boot.
        const int logIndex = DisplayIndex(kLogWindow);
        const int mainIndex = DisplayIndex(kMainPane);
        if (logIndex >= 0 && mainIndex >= 0) {
            IM_CHECK_NO_RET(logIndex > mainIndex);
        }

        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        const bool restored = YieldUntil(ctx, [&] { return PlacementRestored(kLogWindow, before); });
        IM_CHECK_NO_RET(restored);
        IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId == 0u);
        // Consume-once: the replay must not keep re-pinning the window.
        IM_CHECK_NO_RET(g_ui.windowExpand.RestorePending.empty());
        IM_CHECK_NO_RET(g_ui.windowExpand.Saved.empty());
    };
}

// --- expanding a second window hands the slot over ------------------------
void RegisterSecondExpandMinimizesFirst(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "SecondExpandMinimizesTheFirst");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        const bool logUp = OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        const bool auditUp =
            OpenWindow(ctx, &UiDrawSession::showAuditTrail, &UiDrawSession::requestAuditTrailFocus, kAuditWindow);
        IM_CHECK_NO_RET(logUp);
        IM_CHECK_NO_RET(auditUp);
        if (!logUp || !auditUp) {
            return;
        }
        // Re-arm Log's tab: opening Audit may have taken the shared dock slot.
        const bool logBack =
            OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        IM_CHECK_NO_RET(logBack);
        const Placement logBefore = Capture(kLogWindow);

        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kLogWindow); }));

        // Audit is docked behind the fullscreen Log; re-arm its focus so its tab
        // is the selected one before expanding it.
        const bool auditBack =
            OpenWindow(ctx, &UiDrawSession::showAuditTrail, &UiDrawSession::requestAuditTrailFocus, kAuditWindow);
        IM_CHECK_NO_RET(auditBack);
        SmatchetWindowExpand::ToggleWindow(g_ui, kAuditWindow);
        const bool swapped =
            YieldUntil(ctx, [&] { return CoversWorkArea(kAuditWindow) && PlacementRestored(kLogWindow, logBefore); });
        IM_CHECK_NO_RET(swapped);
        IM_CHECK_NO_RET(!CoversWorkArea(kLogWindow));

        SmatchetWindowExpand::ToggleWindow(g_ui, kAuditWindow);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !CoversWorkArea(kAuditWindow); }));
        IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId == 0u);
    };
}

// --- closed while expanded → self-heal, reopen lands in the old slot -------
void RegisterClosedWhileExpandedSelfHeals(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "ClosedWhileExpandedSelfHeals");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        const bool opened = OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        IM_CHECK_NO_RET(opened);
        if (!opened) {
            return;
        }
        const Placement before = Capture(kLogWindow);

        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kLogWindow); }));

        // Close it while expanded (the tab X / Windows menu path). The window stops
        // submitting, so nothing may stay pinned to it.
        g_ui.showLogWindow = false;
        const bool healed = YieldUntil(ctx, [&] { return g_ui.windowExpand.ExpandedId == 0u; }, 30);
        IM_CHECK_NO_RET(healed);

        // Reopening must land in the pre-expand slot, not fullscreen.
        const bool reopened =
            OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        IM_CHECK_NO_RET(reopened);
        const bool back = YieldUntil(ctx, [&] { return PlacementRestored(kLogWindow, before); });
        IM_CHECK_NO_RET(back);
        IM_CHECK_NO_RET(!CoversWorkArea(kLogWindow));
    };
}

// --- the CONTROL itself round-trips (not just the state machine) ----------
// The other cases drive SmatchetWindowExpand::ToggleWindow directly, which
// proves the transitions but not the widget. This one clicks the real title-bar
// button on the expanded (undocked) window — the path that has to work for the
// minimize half of the feature to exist at all.
void RegisterTitleBarToggleClickMinimizes(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "TitleBarToggleClickMinimizes");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        const bool opened = OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        IM_CHECK_NO_RET(opened);
        if (!opened) {
            return;
        }
        const Placement before = Capture(kLogWindow);

        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kLogWindow); }));

        // Expanded ⇒ undocked ⇒ real title bar ⇒ the manual button is submitted
        // into the window itself, so its id is seeded by the window id.
        const ImGuiWindow* logWin = ImGui::FindWindowByName(kLogWindow);
        IM_CHECK_NO_RET(logWin != nullptr);
        if (logWin == nullptr) {
            return;
        }
        ctx->ItemClick(ImGuiTestRef(ToggleIdSeededBy(logWin->ID)));
        const bool minimized = YieldUntil(ctx, [&] { return !CoversWorkArea(kLogWindow); });
        IM_CHECK_NO_RET(minimized);
        IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId == 0u);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PlacementRestored(kLogWindow, before); }));
    };
}

// --- the DOCKED control round-trips (expand from the tab bar, then minimize) -
// The docked half of the widget: a manual button right-glued to the tab bar's
// far edge, submitted into the node's HOST window, so no ref built from the
// docked window's name reaches it — it is addressed by node-seeded id.
void RegisterTabBarToggleClickRoundTrips(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "TabBarToggleClickExpandsThenMinimizes");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        const bool opened = OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        IM_CHECK_NO_RET(opened);
        if (!opened) {
            return;
        }
        const ImGuiWindow* win = ImGui::FindWindowByName(kLogWindow);
        if (win == nullptr || win->DockNode == nullptr) {
            ctx->LogInfo("SKIP: '%s' is floating in this boot — no tab bar to click", kLogWindow);
            return;
        }
        const Placement before = Capture(kLogWindow);
        IM_CHECK_NO_RET(before.dockId != 0u);

        const ImGuiID toggleId = ToggleIdSeededBy(win->DockNode->ID);
        const ImGuiTestItemInfo toggleInfo = ctx->ItemInfo(ImGuiTestRef(toggleId));
        IM_CHECK_NO_RET(toggleInfo.ID == toggleId);
        if (toggleInfo.ID != toggleId) {
            return;
        }
        // Glued to the RIGHT edge of the tab bar, i.e. immediately left of the
        // node's close X (DockNodeCalcTabBarLayout already shrank BarRect past it).
        // A trailing TabItemButton packs against the last TAB instead, which is the
        // left-aligned placement this replaced.
        IM_CHECK_NO_RET(ImFabs(toggleInfo.RectFull.Max.x - win->DockNode->TabBar->BarRect.Max.x) <= kRectEpsilon);

        ctx->ItemClick(ImGuiTestRef(toggleId));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kLogWindow); }));

        // Expanded ⇒ undocked ⇒ real title bar: the minimize half is the manual
        // button in the window itself, so the seed flips to the window id.
        ctx->ItemClick(ImGuiTestRef(ToggleIdSeededBy(win->ID)));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !FootprintCoversWorkArea(kLogWindow); }));
        IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId == 0u);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PlacementRestored(kLogWindow, before); }));
    };
}

// --- minimizing when the node you left no longer exists --------------------
// Expanding UNDOCKS the window, and undocking the last tab out of a node
// destroys that node. Replaying the dead id then docks nowhere and leaves the
// window sitting at its fullscreen rect — the "minimize does nothing" report.
// Staged directly (a real sole-tab node is not deterministic across boots) by
// pointing the saved slot at an id no node owns.
// An id no real dock node owns — the collapsed node's stand-in.
const ImGuiID kStaleNodeId = 0x5A5A5A5Au;

void RegisterStaleDockNodeRestoreFallsBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "StaleDockNodeRestoreFallsBackToFloating");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        const bool opened = OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        IM_CHECK_NO_RET(opened);
        if (!opened) {
            return;
        }
        const ImGuiWindow* win = ImGui::FindWindowByName(kLogWindow);
        IM_CHECK_NO_RET(win != nullptr);
        if (win == nullptr) {
            return;
        }
        const unsigned int id = static_cast<unsigned int>(win->ID);

        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kLogWindow); }));

        // Kill the saved node: an id no ImGuiDockNode owns, standing in for the
        // node that the undock collapsed.
        std::unordered_map<unsigned int, SmatchetWindowExpand::WindowExpandSaved>::iterator saved =
            g_ui.windowExpand.Saved.find(id);
        IM_CHECK_NO_RET(saved != g_ui.windowExpand.Saved.end());
        if (saved == g_ui.windowExpand.Saved.end()) {
            return;
        }
        saved->second.DockId = static_cast<unsigned int>(kStaleNodeId);
        // Clear the split record too, or this stops being the test it claims to be:
        // those fields still name LIVE nodes, so the restore would take RebuildDockSlot
        // and re-cut the layout (DockNodeTreeSplit re-parents the whole subtree and
        // renames settings refs) instead of reaching the float-rect terminal fallback
        // this case exists to cover — and the fresh split would outlive the cleanup
        // below, which only removes kStaleNodeId.
        saved->second.SplitParentId = 0;
        saved->second.SplitSiblingId = 0;
        saved->second.SplitDir = -1;
        saved->second.SplitRatio = 0.5f;
        IM_CHECK_NO_RET(ImGui::DockBuilderGetNode(kStaleNodeId) == nullptr);

        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        // Contract: it stops covering the screen. Where it lands (floating rect, or
        // re-docked) is the layout's call. Footprint rather than CoversWorkArea: a
        // window docked into a node ImGui invents from the dead id clears
        // CoversWorkArea (which wants undocked) while still filling the viewport.
        // This guards the branch, not a specific rescue path — SmatchetUI's
        // repairTopLevelWindow also recovers the window, just tens of frames later.
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !FootprintCoversWorkArea(kLogWindow); }));
        IM_CHECK_NO_RET(!CoversWorkArea(kLogWindow));
        IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId == 0u);

        // Cleanup: on a REGRESSED build the window ends up docked inside the node
        // ImGui invents from the staged id, and that node is then written to
        // imgui.ini — poisoning the next boot (which is a real dev's layout, since
        // the bucket-E spawn shares the user data dir). Drop it either way.
        ImGui::DockBuilderRemoveNode(kStaleNodeId);
        ctx->Yield();
        IM_CHECK_NO_RET(ImGui::DockBuilderGetNode(kStaleNodeId) == nullptr);
    };
}

// --- the main grid pane expands too, and grows a title bar while it does ----
// It is the ONE window that normally runs with ImGuiWindowFlags_NoTitleBar. Undocked
// by the expansion, that would leave the minimize half nowhere to draw and wedge the
// pane fullscreen — so the flag has to lift for the expanded frames.
void RegisterMainPaneExpandsWithTitleBar(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "MainGridPaneExpandsAndMinimizes");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        if (!WindowIsLive(kMainPane)) {
            ctx->LogInfo("SKIP: '%s' is not live in this boot — nothing to assert", kMainPane);
            return;
        }
        WindowExpandSessionGuard guard;

        const Placement before = Capture(kMainPane);
        SmatchetWindowExpand::ToggleWindow(g_ui, kMainPane);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kMainPane); }));

        const ImGuiWindow* mainWin = ImGui::FindWindowByName(kMainPane);
        IM_CHECK_NO_RET(mainWin != nullptr);
        if (mainWin == nullptr) {
            return;
        }
        IM_CHECK_NO_RET((mainWin->Flags & ImGuiWindowFlags_NoTitleBar) == 0);

        // Minimize through the real control, which only exists because of that flag flip.
        ctx->ItemClick(ImGuiTestRef(ToggleIdSeededBy(mainWin->ID)));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !FootprintCoversWorkArea(kMainPane); }));
        IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId == 0u);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PlacementRestored(kMainPane, before); }));
        // No post-restore Flags check: BeginDocked rewrites NoTitleBar off the NODE's
        // shape (set when the node has no tab bar, CLEARED when it does — imgui.cpp
        // "we need a title bar height ... but it won't be displayed"), so what this
        // code passes is unobservable once docked. The flag only has to hold for the
        // FLOATING frames, which is the check above — and PlacementRestored already
        // pins the window back into the exact node it left.
    };
}

// --- resizing the dock tree must not pop a restored window out of it --------
// Reported from manual verification: minimize a window (e.g. Views), then drag
// the splitter between two docked areas, and the restored window undocks. The
// control phase drags the same splitter BEFORE any expand, so a failure there
// says the undock predates this feature rather than following from the restore.

// Every ancestor that actually splits — each one owns a draggable splitter, and
// the report does not say WHICH border was dragged, so the case sweeps them all
// (a leaf typically sits under both a vertical and a horizontal one).
// Ids, not pointers: a drag yields whole frames, and any docking mutation in one
// of them can free a node — a cached ImGuiDockNode* would dangle. Every use
// re-resolves through DockBuilderGetNode.
void CollectSplitAncestors(const ImGuiDockNode* node, ImVector<ImGuiID>& out) {
    out.clear();
    for (const ImGuiDockNode* walk = node; walk != nullptr; walk = walk->ParentNode) {
        const ImGuiDockNode* parent = walk->ParentNode;
        if (parent != nullptr && parent->ChildNodes[0] != nullptr && parent->ChildNodes[1] != nullptr) {
            out.push_back(parent->ID);
        }
    }
}

// Position and size of both children of a split node: what a splitter grab is computed
// from. Zero-initialised and `valid == false` when the split or a child is gone.
struct SplitGeometry {
    float values[8];
    bool valid;
};

SplitGeometry ReadSplitGeometry(ImGuiID splitId) {
    SplitGeometry geometry = {};
    const ImGuiDockNode* split = ImGui::DockBuilderGetNode(splitId);
    if (split == nullptr || split->ChildNodes[0] == nullptr || split->ChildNodes[1] == nullptr) {
        return geometry;
    }
    for (int child = 0; child < 2; ++child) {
        const ImGuiDockNode* node = split->ChildNodes[child];
        geometry.values[child * 4 + 0] = node->Pos.x;
        geometry.values[child * 4 + 1] = node->Pos.y;
        geometry.values[child * 4 + 2] = node->Size.x;
        geometry.values[child * 4 + 3] = node->Size.y;
    }
    geometry.valid = true;
    return geometry;
}

bool SameSplitGeometry(const SplitGeometry& lhs, const SplitGeometry& rhs) {
    if (!lhs.valid || !rhs.valid) {
        return false;
    }
    for (int i = 0; i < 8; ++i) {
        if (ImFabs(lhs.values[i] - rhs.values[i]) > 0.01f) {
            return false;
        }
    }
    return true;
}

// Waits (bounded) until the split's layout is unchanged between two consecutive frames.
// A splitter grab is computed from the children's rects, so grabbing while a dock node is
// still being laid out (first frames after a restore or a minimize) aims at a stale gap.
bool WaitSplitSettled(ImGuiTestContext* ctx, ImGuiID splitId, int maxFrames) {
    SplitGeometry previous = ReadSplitGeometry(splitId);
    return YieldUntil(
        ctx,
        [&] {
            const SplitGeometry current = ReadSplitGeometry(splitId);
            const bool same = SameSplitGeometry(previous, current);
            previous = current;
            return same;
        },
        maxFrames);
}

float NodeSizeAlong(const ImGuiDockNode* node, ImGuiAxis axis) {
    return (axis == ImGuiAxis_X) ? node->Size.x : node->Size.y;
}

// Drags `splitId`'s splitter by `delta` pixels along its axis. False when the node
// is gone or its geometry gives nothing grabbable (degenerate / zero-sized children).
bool DragSplitter(ImGuiTestContext* ctx, ImGuiID splitId, float delta) {
    if (ImGui::DockBuilderGetNode(splitId) == nullptr) {
        return false;
    }
    // Aim at settled geometry, not at whatever frame the previous step happened to leave.
    (void)WaitSplitSettled(ctx, splitId, kSettleFrames);
    const ImGuiDockNode* split = ImGui::DockBuilderGetNode(splitId);
    if (split == nullptr) {
        return false;
    }
    const ImGuiDockNode* first = split->ChildNodes[0];
    const ImGuiDockNode* second = split->ChildNodes[1];
    if (first == nullptr || second == nullptr) {
        return false;
    }
    const ImGuiID firstId = first->ID;
    const ImGuiAxis axis = split->SplitAxis;
    if (axis != ImGuiAxis_X && axis != ImGuiAxis_Y) {
        return false;
    }
    // The splitter fills the gap the two children leave between them.
    const float firstEnd = (axis == ImGuiAxis_X) ? (first->Pos.x + first->Size.x) : (first->Pos.y + first->Size.y);
    const float secondStart = (axis == ImGuiAxis_X) ? second->Pos.x : second->Pos.y;
    const float along = (firstEnd + secondStart) * 0.5f;
    // Across the splitter: the middle of the shared span.
    const float acrossMin = (axis == ImGuiAxis_X) ? split->Pos.y : split->Pos.x;
    const float acrossSize = (axis == ImGuiAxis_X) ? split->Size.y : split->Size.x;
    if (acrossSize <= 2.0f * kRectEpsilon) {
        return false;
    }
    const float across = acrossMin + acrossSize * 0.5f;
    const ImVec2 grab = (axis == ImGuiAxis_X) ? ImVec2(along, across) : ImVec2(across, along);

    const float sizeBefore = NodeSizeAlong(first, axis);
    ctx->MouseMoveToPos(grab);
    ctx->MouseDown(0);
    // Several steps: a single jump can land outside the splitter's grab logic.
    for (int step = 1; step <= 4; ++step) {
        const float moved = delta * (static_cast<float>(step) / 4.0f);
        ctx->MouseMoveToPos((axis == ImGuiAxis_X) ? ImVec2(along + moved, across) : ImVec2(across, along + moved));
        ctx->Yield();
    }
    ctx->MouseUp(0);
    // Wait on observable state, not a frame count. The node usually already resized during
    // the stepped drag above, so this returns at once on a successful drag; it only waits
    // when the resize lags the release. A splitter that legitimately refuses to move never
    // changes, so the wait is bounded and its timeout is not an error. The settle wait that
    // follows can itself pass one frame after the release if no resize has begun; the size
    // is read after both, and a late resize would show as an unmoved drag, which the sweep
    // counts in both directions rather than asserting per drag.
    (void)YieldUntil(
        ctx,
        [&] {
            const ImGuiDockNode* node = ImGui::DockBuilderGetNode(firstId);
            return node == nullptr || ImFabs(NodeSizeAlong(node, axis) - sizeBefore) > kRectEpsilon;
        },
        kSettleFrames);
    (void)WaitSplitSettled(ctx, splitId, kSettleFrames);
    // Re-resolved: `first` may have been freed by a docking mutation during the yields.
    const ImGuiDockNode* firstAfter = ImGui::DockBuilderGetNode(firstId);
    if (firstAfter == nullptr) {
        return false;
    }
    const float sizeAfter = NodeSizeAlong(firstAfter, axis);
    // A drag that moved nothing proves nothing — say so rather than passing.
    LOG_INFO("SplitterDrag: axis=%d grab=(%.1f,%.1f) delta=%.1f size %.1f -> %.1f", static_cast<int>(axis), grab.x,
             grab.y, delta, sizeBefore, sizeAfter);
    return ImFabs(sizeAfter - sizeBefore) > kRectEpsilon;
}

// Lifts the Views first-launch gate for one scope and puts it back.
struct BackendReachableOverride {
    bool Previous;
    BackendReachableOverride() : Previous(g_ui.cfg.BackendHasBeenReachable) { g_ui.cfg.BackendHasBeenReachable = true; }
    ~BackendReachableOverride() { g_ui.cfg.BackendHasBeenReachable = Previous; }
};

// 0 when the window is absent or floating.
unsigned int CurrentDockId(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    if (win == nullptr || win->DockNode == nullptr) {
        return 0u;
    }
    return static_cast<unsigned int>(win->DockNode->ID);
}

bool StillDocked(const char* title, unsigned int dockId) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->DockNode != nullptr && static_cast<unsigned int>(win->DockNode->ID) == dockId;
}

// Docked in `dockId` and its node has a real size: the state a splitter grab needs. No
// `Active` requirement: whether a docked window outside the selected tab counts as active
// is unverified, and a wait that never holds would burn its whole bound.
bool DockLayoutReady(const char* title, unsigned int dockId) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->DockNode != nullptr && static_cast<unsigned int>(win->DockNode->ID) == dockId &&
           win->DockNode->Size.x > 0.0f && win->DockNode->Size.y > 0.0f;
}

// Drags every splitter around `title`'s node. Returns false if the window is not
// docked (nothing to prove); otherwise asserts it is still in its node after each
// drag. `phase` only names the run in the log.
bool SweepSplittersAround(ImGuiTestContext* ctx, const char* title, const char* phase, float delta) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    if (win == nullptr || win->DockNode == nullptr) {
        LOG_WARN("SplitterDrag[%s]: '%s' is not docked in this boot — nothing to resize", phase, title);
        return false;
    }
    const unsigned int dockId = static_cast<unsigned int>(win->DockNode->ID);
    ImVector<ImGuiID> splits;
    CollectSplitAncestors(win->DockNode, splits);
    if (splits.empty()) {
        LOG_WARN("SplitterDrag[%s]: '%s' sits in an unsplit dock tree", phase, title);
        return false;
    }
    bool anyMoved = false;
    for (int i = 0; i < splits.Size; ++i) {
        const bool moved = DragSplitter(ctx, splits[i], delta);
        const bool docked = StillDocked(title, dockId);
        LOG_INFO("SplitterDrag[%s]: '%s' node=%08X split=%08X moved=%d docked=%d", phase, title, dockId,
                 static_cast<unsigned int>(splits[i]), moved ? 1 : 0, docked ? 1 : 0);
        IM_CHECK_NO_RET(docked);
        // Put it back so the next drag starts from the same layout. Not asserted — the
        // forward drag may have pushed a sibling to its minimum, which legitimately
        // refuses the reverse. Logged so a silently un-restored layout is diagnosable
        // when a later phase in this sweep starts from an unexpected geometry.
        const bool movedBack = DragSplitter(ctx, splits[i], -delta);
        // Either direction proves the grab landed: a splitter parked at a child's minimum
        // (a profile or layout this boot inherited) refuses `delta` but takes `-delta`, and
        // that must not read as "every grab missed".
        anyMoved = anyMoved || moved || movedBack;
        if (moved != movedBack) {
            // moved && !movedBack: the restore was refused. !moved && movedBack: the forward
            // drag was refused and the "restore" displaced the splitter by -delta instead.
            // Either way the layout no longer matches where this split started.
            LOG_WARN("SplitterDrag[%s]: '%s' split=%08X forward moved=%d, restore moved=%d — later phases start "
                     "from a drifted layout",
                     phase, title, static_cast<unsigned int>(splits[i]), moved ? 1 : 0, movedBack ? 1 : 0);
        }
        IM_CHECK_NO_RET(StillDocked(title, dockId));
    }
    // Asserted, not merely logged: if every grab point missed its splitter (geometry
    // drift, a DockingSeparatorSize change, a node laid out at 0x0), each drag is a
    // no-op, `docked` is trivially true, and the sweep goes green having resized
    // nothing. An individual splitter may legitimately refuse to move (already at a
    // child's minimum), so the bar is at least one real movement per sweep.
    IM_CHECK_NO_RET(anyMoved);
    return true;
}

// One window: sweep the splitters, expand, minimize, sweep again.
// `splitTreeRequired` makes the control phase an assertion rather than a skip — the
// id check below is the ONLY coverage of the bug this feature fixes, so at least one
// subject must be a deterministic split-tree resident (Log, in a throwaway test home).
// Without it a boot that brings every window up floating passes with zero assertions.
void RunSplitterCase(ImGuiTestContext* ctx, const char* title, bool splitTreeRequired) {
    const bool swept = SweepSplittersAround(ctx, title, "control", -24.0f);
    if (splitTreeRequired) {
        IM_CHECK_NO_RET(swept);
    }
    const unsigned int dockBefore = CurrentDockId(title);
    SmatchetWindowExpand::ToggleWindow(g_ui, title);
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(title); }));
    SmatchetWindowExpand::ToggleWindow(g_ui, title);
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !FootprintCoversWorkArea(title); }));
    // Wait for the restored window to be back in a laid-out node rather than a frame count;
    // the node-id check below reports a window that never returns.
    (void)YieldUntil(ctx, [&] { return dockBefore == 0u || DockLayoutReady(title, dockBefore); }, 120);
    // Same NODE, not merely the same place. Rebuilding an equivalent slot mints a
    // fresh auto-generated id (DockBuilderSplitNode returns a child id, never the
    // caller's), which leaves the canonical layout constant dead for every other
    // window that replays it — those then dock into nothing and float on a
    // remembered rect. Expanding must preserve the id, not re-cut the layout.
    const unsigned int dockAfter = CurrentDockId(title);
    LOG_INFO("SplitterDrag[node-id]: '%s' before=%08X after=%08X", title, dockBefore, dockAfter);
    IM_CHECK_NO_RET(dockAfter == dockBefore);
    if (swept) {
        // The control phase proved this window sits in a split tree, so a post-minimize
        // sweep that finds no splitter is the bug itself (restored as a float parked on
        // the old rect), not a layout this boot cannot exercise — fail rather than warn.
        IM_CHECK_NO_RET(SweepSplittersAround(ctx, title, "post-minimize", -24.0f));
    }
}

void RegisterSplitterDragAfterMinimizeKeepsDocking(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "SplitterDragAfterMinimizeKeepsDocking");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        IM_CHECK_NO_RET(OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow));
        RunSplitterCase(ctx, kLogWindow, /*splitTreeRequired=*/true);

        // Views hides behind a first-launch gate (no backend has ever been
        // reachable in a throwaway test home), so lift it for this test only.
        // RAII, so an early exit added later cannot leak the override into siblings.
        BackendReachableOverride reachable;
        const bool viewsOpen = OpenWindow(ctx, &UiDrawSession::showViewsDashboard,
                                          &UiDrawSession::requestViewsDashboardFocus, kViewsWindow);
        if (viewsOpen) {
            RunSplitterCase(ctx, kViewsWindow, /*splitTreeRequired=*/false);
        } else {
            LOG_WARN("SplitterDrag: '%s' did not come up in this boot", kViewsWindow);
        }
    };
}

// --- a tool window the user floated goes back to its slot -------------------
// The MCP Server and Scripting windows re-arm their redock while they float, so undocking one from the
// bottom panel lasts only until the mouse is released.
#if defined(SMATCHET_WITH_MCP) || defined(SMATCHET_WITH_LUA_AUTOMATION)
void CheckFloatedWindowReturnsToBottomPanel(ImGuiTestContext* ctx, bool UiDrawSession::* openFlag,
                                            bool UiDrawSession::* focusFlag, const char* title, const char* layoutKey) {
    const bool wasOpen = g_ui.*openFlag;
    const bool opened = OpenWindow(ctx, openFlag, focusFlag, title);
    IM_CHECK_NO_RET(opened);
    if (opened) {
        ImGuiWindow* win = ImGui::FindWindowByName(title);
        const auto inBottomPanel = [win] {
            return win->DockNode != nullptr &&
                   SmatchetDockNodeIds::DockNodeIsWithinSlot(win->DockNode->ID, SmatchetDockNodeIds::kBottomPanel);
        };
        IM_CHECK_NO_RET(YieldUntil(ctx, inBottomPanel));

        ImGui::DockContextQueueUndockWindow(ImGui::GetCurrentContext(), win);
        IM_CHECK_NO_RET(YieldUntil(ctx, [win] { return win->DockNode == nullptr; }, kSettleFrames));
        IM_CHECK_NO_RET(YieldUntil(ctx, inBottomPanel, kSettleFrames));
        // The request that brought it back is spent, or it would keep forcing the slot.
        IM_CHECK_NO_RET(
            YieldUntil(ctx, [layoutKey] { return g_ui.pendingReDockWindows.count(layoutKey) == 0; }, kSettleFrames));
    }
    g_ui.*openFlag = wasOpen;
    ctx->Yield(2);
}

void RegisterFloatedToolWindowReturns(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "FloatedToolWindowReturnsToBottomPanel");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
#if defined(SMATCHET_WITH_MCP)
        CheckFloatedWindowReturnsToBottomPanel(ctx, &UiDrawSession::showMcpServerWindow,
                                               &UiDrawSession::requestMcpServerFocus, "MCP Server", "mcp");
#endif
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        CheckFloatedWindowReturnsToBottomPanel(ctx, &UiDrawSession::showLuaAutomationWindow,
                                               &UiDrawSession::requestLuaAutomationFocus, "Scripting", "scripting");
#endif
    };
}
#endif

// --- every dockable window is wired, not just the ones we happened to try ---
// The Scripting window was the one registered dock-slot window that never called
// BeginWindow/DrawToggle, so its node queued NO button while Scripting was the
// selected tab — only the selected tab's Begin returns true, so the whole bottom
// panel looked like it had lost the control ("the first tab doesn't have the
// expand icon"). Switching tabs made it reappear, which is what made it read as a
// first-tab bug rather than a missing call site.
// Guarded whole: the window itself only exists in a Lua-ON build (LuaConsolePlugin.cpp
// isn't compiled otherwise), and the g_ui flags this case drives are declared inside the
// same #if in SmatchetUiSession.h — so an unguarded body would fail to compile the ENTIRE
// bucket-E suite under -DSMATCHET_WITH_LUA_AUTOMATION=OFF, not just this case.
#if defined(SMATCHET_WITH_LUA_AUTOMATION)

const char* const kScriptingWindow = "Scripting";

void RegisterScriptingWindowHasToggle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "ScriptingWindowContributesTabBarToggle");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;

        const bool opened = OpenWindow(ctx, &UiDrawSession::showLuaAutomationWindow,
                                       &UiDrawSession::requestLuaAutomationFocus, kScriptingWindow);
        IM_CHECK_NO_RET(opened);
        if (!opened) {
            return;
        }
        // Docked is the CONTRACT, not an accident: SmatchetDockNodeIds.cpp kEntries pins
        // {"scripting", kBottomPanel}. Skipping here instead of asserting would make a
        // future layout change that floats Scripting silently disarm the only automated
        // coverage of this bug — and a floating Scripting is itself a no-tab-bar-toggle
        // state, i.e. adjacent to the very regression being guarded.
        const ImGuiWindow* win = ImGui::FindWindowByName(kScriptingWindow);
        IM_CHECK_NO_RET(win != nullptr && win->DockNode != nullptr);
        if (win == nullptr || win->DockNode == nullptr) {
            return;
        }
        // Being open is not being SELECTED: SetNextWindowFocus cannot raise a docked tab
        // (imgui#2304), and only the selected tab's Begin returns true, so an unselected
        // Scripting would bail in DrawToggle on SkipItems and fail this case on layout
        // rather than on regression. Drive the selection explicitly, then assert it.
        // Re-armed every frame like OpenWindow's focus request: selectDockedTab silently
        // no-ops while the node has no TabBar yet, so a single call can be dropped.
        const bool selected = YieldUntil(ctx, [&] {
            SmatchetUI::selectDockedTab(kScriptingWindow);
            return win->DockNode != nullptr && win->DockNode->TabBar != nullptr &&
                   win->DockNode->TabBar->SelectedTabId == win->TabId;
        });
        IM_CHECK_NO_RET(selected);
        if (!selected) {
            return;
        }
        const ImGuiID toggleId = ToggleIdSeededBy(win->DockNode->ID);
        const ImGuiTestItemInfo toggleInfo = ctx->ItemInfo(ImGuiTestRef(toggleId));
        IM_CHECK_NO_RET(toggleInfo.ID == toggleId);
        if (toggleInfo.ID != toggleId) {
            // Clicking a missing item aborts the whole suite mid-run; a clean check-fail
            // is the useful signal.
            return;
        }

        // The id above is NODE-seeded, so on its own it only proves *some* window on the
        // bottom node queued a button. The round trip is the attribution: the click has
        // to expand SCRIPTING and restore SCRIPTING, which is only true if Scripting is
        // the window that registered the placement behind that button.
        const Placement before = Capture(kScriptingWindow);
        IM_CHECK_NO_RET(before.dockId != 0u);
        ctx->ItemClick(ImGuiTestRef(toggleId));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kScriptingWindow); }));
        ctx->ItemClick(ImGuiTestRef(ToggleIdSeededBy(win->ID)));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PlacementRestored(kScriptingWindow, before); }));
    };
}

#endif // SMATCHET_WITH_LUA_AUTOMATION

// --- a FULL tab bar still leaves the toggle clickable ---------------------
// ReserveTabBarSlot submits a trailing spacing item so the central tabs, hit boxes
// included, stop short of the toggle (ImGui::TabItemSpacing, an internal API). Only a
// bar with more tabs than room can show that reservation regressing: with space to
// spare no tab ever reaches the toggle.
const int kFillerCount = 16;
ImGuiID g_fillerNode = 0;

// Runs at the end of the frame: a window docked before the app has submitted its dockspace is undocked at once, and a
// test's GuiFunc runs that early.
void DrawFillerTabs(ImGuiContext* /*ctx*/, ImGuiContextHook* /*hook*/) {
    for (int i = 0; i < kFillerCount; ++i) {
        char name[64];
        std::snprintf(name, sizeof(name), "Window expand filler tab %02d", i);
        ImGui::SetNextWindowDockID(g_fillerNode, ImGuiCond_Always);
        ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::End();
    }
}

void RegisterFullTabBarToggleClick(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "FullTabBarLeavesTheToggleClickable");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        WindowExpandSessionGuard guard;
        const bool opened = OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow);
        const ImGuiWindow* win = ImGui::FindWindowByName(kLogWindow);
        const bool docked = opened && win != nullptr && win->DockNode != nullptr;
        IM_CHECK_NO_RET(docked); // the default layout docks Log in the bottom panel
        if (!docked) {
            return;
        }

        g_fillerNode = win->DockNode->ID;
        ImGuiContextHook hook;
        hook.Type = ImGuiContextHookType_EndFramePre;
        hook.Callback = DrawFillerTabs;
        const ImGuiID hookId = ImGui::AddContextHook(GImGui, &hook);
        const bool full = YieldUntil(ctx, [&] {
            SmatchetUI::selectDockedTab(kLogWindow);
            const ImGuiTabBar* bar = (win->DockNode != nullptr) ? win->DockNode->TabBar : nullptr;
            return bar != nullptr && bar->Tabs.Size > kFillerCount && bar->SelectedTabId == win->TabId &&
                   bar->WidthAllTabsIdeal > bar->BarRect.GetWidth();
        });
        IM_CHECK_NO_RET(full);
        ctx->Yield(3); // let the bar lay out with the selection settled
        if (full && win->DockNode != nullptr && win->DockNode->TabBar != nullptr) {
            const ImGuiID toggleId = ToggleIdSeededBy(win->DockNode->ID);
            const ImGuiTestItemInfo toggle = ctx->ItemInfo(ImGuiTestRef(toggleId));
            IM_CHECK_NO_RET(toggle.ID == toggleId);
            // Tabs are clipped, for drawing and for hits, at ScrollingRectMaxX.
            IM_CHECK_NO_RET(win->DockNode->TabBar->ScrollingRectMaxX <= toggle.RectFull.Min.x + kRectEpsilon);
            if (toggle.ID == toggleId) {
                // The left edge is where an overlapping tab would take the click.
                ctx->MouseMoveToPos(ImVec2(toggle.RectFull.Min.x + 2.0f, toggle.RectFull.GetCenter().y));
                ctx->Yield();
                IM_CHECK_NO_RET(GImGui->HoveredId == toggleId);
                IM_CHECK_NO_RET(win->DockNode->TabBar->SelectedTabId == win->TabId);
                ctx->MouseClick(0);
                IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(kLogWindow); }, 60));
                IM_CHECK_NO_RET(g_ui.windowExpand.ExpandedId == static_cast<unsigned int>(win->ID));
            }
        }
        ImGui::RemoveContextHook(GImGui, hookId);
        ctx->Yield(3);
    };
}

#if defined(SMATCHET_WITH_MCP) || defined(SMATCHET_WITH_AI)
// --- an expanded window does not ask to be docked again --------------------
// MCP Server and the assistant each carry their own "floating means broken, dock me
// again" latch. Expanding undocks on purpose, so both must stay quiet until minimized.
void CheckExpandDoesNotArmRedock(ImGuiTestContext* ctx, const char* title, bool UiDrawSession::* openFlag,
                                 bool UiDrawSession::* focusFlag, bool (*redockAsked)()) {
    WindowExpandSessionGuard guard;
    const bool wasOpen = g_ui.*openFlag;
    const bool opened = OpenWindow(ctx, openFlag, focusFlag, title);
    IM_CHECK_NO_RET(opened);
    // A first open can take a few frames to land in its node.
    const bool docked = opened && YieldUntil(ctx, [&] { return Capture(title).dockId != 0u; }, 60);
    IM_CHECK_NO_RET(docked);
    if (docked) {
        const Placement before = Capture(title);
        SmatchetWindowExpand::ToggleWindow(g_ui, title);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return CoversWorkArea(title); }));
        redockAsked(); // the assistant's probe starts watching here
        for (int i = 0; i < kSettleFrames; ++i) {
            ctx->Yield();
            // An armed latch is consumed by the next prepare pass, so look every frame.
            IM_CHECK_NO_RET(!redockAsked());
            IM_CHECK_NO_RET(CoversWorkArea(title));
        }
        SmatchetWindowExpand::ToggleWindow(g_ui, title);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return PlacementRestored(title, before); }));
    }
    g_ui.*openFlag = wasOpen;
}
#endif

#if defined(SMATCHET_WITH_MCP)
void RegisterMcpExpandDoesNotArmRedock(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "McpServerExpandDoesNotArmTheRedock");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) != nullptr) {
            CheckExpandDoesNotArmRedock(ctx, "MCP Server", &UiDrawSession::showMcpServerWindow,
                                        &UiDrawSession::requestMcpServerFocus,
                                        [] { return g_ui.pendingReDockWindows.count("mcp") != 0; });
        }
    };
}
#endif

#if defined(SMATCHET_WITH_AI)
void RegisterAssistantExpandDoesNotArmRedock(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WindowExpand", "AssistantExpandDoesNotArmTheRedock");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (BootedAppOrSkip(ctx) != nullptr) {
            // Its latch is file-static and the fullscreen pin hides the dock write it causes, but that write also
            // records which side the panel went to: -1 when it is the preferred one. So hold another valid value.
            // (It writes 0, the value held, only when the secondary side is preferred and missing.)
            const int fallbackBefore = g_ui.assistantSideFallback;
            const bool secondaryBefore = g_ui.cfg.AssistantPanelOnSecondarySide;
            g_ui.cfg.AssistantPanelOnSecondarySide = false;
            CheckExpandDoesNotArmRedock(ctx, "Smatchet Assistant", &UiDrawSession::assistantPanelOpen,
                                        &UiDrawSession::requestAssistantFocus, [] {
                                            const bool asked = g_ui.assistantSideFallback != 0;
                                            g_ui.assistantSideFallback = 0;
                                            return asked;
                                        });
            g_ui.cfg.AssistantPanelOnSecondarySide = secondaryBefore;
            g_ui.assistantSideFallback = fallbackBefore;
        }
    };
}
#endif

// --- what the app writes at exit: quit, relaunch, look -----------------------
// The only two cases that span two launches. scripts/dev/test-ui-window-relaunch.sh runs one,
// waits for the app to exit, and runs the other on the same profile, so the second reads the
// imgui.ini the first wrote. SMATCHET_UITEST_RELAUNCH_STEP says which launch this is; without
// it both skip, because in one process they would prove nothing.
bool IsRelaunchStep(ImGuiTestContext* ctx, const char* step) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* v = std::getenv("SMATCHET_UITEST_RELAUNCH_STEP");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (v != nullptr && std::strcmp(v, step) == 0) {
        return true;
    }
    ctx->LogInfo("SKIP: SMATCHET_UITEST_RELAUNCH_STEP is not '%s' — run scripts/dev/test-ui-window-relaunch.sh", step);
    return false;
}

// The home the user chose for Log: the central node, not its default bottom panel. Losing the
// placement at exit would bring it back in the bottom panel.
const ImGuiID kChosenHome = SmatchetDockNodeIds::kCentralNode;

void RegisterRelaunchQuitWhileExpanded(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "RelaunchLayout", "RelaunchQuit_LeavesLogExpanded");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!IsRelaunchStep(ctx, "quit") || BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        // No session guard: this launch must exit with the window still expanded.
        IM_CHECK(OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow));
        // From here only the exit may write imgui.ini. The rate alone does not stop a save the boot already armed: that
        // one would land with Log docked and pass for the exit's.
        ImGui::GetIO().IniSavingRate = 3600.0f;
        GImGui->SettingsDirtyTimer = 0.0f;
        ImGui::DockBuilderDockWindow(kLogWindow, kChosenHome);
        IM_CHECK(YieldUntil(ctx, [] { return Capture(kLogWindow).dockId == kChosenHome; }));
        SmatchetWindowExpand::ToggleWindow(g_ui, kLogWindow);
        IM_CHECK(YieldUntil(ctx, [] { return CoversWorkArea(kLogWindow); }));
    };
}

void RegisterRelaunchRestoresHome(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "RelaunchLayout", "RelaunchBoot_LogIsBackInItsChosenNode");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!IsRelaunchStep(ctx, "relaunch") || BootedAppOrSkip(ctx) == nullptr) {
            return;
        }
        IM_CHECK(OpenWindow(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, kLogWindow));
        ctx->Yield(kSettleFrames); // the re-dock repair pass gets its chance to move it
        IM_CHECK(!CoversWorkArea(kLogWindow));
        IM_CHECK_EQ(Capture(kLogWindow).dockId, static_cast<unsigned int>(kChosenHome));
    };
}

} // namespace

extern "C" void SmatchetRegisterWindowExpandTests(ImGuiTestEngine* engine) {
    // Order is load-bearing: the splitter-drag case must run against a boot whose
    // layout no earlier case has mutated, so it stays first. New cases append.
    RegisterSplitterDragAfterMinimizeKeepsDocking(engine);
    RegisterExpandThenMinimize(engine);
    RegisterSecondExpandMinimizesFirst(engine);
    RegisterClosedWhileExpandedSelfHeals(engine);
    RegisterTitleBarToggleClickMinimizes(engine);
    RegisterTabBarToggleClickRoundTrips(engine);
    RegisterStaleDockNodeRestoreFallsBack(engine);
    RegisterMainPaneExpandsWithTitleBar(engine);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    RegisterScriptingWindowHasToggle(engine);
#endif
#if defined(SMATCHET_WITH_MCP) || defined(SMATCHET_WITH_LUA_AUTOMATION)
    RegisterFloatedToolWindowReturns(engine);
#endif
    RegisterRelaunchQuitWhileExpanded(engine);
    RegisterRelaunchRestoresHome(engine);
    RegisterFullTabBarToggleClick(engine);
#if defined(SMATCHET_WITH_MCP)
    RegisterMcpExpandDoesNotArmRedock(engine);
#endif
#if defined(SMATCHET_WITH_AI)
    RegisterAssistantExpandDoesNotArmRedock(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS
