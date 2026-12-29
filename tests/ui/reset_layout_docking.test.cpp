// reset_layout_docking.test.cpp — bucket-E regression guard for the live
// "reset layout" docking-corruption fix.
//
// Bug (fixed): SmatchetUI_ResetLayoutToDefault used to do the heavy dock work
// (ImGui::LoadIniSettingsFromMemory + force-redock arming) INLINE. It is always
// invoked mid-frame — from the menu bar (SmatchetUI_MainMenu.cpp) or a command
// handler (BuiltinCommands_Debug.cpp). A mid-frame LoadIniSettingsFromMemory
// only QUEUES the dock-node-tree rebuild for the next NewFrame, but the
// same-frame force-redock then ran against the stale/half-loaded tree and
// orphaned the fixed nodes 0x02 / 0x04 / 0x08 (ParentNode==null, HostWindow==
// null) — every window looked placed but was actually un-docked.
//
// Fix: SmatchetUI_ResetLayoutToDefault now ONLY latches
// (UiDrawSession::pendingLayoutReset). drawEndOfFramePersistence drains the
// latch via SmatchetUI_ApplyDeferredLayoutReset at end-of-frame — the timing
// that lets the queued rebuild land cleanly on the next NewFrame and the
// force-redock settle on a freshly-built tree.
//
// Two variants:
//   1. DeferralContract_LatchesOnly (PRIMARY, deterministic) — calls the real
//      SmatchetUI_ResetLayoutToDefault on a throwaway heap UiDrawSession and
//      asserts it LATCHED but did NOT do the heavy work inline. Fails the
//      instant anyone re-inlines the dock work into the mid-frame entry point
//      (the exact shape of the original bug). No host-window dependency — this
//      is the robust CI gate that survives Mesa-headless GL.
//   2. LiveHostProbe_TreeRebuildsNoOrphans (SECONDARY, informational) — drives
//      the LIVE host: triggers a reset on g_ui, Yields for the end-of-frame
//      drain + force-redock to settle, then asserts the canonical nodes stay
//      non-orphan. Gated on each node's PRE-reset realization so Mesa-headless
//      (no HostWindow even when healthy) skips cleanly instead of false-failing;
//      only a real-GL host that actually realized a node before the reset
//      asserts it survives — the precise inverse of the orphan bug.
//   3. MenuReset_AsksNothingAndUndoPutsTheLayoutBack — the View menu's side-bar move
//      resets at once, and Undo brings back the window, its place and the side.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "SmatchetDockNodeIds.h"
#include "SmatchetUI.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiDockNode::ParentNode / HostWindow, DockBuilderGetNode
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstddef>
#include <memory>
#include <string>

#include <nlohmann/json.hpp> // heap UiDrawSession (below) needs complete json for its vector<json> members

namespace {

// ---------------------------------------------------------------------------
// Variant 1 (PRIMARY, deterministic): the mid-frame entry point only latches.
// ---------------------------------------------------------------------------
void RegisterDeferralContractVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ResetLayout", "DeferralContract_LatchesOnly");

    // Minimal GuiFunc — the engine expects a window to drive; the assertions
    // themselves are pure state checks in TestFunc.
    t->GuiFunc = [](ImGuiTestContext*) {
        ImGui::SetNextWindowSize(ImVec2(220, 60), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::ResetLayoutDeferral", nullptr,
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::TextUnformatted("deferral contract probe");
        }
        ImGui::End();
    };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        ctx->Yield(); // one frame so the engine has a live context for IM_CHECK

        // Throwaway heap instance — never touch the live g_ui from the
        // deterministic variant. Default-constructs cleanly; its dtor
        // (DrainAuditReloadFuture) early-returns on the invalid future.
        std::unique_ptr<UiDrawSession> session(new UiDrawSession());
        UiDrawSession& d = *session;

        // Baseline: latch clear, heavy-work signals clear.
        d.pendingLayoutReset = false;
        d.layoutForceDefaultsFrames = 0;
        d.pendingReDockWindows.clear();

        SmatchetUI_ResetLayoutToDefault(d);

        // Contract: the mid-frame call LATCHED and did NOTHING heavy. If anyone
        // re-inlines LoadIniSettingsFromMemory + force-redock arming here, the
        // force-redock counter goes to 8 and pendingReDockWindows fills — these
        // two assertions then fail, catching the original bug's reintroduction.
        IM_CHECK(d.pendingLayoutReset == true);
        IM_CHECK(d.layoutForceDefaultsFrames == 0);
        IM_CHECK(d.pendingReDockWindows.empty());
    };
}

// ---------------------------------------------------------------------------
// Variant 2 (SECONDARY, informational): live host rebuilds a non-orphan tree.
// ---------------------------------------------------------------------------
bool NodeIsDockedNonOrphan(ImGuiID nodeId) {
    const ImGuiDockNode* node = ImGui::DockBuilderGetNode(nodeId);
    return node != nullptr && node->ParentNode != nullptr && node->HostWindow != nullptr;
}

void RegisterLiveHostProbeVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ResetLayout", "LiveHostProbe_TreeRebuildsNoOrphans");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        using namespace SmatchetDockNodeIds;

        // Let the boot layout settle, then snapshot which canonical nodes the
        // host actually REALIZED (parented + host-window). In Mesa-headless none
        // are realized even when healthy — that's the skip path, not a failure.
        for (int i = 0; i < 8; ++i) {
            ctx->Yield();
        }
        const bool preCentral = NodeIsDockedNonOrphan(kCentralNode); // 0x02 Issues
        const bool preViews = NodeIsDockedNonOrphan(kViewsColumn);   // 0x08 Views
        const bool preSide = NodeIsDockedNonOrphan(kPrimarySideBar); // 0x04 Assistant

        if (!preCentral && !preViews && !preSide) {
            ctx->LogInfo("SKIP: no canonical node realized pre-reset — headless/non-default host layout");
            return;
        }

        // Snapshot the live in-memory layout so we can restore it after — a dev
        // running the full bucket-E suite against their real profile must not
        // have their working dock layout wiped by this probe. (The on-disk
        // default-ini write inside the reset matches the live-probe convention —
        // other live probes persist config too; bucket-E expects an ephemeral
        // or CI profile.)
        const char* savedIniRaw = ImGui::SaveIniSettingsToMemory(nullptr);
        const std::string savedIni = savedIniRaw != nullptr ? savedIniRaw : "";

        // Trigger a LIVE reset exactly as the menu / command path does: latch
        // only. The running Draw loop's drawEndOfFramePersistence drains it at
        // end-of-frame, the queued rebuild lands next NewFrame, then the
        // force-redock runs for layoutForceDefaultsFrames (8) frames.
        SmatchetUI_ResetLayoutToDefault(g_ui);

        // Poll-until-settled rather than a fixed frame count: the orphan bug
        // NEVER recovers (the node stays parent==null / host==null forever), so
        // a generous cap cleanly separates "slow Mesa settle" (passes late) from
        // "permanently orphaned" (the bug — fails). Eliminates the frame-count
        // flake that is exactly the bucket-E gate-escape risk.
        bool restored = false;
        for (int i = 0; i < 120 && !restored; ++i) {
            ctx->Yield();
            restored = (!preCentral || NodeIsDockedNonOrphan(kCentralNode)) &&
                       (!preViews || NodeIsDockedNonOrphan(kViewsColumn)) &&
                       (!preSide || NodeIsDockedNonOrphan(kPrimarySideBar));
        }

        // The exact inverse of the orphan bug: every node the host had realized
        // before the reset is STILL parented + hosted after it.
        IM_CHECK(restored);

        // Best-effort restore of the dev's in-session layout (deferred load +
        // a few frames to apply). The reset already persisted the default ini to
        // disk; restoring memory keeps the running session visually intact.
        if (!savedIni.empty()) {
            ImGui::LoadIniSettingsFromMemory(savedIni.c_str(), savedIni.size());
            for (int i = 0; i < 8; ++i) {
                ctx->Yield();
            }
        }
    };
}

// The View menu's two side settings reach the live dock tree through the same reset.
void CheckSides(ImGuiTestContext* ctx, bool panelRight, bool barRight) {
    g_ui.cfg.PanelDockSide = panelRight ? TrackerConfig::PanelPosition::Right : TrackerConfig::PanelPosition::Bottom;
    g_ui.cfg.PrimarySideBarOnRight = barRight;
    SmatchetUI_ResetLayoutToDefault(g_ui);
    const ImGuiAxis panelAxis = panelRight ? ImGuiAxis_X : ImGuiAxis_Y;
    const auto applied = [&] {
        const ImGuiDockNode* panel = ImGui::DockBuilderGetNode(SmatchetDockNodeIds::kBottomPanel);
        const ImGuiDockNode* views = ImGui::DockBuilderGetNode(SmatchetDockNodeIds::kViewsColumn);
        const ImGuiDockNode* bar = ImGui::DockBuilderGetNode(SmatchetDockNodeIds::kPrimarySideBar);
        if (panel == nullptr || views == nullptr || bar == nullptr || panel->ParentNode == nullptr ||
            views->ParentNode == nullptr || bar->ParentNode == nullptr) {
            return false;
        }
        const int side = barRight ? 1 : 0;
        return panel->ParentNode->SplitAxis == panelAxis && panel->ParentNode->ChildNodes[1] == panel &&
               views->ParentNode->ChildNodes[side] == views && bar->ParentNode->ChildNodes[side] == bar;
    };
    bool ok = false;
    for (int i = 0; i < 60 && !ok; ++i) {
        ctx->Yield();
        ok = applied();
    }
    IM_CHECK_NO_RET(ok);
    ctx->Yield(10); // the forced re-dock runs for some frames after the reset and must not undo it
    IM_CHECK_NO_RET(applied());
}

void RegisterSidesFollowSettings(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ResetLayout", "SidesFollowTheViewMenu");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const TrackerConfig::PanelPosition panelBefore = g_ui.cfg.PanelDockSide;
        const bool barBefore = g_ui.cfg.PrimarySideBarOnRight;
        CheckSides(ctx, true, true);
        CheckSides(ctx, true, false);
        CheckSides(ctx, false, false);
        CheckSides(ctx, false, true);
        g_ui.cfg.PanelDockSide = panelBefore;
        g_ui.cfg.PrimarySideBarOnRight = barBefore;
        SmatchetUI_ResetLayoutToDefault(g_ui);
        ctx->Yield(12);
    };
}

// ---------------------------------------------------------------------------
// Variant 3: the reset asks nothing, and its notification's Undo puts the layout back (INPUT_UX_AUDIT.md #90).
// ---------------------------------------------------------------------------
template <typename Pred> bool YieldUntilTrue(ImGuiTestContext* ctx, Pred pred, int maxFrames = 120) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

const char* const kPerformanceWindow = "Performance";

ImVec2 PerformancePos() {
    const ImGuiWindow* const window = ImGui::FindWindowByName(kPerformanceWindow);
    return window != nullptr ? window->Pos : ImVec2(-1.0f, -1.0f);
}

ImGuiID PerformanceDockId() {
    const ImGuiWindow* const window = ImGui::FindWindowByName(kPerformanceWindow);
    return window != nullptr ? window->DockId : 0;
}

bool SettledAfterReset() { return !g_ui.pendingLayoutReset && g_ui.layoutForceDefaultsFrames == 0; }

ImVec2 PerformanceSize() {
    const ImGuiWindow* const window = ImGui::FindWindowByName(kPerformanceWindow);
    return window != nullptr ? window->Size : ImVec2(-1.0f, -1.0f);
}

// A window the user docked where the default layout does not put it comes back to that slot.
void CheckUndoOfADockedWindow(ImGuiTestContext* ctx) {
    const ImGuiWindow* const grid = ImGui::FindWindowByName("Smatchet - Active Project");
    if (grid == nullptr || grid->DockNode == nullptr || ImGui::FindWindowByName(kPerformanceWindow) == nullptr) {
        ctx->LogInfo("SKIP: the grid is not docked in this host");
        return;
    }
    const ImGuiID gridSlot = grid->DockId;
    ImGui::DockBuilderDockWindow(kPerformanceWindow, gridSlot);
    ctx->Yield(4);
    IM_CHECK_EQ_NO_RET(PerformanceDockId(), gridSlot);
    const ImVec2 size = PerformanceSize();
    SmatchetToastManager::Instance().DismissAllLive();
    SmatchetUI_ResetLayoutToDefault(g_ui);
    ctx->Yield(2);
    IM_CHECK_NO_RET(YieldUntilTrue(ctx, SettledAfterReset));
    IM_CHECK_NO_RET(SmatchetToastManager::Instance().UndoNewest());
    IM_CHECK_NO_RET(YieldUntilTrue(ctx, [&] { return g_ui.showPerformance; }, 10));
    ctx->Yield(12);
    IM_CHECK_EQ_NO_RET(PerformanceDockId(), gridSlot);
    IM_CHECK_EQ_NO_RET(PerformanceSize().x, size.x);

    // Two resets, both still on offer: undone newest first, each gives back the layout it took away.
    SmatchetToastManager::Instance().DismissAllLive();
    SmatchetUI_ResetLayoutToDefault(g_ui);
    ctx->Yield(2);
    IM_CHECK_NO_RET(YieldUntilTrue(ctx, SettledAfterReset));
    g_ui.showPerformance = true;
    ctx->Yield(4);
    IM_CHECK_NO_RET(PerformanceDockId() != gridSlot);
    SmatchetUI_ResetLayoutToDefault(g_ui);
    ctx->Yield(2);
    IM_CHECK_NO_RET(YieldUntilTrue(ctx, SettledAfterReset));
    IM_CHECK_NO_RET(!g_ui.showPerformance);
    IM_CHECK_EQ_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount(), static_cast<std::size_t>(2));
    IM_CHECK_NO_RET(SmatchetToastManager::Instance().UndoNewest());
    IM_CHECK_NO_RET(YieldUntilTrue(ctx, [&] { return g_ui.showPerformance; }, 10));
    ctx->Yield(12);
    IM_CHECK_NO_RET(PerformanceDockId() != gridSlot);
    IM_CHECK_NO_RET(SmatchetToastManager::Instance().UndoNewest());
    ctx->Yield(12);
    IM_CHECK_EQ_NO_RET(PerformanceDockId(), gridSlot);
}

void RegisterUndoPutsTheLayoutBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ResetLayout", "MenuReset_AsksNothingAndUndoPutsTheLayoutBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (ImGui::FindWindowByName("##MainMenuBar") == nullptr) {
            ctx->LogInfo("SKIP: no menu bar in this host");
            return;
        }
        // The first-launch gate disables the View menu until a tracker answered.
        struct ReachableRestore {
            bool Previous;
            ~ReachableRestore() { g_ui.cfg.BackendHasBeenReachable = Previous; }
        } const restoreReachable{g_ui.cfg.BackendHasBeenReachable};
        g_ui.cfg.BackendHasBeenReachable = true;
        ctx->Yield(2);
        SmatchetToastManager::Instance().DismissAllLive();
        const char* const savedIniRaw = ImGui::SaveIniSettingsToMemory(nullptr);
        const std::string savedIni = savedIniRaw != nullptr ? savedIniRaw : "";
        const bool performanceBefore = g_ui.showPerformance;
        const bool sideBefore = g_ui.cfg.PrimarySideBarOnRight;

        // An arrangement of the user's own: the Performance window open, floating, at a place it never has by default.
        g_ui.showPerformance = true;
        const bool open = YieldUntilTrue(ctx, [] {
            const ImGuiWindow* const w = ImGui::FindWindowByName(kPerformanceWindow);
            return w != nullptr && w->WasActive;
        });
        IM_CHECK_NO_RET(open);
        if (open) {
            ImGuiWindow* const window = ImGui::FindWindowByName(kPerformanceWindow);
            ImGui::DockContextProcessUndockWindow(ImGui::GetCurrentContext(), window);
            ctx->Yield(2);
            const ImVec2 work = ImGui::GetMainViewport()->WorkPos;
            ImGui::SetWindowPos(window, ImVec2(work.x + 131.0f, work.y + 77.0f), ImGuiCond_Always);
            ctx->Yield(3);
            const ImVec2 placed = PerformancePos();
            const ImGuiID dockBefore = PerformanceDockId();

            ctx->MenuClick(sideBefore ? "//##MainMenuBar/View/Move Primary Side Bar Left"
                                      : "//##MainMenuBar/View/Move Primary Side Bar Right");
            IM_CHECK_NO_RET(YieldUntilTrue(ctx, [&] { return g_ui.cfg.PrimarySideBarOnRight != sideBefore; }, 10));
            IM_CHECK_NO_RET(ImGui::GetTopMostPopupModal() == nullptr); // nothing was asked
            IM_CHECK_NO_RET(YieldUntilTrue(ctx, SettledAfterReset));
            IM_CHECK_NO_RET(!g_ui.showPerformance);
            IM_CHECK_EQ_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount(), static_cast<std::size_t>(1));

            IM_CHECK_NO_RET(SmatchetToastManager::Instance().UndoNewest()); // what the button and Ctrl+Z run
            IM_CHECK_NO_RET(YieldUntilTrue(ctx, [&] { return g_ui.showPerformance; }, 10));
            ctx->Yield(12); // longer than the reset's own settling: nothing forces the default slot again
            IM_CHECK_NO_RET(g_ui.cfg.PrimarySideBarOnRight == sideBefore);
            IM_CHECK_EQ_NO_RET(PerformanceDockId(), dockBefore);
            IM_CHECK_EQ_NO_RET(PerformancePos().x, placed.x);
            IM_CHECK_EQ_NO_RET(PerformancePos().y, placed.y);
            CheckUndoOfADockedWindow(ctx);
        }

        SmatchetToastManager::Instance().DismissAllLive();
        g_ui.showPerformance = performanceBefore;
        ctx->Yield();
        ImGui::LoadIniSettingsFromMemory(savedIni.c_str(), savedIni.size());
        ctx->Yield(8);
    };
}

} // namespace

extern "C" void SmatchetRegisterResetLayoutDockingTests(ImGuiTestEngine* engine) {
    RegisterSidesFollowSettings(engine);
    RegisterDeferralContractVariant(engine);
    RegisterLiveHostProbeVariant(engine);
    RegisterUndoPutsTheLayoutBack(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
