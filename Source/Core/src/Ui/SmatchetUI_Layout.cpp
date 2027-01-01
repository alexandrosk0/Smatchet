#include "SmatchetUI_Internal.h"

class AppController; // fan-in Phase 6: this TU only names AppController& in signatures / pass-throughs — fwd-decl
                     // suffices
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Logger.h"
#include "SmatchetDockNodeIds.h"
#include "SmatchetGridPaneWindows.h"
#include "SmatchetGridUiSupport.h" // StashUnsentGridFieldEditsForShutdown
#include "SmatchetLayoutUndo.h"
#include "SmatchetToast.h"
#include "SmatchetWindowExpand.h"
#include "Ui/SmatchetCjkFonts.h"
#include "Ui/SmatchetQuickCreateIssueUi.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <future>
#include <memory>
#include <utility>

#include <nlohmann/json.hpp>

namespace {

struct LayoutRect {
    ImVec2 Pos;
    ImVec2 Size;
};

float ClampFloat(float v, float lo, float hi) { return (std::max)(lo, (std::min)(v, hi)); }

LayoutRect DefaultLayoutRectFor(const char* key, float defaultW, float defaultH) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 workPos = vp ? vp->WorkPos : ImVec2(0.0f, 0.0f);
    const ImVec2 workSize = vp ? vp->WorkSize : ImGui::GetIO().DisplaySize;
    const float w = (std::max)(320.0f, workSize.x);
    const float h = (std::max)(240.0f, workSize.y);

    auto centered = [&](float rw, float rh) {
        rw = ClampFloat(rw, 320.0f, w * 0.92f);
        rh = ClampFloat(rh, 240.0f, h * 0.88f);
        return LayoutRect{ImVec2(workPos.x + (w - rw) * 0.5f, workPos.y + (h - rh) * 0.5f), ImVec2(rw, rh)};
    };

    const float sideW = ClampFloat(w * 0.13f, 250.0f, 360.0f);
    const float mainW = (std::max)(420.0f, w - sideW);
    const float prefsH = g_ui.showPreferences ? ClampFloat(h * 0.36f, 300.0f, 470.0f) : 0.0f;
    const float activeH = (std::max)(300.0f, h - prefsH);

    if (std::strcmp(key, "active") == 0) {
        return LayoutRect{workPos, ImVec2(mainW, activeH)};
    }
    if (std::strcmp(key, "views") == 0) {
        return LayoutRect{ImVec2(workPos.x + w - sideW, workPos.y), ImVec2(sideW, h)};
    }
    if (std::strcmp(key, "preferences") == 0) {
        return LayoutRect{ImVec2(workPos.x, workPos.y + activeH), ImVec2(mainW, prefsH)};
    }
    if (std::strcmp(key, "log") == 0) {
        const float logH = ClampFloat(h * 0.34f, 260.0f, 420.0f);
        return LayoutRect{ImVec2(workPos.x, workPos.y + h - logH), ImVec2(w, logH)};
    }
    if (std::strcmp(key, "scripting") == 0 || std::strcmp(key, "mcp") == 0) {
        const float utilityPanelW = ClampFloat(defaultW, 420.0f, (std::min)(720.0f, w * 0.46f));
        const float sideH = ClampFloat(defaultH, 420.0f, h * 0.88f);
        return LayoutRect{ImVec2(workPos.x + w - utilityPanelW - 24.0f, workPos.y + 48.0f),
                          ImVec2(utilityPanelW, sideH)};
    }
    return centered(defaultW, defaultH);
}

bool WindowNeedsRepair(const ImVec2& pos, const ImVec2& size, float minW, float minH) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) {
        return false;
    }
    const ImVec2 workMin = vp->WorkPos;
    const ImVec2 workMax(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y);
    if (size.x < minW || size.y < minH) {
        return true;
    }
    if (pos.x > workMax.x - 96.0f || pos.y > workMax.y - 72.0f) {
        return true;
    }
    return pos.x + size.x < workMin.x + 96.0f || pos.y + size.y < workMin.y + 72.0f;
}

} // namespace

namespace smatchet {
namespace ui_detail {

// Persist the open/closed state of all UI windows to configuration with deferred write semantics.
void PersistWindowOpenPreferences(UiDrawSession& d) {
    bool changed = false;
    auto setBool = [&changed](bool& dst, bool src) {
        if (dst != src) {
            dst = src;
            changed = true;
        }
    };
    setBool(d.cfg.ShowPreferencesWindow, d.showPreferences);
    setBool(d.cfg.ShowViewsDashboardWindow, d.showViewsDashboard);
    setBool(d.cfg.ShowPerformanceWindow, d.showPerformance);
    setBool(d.cfg.ShowLogWindow, d.showLogWindow);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    setBool(d.cfg.ShowLuaAutomationWindow, d.showLuaAutomationWindow);
#endif
#if defined(SMATCHET_WITH_MCP)
    setBool(d.cfg.ShowMcpServerWindow, d.showMcpServerWindow);
#endif
    if (changed) {
        // Pillar 2 (#2145) + the clobber-ordering rule: this runs on the per-frame draw path
        // (drawEndOfFramePersistence), so it is both a frame-thread write and a co-frame writer
        // against the enqueues added for #2145. A synchronous Save here could land BEFORE the
        // worker drains an older `d.cfg` snapshot queued earlier in the same frame (the worker
        // wakes into GetConfigRmwMutexRef and writes as soon as this Save releases it), reverting
        // these window flags on disk. Both writers use the coalescing slot instead, so the newest
        // snapshot — always a superset, since every one is taken from this same `d.cfg` — wins.
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    }
}

} // namespace ui_detail
} // namespace smatchet

void SmatchetUI::prepareTopLevelWindow(UiDrawSession& d, const char* layoutKey, float defaultW, float defaultH,
                                       bool requestFocus) {
    // Re-force the redock EVERY frame while the reset is settling (as SmatchetToolWindowLayout
    // does). Consuming the arm once, on the reset frame, is not enough: that frame the freshly
    // LoadIni'd dock nodes are not yet marked LastFrameAlive (DockSpaceOverViewport already
    // walked the OLD tree this frame), so BeginDocked's liveness guard (imgui.cpp ~21208)
    // silently undocks the window. The node only becomes alive next frame; without a re-force
    // the window stays floating, masked by repairTopLevelWindow's fallback-rect snap. Nor does
    // repair's re-insert cover it: a window whose Begin() returns false (collapsed / unselected
    // bottom-panel tab) never runs repair, so its arm is never re-inserted after the consume.
    const bool needsForce = d.pendingReDockWindows.count(layoutKey) > 0 || d.layoutForceDefaultsFrames > 0;
    if (SmatchetDockNodeIds::DockNextWindow(SmatchetDockNodeIds::DefaultDockSlotForLayoutKey(layoutKey), needsForce)) {
        d.pendingReDockWindows.erase(layoutKey);
    }
    ImGui::SetNextWindowSize(ImVec2(defaultW, defaultH), ImGuiCond_FirstUseEver);
    if (requestFocus) {
        ImGui::SetNextWindowFocus();
    }
}

bool SmatchetUI::selectDockedTab(const char* windowName) {
    // ImGui::SetNextWindowFocus() does not select a docked tab itself: FocusWindow()'s
    // "select in dock node" lines are commented out upstream (imgui.cpp, issue #2304).
    // DockNodeUpdateTabBar copies the nav focus to the tab bar on a later frame, but on
    // the frame the tab bar is CREATED the node's own selection wins (node->SelectedTabId
    // if it resolves, else the last-added tab), which is how a window sharing a node with
    // a sibling could come up behind it. Write the selection explicitly instead.
    // Callers pass the SOURCE title they hand to Begin(); the real ImGui window name is
    // the localized one (SmatchetLocalizedImGui::Begin runs the same transform), so a raw
    // lookup on the English literal would miss in every non-English locale.
    ImGuiWindow* window = ImGui::FindWindowByName(SmatchetLocalization::WindowTitleFromSource(windowName));
    if (window == nullptr) {
        // The window has never run its Begin, so ImGui has not created it yet — this
        // call cannot do anything and the caller's focus request must survive to be
        // retried next frame (it is the FIRST-EVER open that needs the tab raised most).
        return false;
    }
    if (window->DockNode == nullptr || window->DockNode->TabBar == nullptr) {
        // Floating, or docked on a frame whose node has no tab bar — SetNextWindowFocus
        // suffices, so the request counts as serviced and the caller stops retrying.
        return true;
    }
    window->DockNode->TabBar->NextSelectedTabId = window->TabId;
    // Selecting the tab is not enough: the node's tab-bar chrome renders in the
    // UNFOCUSED palette (ImGuiCol_TabDimmed*) unless a window inside the node holds
    // nav focus. SetNextWindowFocus() cannot supply that either — it is consumed by
    // the docked child's Begin(), which runs AFTER DockNodeUpdateTabBar has already
    // picked this frame's colours. Focus the window directly so the node is focused
    // from the next frame on (the request is re-armed every warm-up frame).
    ImGui::FocusWindow(window);
    return true;
}

// selectDockedTab for the window that is CURRENTLY between Begin/End — same mechanism, no
// name lookup. A freshly created grid pane cannot use the by-name variant: its window name
// carries a "###GridPane:<id>" settings id that the localization transform in
// WindowTitleFromSource is not meant to see, and the window is right here on the stack anyway.
void SmatchetUI::selectCurrentDockedTab() {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window == nullptr || window->DockNode == nullptr || window->DockNode->TabBar == nullptr) {
        // Floating, or docked on a frame where the node's tab bar does not exist yet — the
        // caller re-tries for a few frames, so a miss here is not terminal.
        return;
    }
    window->DockNode->TabBar->NextSelectedTabId = window->TabId;
    // Selection alone leaves the node's chrome in the unfocused palette (see selectDockedTab).
    ImGui::FocusWindow(window);
}

void SmatchetUI::repairTopLevelWindow(UiDrawSession& d, const char* layoutKey, float minW, float minH) {
    if (ImGui::IsWindowDocked()) {
        return;
    }
    if (SmatchetWindowExpand::IsCurrentWindowExpanded(d)) {
        // An expanded window is deliberately undocked and deliberately fills the work
        // area; both the re-dock arm and the fallback-rect snap below would fight the
        // per-frame fullscreen pin in SmatchetWindowExpand::BeginWindow.
        return;
    }
    // Window is floating — schedule force-dock on next frame if it has a LIVE registered slot.
    // Arming against a dead node would return early forever and leave the off-screen/degenerate
    // rect repair below unreachable, while prepareTopLevelWindow declines to act on the arm:
    // the window would sit floating at a broken rect with nothing left to fix it.
    const ImGuiID slot =
        SmatchetDockNodeIds::EnsureDockSlotAlive(SmatchetDockNodeIds::DefaultDockSlotForLayoutKey(layoutKey));
    if (slot != 0 && !ImGui::IsMouseDown(0) && !ImGui::IsMouseReleased(0)) {
        d.pendingReDockWindows.insert(layoutKey);
        return;
    }

    const ImVec2 pos = ImGui::GetWindowPos();
    ImVec2 size = ImGui::GetWindowSize();
    if (!WindowNeedsRepair(pos, size, minW, minH) && d.layoutForceDefaultsFrames <= 0) {
        return;
    }

    const LayoutRect fallback = DefaultLayoutRectFor(layoutKey, minW, minH);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (!vp) {
        ImGui::SetWindowPos(fallback.Pos, ImGuiCond_Always);
        ImGui::SetWindowSize(fallback.Size, ImGuiCond_Always);
        return;
    }

    size.x = ClampFloat((std::max)(size.x, minW), minW, (std::max)(minW, vp->WorkSize.x * 0.96f));
    size.y = ClampFloat((std::max)(size.y, minH), minH, (std::max)(minH, vp->WorkSize.y * 0.94f));
    ImVec2 nextPos = pos;
    if (WindowNeedsRepair(pos, size, minW, minH) || d.layoutForceDefaultsFrames > 0) {
        nextPos = fallback.Pos;
        size = fallback.Size;
    }

    const ImVec2 workMin = vp->WorkPos;
    const ImVec2 workMax(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y);
    nextPos.x = ClampFloat(nextPos.x, workMin.x, (std::max)(workMin.x, workMax.x - size.x));
    nextPos.y = ClampFloat(nextPos.y, workMin.y, (std::max)(workMin.y, workMax.y - size.y));
    ImGui::SetWindowPos(nextPos, ImGuiCond_Always);
    ImGui::SetWindowSize(size, ImGuiCond_Always);
}

void SmatchetUI::resetWindowLayoutToDefault(UiDrawSession& d) {
    // Delegates to the free function (single source of truth). The reset body touches only
    // `d` + globals, never `this`, so this member exists purely for callers holding a
    // SmatchetUI*. Keep the two in lock-step by forwarding rather than copying.
    SmatchetUI_ResetLayoutToDefault(d);
}

void SmatchetUI_ResetLayoutToDefault(UiDrawSession& d) {
    // Reset is always requested MID-FRAME — from the menu bar draw (SmatchetUI_MainMenu.cpp)
    // or from a command handler draining on the UI thread (BuiltinCommands_Debug.cpp), both of
    // which run before drawSecondaryWindows / drawEndOfFramePersistence in the frame. Doing the
    // heavy dock work inline corrupts the LIVE dock tree: a mid-frame LoadIniSettingsFromMemory
    // queues the node-tree rebuild for the NEXT NewFrame, but the same-frame force-redock then
    // runs against the stale/half-loaded tree and orphans nodes 0x02/0x04/0x08 (empirically
    // reproduced — Smatchet-31412.log). So only LATCH here; drawEndOfFramePersistence drains the
    // latch via SmatchetUI_ApplyDeferredLayoutReset at end-of-frame, the timing that rebuilds the
    // correct nested tree (Smatchet-50156.log). Keep this the single mid-frame entry point.
    d.pendingLayoutReset = true;
}

// The panel or side-bar move whose menu item asked for the reset.
static void ApplyLayoutResetAction(UiDrawSession& d) {
    switch (d.pendingLayoutResetAction) {
    case PendingLayoutResetAction::PanelBottom:
        d.cfg.PanelDockSide = TrackerConfig::PanelPosition::Bottom;
        break;
    case PendingLayoutResetAction::PanelRight:
        d.cfg.PanelDockSide = TrackerConfig::PanelPosition::Right;
        break;
    case PendingLayoutResetAction::SwapPrimarySideBar:
        d.cfg.PrimarySideBarOnRight = !d.cfg.PrimarySideBarOnRight;
        break;
    case PendingLayoutResetAction::None:
    default:
        break; // a plain reset
    }
    d.pendingLayoutResetAction = PendingLayoutResetAction::None;
}

static void PushLayoutResetUndoToast(UiDrawSession& d, std::shared_ptr<const smatchet::ui::LayoutSnapshot> before) {
    UiDrawSession* const dp = &d; // the app's one session object
    SmatchetToastManager::Instance().PushUndoable(
        SmatchetLocalization::T("toast.layout_reset", "Layout reset"),
        SmatchetLocalization::T("toast.layout_reset_body", "Undo brings your window arrangement back."), 8000,
        [dp, before]() { dp->pendingLayoutRestore = before; }, nullptr);
}

void SmatchetUI_ApplyDeferredLayoutReset(UiDrawSession& d) {
    if (d.pendingLayoutRestore) { // the Undo of an earlier reset, clicked this frame
        const std::shared_ptr<const smatchet::ui::LayoutSnapshot> before = std::move(d.pendingLayoutRestore);
        d.pendingLayoutRestore.reset();
        if (!smatchet::ui::RestoreLayout(d, *before)) {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.layout_not_restored", "Layout not restored"),
                SmatchetLocalization::T("toast.layout_not_restored_body",
                                        "The app has changed between the desktop and the mobile layout since."),
                ToastType::Warning);
        }
    }
    if (!d.pendingLayoutReset) {
        return;
    }
    d.pendingLayoutReset = false;
    // Taken before anything changes, the menu item's own setting included.
    const std::shared_ptr<const smatchet::ui::LayoutSnapshot> before = smatchet::ui::CaptureLayout(d);
    ApplyLayoutResetAction(d);

    // Drop any expansion first: the reset's forced redock and the fullscreen pin are
    // mutually exclusive, and the user asked for the DEFAULT layout.
    SmatchetWindowExpand::Reset(d);

    // Runs at end-of-frame (drawEndOfFramePersistence). Must be called on the UI thread.
    d.showViewsDashboard = true;
    d.requestActiveProjectFocus = false;
    d.requestViewsDashboardFocus = false;
    d.showPerformance = false;
    d.showAnnotateAnalysis = false;
    d.showBulkImport = false;
    d.showBulkExport = false;
    d.showAuditTrail = false;
    d.showLogWindow = false;
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    d.showLuaAutomationWindow = false;
    d.requestLuaAutomationFocus = false;
    d.requestScriptingEditorTabFocus = false;
#endif
#if defined(SMATCHET_WITH_MCP)
    d.showMcpServerWindow = false;
    d.requestMcpServerFocus = false;
#endif

    // Drop any in-flight bottom-panel gesture state: the default tree has an empty
    // (hidden) bottom panel, so a stale restore set / pending height must not re-apply
    // against the freshly rebuilt nodes. cfg.ShowPanel mirrors the hidden default.
    d.bottomPanelDrag = EdgePanelDragState();
    // Views is reopened by this reset (showViewsDashboard = true above), so the side
    // panels' gesture state only needs clearing, same as the bottom panel's.
    d.viewsColumnDrag = EdgePanelDragState();
    d.primarySideBarDrag = EdgePanelDragState();
    d.secondarySideBarDrag = EdgePanelDragState();
    d.cfg.ShowPanel = false;
    d.cfg.ShowPrimarySideBar = true; // the reset reopens Views in its home column

    // Immediate-effect reset (no restart). Three coordinated steps:
    //  1. Rebuild the dock-node tree LIVE from the canonical default. ImGui parses the
    //     embedded default ini and recreates the fixed-ID nodes (0x02 central, 0x08 views,
    //     0x0A bottom, …) with their default split geometry at the next NewFrame. We feed
    //     the embedded string (single source of truth) rather than reading back the file we
    //     are about to write, so there is no flush/read race.
    //  2. Persist that same default to disk so the next launch loads it too.
    // The default keeps the sides the user chose in the View menu (Panel Position, Move Primary Side Bar).
    ImGui::LoadIniSettingsFromMemory(ConfigManager::DefaultImGuiDockLayoutIniFor(d.cfg).c_str());
    ConfigManager::WriteDefaultImGuiSettingsFile(d.cfg);

    //  3. Force-re-parent already-created windows. LoadIniSettings rebuilds node metadata
    //     but does NOT re-dock live windows — they keep their old DockId and float free.
    //     Two triggers cooperate: the layoutForceDefaultsFrames countdown below makes
    //     prepareTopLevelWindow() re-issue SetNextWindowDockID(slot, ImGuiCond_Always) EVERY
    //     frame for ~8 frames (the durable path — it lands once the rebuilt nodes become
    //     LastFrameAlive next frame, and covers windows whose Begin() returns false so their
    //     repair pass never runs); the pendingReDockWindows arm below additionally re-docks
    //     windows that are currently CLOSED, harmlessly waiting in the set until they next
    //     open (possibly long after the 8-frame window expires) so they also land home.
    d.pendingReDockWindows.clear();
    const size_t keyCount = SmatchetDockNodeIds::DefaultDockLayoutKeyCount();
    for (size_t i = 0; i < keyCount; ++i) {
        d.pendingReDockWindows.insert(SmatchetDockNodeIds::DefaultDockLayoutKeyAt(i));
    }

    //  3a. Extra grid panes ride NEITHER trigger: their "###GridPane:<id>" windows are absent
    //      from both the default ini and the layout-key table, so the reset used to leave them
    //      floating and centred (#2082). PrepareExtraPaneWindow re-docks them into the central
    //      node for the whole layoutForceDefaultsFrames window; all that is owed from here is
    //      the tab selection, since docking a window into a node does not select its tab
    //      (imgui #2304) and the reset would otherwise surface whichever pane docked last.
    //      Re-armed for the settle window because the node's tab bar does not exist yet on the
    //      frame the panes dock.
    if (GridPane* focusedPane = FindGridPaneById(d.gridPanes, d.focusedPaneId)) {
        focusedPane->selectTabFrames = 8;
    }

    //  3b. The AI Assistant panel docks through its own ApplyAssistantDocking() path, NOT the
    //      pendingReDockWindows list above. The default tree leaves the secondary side bar
    //      (0x10) empty for the user to move the panel into, so a reset returns the
    //      panel to its default primary (left) side bar and arms a side-swap so the open panel
    //      snaps home next frame (a closed panel docks correctly when it next opens). Persist
    //      the side/visibility preferences so the next launch agrees with the reset layout.
    //      `assistantPendingSideSwap` only exists when the assistant is compiled in.
#if defined(SMATCHET_WITH_AI)
    d.cfg.AssistantPanelOnSecondarySide = false;
    d.cfg.ShowSecondarySideBar = false;
    d.assistantPendingSideSwap = true;
#endif
    smatchet::config_save::EnqueueTrackerConfig(d.cfg);

    // Keep ImGui auto-save ON: the live tree now equals the default, so the periodic save
    // and the DestroyContext save both write the correct layout. Run the force-dock/repair
    // pass for a few frames so any floating straggler snaps home and the settled default is
    // saved by SmatchetUI.cpp's end-of-frame SaveIniSettingsToDisk when the counter hits 0.
    d.layoutForceDefaultsFrames = 8;

    if (std::exchange(d.pendingLayoutResetOffersUndo, true)) {
        PushLayoutResetUndoToast(d, before);
    }
    smatchet::ui_detail::PersistWindowOpenPreferences(d);
}

namespace {

template <typename T> void DrainFutureJoinQuiet(std::future<T>& f) {
    if (!f.valid()) {
        return;
    }
    try {
        f.wait();
        (void)f.get();
    } catch (...) { // catch-all-ok: swallow future exception on shutdown drain
    }
}

} // namespace

// Flush pending UI state changes to disk before application shutdown, including outstanding preference changes.
void DrainUiDrawSessionFuturesBeforeAppTeardown(AppController& app) {
    UiDrawSession& d = g_ui;

    // Final synchronous Save if a Preferences mutation is still dirty — catches the
    // "user changed a setting + immediately quit before the 100 ms debounce fired"
    // case. See SmatchetUiSession.h MarkPrefsDirty + SmatchetUI.cpp Draw tail.
    if (d.cfgInitialized && d.prefsDirty) {
        // Enqueue rather than Save (#2145): the end-of-frame drain now fills the worker's
        // coalescing slot, and a direct Save here could be overwritten by an older snapshot still
        // pending in that slot. Enqueue replaces the slot with this newest snapshot instead, and
        // falls back to a synchronous save when the worker is already stopped (as it is when
        // ~AppController reaches this drain). config_save::Stop writes every queued snapshot
        // before it joins, so this enqueue only catches a mutation still inside its 100 ms
        // debounce window.
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
        d.prefsDirty = false;
    }

    // An installer still downloading must not hold up the quit: its task is joined later. The service itself refuses to
    // start one once the app is closing.
    if (d.installerDownloadCancel) {
        d.installerDownloadCancel->store(true, std::memory_order_release);
    }

    // DR8: the app-update-check worker (StartAppUpdateCheck) captures AppController& by
    // reference. Its future was previously only joined by g_ui's static destructor, which runs
    // after main() returns and after AppController is gone — a use-after-free if a check is still
    // in flight at shutdown. Drain it here while AppController is still alive (teardown ordering).
    DrainFutureJoinQuiet(d.appUpdateFuture);
    d.appUpdateCheckInFlight = false;

    SmatchetJoinCjkFontRead();

    // The query boxes' user search and id lookup run on workers that read the app's tracker.
    for (JqlEditorState* box : {&d.gridSearchAcp, &d.viewJqlEditor}) {
        DrainFutureJoinQuiet(box->jqlAcpUserSearchFuture);
        DrainFutureJoinQuiet(box->jqlIdResolveFuture);
    }

    DrainFutureJoinQuiet(d.fieldCatalogFuture);
    d.fieldCatalogLoading = false;
    d.fieldCatalogFetchStarted = false;

    DrainFutureJoinQuiet(d.initialTicketSyncFuture);
    d.initialTicketSyncLoading = false;
    d.initialTicketSyncStarted = false;

    // The cached-projects read (Preferences / JQL project pill) runs on a worker. Join it, then apply the Forget
    // clicks still queued for the next read: a quit between the click and that read must not undo them. Shutdown, so
    // the few small file writes are fine on this thread.
    DrainFutureJoinQuiet(d.cachedProjectsFuture);
    d.cachedProjectsReadInFlight = false;
    for (const FieldCatalogCache::CachedProjectEntry& forgotten : d.cachedProjectsForgetPending) {
        FieldCatalogCache::ForgetProject(forgotten.projectKey, forgotten.backend, forgotten.endpoint);
    }
    d.cachedProjectsForgetPending.clear();

    DrainFutureJoinQuiet(d.connectivityRecoveryTicketFetchFuture);
    d.connectivityRecoveryTicketFetchLoading = false;
    d.connectivityRecoveryTicketResyncPending = false;

    // DR8 class: the watchers / votes loads and the Watch action capture AppController& and call into it
    // after their HTTP request returns.
    DrainFutureJoinQuiet(d.trackerGridAsync.watchersFuture);
    d.trackerGridAsync.watchersLoadInProgress = false;
    DrainFutureJoinQuiet(d.trackerGridAsync.votesFuture);
    d.trackerGridAsync.votesLoadInProgress = false;
    DrainFutureJoinQuiet(d.trackerGridAsync.watchSelfFuture);
    d.trackerGridAsync.watchSelfInProgress = false;

    // The grid edits not sent yet (a bulk job's remaining rows among them) go to the offline queue and replay on the
    // next start (#2448). Only handed over here: ~AppController queues them on a worker after
    // BackgroundTaskPool::JoinAll.
    try {
        StashUnsentGridFieldEditsForShutdown(app, d);
    } catch (const std::exception& ex) { // a throw out of ~AppController would terminate
        LOG_ERROR("Shutdown: the unsent grid edits could not be handed to the offline queue: %s", ex.what());
    }
    d.hasInFlightEdit = false;

    // A create that ends only now settles its kept draft too, or the issue is offered again at the next start (#3581).
    // ~AppController writes the drafts after this.
    try {
        SettleNewIssueCreateAtShutdown(d);
        SmatchetQuickCreateIssueUi_SettleCreateAtShutdown(d);
    } catch (const std::exception& ex) { // a throw out of ~AppController would terminate
        LOG_ERROR("Shutdown: the draft of an issue being created could not be settled: %s", ex.what());
    }
    DrainFutureJoinQuiet(d.newIssueCreateFuture); // when it was not waited for above
    d.newIssueCreateInFlight = false;
    DrainFutureJoinQuiet(d.quickCreateFuture);
    d.quickCreateInFlight = false;

    // WS-A: signal cancel BEFORE the join so any still-running create short-circuits
    // its remaining network/refresh work — the join then drains fast (signal → join).
    // The captured AppController is still alive here (teardown ordering), preserving
    // the no-UAF guarantee (Pillar-3).
    d.bulkImportCancel.Cancel();
    for (auto& f : d.bulkImportFutures) {
        DrainFutureJoinQuiet(f);
    }
    d.bulkImportFutures.clear();
    // Abandoned-but-still-running creates from earlier `.clear()` calls this session.
    for (auto& f : d.bulkImportFutureGraveyard) {
        DrainFutureJoinQuiet(f);
    }
    d.bulkImportFutureGraveyard.clear();
    d.bulkImportRunning = false;

    DrainAuditReloadFuture(d);
}

UiDrawSession::~UiDrawSession() { DrainAuditReloadFuture(*this); }

// Dock-node debug overlay — toggled by the rebindable app.dock_debug.toggle keybinding
// (default Ctrl+Alt+D). Owns its own ::ImGui::Begin/End pair.
// LOG_DEBUG throttle counter hoisted to drawBodyState_.
void SmatchetUI::drawDockDebugOverlay(UiDrawSession& d) {
    if (!d.showDockDebug) {
        return;
    }
    const ImGuiWindowFlags kDbgFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    ::ImGui::Begin("##DockDebug", nullptr, kDbgFlags);
    // Resolve the live hotkey bound to app.dock_debug.toggle so the hint stays correct
    // after a rebind (default Ctrl+Alt+D); show no key if the user disabled the binding.
    // Shares the one display lookup every other surface uses (menus, palette, toolbar).
    const std::string dbgHotkey = BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "app.dock_debug.toggle");
    if (dbgHotkey.empty()) {
        ::ImGui::TextDisabled("Dock Node Debug");
    } else {
        ::ImGui::TextDisabled("Dock Node Debug (%s to hide)", dbgHotkey.c_str());
    }
    ::ImGui::Separator();
    static const ImGuiID kNodes[] = {
        SmatchetDockNodeIds::kPrimarySideBar,
        SmatchetDockNodeIds::kBottomPanel,
        SmatchetDockNodeIds::kSecondarySideBar,
    };
    static const char* const kNames[] = {
        "PrimarySideBar(0x4)",
        "BottomPanel(0xA)",
        "SecondarySideBar(0x10)",
    };
    for (int i = 0; i < 3; ++i) {
        ImGuiDockNode* node = ::ImGui::DockBuilderGetNode(kNodes[i]);
        if (!node) {
            ::ImGui::TextDisabled("%s: NOT FOUND", kNames[i]);
            continue;
        }
        ::ImGui::Text("%s: size=(%.0f,%.0f) flags=0x%X tabs=%d empty=%d", kNames[i], node->Size.x, node->Size.y,
                      static_cast<int>(node->LocalFlags), node->Windows.Size, static_cast<int>(node->IsEmpty()));
    }
    ::ImGui::Separator();
    ::ImGui::Text("ShowPrimary=%d ShowPanel=%d ShowSecondary=%d", d.cfg.ShowPrimarySideBar, d.cfg.ShowPanel,
                  d.cfg.ShowSecondarySideBar);
    ::ImGui::End();

    // Per-frame LOG_DEBUG throttled to every 120 frames.
    ++drawBodyState_.dockDebugLogFrame;
    if (drawBodyState_.dockDebugLogFrame >= 120) {
        drawBodyState_.dockDebugLogFrame = 0;
        for (int i = 0; i < 3; ++i) {
            ImGuiDockNode* node = ::ImGui::DockBuilderGetNode(kNodes[i]);
            if (!node) {
                LOG_DEBUG("DockDebug: %s NOT FOUND", kNames[i]);
            } else {
                LOG_DEBUG("DockDebug: %s size=(%.0f,%.0f) flags=0x%X tabs=%d empty=%d", kNames[i], node->Size.x,
                          node->Size.y, static_cast<int>(node->LocalFlags), node->Windows.Size,
                          static_cast<int>(node->IsEmpty()));
            }
        }
        LOG_DEBUG("DockDebug: ShowPrimary=%d ShowPanel=%d ShowSecondary=%d", d.cfg.ShowPrimarySideBar, d.cfg.ShowPanel,
                  d.cfg.ShowSecondarySideBar);
    }
}

void SmatchetUI::flushDebouncedLayoutSaves(const char* when) {
    SmatchetGridPaneWindows::FlushPanesSave(g_ui, ViewState.IsFromUnreadableFile());
    if (g_ui.viewLayoutSaveAt == std::chrono::steady_clock::time_point::max()) {
        return;
    }
    g_ui.viewLayoutSaveAt = std::chrono::steady_clock::time_point::max();
    try {
        saveViewsKeepingConfirmedQuery(g_ui);
    } catch (const std::exception& ex) {
        LOG_ERROR("SmatchetUI: layout save at %s failed: %s", when, ex.what());
    } catch (...) {
        LOG_ERROR("SmatchetUI: layout save at %s failed (unknown exception)", when);
    }
}

bool SmatchetUI::SaveBeforeSuspend(AppController& app, std::chrono::milliseconds budget) {
    flushDebouncedLayoutSaves("suspend");
    return SaveLayoutAndUnsentEditsBeforeSuspend(app, g_ui, budget);
}

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E hook (see Commands/Scenarios/UiTestScenario.h): no test holds the live SmatchetUI, and a second instance
// would save its own empty view store. UI thread only; compiled out of ship builds.
namespace {
int g_uiTestSuspendSave = 0; // 0 idle, 1 requested, 2 ran and returned false, 3 ran and returned true
} // namespace
extern "C" void SmatchetUiTestRequestSaveBeforeSuspend() { g_uiTestSuspendSave = 1; }
extern "C" int SmatchetUiTestSaveBeforeSuspendResult() {
    return g_uiTestSuspendSave < 2 ? -1 : g_uiTestSuspendSave - 2;
}
void SmatchetUI::serviceUiTestSuspendRequest(AppController& app) {
    if (g_uiTestSuspendSave == 1) {
        g_uiTestSuspendSave = SaveBeforeSuspend(app, std::chrono::seconds(10)) ? 3 : 2;
    }
}
#endif
