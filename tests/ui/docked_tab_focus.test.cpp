// docked_tab_focus.test.cpp — bucket-E regression guard for
// SmatchetUI::selectDockedTab (Source/Core/src/Ui/SmatchetUI_Layout.cpp).
//
// Bug (fixed): User Info shares its dock node with Preferences. The focus
// paths raised it with ImGui::SetNextWindowFocus(), which does not select a
// docked tab itself (ocornut/imgui#2304). DockNodeUpdateTabBar copies the nav
// focus to the tab bar on a later frame, but on the frame the tab bar is
// CREATED the node's own saved selection wins, so a window could come up behind
// its sibling — which is how the bucket-C user-info-* captures
// intermittently photographed the Preferences pane.
//
// Fix: selectDockedTab writes window->DockNode->TabBar->NextSelectedTabId
// directly and then calls ImGui::FocusWindow (the tab-bar chrome renders in the
// ImGuiCol_TabDimmed* palette unless a window inside the node holds nav focus).
//
// Drift warning — the window->DockNode->TabBar->NextSelectedTabId chain is
// imgui_internal API with no stability guarantee. A break is loud here rather
// than silent in a masked bucket-C golden diff.
//
// Two variants:
//   1. DockedSibling_SelectDockedTabRaisesTab (PRIMARY) — docks two throwaway
//      windows into one private node, lets the tab bar settle on the sibling,
//      then asserts selectDockedTab moves it.
//   2. NotDocked_SelectDockedTabIsNoOp (DETERMINISTIC) — a floating window and
//      an unknown name must both take the early-return path without crashing
//      and without disturbing the caller's window. No host dependency.
//   3. DockedSibling_BeginWindowWithToggleRaisesTab — the shared begin of Log,
//      Bulk Import, Bulk Export, Notifications and MCP Server
//      (SmatchetWindowExpand::BeginWindowWithToggle) raises its window from
//      behind a docked sibling when its focus latch is set, and clears the latch
//      (#2274: the latch used to reach only SetNextWindowFocus / SetWindowFocus,
//      so the tab stayed behind).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "SmatchetUI.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow::DockNode / TabBar, DockBuilder*
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

namespace {

// Private node id for this test only — deliberately not one of
// SmatchetDockNodeIds' canonical ids, so the live host layout is untouched.
// The node is created in TestFunc and removed again at the end.
ImGuiID TestNodeId() { return ImHashStr("SmatchetTest::DockedTabFocusNode"); }

const char* kTabA = "SmatchetTest DockedTabFocus A";
const char* kTabB = "SmatchetTest DockedTabFocus B";

// Neither name is a localization key, so WindowTitleFromSource (which
// selectDockedTab applies before FindWindowByName) returns them verbatim in
// every locale — the lookup inside the function resolves to these windows.
struct FocusState {
    bool visible = false;
};

FocusState g_focusState;

void DrawTwoWindows(FocusState& s) {
    if (!s.visible) {
        return;
    }
    if (ImGui::Begin(kTabA, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("(pane A)");
    }
    ImGui::End();

    if (ImGui::Begin(kTabB, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("(pane B)");
    }
    ImGui::End();
}

ImGuiTabBar* TabBarOf(const char* name) {
    ImGuiWindow* w = ImGui::FindWindowByName(name);
    if (w == nullptr || w->DockNode == nullptr) {
        return nullptr;
    }
    return w->DockNode->TabBar;
}

// ---------------------------------------------------------------------------
// Variant 1 (PRIMARY): selectDockedTab raises a docked sibling.
// ---------------------------------------------------------------------------
void RegisterDockedSiblingVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DockedTabFocus", "DockedSibling_SelectDockedTabRaisesTab");
    t->UserData = &g_focusState;

    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawTwoWindows(*static_cast<FocusState*>(ctx->Test->UserData)); };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        FocusState* s = static_cast<FocusState*>(ctx->Test->UserData);
        s->visible = true;

        if ((ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_DockingEnable) == 0) {
            ctx->LogInfo("SKIP: docking disabled in this host configuration");
            s->visible = false;
            return;
        }

        // The windows save no settings, so a dock id given before their first Begin would be lost.
        ctx->Yield();
        IM_CHECK(ImGui::FindWindowByName(kTabA) != nullptr && ImGui::FindWindowByName(kTabB) != nullptr);

        // Build a private node and dock both windows into it, B last so the tab
        // bar settles on B — the "sibling in front" state the bug produced.
        const ImGuiID nodeId = TestNodeId();
        ImGui::DockBuilderRemoveNode(nodeId);
        ImGui::DockBuilderAddNode(nodeId, ImGuiDockNodeFlags_None);
        ImGui::DockBuilderSetNodeSize(nodeId, ImVec2(400, 300));
        ImGui::DockBuilderDockWindow(kTabA, nodeId);
        ImGui::DockBuilderDockWindow(kTabB, nodeId);
        ImGui::DockBuilderFinish(nodeId);
        // Runs on every exit, a failed IM_CHECK's early return included, so the rest of the suite finds neither the
        // node nor the windows.
        struct Cleanup {
            ImGuiID Node;
            FocusState* State;
            ~Cleanup() {
                ImGui::DockBuilderRemoveNode(Node);
                State->visible = false;
            }
        } cleanup{nodeId, s};

        // Poll rather than a fixed frame count: a slow Mesa settle must not read
        // as the bug. DockNodeUpdateTabBar creates the tab bar once the node has a
        // host window.
        ImGuiTabBar* bar = nullptr;
        for (int i = 0; i < 60 && bar == nullptr; ++i) {
            ctx->Yield();
            bar = TabBarOf(kTabA);
        }
        IM_CHECK(bar != nullptr);

        ImGuiWindow* wa = ImGui::FindWindowByName(kTabA);
        ImGuiWindow* wb = ImGui::FindWindowByName(kTabB);
        IM_CHECK(wa != nullptr);
        IM_CHECK(wb != nullptr);

        // Put B in front explicitly so the assertions below have a known start.
        bar->NextSelectedTabId = wb->TabId;
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(bar->VisibleTabId, wb->TabId);

        // The fix: selectDockedTab writes the selection directly.
        SmatchetUI::selectDockedTab(kTabA);
        bar = TabBarOf(kTabA);
        IM_CHECK(bar != nullptr);
        IM_CHECK_EQ(bar->NextSelectedTabId, wa->TabId);

        ctx->Yield();
        ctx->Yield();
        bar = TabBarOf(kTabA);
        IM_CHECK(bar != nullptr);
        IM_CHECK_EQ(bar->VisibleTabId, wa->TabId);
    };
}

// ---------------------------------------------------------------------------
// Variant 2 (DETERMINISTIC): undocked / unknown names take the early return.
// ---------------------------------------------------------------------------
void RegisterNotDockedVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DockedTabFocus", "NotDocked_SelectDockedTabIsNoOp");

    t->GuiFunc = [](ImGuiTestContext*) {
        ImGui::SetNextWindowSize(ImVec2(220, 60), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::DockedTabFocusFloating", nullptr,
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::TextUnformatted("floating probe");
        }
        ImGui::End();
    };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        ctx->Yield();
        ctx->Yield();

        ImGuiWindow* floating = ImGui::FindWindowByName("SmatchetTest::DockedTabFocusFloating");
        IM_CHECK(floating != nullptr);
        IM_CHECK(floating->DockNode == nullptr); // NoDocking — never joins a node

        // Both of these must hit the `window == nullptr || DockNode == nullptr`
        // early return. A regression that dereferences before the null checks
        // crashes the suite here instead of corrupting a screenshot.
        SmatchetUI::selectDockedTab("SmatchetTest::DockedTabFocusFloating");
        SmatchetUI::selectDockedTab("SmatchetTest::NoSuchWindowExists");
        ctx->Yield();

        // The floating window is untouched — still present, still undocked.
        floating = ImGui::FindWindowByName("SmatchetTest::DockedTabFocusFloating");
        IM_CHECK(floating != nullptr);
        IM_CHECK(floating->DockNode == nullptr);
    };
}

// ---------------------------------------------------------------------------
// Variant 3: BeginWindowWithToggle raises its docked tab on a focus request (#2274).
// ---------------------------------------------------------------------------
const char* kToggleA = "SmatchetTest DockedTabFocus ToggleA";
const char* kToggleB = "SmatchetTest DockedTabFocus ToggleB";

ImGuiID ToggleNodeId() { return ImHashStr("SmatchetTest::DockedTabFocusToggleNode"); }

struct ToggleState {
    bool visible = false;
    bool openA = true;
    bool openB = true;
    bool focusA = false; ///< the window's focus latch, as d.requestLogFocus is for Log
};

ToggleState g_toggleState;

void DrawToggleWindows(ToggleState& s) {
    if (!s.visible) {
        return;
    }
    if (SmatchetWindowExpand::BeginWindowWithToggle(g_ui, kToggleA, &s.openA, s.focusA)) {
        ImGui::TextUnformatted("(toggle A)");
        ImGui::End();
    }
    bool noFocusRequest = false;
    if (SmatchetWindowExpand::BeginWindowWithToggle(g_ui, kToggleB, &s.openB, noFocusRequest)) {
        ImGui::TextUnformatted("(toggle B)");
        ImGui::End();
    }
}

void RegisterToggleHelperVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DockedTabFocus", "DockedSibling_BeginWindowWithToggleRaisesTab");
    t->UserData = &g_toggleState;

    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawToggleWindows(*static_cast<ToggleState*>(ctx->Test->UserData)); };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        ToggleState* s = static_cast<ToggleState*>(ctx->Test->UserData);
        s->visible = true;
        s->openA = true;
        s->openB = true;
        s->focusA = false;

        if ((ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_DockingEnable) == 0) {
            ctx->LogInfo("SKIP: docking disabled in this host configuration");
            s->visible = false;
            return;
        }

        const ImGuiID nodeId = ToggleNodeId();
        ImGui::DockBuilderRemoveNode(nodeId);
        ImGui::DockBuilderAddNode(nodeId, ImGuiDockNodeFlags_None);
        ImGui::DockBuilderSetNodeSize(nodeId, ImVec2(400, 300));
        ImGui::DockBuilderDockWindow(kToggleA, nodeId);
        ImGui::DockBuilderDockWindow(kToggleB, nodeId);
        ImGui::DockBuilderFinish(nodeId);
        // Runs on every exit, including an IM_CHECK failure's early return: the private dock node goes, the
        // windows stop drawing, and neither window's settings reach the host's real ini file.
        struct Cleanup {
            ImGuiID Node;
            ToggleState* State;
            ~Cleanup() {
                ImGui::DockBuilderRemoveNode(Node);
                State->visible = false;
                ImGui::ClearWindowSettings(kToggleA);
                ImGui::ClearWindowSettings(kToggleB);
                g_ui.windowExpand.FocusRetries.erase(static_cast<unsigned int>(ImHashStr(kToggleA)));
            }
        } cleanup{nodeId, s};

        ImGuiTabBar* bar = nullptr;
        for (int i = 0; i < 60 && bar == nullptr; ++i) {
            ctx->Yield();
            bar = TabBarOf(kToggleA);
        }
        IM_CHECK(bar != nullptr);

        ImGuiWindow* wa = ImGui::FindWindowByName(kToggleA);
        ImGuiWindow* wb = ImGui::FindWindowByName(kToggleB);
        IM_CHECK(wa != nullptr);
        IM_CHECK(wb != nullptr);

        // B in front: A is the window "behind a sibling" the menu item is asked to raise.
        bar->NextSelectedTabId = wb->TabId;
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(bar->VisibleTabId, wb->TabId);

        // The menu's request: set A's latch and let the helper service it.
        s->focusA = true;
        for (int i = 0; i < 4; ++i) {
            ctx->Yield();
        }
        bar = TabBarOf(kToggleA);
        IM_CHECK(bar != nullptr);
        IM_CHECK_EQ(bar->VisibleTabId, wa->TabId);
        IM_CHECK(!s->focusA); // serviced: the latch is cleared, not held
    };
}

} // namespace

extern "C" void SmatchetRegisterDockedTabFocusTests(ImGuiTestEngine* engine) {
    RegisterDockedSiblingVariant(engine);
    RegisterNotDockedVariant(engine);
    RegisterToggleHelperVariant(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
