// views_editor_header.test.cpp — bucket-E coverage for the Views editor header's action row
// (drawViewsEditorHeader, SmatchetViewsDashboardUi.cpp): Apply & Sync, then Discard, then Delete view
// on one row, with the destructive action last. The row uses plain SameLine flow, so the laid-out
// item rects give the left-to-right order. They are not clipped, so this does not prove a button
// fits the pane. Discard is the one button whose enabled state depends on the draft, so that gate
// is asserted as well.
//
// The button-order case clicks nothing: Apply & Sync would start a backend sync, Delete view would delete
// the view, and Discard would leave a toast over whichever test runs next. The dashboard-keys case does
// press Ctrl+Enter (which syncs, as the view-switch cases do) and the strip's Save, on a view of its own.
//
// SEEDING SEAM: a fresh backend key (cfg.TrackerType flip) bootstraps a default workspace, so
// GetActiveView() is non-null and the editor pane renders (same seam as
// mobile_views_confirm_modal.test.cpp, here on the desktop dashboard).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h" // what reached the disk
#include "FakeTrackerClient.h"    // a tracker with and without a search page
#include "ITrackerBackend.h"
#include "SmatchetUiModeIds.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h" // the undo toast of a deleted view
#include "views_on_disk.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using views_test::ViewOnDisk;
using views_test::WaitWallClock;

namespace {

const char* const kViewsWindow = "###SmatchetViewsDashboard";
const char* const kReseedSentinel = "smatchet_force_reseed_sentinel";
// SmatchetIconLeadingButton pins its id to the English label with "###", so the ref holds whether or
// not the icon font has loaded.
const char* const kApplyRef = "###Apply & Sync";
// Pixel slack for the same-row compare; ImGui rounds item positions.
const float kRowEpsilon = 1.0f;
const int kRowSettleAttempts = 120;

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// The editor pane is a child window, and items inside it hash from the child's own id, so the
// buttons resolve only with the child as the ref. Its name embeds the parent's full title, which
// carries the backend name, so it is matched on the stable "/ViewsEditor_" part.
ImGuiWindow* FindLiveEditorPane() {
    const ImGuiWindow* host = ImGui::FindWindowByName(kViewsWindow);
    if (host == nullptr || !host->Active) {
        return nullptr;
    }
    for (ImGuiWindow* child : host->DC.ChildWindows) {
        // SkipItems, not just Active: the dashboard ignores Begin's return, so a hidden tab's pane
        // still reports Active while submitting nothing.
        if (child->Active && !child->SkipItems && std::strstr(child->Name, "/ViewsEditor_") != nullptr) {
            return child;
        }
    }
    return nullptr;
}

// Hard-fails with the literal ref in the log, so a renamed label cannot degrade the test to a skip.
bool LocateItem(ImGuiTestContext* ctx, const char* label, ImGuiTestItemInfo* out) {
    *out = ctx->ItemInfo(label, ImGuiTestOpFlags_NoError);
    if (out->ID != 0) {
        return true;
    }
    ctx->LogError("Views editor header has no item \"%s\"", label);
    return false;
}

bool IsDisabled(const ImGuiTestItemInfo& item) { return (item.ItemFlags & ImGuiItemFlags_Disabled) != 0; }

struct HeaderRow {
    ImGuiTestItemInfo apply;
    ImGuiTestItemInfo discard;
    ImGuiTestItemInfo del;
};

bool SharesOneRow(const HeaderRow& row) {
    return ImFabs(row.apply.RectFull.Min.y - row.discard.RectFull.Min.y) <= kRowEpsilon &&
           ImFabs(row.discard.RectFull.Min.y - row.del.RectFull.Min.y) <= kRowEpsilon;
}

// The first ItemInfo for a ref yields a frame, and the content above the row can still be moving
// after the backend flip, so a pass can mix two layouts. A pass counts only if no frame elapsed
// during it and the three buttons report one row; a row that never forms is a failure, so this also
// asserts the same-row half of the layout. Focus is re-armed on every attempt: another docked window
// can take the tab at any time, and a pane that stops submitting must be waited on, not failed on.
bool ReadSettledRow(ImGuiTestContext* ctx, HeaderRow* row) {
    int paneMissing = 0;
    for (int i = 0; i < kRowSettleAttempts; ++i) {
        g_ui.requestViewsDashboardFocus = true;
        if (FindLiveEditorPane() == nullptr) {
            ++paneMissing;
            ctx->Yield();
            continue;
        }
        const int frameAtStart = ctx->FrameCount;
        if (!LocateItem(ctx, kApplyRef, &row->apply) || !LocateItem(ctx, "Discard", &row->discard) ||
            !LocateItem(ctx, "Delete view", &row->del)) {
            return false;
        }
        if (ctx->FrameCount == frameAtStart && SharesOneRow(*row)) {
            return true;
        }
        ctx->Yield();
    }
    if (paneMissing == kRowSettleAttempts) {
        ctx->LogError("Views editor pane never became live (%d/%d attempts)", paneMissing, kRowSettleAttempts);
        return false;
    }
    ctx->LogError("Views editor header buttons never shared a row: y = %.1f, %.1f, %.1f", row->apply.RectFull.Min.y,
                  row->discard.RectFull.Min.y, row->del.RectFull.Min.y);
    return false;
}

// Left to right, with no overlap.
void CheckRowOrder(const HeaderRow& row) {
    IM_CHECK_NO_RET(row.apply.RectFull.Max.x <= row.discard.RectFull.Min.x);
    IM_CHECK_NO_RET(row.discard.RectFull.Max.x <= row.del.RectFull.Min.x);
}

// Restores the flags the test mutates. The draft is not copied back: viewDraftId stays on the
// sentinel, so the next draw reloads the draft and its text buffers from the active view, and a later
// test cannot inherit this test's dirty name. Queued side effects of the backend flip (the restarted
// sync, navHistory entries) are not undone, as with the other tests that use this seam.
struct ViewsDashboardStateGuard {
    UiMode uiMode = g_ui.cfg.UiMode;
    std::string tracker = g_ui.cfg.TrackerType;
    bool reachable = g_ui.cfg.BackendHasBeenReachable;
    bool showViews = g_ui.showViewsDashboard;
    ~ViewsDashboardStateGuard() {
        g_ui.requestViewsDashboardFocus = false;
        g_ui.viewDraftId = kReseedSentinel;
        g_ui.showViewsDashboard = showViews;
        g_ui.cfg.UiMode = uiMode;
        g_ui.cfg.TrackerType = tracker;
        g_ui.cfg.BackendHasBeenReachable = reachable;
    }
};

void CheckActionButtonOrder(ImGuiTestContext* ctx) {
    ViewsDashboardStateGuard guard;
    g_ui.cfg.UiMode = UiMode::Desktop;
    g_ui.cfg.TrackerType = "Plane";
    g_ui.cfg.BackendHasBeenReachable = true; // the first-launch gate on drawViewsDashboardWindow
    g_ui.showViewsDashboard = true;
    g_ui.viewDraftId = kReseedSentinel; // start from a clean draft, whatever an earlier test left

    // Re-arm focus each frame: the window docks as a tab, and an inactive tab submits no body.
    ImGuiWindow* pane = nullptr;
    const bool paneLive = YieldUntil(ctx, [&] {
        g_ui.requestViewsDashboardFocus = true;
        pane = FindLiveEditorPane();
        return pane != nullptr && g_ui.viewDraftId != kReseedSentinel;
    });
    IM_CHECK(paneLive);
    ctx->SetRef(pane);

    // A clean draft has nothing to discard; Apply & Sync stays available regardless.
    HeaderRow row;
    IM_CHECK(ReadSettledRow(ctx, &row));
    CheckRowOrder(row);
    IM_CHECK_NO_RET(IsDisabled(row.discard));
    IM_CHECK_NO_RET(!IsDisabled(row.apply));

    // An unsaved edit enables Discard, and the row keeps its order in that state too.
    g_ui.viewDraft.Name += "_dirty";
    ctx->Yield(2);
    IM_CHECK(ReadSettledRow(ctx, &row));
    CheckRowOrder(row);
    IM_CHECK_NO_RET(!IsDisabled(row.discard));
    IM_CHECK_NO_RET(!IsDisabled(row.apply));
}

void RegisterActionButtonOrder(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "ActionButtons_ApplyThenDiscardThenDelete");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        CheckActionButtonOrder(ctx);
        ctx->Yield(); // lands the backend flip-back inside this test, not the next one
    };
}

// ---- View-switch keys (INPUT_UX_AUDIT.md #65) -------------------------------------------------------

// The view.* handlers hop to the UI thread and wait for it, so they run on a worker while the test keeps
// stepping frames.
smatchet::cmd::CommandResult RunCommand(ImGuiTestContext* ctx, AppController* app, const std::string& name,
                                        const nlohmann::json& args) {
    std::future<smatchet::cmd::CommandResult> pending = std::async(std::launch::async, [app, name, args] {
        smatchet::cmd::CommandContext cmdCtx;
        cmdCtx.ConfirmedDestructive = true; // view.delete, for the clean-up
        return app->Commands().Dispatch(name, args, cmdCtx);
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    return pending.get();
}

std::string CurrentViewId(ImGuiTestContext* ctx, AppController* app) {
    const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.current", nlohmann::json::object());
    return r.Ok && r.Data ? r.Data->value("id", std::string()) : std::string();
}

// The saved views in list order (the order view.next steps through).
std::vector<std::string> ViewIdsInOrder(ImGuiTestContext* ctx, AppController* app) {
    nlohmann::json args;
    args["limit"] = 500;
    const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.list", args);
    std::vector<std::string> ids;
    if (r.Ok && r.Data && r.Data->contains("items")) {
        for (const auto& item : (*r.Data)["items"]) {
            ids.push_back(item.value("id", std::string()));
        }
    }
    return ids;
}

// The id `step` places from `id` in `ids`, wrapping.
std::string Neighbour(const std::vector<std::string>& ids, const std::string& id, int step) {
    const int n = static_cast<int>(ids.size());
    for (int i = 0; i < n; ++i) {
        if (ids[static_cast<std::size_t>(i)] == id) {
            return ids[static_cast<std::size_t>(((i + step) % n + n) % n)];
        }
    }
    return std::string();
}

bool WaitForCurrentView(ImGuiTestContext* ctx, AppController* app, const std::string& id) {
    for (int i = 0; i < 60; ++i) {
        if (CurrentViewId(ctx, app) == id) {
            return true;
        }
        ctx->Yield();
    }
    return false;
}

// Ctrl+PageDown / Ctrl+PageUp (view.next / view.previous) move the active view one step through the list
// and back, and ask before switching when the Views editor holds unapplied edits.
void CheckViewSwitchKeys(ImGuiTestContext* ctx, AppController* app) {
    // Two views of its own, so there is always a next and a previous.
    std::vector<std::string> created;
    for (const char* name : {"zz input keys view A", "zz input keys view B"}) {
        nlohmann::json args;
        args["name"] = name;
        const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.create", args);
        IM_CHECK_NO_RET(r.Ok);
        if (r.Ok && r.Data) {
            created.push_back(r.Data->value("id", std::string()));
        }
    }
    IM_CHECK_NO_RET(created.size() == 2);
    if (created.size() == 2) {
        ctx->Yield(3); // the deferred create lands
        const std::vector<std::string> ids = ViewIdsInOrder(ctx, app);
        IM_CHECK_NO_RET(ids.size() >= 2);
        const std::string start = CurrentViewId(ctx, app);
        IM_CHECK_NO_RET(!start.empty());
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        ImGui::ClearActiveID(); // a global chord: no text field holds the caret

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_PageDown);
        const std::string next = Neighbour(ids, start, 1);
        const bool movedNext = WaitForCurrentView(ctx, app, next);
        if (!movedNext) {
            ctx->LogError("Ctrl+PageDown did not switch from '%s' to the next view '%s'", start.c_str(), next.c_str());
        }
        IM_CHECK_NO_RET(movedNext);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_PageUp);
        const bool movedBack = WaitForCurrentView(ctx, app, start);
        if (!movedBack) {
            ctx->LogError("Ctrl+PageUp did not switch back to '%s'", start.c_str());
        }
        IM_CHECK_NO_RET(movedBack);

        // Unapplied edits in the Views editor are not thrown away by the key: it asks first (the same
        // "Discard changes?" a sidebar click raises), keeps the draft and stays on the active view.
        g_ui.cfg.BackendHasBeenReachable = true; // the first-launch gate on drawViewsDashboardWindow
        g_ui.showViewsDashboard = true;
        ImGuiWindow* editor = nullptr;
        const bool draftLive = YieldUntil(ctx, [&] {
            g_ui.requestViewsDashboardFocus = true;
            editor = FindLiveEditorPane();
            return editor != nullptr && g_ui.viewDraftId == start;
        });
        IM_CHECK_NO_RET(draftLive);
        if (draftLive) {
            g_ui.viewDraft.Name += "_unapplied";
            ctx->Yield(2);
            ImGui::ClearActiveID();
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_PageDown);
            // The dashboard turns the show flag into the open popup on the next draw, so the pending id,
            // which stays until the question is answered, is the lasting sign that it was asked.
            const bool asked = YieldUntil(ctx, [] { return !g_ui.viewsPendingActivateId.empty(); }, 60);
            if (!asked) {
                ctx->LogError("Ctrl+PageDown with unapplied editor edits did not ask before switching");
            }
            IM_CHECK_NO_RET(asked);
            IM_CHECK_NO_RET(CurrentViewId(ctx, app) == start);                            // nothing was switched
            IM_CHECK_NO_RET(g_ui.viewDraft.Name.find("_unapplied") != std::string::npos); // the draft is kept
            // Esc answers the question as Cancel does: it clears the pending switch and keeps the view.
            ctx->KeyPress(ImGuiKey_Escape);
            const bool answered = YieldUntil(ctx, [] { return g_ui.viewsPendingActivateId.empty(); }, 60);
            IM_CHECK_NO_RET(answered);
            IM_CHECK_NO_RET(CurrentViewId(ctx, app) == start);

            // view.activate (what the palette's view switcher runs) asks the same question for the same draft,
            // and says so in its result instead of switching.
            nlohmann::json activate;
            activate["id"] = next;
            const smatchet::cmd::CommandResult byId = RunCommand(ctx, app, "view.activate", activate);
            IM_CHECK_NO_RET(byId.Ok);
            IM_CHECK_NO_RET(byId.Data && byId.Data->value("pendingConfirm", std::string()) == next);
            IM_CHECK_NO_RET(byId.Data && (*byId.Data)["activated"].is_null());
            IM_CHECK_STR_EQ_NO_RET(g_ui.viewsPendingActivateId.c_str(), next.c_str());
            IM_CHECK_NO_RET(CurrentViewId(ctx, app) == start);
            IM_CHECK_NO_RET(g_ui.viewDraft.Name.find("_unapplied") != std::string::npos);
            ctx->Yield(2);
            ctx->KeyPress(ImGuiKey_Escape);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.viewsPendingActivateId.empty(); }, 60));
            g_ui.viewDraftId = kReseedSentinel; // the next case starts from a clean draft
            ctx->Yield(2);
        }

        // view.switcher opens the palette on the views by name: typing part of a name and Enter switches to it
        // through view.activate (no unapplied draft now, so no question).
        g_ui.requestViewsDashboardFocus = false;
        g_ui.showViewsDashboard = false; // the palette is the only window that wants the keyboard
        ctx->Yield(3);
        ImGui::ClearActiveID();
        const std::string target = (start == created[1]) ? created[0] : created[1];
        const char* targetWord = (target == created[1]) ? "zz input keys view B" : "zz input keys view A";
        IM_CHECK_NO_RET(RunCommand(ctx, app, "view.switcher", nlohmann::json::object()).Ok);
        const bool paletteUp = YieldUntil(
            ctx,
            [] {
                const ImGuiWindow* w = ImGui::FindWindowByName("##cmdpalette");
                return w != nullptr && w->Active;
            },
            60);
        IM_CHECK_NO_RET(paletteUp);
        if (paletteUp) {
            // The palette puts the caret in its own search box when it opens, so the keys go straight there.
            // (No ItemInput: in this harness it closed the live palette before the first key.)
            ctx->Yield(2);
            ctx->SetRef("##cmdpalette");
            ctx->KeyChars(targetWord);
            ctx->Yield(2);
            const ImGuiTestItemInfo query = ctx->ItemInfo("##cmdq");
            IM_CHECK_NO_RET(query.ID != 0 && ImGui::GetActiveID() == query.ID); // the typing went to the palette
            ctx->KeyPress(ImGuiKey_Enter);
            const bool switched = WaitForCurrentView(ctx, app, target);
            if (!switched) {
                ctx->LogError("view.switcher: Enter on '%s' did not switch to '%s'", targetWord, target.c_str());
            }
            IM_CHECK_NO_RET(switched);
        }

        g_ui.requestViewsDashboardFocus = false;
    }
    for (const std::string& id : created) {
        nlohmann::json del;
        del["id"] = id;
        RunCommand(ctx, app, "view.delete", del);
    }
}

void RegisterViewSwitchKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "ViewKeys_CtrlPageDownUpAndDirtyDraftAsks");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        ViewsDashboardStateGuard guard;
        g_ui.cfg.UiMode = UiMode::Desktop;
        CheckViewSwitchKeys(ctx, app);
        ctx->Yield();
    };
}

// ---- Views sidebar search and the title rename (INPUT_UX_AUDIT.md #5, #65; one-matcher plan) ------------

// The sidebar's list child, live this frame. Items in it hash from the sidebar child's own id.
ImGuiWindow* FindLiveSidebarChild(const char* namePart) {
    const ImGuiWindow* host = ImGui::FindWindowByName(kViewsWindow);
    if (host == nullptr || !host->Active) {
        return nullptr;
    }
    std::vector<const ImGuiWindow*> stack(1, host);
    while (!stack.empty()) {
        const ImGuiWindow* w = stack.back();
        stack.pop_back();
        for (ImGuiWindow* child : w->DC.ChildWindows) {
            if (child->Active && !child->SkipItems && std::strstr(child->Name, namePart) != nullptr) {
                return child;
            }
            stack.push_back(child);
        }
    }
    return nullptr;
}

void SetSidebarSearch(const char* text) {
    std::memset(g_ui.viewsSidebarSearchBuf, 0, sizeof(g_ui.viewsSidebarSearchBuf));
#if defined(_MSC_VER)
    strncpy_s(g_ui.viewsSidebarSearchBuf, sizeof(g_ui.viewsSidebarSearchBuf), text, _TRUNCATE);
#else
    std::strncpy(g_ui.viewsSidebarSearchBuf, text, sizeof(g_ui.viewsSidebarSearchBuf) - 1);
#endif
}

// Vertices the last frame drew in `w` in the theme's match-mark colour: SmatchetMatchHighlight's marks.
int MatchMarkVertices(const ImGuiWindow* w) {
    if (w == nullptr || w->DrawList == nullptr) {
        return 0;
    }
    const ImU32 mark = ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
    int n = 0;
    for (const ImDrawVert& v : w->DrawList->VtxBuffer) {
        n += v.col == mark ? 1 : 0;
    }
    return n;
}

// Opens the dashboard on `viewId` with a clean draft and returns its live editor pane (nullptr on timeout).
ImGuiWindow* OpenDashboardOn(ImGuiTestContext* ctx, AppController* app, const std::string& viewId) {
    nlohmann::json activate;
    activate["id"] = viewId;
    if (!RunCommand(ctx, app, "view.activate", activate).Ok) {
        ctx->LogError("view.activate '%s' failed", viewId.c_str());
        IM_CHECK_NO_RET(false); // LogError alone does not fail the test
        return nullptr;
    }
    g_ui.cfg.BackendHasBeenReachable = true; // the first-launch gate on drawViewsDashboardWindow
    g_ui.showViewsDashboard = true;
    g_ui.viewsTitleEditing = false;
    g_ui.viewDraftId = kReseedSentinel;
    ImGuiWindow* editor = nullptr;
    const bool live = YieldUntil(ctx, [&] {
        g_ui.requestViewsDashboardFocus = true;
        editor = FindLiveEditorPane();
        return editor != nullptr && g_ui.viewDraftId == viewId;
    });
    if (!live) {
        ctx->LogError("Views dashboard never showed view '%s'", viewId.c_str());
        IM_CHECK_NO_RET(live);
        return nullptr;
    }
    return editor;
}

// The sidebar child, live, with the dashboard kept in front (nullptr on timeout).
ImGuiWindow* WaitForSidebar(ImGuiTestContext* ctx) {
    ImGuiWindow* sidebar = nullptr;
    YieldUntil(ctx, [&] {
        g_ui.requestViewsDashboardFocus = true;
        sidebar = FindLiveSidebarChild("/ViewsSidebar_");
        return sidebar != nullptr;
    });
    return sidebar;
}

// Waits until the views list is live and its match marks satisfy `wantMarks`; reports whether it got there.
template <typename Want> bool WaitForListMarks(ImGuiTestContext* ctx, Want wantMarks) {
    return YieldUntil(
        ctx,
        [&] {
            g_ui.requestViewsDashboardFocus = true;
            const ImGuiWindow* list = FindLiveSidebarChild("/ViewsSidebarList_");
            return list != nullptr && wantMarks(MatchMarkVertices(list));
        },
        60);
}

// Types `query` into the search (with the caret in it), presses `chord`, and returns the current view after.
std::string PressInSidebarSearch(ImGuiTestContext* ctx, AppController* app, ImGuiWindow* sidebar, const char* query,
                                 ImGuiKeyChord chord) {
    SetSidebarSearch(query);
    ctx->Yield(2);
    ctx->SetRef(sidebar);
    ctx->ItemNavActivate("##ViewsSidebarSearch"); // the caret in the search box, without a mouse path
    ctx->KeyPress(chord);
    ctx->Yield(5);
    ImGui::ClearActiveID();
    return CurrentViewId(ctx, app);
}

// 1. A bare Enter in the views search opens the first view it lists: with "alpha" active, search "kilo", a word
// only the other view holds, so the list has one row whatever the scorer's tie-breaks. The listed row marks the
// letters that matched. Ctrl+Enter (the dashboard's Apply & Sync key) and Enter on a blank search open nothing.
void CheckSidebarEnterAndMarks(ImGuiTestContext* ctx, AppController* app, const std::vector<std::string>& created) {
    if (OpenDashboardOn(ctx, app, created[0]) == nullptr) {
        return;
    }
    ImGuiWindow* sidebar = WaitForSidebar(ctx);
    IM_CHECK_NO_RET(sidebar != nullptr);
    if (sidebar == nullptr) {
        return;
    }
    SetSidebarSearch("kilo");
    const bool marked = WaitForListMarks(ctx, [](int n) { return n > 0; });
    if (!marked) {
        ctx->LogError("The views list drew no match mark for the search 'kilo'");
    }
    IM_CHECK_NO_RET(marked);

    const std::string afterCtrlEnter = PressInSidebarSearch(ctx, app, sidebar, "kilo", ImGuiMod_Ctrl | ImGuiKey_Enter);
    IM_CHECK_STR_EQ_NO_RET(afterCtrlEnter.c_str(), created[0].c_str());
    const std::string afterBlankEnter = PressInSidebarSearch(ctx, app, sidebar, "   ", ImGuiKey_Enter);
    IM_CHECK_STR_EQ_NO_RET(afterBlankEnter.c_str(), created[0].c_str());

    PressInSidebarSearch(ctx, app, sidebar, "kilo", ImGuiKey_Enter);
    const bool opened = WaitForCurrentView(ctx, app, created[1]);
    if (!opened) {
        ctx->LogError("Enter in the views search did not open the view it lists");
    }
    IM_CHECK_NO_RET(opened);

    // Up/Down in the search pick a row and Enter opens it (#65). Both views are listed for their shared words,
    // in store order (alpha, kilo); kilo is active now. Down from no pick highlights alpha.
    SetSidebarSearch("zz sidebar keys");
    ctx->Yield(2);
    ctx->SetRef(sidebar);
    ctx->ItemNavActivate("##ViewsSidebarSearch");
    ctx->KeyPress(ImGuiKey_DownArrow);
    ctx->Yield();
    IM_CHECK_EQ_NO_RET(g_ui.viewsSidebarHighlight, 0);
    // The caret stayed in the box: the arrow moved the pick, not the keyboard focus.
    IM_CHECK_NO_RET(ImGui::GetActiveID() == ctx->GetID("##ViewsSidebarSearch"));
    ctx->KeyPress(ImGuiKey_Enter);
    const bool openedPicked = WaitForCurrentView(ctx, app, created[0]);
    if (!openedPicked) {
        ctx->LogError("Down then Enter in the views search did not open the picked view");
    }
    IM_CHECK_NO_RET(openedPicked);
    ImGui::ClearActiveID();

    // Up from no pick wraps to the last row, and typing drops the pick.
    ctx->Yield(2);
    ctx->SetRef(sidebar);
    ctx->ItemNavActivate("##ViewsSidebarSearch");
    ctx->KeyPress(ImGuiKey_UpArrow);
    ctx->Yield();
    IM_CHECK_EQ_NO_RET(g_ui.viewsSidebarHighlight, 1);
    ctx->KeyChars(" ");
    ctx->Yield();
    IM_CHECK_EQ_NO_RET(g_ui.viewsSidebarHighlight, -1);
    ImGui::ClearActiveID();

    SetSidebarSearch("");
    IM_CHECK_NO_RET(WaitForListMarks(ctx, [](int n) { return n == 0; }));
}

// Types `text` into the title field once Rename is on and its caret has settled, then presses `key`; reports
// whether the edit ended.
bool TypeIntoTitle(ImGuiTestContext* ctx, const char* text, ImGuiKey key) {
    if (!YieldUntil(ctx, [] { return g_ui.viewsTitleEditing; }, 30)) {
        ctx->LogError("Rename did not open the title field");
        return false;
    }
    ctx->Yield(2); // the field takes the caret on the frame it first draws
    ctx->KeyChars(text);
    ctx->KeyPress(key);
    return YieldUntil(ctx, [] { return !g_ui.viewsTitleEditing; }, 30);
}

// 2. Rename puts the caret in the title with the name selected: typing replaces it, Enter keeps it, Esc puts
// the name back.
void CheckTitleRename(ImGuiTestContext* ctx, AppController* app, const std::vector<std::string>& created) {
    ImGuiWindow* editor = OpenDashboardOn(ctx, app, created[0]);
    if (editor == nullptr) {
        return;
    }
    ctx->SetRef(editor);
    ctx->ItemClick("Rename");
    IM_CHECK_NO_RET(TypeIntoTitle(ctx, "renamed by keys", ImGuiKey_Enter));
    if (g_ui.viewDraft.Name != "renamed by keys") {
        ctx->LogError("Rename did not select the name for typing: draft name is '%s'", g_ui.viewDraft.Name.c_str());
    }
    IM_CHECK_NO_RET(g_ui.viewDraft.Name == "renamed by keys");

    const std::string before = g_ui.viewDraft.Name;
    ctx->ItemClick("Rename");
    IM_CHECK_NO_RET(TypeIntoTitle(ctx, "x", ImGuiKey_Escape));
    IM_CHECK_STR_EQ_NO_RET(g_ui.viewDraft.Name.c_str(), before.c_str());

    // Ctrl+Enter with the caret still in the field saves the typed name, trimmed like Enter does.
    ctx->ItemClick("Rename");
    IM_CHECK(YieldUntil(ctx, [] { return g_ui.viewsTitleEditing; }, 30));
    ctx->Yield(2);
    ctx->KeyChars("renamed and applied ");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    ctx->Yield(3);
    IM_CHECK_NO_RET(!g_ui.viewsTitleEditing);
    nlohmann::json args;
    args["id"] = created[0];
    const smatchet::cmd::CommandResult saved = RunCommand(ctx, app, "view.get", args);
    IM_CHECK(saved.Ok && saved.Data);
    IM_CHECK_STR_EQ_NO_RET(saved.Data->value("name", std::string()).c_str(), "renamed and applied");
    g_ui.viewDraftId = kReseedSentinel; // drop an edit a failed check left
    ctx->Yield(2);
}

// The Name field on the Filter tab writes each keystroke to the draft.
void CheckFilterTabName(ImGuiTestContext* ctx, AppController* app, const std::vector<std::string>& created) {
    ImGuiWindow* editor = OpenDashboardOn(ctx, app, created[0]);
    if (editor == nullptr) {
        return;
    }
    const std::string before = g_ui.viewDraft.Name;
    ctx->SetRef(editor);
    ctx->ItemClick("**/Filter");
    ctx->ItemInput("**/##ViewNameInput");
    ctx->KeyPress(ImGuiKey_End);
    ctx->KeyChars(" two");
    ctx->Yield();
    IM_CHECK_STR_EQ_NO_RET(g_ui.viewDraft.Name.c_str(), (before + " two").c_str());
    ImGui::ClearActiveID();
    g_ui.viewDraftId = kReseedSentinel; // drop the unapplied name
    ctx->Yield(2);
}

// A name of any length survives the title and the Filter tab's Name field: no edit, Esc, and typing at its end.
void CheckLongNameIsKeptWhole(ImGuiTestContext* ctx, AppController* app) {
    const std::string longName = "zz sidebar keys " + std::string(200, 'n') + " end";
    nlohmann::json args;
    args["name"] = longName;
    const smatchet::cmd::CommandResult made = RunCommand(ctx, app, "view.create", args);
    IM_CHECK_NO_RET(made.Ok && made.Data);
    if (!made.Ok || !made.Data) {
        return;
    }
    const std::string id = made.Data->value("id", std::string());
    ctx->Yield(3); // the deferred create lands
    if (ImGuiWindow* editor = OpenDashboardOn(ctx, app, id)) {
        ctx->SetRef(editor);
        ctx->ItemClick("Rename");
        IM_CHECK_NO_RET(TypeIntoTitle(ctx, "x", ImGuiKey_Escape));
        IM_CHECK_STR_EQ_NO_RET(g_ui.viewDraft.Name.c_str(), longName.c_str());

        ctx->ItemClick("Rename");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.viewsTitleEditing; }, 30));
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_End);
        IM_CHECK_NO_RET(TypeIntoTitle(ctx, "ing", ImGuiKey_Enter));
        IM_CHECK_STR_EQ_NO_RET(g_ui.viewDraft.Name.c_str(), (longName + "ing").c_str());

        ctx->ItemClick("**/Filter");
        ctx->ItemInput("**/##ViewNameInput");
        ctx->KeyPress(ImGuiKey_End);
        ctx->KeyChars("s");
        ctx->Yield();
        IM_CHECK_STR_EQ_NO_RET(g_ui.viewDraft.Name.c_str(), (longName + "ings").c_str());
        ImGui::ClearActiveID();
        g_ui.viewDraftId = kReseedSentinel; // drop the unapplied rename
        ctx->Yield(2);
    }
    nlohmann::json del;
    del["id"] = id;
    RunCommand(ctx, app, "view.delete", del);
}

// 3. Rename... in a row's right-click menu takes the caret too, with no window focused beforehand.
void CheckMenuRename(ImGuiTestContext* ctx, AppController* app, const std::vector<std::string>& created) {
    if (OpenDashboardOn(ctx, app, created[0]) == nullptr) {
        return;
    }
    ImGuiWindow* list = nullptr;
    YieldUntil(ctx, [&] {
        g_ui.requestViewsDashboardFocus = true;
        list = FindLiveSidebarChild("/ViewsSidebarList_");
        return list != nullptr;
    });
    IM_CHECK_NO_RET(list != nullptr);
    if (list == nullptr) {
        return;
    }
    g_ui.requestViewsDashboardFocus = false;
    ImGui::FocusWindow(nullptr);
    ctx->Yield(2);
    ctx->SetRef(list);
    // NoFocusWindow: a right-click does not focus the window it lands in, and the engine must not either.
    ctx->ItemClick((created[0] + "/##row").c_str(), ImGuiMouseButton_Right, ImGuiTestOpFlags_NoFocusWindow);
    ctx->ItemClick("//$FOCUSED/Rename...");
    IM_CHECK_NO_RET(TypeIntoTitle(ctx, "renamed from the menu", ImGuiKey_Enter));
    if (g_ui.viewDraft.Name != "renamed from the menu") {
        ctx->LogError("Rename... from the row menu left the caret elsewhere: draft name is '%s'",
                      g_ui.viewDraft.Name.c_str());
    }
    IM_CHECK_NO_RET(g_ui.viewDraft.Name == "renamed from the menu");
    g_ui.viewDraftId = kReseedSentinel; // drop the unapplied rename
    ctx->Yield(2);
}

// 4. Rename... on another row while a rename was left open without the caret is a new rename: it brings the editor to
// the front again.
void CheckMenuRenameOverAnOpenOne(ImGuiTestContext* ctx, AppController* app, const std::vector<std::string>& created) {
    ImGuiWindow* editor = OpenDashboardOn(ctx, app, created[0]);
    if (editor == nullptr) {
        return;
    }
    ImGuiWindow* const list = FindLiveSidebarChild("/ViewsSidebarList_");
    IM_CHECK_NO_RET(list != nullptr);
    if (list == nullptr) {
        return;
    }
    g_ui.requestViewsDashboardFocus = false;
    ImGui::FocusWindow(nullptr);
    ctx->Yield(2);
    g_ui.viewsTitleEditing = true; // open, already drawn, and no window has the keyboard
    g_ui.viewsTitleWasEditing = true;
    ctx->Yield(3);
    IM_CHECK_NO_RET(g_ui.viewsTitleEditing);
    IM_CHECK_NO_RET(ImGui::GetCurrentContext()->NavWindow != editor);

    ctx->SetRef(list);
    ctx->ItemClick((created[1] + "/##row").c_str(), ImGuiMouseButton_Right, ImGuiTestOpFlags_NoFocusWindow);
    ctx->ItemClick("//$FOCUSED/Rename...");
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.viewDraftId == created[1] && g_ui.viewsTitleEditing; }, 30));
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return ImGui::GetCurrentContext()->NavWindow == editor; }, 30));

    g_ui.viewDraftId = kReseedSentinel; // ends the rename
    ctx->Yield(2);
}

void CheckSidebarSearchAndRename(ImGuiTestContext* ctx, AppController* app) {
    std::vector<std::string> created;
    for (const char* name : {"zz sidebar keys alpha", "zz sidebar keys kilo"}) {
        nlohmann::json args;
        args["name"] = name;
        const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.create", args);
        IM_CHECK_NO_RET(r.Ok);
        if (r.Ok && r.Data) {
            created.push_back(r.Data->value("id", std::string()));
        }
    }
    IM_CHECK_NO_RET(created.size() == 2);
    if (created.size() == 2) {
        ctx->Yield(3); // the deferred create lands
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        CheckSidebarEnterAndMarks(ctx, app, created);
        SetSidebarSearch("");
        CheckTitleRename(ctx, app, created);
        CheckLongNameIsKeptWhole(ctx, app);
        CheckFilterTabName(ctx, app, created);
        ctx->SetInputMode(ImGuiInputSource_Mouse);
        CheckMenuRename(ctx, app, created);
        CheckMenuRenameOverAnOpenOne(ctx, app, created);
        g_ui.requestViewsDashboardFocus = false;
    }
    for (const std::string& id : created) {
        nlohmann::json del;
        del["id"] = id;
        RunCommand(ctx, app, "view.delete", del);
    }
}

void RegisterSidebarSearchAndRename(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "Sidebar_EnterOpensFirstMarksMatchRenameSelects");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        ViewsDashboardStateGuard guard;
        g_ui.cfg.UiMode = UiMode::Desktop;
        CheckSidebarSearchAndRename(ctx, app);
        g_ui.viewsTitleEditing = false;
        ctx->Yield();
    };
}

// ---- View-delete Undo (INPUT_UX_AUDIT.md #90; docs/plans/input-ux-w2-view-delete-undo.md) -----------

bool HasView(ImGuiTestContext* ctx, AppController* app, const std::string& id) {
    const std::vector<std::string> ids = ViewIdsInOrder(ctx, app);
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// Sets the latch Delete view sets, and waits for the top-of-frame delete to run.
bool DeleteThroughLatch(ImGuiTestContext* ctx, AppController* app, const std::string& id, const char* name) {
    g_ui.viewsPendingDeleteId = id;
    g_ui.viewsPendingDeleteToastName = name;
    g_ui.viewsPendingDeleteActive = true;
    for (int i = 0; i < 60; ++i) {
        ctx->Yield();
        if (!g_ui.viewsPendingDeleteActive && !HasView(ctx, app, id)) {
            return true;
        }
    }
    return false;
}

// The toast history is not time-bound, unlike the live toast (1.8 s), so a slow lane cannot miss it.
bool RestoredToastRaised(const char* name) {
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        if (entry.Title == "View restored" && entry.Message == name) {
            return true;
        }
    }
    return false;
}

bool WaitForView(ImGuiTestContext* ctx, AppController* app, const std::string& id) {
    for (int i = 0; i < 60; ++i) {
        if (HasView(ctx, app, id)) {
            return true;
        }
        ctx->Yield();
    }
    return false;
}

// The "View deleted" toast's Undo puts the view back under its id. Deleting the active view and undoing it
// makes it active again; undoing the delete of another view brings it back without switching away from the
// view the user is on.
void CheckViewDeleteUndo(ImGuiTestContext* ctx, AppController* app) {
    const char* const kNameA = "zz undo delete view A";
    const char* const kNameB = "zz undo delete view B";
    const char* const kJqlB = "project = ZZUNDO ORDER BY key";
    std::vector<std::string> created;
    for (const char* name : {kNameA, kNameB}) {
        nlohmann::json args;
        args["name"] = name;
        if (std::strcmp(name, kNameB) == 0) {
            args["jql"] = kJqlB; // the restored active view's query reaches the grid config
        }
        const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.create", args);
        IM_CHECK_NO_RET(r.Ok);
        if (r.Ok && r.Data) {
            created.push_back(r.Data->value("id", std::string()));
        }
    }
    IM_CHECK_NO_RET(created.size() == 2);
    if (created.size() == 2) {
        ctx->Yield(3); // the deferred create lands
        const std::string idA = created[0];
        const std::string idB = created[1];
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.DismissAllLive();
        toasts.ClearHistory(); // RestoredToastRaised reads the history
        ctx->Yield(2);
        IM_CHECK_NO_RET(CurrentViewId(ctx, app) == idB); // the last one created is active

        // The active view: deleted, then back and active again.
        IM_CHECK_NO_RET(DeleteThroughLatch(ctx, app, idB, kNameB));
        IM_CHECK_NO_RET(CurrentViewId(ctx, app) != idB);
        IM_CHECK_NO_RET(toasts.LiveUndoableCount() == 1);
        IM_CHECK_NO_RET(toasts.HasLive("View deleted", kNameB));
        IM_CHECK_NO_RET(toasts.UndoNewest());
        const bool backB = WaitForView(ctx, app, idB);
        if (!backB) {
            ctx->LogError("Undo did not bring the deleted active view '%s' back", idB.c_str());
        }
        IM_CHECK_NO_RET(backB);
        IM_CHECK_NO_RET(WaitForCurrentView(ctx, app, idB));
        IM_CHECK_NO_RET(toasts.LiveUndoableCount() == 0);
        IM_CHECK_NO_RET(RestoredToastRaised(kNameB));
        // The editor and the grid query follow the restored view, as they followed its neighbour at delete.
        IM_CHECK_NO_RET(g_ui.viewDraft.Id == idB);
        IM_CHECK_NO_RET(g_ui.cfg.JqlQuery == kJqlB);

        // Another view: back, and the active view stays B.
        IM_CHECK_NO_RET(DeleteThroughLatch(ctx, app, idA, kNameA));
        IM_CHECK_NO_RET(CurrentViewId(ctx, app) == idB);
        IM_CHECK_NO_RET(toasts.UndoNewest());
        const bool backA = WaitForView(ctx, app, idA);
        if (!backA) {
            ctx->LogError("Undo did not bring the deleted view '%s' back", idA.c_str());
        }
        IM_CHECK_NO_RET(backA);
        ctx->Yield(2);
        IM_CHECK_NO_RET(CurrentViewId(ctx, app) == idB);
        toasts.DismissAllLive();
        ctx->Yield(2);
    }
    for (const std::string& id : created) {
        nlohmann::json del;
        del["id"] = id;
        RunCommand(ctx, app, "view.delete", del);
    }
}

void RegisterViewDeleteUndo(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "DeleteUndo_BringsViewBackKeepsCurrentView");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        ViewsDashboardStateGuard guard;
        g_ui.cfg.UiMode = UiMode::Desktop;
        CheckViewDeleteUndo(ctx, app);
        // A failed check can leave the undoable "View deleted" toast live; a later test's Ctrl+Z must not undo it.
        SmatchetToastManager::Instance().DismissAllLive();
        g_ui.viewsPendingDeleteActive = false;
        g_ui.viewsPendingDeleteId.clear();
        g_ui.viewsPendingDeleteToastName.clear();
        g_ui.viewsPendingRestore = false;
        g_ui.viewsPendingRestorePayload = ViewDefinition();
        g_ui.viewsPendingRestoreDraft = ViewDefinition();
        g_ui.viewsPendingRestoreWasActive = false;
        g_ui.viewsPendingRestoreBackendKey.clear();
        g_ui.viewsPendingRestorePaneIds.clear();
        g_ui.viewsPendingRestoreFallbackId.clear();
        g_ui.viewsPendingRestoreFocusedPaneId.clear();
        ctx->Yield();
    };
}

// ---- Dashboard keys and the unsaved-query strip -------------------------------------------------------

std::string ViewNameOf(ImGuiTestContext* ctx, AppController* app, const std::string& id) {
    nlohmann::json args;
    args["limit"] = 500;
    const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.list", args);
    if (r.Ok && r.Data && r.Data->contains("items")) {
        for (const auto& item : (*r.Data)["items"]) {
            if (item.value("id", std::string()) == id) {
                return item.value("name", std::string());
            }
        }
    }
    return std::string();
}

// With the dashboard holding the keyboard, Ctrl+Enter applies the editor's draft and Alt+N creates a view (the
// dashboard's own new-view key: Ctrl+N is "new issue" app-wide, see global_action_keys.test.cpp).
void CheckDashboardKeys(ImGuiTestContext* ctx, AppController* app, const std::string& viewId) {
    // Checked, not just logged: a dashboard that never opens must fail this case, not skip its key presses.
    const bool opened = OpenDashboardOn(ctx, app, viewId) != nullptr;
    IM_CHECK_NO_RET(opened);
    if (!opened) {
        return;
    }
    g_ui.viewDraft.Name = "zz dashboard keys applied";
    ctx->Yield(2);
    ImGui::ClearActiveID();
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    const bool applied =
        YieldUntil(ctx, [&] { return ViewNameOf(ctx, app, viewId) == "zz dashboard keys applied"; }, 60);
    if (!applied) {
        ctx->LogError("Ctrl+Enter in the Views dashboard did not apply the draft");
    }
    IM_CHECK_NO_RET(applied);

    const std::vector<std::string> before = ViewIdsInOrder(ctx, app);
    g_ui.requestViewsDashboardFocus = true;
    ctx->Yield(3);
    ImGui::ClearActiveID();
    ctx->KeyPress(ImGuiMod_Alt | ImGuiKey_N);
    const bool created = YieldUntil(ctx, [&] { return ViewIdsInOrder(ctx, app).size() == before.size() + 1; }, 60);
    if (!created) {
        ctx->LogError("Alt+N in the Views dashboard did not create a view");
    }
    IM_CHECK_NO_RET(created);
    for (const std::string& id : ViewIdsInOrder(ctx, app)) {
        if (std::find(before.begin(), before.end(), id) == before.end()) {
            nlohmann::json del;
            del["id"] = id;
            RunCommand(ctx, app, "view.delete", del);
        }
    }
    // Deleting the new view moved the active view to a neighbour; the strip case saves the active view, so
    // hand it back to this case's own view.
    nlohmann::json activate;
    activate["id"] = viewId;
    g_ui.viewDraftId = kReseedSentinel;
    ctx->Yield(2);
    IM_CHECK_NO_RET(RunCommand(ctx, app, "view.activate", activate).Ok);
    ctx->Yield(2);
}

// The strip a query edit raises over the grid: its Save button persists the view and takes the strip down.
void CheckUnsavedStripSave(ImGuiTestContext* ctx) {
    g_ui.showViewsDashboard = false;
    g_ui.viewsDirty = true;
    ImGuiWindow* strip = nullptr;
    const bool stripUp = YieldUntil(ctx, [&] {
        g_ui.requestActiveProjectFocus = true;
        const ImGuiWindow* host = ImGui::FindWindowByName("Smatchet - Active Project");
        strip = nullptr;
        if (host != nullptr && host->Active) {
            for (ImGuiWindow* child : host->DC.ChildWindows) {
                if (child->Active && std::strstr(child->Name, "UnsavedQueryStrip") != nullptr) {
                    strip = child;
                }
            }
        }
        return strip != nullptr;
    });
    IM_CHECK_NO_RET(stripUp);
    if (stripUp) {
        ctx->SetRef(strip);
        ctx->ItemClick("Save");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.viewsDirty; }, 60));
    }
    g_ui.requestActiveProjectFocus = false;
    g_ui.viewsDirty = false;
}

void RegisterDashboardKeysAndStrip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "DashboardKeys_ApplyAndNew_StripSaveButton");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        ViewsDashboardStateGuard guard;
        g_ui.cfg.UiMode = UiMode::Desktop;
        g_ui.cfg.BackendHasBeenReachable = true;
        const std::string startView = CurrentViewId(ctx, app);
        nlohmann::json args;
        args["name"] = "zz dashboard keys";
        const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.create", args);
        IM_CHECK_NO_RET(r.Ok && r.Data);
        if (!r.Ok || !r.Data) {
            return;
        }
        const std::string id = r.Data->value("id", std::string());
        ctx->Yield(3); // the deferred create lands
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        CheckDashboardKeys(ctx, app, id);
        ctx->SetInputMode(ImGuiInputSource_Mouse);
        CheckUnsavedStripSave(ctx);
        g_ui.requestViewsDashboardFocus = false;
        nlohmann::json del;
        del["id"] = id;
        RunCommand(ctx, app, "view.delete", del);
        if (!startView.empty()) {
            nlohmann::json back;
            back["id"] = startView;
            RunCommand(ctx, app, "view.activate", back);
        }
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield();
    };
}

// ---- The editor's tabs: field ticks and sort keys, and the sidebar splitter ------------------------------

bool HasColumn(const ViewDefinition& view, const std::string& key) {
    return std::any_of(view.Columns.begin(), view.Columns.end(), [&](const ViewColumn& c) { return c.Key == key; });
}

// Clicks `ref` with no toast over it: "View saved" and "View created" lie on top of the editor.
void ClickClearOfToasts(ImGuiTestContext* ctx, const std::string& ref) {
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->Yield(2);
    ctx->ItemClick(ref.c_str());
}

// Opens the editor on a tab and points the refs at the pane; false (and a failed check) on timeout.
bool OpenEditorTab(ImGuiTestContext* ctx, AppController* app, const std::string& viewId, const char* tab) {
    ImGuiWindow* pane = OpenDashboardOn(ctx, app, viewId);
    IM_CHECK_RETV(pane != nullptr, false);
    ctx->SetRef(pane);
    ClickClearOfToasts(ctx, std::string("##ViewsEditorTabs/") + tab);
    ctx->Yield(2);
    return true;
}

// Clicks a view's row in the sidebar, as a user switches views.
void ClickSidebarRow(ImGuiTestContext* ctx, const std::string& viewId) {
    ImGuiWindow* list = FindLiveSidebarChild("/ViewsSidebarList_");
    IM_CHECK_NO_RET(list != nullptr);
    if (list != nullptr) {
        ctx->SetRef(list);
        ClickClearOfToasts(ctx, viewId + "/##row");
        ctx->Yield(3);
    }
}

// The tick box of `fieldId` in the Fields tab: 1 ticked, 0 not, -1 when the tab does not show it.
int FieldTick(ImGuiTestContext* ctx, const std::string& fieldId) {
    ImGuiWindow* list = FindLiveSidebarChild("/##AvailableScroll_");
    if (list == nullptr) {
        return -1;
    }
    ctx->SetRef(list);
    const ImGuiTestItemInfo box = ctx->ItemInfo(("##ViewField_" + fieldId).c_str(), ImGuiTestOpFlags_NoError);
    if (box.ID == 0) {
        return -1;
    }
    return (box.StatusFlags & ImGuiItemStatusFlags_Checked) != 0 ? 1 : 0;
}

void ClickFieldTick(ImGuiTestContext* ctx, const std::string& fieldId) {
    ctx->SetRef(FindLiveSidebarChild("/##AvailableScroll_"));
    ClickClearOfToasts(ctx, "##ViewField_" + fieldId);
    ctx->Yield(2);
}

void ClickApplyAndSync(ImGuiTestContext* ctx) {
    ctx->SetRef(FindLiveEditorPane());
    ClickClearOfToasts(ctx, kApplyRef);
    ctx->Yield(3);
}

// Runs `body(a, b)` over two views of its own, and removes them.
void WithTwoViews(ImGuiTestContext* ctx, AppController* app,
                  const std::function<void(const std::string&, const std::string&)>& body) {
    ViewsDashboardStateGuard guard;
    g_ui.cfg.UiMode = UiMode::Desktop;
    g_ui.cfg.BackendHasBeenReachable = true;
    const bool queryUnsaved = g_ui.viewsDirty;
    g_ui.viewsDirty = false; // an unsaved query left by another test would hold back the layout autosave
    const std::string startView = CurrentViewId(ctx, app);
    std::vector<std::string> created;
    for (const char* name : {"zz editor tabs A", "zz editor tabs B"}) {
        nlohmann::json args;
        args["name"] = name;
        const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.create", args);
        IM_CHECK_NO_RET(r.Ok && r.Data);
        if (r.Ok && r.Data) {
            created.push_back(r.Data->value("id", std::string()));
        }
        ctx->Yield(3); // the deferred create lands
    }
    if (created.size() == 2) {
        SetSidebarSearch("");
        g_ui.fieldSearchBuf[0] = '\0';
        body(created[0], created[1]);
    }
    g_ui.requestViewsDashboardFocus = false;
    g_ui.viewsPendingActivateId.clear();
    g_ui.viewDraftId = kReseedSentinel; // drop a draft a failed check left, so the switch back does not ask
    ctx->Yield(2);
    for (const std::string& id : created) {
        nlohmann::json del;
        del["id"] = id;
        RunCommand(ctx, app, "view.delete", del);
    }
    if (!startView.empty()) {
        nlohmann::json back;
        back["id"] = startView;
        RunCommand(ctx, app, "view.activate", back);
    }
    g_ui.viewsDirty = queryUnsaved;
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->Yield();
}

// A tick in the Fields tab: kept in the draft, asked about on a switch, saved by Apply & Sync, and still there
// after going to another view and back. Clearing every field sticks the same way.
void CheckFieldTicks(ImGuiTestContext* ctx, AppController* app, const std::string& a, const std::string& b) {
    if (!OpenEditorTab(ctx, app, a, "Fields")) {
        return;
    }
    app->RefreshFieldCatalog(g_ui.cfg);
    ctx->Yield(2);
    // The last catalog field the view does not show: the end of the list is where a truncated copy lost ticks.
    std::string field;
    for (const TrackerField& f : *app->GetAvailableFields()) {
        if (f.Id != "id" && FieldTick(ctx, f.Id) == 0) {
            field = f.Id;
        }
    }
    IM_CHECK(!field.empty());
    const std::string column = "field:" + field;

    ClickFieldTick(ctx, field);
    IM_CHECK_EQ_NO_RET(FieldTick(ctx, field), 1);
    IM_CHECK_NO_RET(!HasColumn(g_ui.viewDraftBase, column)); // not saved yet
    ClickApplyAndSync(ctx);
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return HasColumn(ViewOnDisk(a), column); }));

    ClickSidebarRow(ctx, b);
    IM_CHECK_STR_EQ(g_ui.viewDraftId.c_str(), b.c_str()); // nothing unsaved, so no question
    IM_CHECK_EQ_NO_RET(FieldTick(ctx, field), 0);         // the tick did not leak into the other view
    ClickSidebarRow(ctx, a);
    IM_CHECK_STR_EQ(g_ui.viewDraftId.c_str(), a.c_str());
    IM_CHECK_EQ_NO_RET(FieldTick(ctx, field), 1);

    // Unsaved: the switch asks. Discarding drops the change, saving keeps it.
    ClickFieldTick(ctx, field);
    ClickSidebarRow(ctx, b);
    IM_CHECK_STR_EQ(g_ui.viewDraftId.c_str(), a.c_str());
    ctx->ItemClick("//$FOCUSED/Discard & switch");
    ctx->Yield(3);
    IM_CHECK_STR_EQ(g_ui.viewDraftId.c_str(), b.c_str());
    ClickSidebarRow(ctx, a);
    IM_CHECK_EQ_NO_RET(FieldTick(ctx, field), 1);
    ClickFieldTick(ctx, field);
    ClickSidebarRow(ctx, b);
    ctx->ItemClick("//$FOCUSED/Save & switch");
    ctx->Yield(3);
    IM_CHECK_STR_EQ(g_ui.viewDraftId.c_str(), b.c_str());
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return !HasColumn(ViewOnDisk(a), column); }));
    ClickSidebarRow(ctx, a);
    IM_CHECK_EQ_NO_RET(FieldTick(ctx, field), 0);

    ctx->SetRef(FindLiveSidebarChild("/ViewsFieldsAvailable_"));
    ClickClearOfToasts(ctx, "Clear visible");
    ClickApplyAndSync(ctx);
    ClickSidebarRow(ctx, b);
    ClickSidebarRow(ctx, a);
    IM_CHECK_STR_EQ(g_ui.viewDraftId.c_str(), a.c_str());
    for (const ViewColumn& c : g_ui.viewDraft.Columns) {
        IM_CHECK_STR_EQ_NO_RET(c.Key.c_str(), "id");
    }
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] {
        const ViewDefinition saved = ViewOnDisk(a);
        return saved.Id == a && saved.Fields.empty();
    }));
}

// The Sort tab: add a key, step its direction, remove it. Each change is saved on its own.
void CheckSortTab(ImGuiTestContext* ctx, AppController* app, const std::string& a) {
    if (!OpenEditorTab(ctx, app, a, "Sort")) {
        return;
    }
    const auto savedDirection = [&a](int want) {
        const ViewDefinition saved = ViewOnDisk(a);
        return saved.SortSpecs.size() == 1 && saved.SortSpecs[0].ColumnKey == "id" &&
               saved.SortSpecs[0].Direction == want;
    };
    IM_CHECK_NO_RET(ViewOnDisk(a).SortSpecs.empty());
    ctx->SetRef(FindLiveEditorPane());
    ClickClearOfToasts(ctx, "##ViewsEditorTabs/Sort/+ Add sort key");
    ctx->ItemClick("//$FOCUSED/ID");
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return savedDirection(1); }));
    const auto clickInRow = [ctx](const char* item) {
        ctx->SetRef(FindLiveSidebarChild("/##SortScroll_"));
        ClickClearOfToasts(ctx, std::string("$$0/") + item);
    };
    clickInRow("Asc");
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return savedDirection(2); }));
    clickInRow("Desc"); // to "no direction", which the file leaves out
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return ViewOnDisk(a).SortSpecs.empty(); }));
    clickInRow("\xE2\x80\x94");
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return savedDirection(1); }));
    clickInRow("X");
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return ViewOnDisk(a).SortSpecs.empty(); }));
}

// The direction the focused pane's grid is sorted in on its first sort key: 0 when unsorted, -1 when no grid is drawn.
int GridSortDirection() {
    const ImGuiWindow* paneWindow = ImGui::FindWindowByName(g_ui.focusedPane().cachedWindowName.c_str());
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (int n = 0; paneWindow != nullptr && n < g.Tables.GetMapSize(); ++n) {
        ImGuiTable* table = g.Tables.TryGetMapData(n);
        if (table == nullptr || table->OuterWindow == nullptr || table->OuterWindow->RootWindow != paneWindow ||
            table->LastFrameActive < g.FrameCount - 1 || (table->Flags & ImGuiTableFlags_Sortable) == 0) {
            continue;
        }
        for (int c = 0; c < table->ColumnsCount; ++c) {
            if (table->Columns[c].SortOrder == 0) {
                return static_cast<int>(table->Columns[c].SortDirection);
            }
        }
        return 0;
    }
    return -1;
}

// The Sort tab sorts the grid at once: every edit reaches the pane that shows the view, not only the file.
void CheckSortTabSortsGrid(ImGuiTestContext* ctx, AppController* app, const std::string& a) {
    if (!OpenEditorTab(ctx, app, a, "Sort")) {
        return;
    }
    const auto gridSorted = [ctx](int want) {
        return YieldUntil(ctx, [want] { return GridSortDirection() == want; }, 60);
    };
    IM_CHECK(gridSorted(0)); // the grid is drawn, unsorted
    ctx->SetRef(FindLiveEditorPane());
    ClickClearOfToasts(ctx, "##ViewsEditorTabs/Sort/+ Add sort key");
    ctx->ItemClick("//$FOCUSED/ID");
    IM_CHECK_NO_RET(gridSorted(1));
    const auto clickInRow = [ctx](const char* item) {
        ctx->SetRef(FindLiveSidebarChild("/##SortScroll_"));
        ClickClearOfToasts(ctx, std::string("$$0/") + item);
    };
    clickInRow("Asc");
    IM_CHECK_NO_RET(gridSorted(2));
    clickInRow("X");
    IM_CHECK_NO_RET(gridSorted(0));
}

// Waits for the toast that names `viewName`, checks its title and type, and that the action raised no second one.
// The sync an action starts raises toasts of its own, which name no view.
void CheckOneToast(ImGuiTestContext* ctx, const char* title, const std::string& viewName, ToastType type) {
    const auto raised = [&viewName] {
        std::vector<ToastHistoryEntry> named;
        for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
            if (entry.Message.find(viewName) != std::string::npos) {
                named.push_back(entry);
            }
        }
        return named;
    };
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !raised().empty(); }, 60));
    ctx->Yield(5);
    const std::vector<ToastHistoryEntry> named = raised();
    IM_CHECK_EQ_NO_RET(static_cast<int>(named.size()), 1);
    if (!named.empty()) {
        IM_CHECK_STR_EQ_NO_RET(named.front().Title.c_str(), title);
        IM_CHECK_STR_EQ_NO_RET(named.front().Message.c_str(), viewName.c_str());
        IM_CHECK_NO_RET(named.front().Type == type);
    }
    SmatchetToastManager::Instance().ClearHistory();
}

// Save, discard, duplicate and delete each answer with one toast that names the view.
void CheckViewToasts(ImGuiTestContext* ctx, AppController* app, const std::string& a) {
    if (!OpenEditorTab(ctx, app, a, "Sort")) {
        return;
    }
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    const std::string name = "zz editor tabs A";
    toasts.ClearHistory();
    ClickApplyAndSync(ctx);
    CheckOneToast(ctx, "View saved", name, ToastType::Success);

    g_ui.viewDraft.Name += " edited";
    ctx->Yield(2);
    ctx->SetRef(FindLiveEditorPane());
    ClickClearOfToasts(ctx, "Discard");
    CheckOneToast(ctx, "Discarded changes", name, ToastType::Info);

    const std::vector<std::string> before = ViewIdsInOrder(ctx, app);
    const auto openRowMenu = [ctx, &toasts](const std::string& viewId) {
        toasts.DismissAllLive();
        ctx->Yield(2);
        ctx->SetRef(FindLiveSidebarChild("/ViewsSidebarList_"));
        ctx->ItemClick((viewId + "/##row").c_str(), ImGuiMouseButton_Right);
    };
    openRowMenu(a);
    ctx->ItemClick("//$FOCUSED/Duplicate");
    CheckOneToast(ctx, "View duplicated", name + " (copy)", ToastType::Success);
    std::string copy;
    for (const std::string& id : ViewIdsInOrder(ctx, app)) {
        if (std::find(before.begin(), before.end(), id) == before.end()) {
            copy = id;
        }
    }
    IM_CHECK(!copy.empty());
    openRowMenu(copy);
    ctx->ItemClick("//$FOCUSED/Delete view"); // at once: nothing is asked
    CheckOneToast(ctx, "View deleted", name + " (copy)", ToastType::Success);
    IM_CHECK_NO_RET(!HasView(ctx, app, copy));
}

bool SetViewJql(ImGuiTestContext* ctx, AppController* app, const std::string& id, const std::string& jql) {
    nlohmann::json which;
    which["id"] = id;
    nlohmann::json args;
    args["jql"] = jql;
    const bool ok = RunCommand(ctx, app, "view.activate", which).Ok && RunCommand(ctx, app, "view.update", args).Ok;
    ctx->Yield(3);
    return ok;
}

const char* const kQueryField = "##ViewsEditorTabs/Filter/##JQLEmbedded";

// A copy of a view that is not the active one becomes active with its own query, not the one of the view before.
void CheckDuplicateRunsItsQuery(ImGuiTestContext* ctx, AppController* app, const std::string& a, const std::string& b) {
    IM_CHECK(SetViewJql(ctx, app, b, "project = BBB"));
    IM_CHECK(SetViewJql(ctx, app, a, "project = AAA"));
    IM_CHECK(OpenDashboardOn(ctx, app, a) != nullptr);
    g_ui.navHistory.Push(NavigationEntry{"project = AAA"});
    const std::vector<std::string> before = ViewIdsInOrder(ctx, app);
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->Yield(2);
    ctx->SetRef(FindLiveSidebarChild("/ViewsSidebarList_"));
    ctx->ItemClick((b + "/##row").c_str(), ImGuiMouseButton_Right);
    ctx->ItemClick("//$FOCUSED/Duplicate");
    ctx->Yield(3);
    IM_CHECK_EQ_NO_RET(static_cast<int>(ViewIdsInOrder(ctx, app).size()), static_cast<int>(before.size()) + 1);
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), "project = BBB");
    const NavigationEntry* ran = g_ui.navHistory.Current(); // each sync pushes the query it runs
    IM_CHECK_NO_RET(ran != nullptr && ran->Jql == "project = BBB");
    for (const std::string& id : ViewIdsInOrder(ctx, app)) {
        if (std::find(before.begin(), before.end(), id) == before.end()) {
            nlohmann::json del;
            del["id"] = id;
            RunCommand(ctx, app, "view.delete", del);
        }
    }
}

// New view from an editor draft with one more column: the query is the same, but the rows on screen were fetched
// without that field, so the grid asks again.
void CheckNewViewWithAColumnSyncs(ImGuiTestContext* ctx, AppController* app, const std::string& a) {
    IM_CHECK(SetViewJql(ctx, app, a, "project = AAA"));
    IM_CHECK(OpenDashboardOn(ctx, app, a) != nullptr);
    const std::vector<std::string> before = ViewIdsInOrder(ctx, app);
    ViewColumn added;
    added.Key = "field:customfield_90001";
    g_ui.viewDraft.Columns.push_back(added);
    g_ui.navHistory.Push(NavigationEntry{"sentinel"}); // each sync pushes the query it runs
    IM_CHECK_NO_RET(RunCommand(ctx, app, "view.dashboard.new_view", nlohmann::json::object()).Ok);
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return ViewIdsInOrder(ctx, app).size() == before.size() + 1; }, 30));
    const NavigationEntry* ran = g_ui.navHistory.Current();
    IM_CHECK_NO_RET(ran != nullptr && ran->Jql == "project = AAA");
    for (const std::string& id : ViewIdsInOrder(ctx, app)) {
        if (std::find(before.begin(), before.end(), id) == before.end()) {
            RunCommand(ctx, app, "view.delete", {{"id", id}});
        }
    }
}

// A query of any length survives an edit whole.
void CheckLongQueries(ImGuiTestContext* ctx, AppController* app, const std::string& a) {
    const std::string query = "project = AAA AND summary ~ \"" + std::string(9000, 'x') + "\"";
    IM_CHECK(SetViewJql(ctx, app, a, query));
    if (!OpenEditorTab(ctx, app, a, "Filter")) {
        return;
    }
    ctx->SetRef(FindLiveEditorPane());
    ctx->ItemInput(kQueryField);
    ctx->KeyPress(ImGuiKey_End);
    ctx->KeyChars(" ");
    ctx->Yield(2);
    IM_CHECK_NO_RET(g_ui.viewDraft.Jql == query + " ");
    ImGui::ClearActiveID();
}

// "Add to view query" in the User Info window writes the query in the form of the pane's own tracker: on Plane a JSON
// object with the issue's own project.
void CheckAddToQueryOnPlane(ImGuiTestContext* ctx, AppController* app, const std::string& viewId) {
    IM_CHECK(static_cast<bool>(g_ui.onUserInfoAddToQuery));
    const std::string planeQuery = R"({"project_id":"p-1","state":"open"})";
    IM_CHECK(RunCommand(ctx, app, "view.activate", {{"id", viewId}}).Ok);
    IM_CHECK(RunCommand(ctx, app, "view.update", {{"id", viewId}, {"jql", planeQuery}}).Ok);
    const std::string paneId = g_ui.focusedPaneId;
    const bool onPlane = YieldUntil(ctx, [&] {
        const GridPane* pane = FindGridPaneById(g_ui.gridPanes, paneId);
        return pane != nullptr && pane->backendKey == "Plane" && pane->viewId == viewId;
    });
    IM_CHECK(onPlane);

    const bool queryUnsaved = g_ui.viewsDirty;
    g_ui.onUserInfoAddToQuery(paneId, "PROJ-7");
    const nlohmann::json applied = nlohmann::json::parse(g_ui.cfg.JqlQuery, nullptr, false);
    if (applied != nlohmann::json({{"project_id", "PROJ"}, {"key", "PROJ-7"}})) {
        ctx->LogError("query on the Plane pane: %s", g_ui.cfg.JqlQuery.c_str());
    }
    IM_CHECK_NO_RET(applied == nlohmann::json({{"project_id", "PROJ"}, {"key", "PROJ-7"}}));
    g_ui.viewsDirty = queryUnsaved; // the view is deleted with the test
    g_ui.viewsHasOriginalSnapshot = false;
}

bool FieldCatalogFixtureActive() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform
#endif
    const char* fixture = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return fixture != nullptr && std::strstr(fixture, "grid-spreadsheet") != nullptr;
}

void RegisterEditorTabs(ImGuiTestEngine* engine) {
    // In the group that runs on the grid-spreadsheet fixture, the one with a field catalog to tick.
    ImGuiTest* fields = IM_REGISTER_TEST(engine, "GridSpreadsheet", "ViewsEditor_FieldTicksSurviveSwitch");
    fields->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr || !FieldCatalogFixtureActive()) {
            ctx->LogInfo("SKIP: grid-spreadsheet fixture not active");
            return;
        }
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string& b) { CheckFieldTicks(ctx, app, a, b); });
    };
    ImGuiTest* sortGrid = IM_REGISTER_TEST(engine, "GridSpreadsheet", "ViewsEditor_SortTabSortsGridAtOnce");
    sortGrid->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr || !FieldCatalogFixtureActive()) {
            ctx->LogInfo("SKIP: grid-spreadsheet fixture not active");
            return;
        }
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string&) { CheckSortTabSortsGrid(ctx, app, a); });
    };
    ImGuiTest* sort = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "SortTab_KeyAddedSteppedRemoved");
    sort->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string&) { CheckSortTab(ctx, app, a); });
    };
    ImGuiTest* addToQuery = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "UserInfo_AddToQueryFitsPlane");
    addToQuery->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        const std::string query = g_ui.cfg.JqlQuery;
        const auto fields = g_ui.cfg.SelectedFields;
        ViewsDashboardStateGuard guard;
        g_ui.cfg.TrackerType = "Plane";
        ctx->Yield(3); // the views and the focused pane follow the tracker
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string&) { CheckAddToQueryOnPlane(ctx, app, a); });
        g_ui.cfg.JqlQuery = query;
        g_ui.cfg.SelectedFields = fields;
    };
    ImGuiTest* dup = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "Duplicate_RunsTheCopysQuery");
    dup->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app,
                     [&](const std::string& a, const std::string& b) { CheckDuplicateRunsItsQuery(ctx, app, a, b); });
    };
    ImGuiTest* column = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "NewView_WithAColumnAsksForItsData");
    column->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app,
                     [&](const std::string& a, const std::string&) { CheckNewViewWithAColumnSyncs(ctx, app, a); });
    };
    ImGuiTest* longQuery = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "FilterTab_LongQueryIsNotCut");
    longQuery->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string&) { CheckLongQueries(ctx, app, a); });
    };
    ImGuiTest* toasts = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "Toasts_OnePerActionNamingTheView");
    toasts->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string&) { CheckViewToasts(ctx, app, a); });
    };
}

// Toasts titled `title` since the history was cleared.
int ToastsTitled(const char* title) {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    return static_cast<int>(std::count_if(history.begin(), history.end(),
                                          [title](const ToastHistoryEntry& e) { return e.Title == title; }));
}

// The Filter tab's query field, typed over and left with the caret in it.
void TypeEditorQuery(ImGuiTestContext* ctx, const std::string& query) {
    ctx->SetRef(FindLiveEditorPane());
    ClickClearOfToasts(ctx, "**/##JQLEmbedded");
    ctx->KeyCharsReplace(query.c_str());
    ctx->Yield(2);
}

// The Views editor's query field (INPUT_UX_AUDIT.md #64, #3281, #3282): Enter runs the query as an unsaved edit, and
// Ctrl+Enter saves it, once. A query that cannot be sent is not saved, by the key or by "Save & switch". A query over
// the old 511 bytes survives an edit whole.
void CheckEditorQueryKeys(ImGuiTestContext* ctx, AppController* app, const std::string& a, const std::string& b) {
    if (!OpenEditorTab(ctx, app, a, "Filter")) {
        return;
    }
    const std::string saved = g_ui.viewDraft.Jql;
    SmatchetToastManager::Instance().ClearHistory();

    TypeEditorQuery(ctx, "summary ~ zqxeditor");
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK(YieldUntil(ctx, [] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == "summary ~ zqxeditor"; }));
    IM_CHECK_EQ_NO_RET(ToastsTitled("View saved"), 0);
    ctx->SetRef(FindLiveEditorPane());
    ClickClearOfToasts(ctx, "Discard");
    IM_CHECK(YieldUntil(ctx, [&saved] { return !g_ui.viewsDirty && g_ui.cfg.JqlQuery == saved; }));
    IM_CHECK_STR_EQ_NO_RET(g_ui.viewJqlEditor.buf.c_str(), saved.c_str());

    TypeEditorQuery(ctx, "(status = Open");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return ToastsTitled("View not saved") == 1; }, 60));
    IM_CHECK_STR_EQ_NO_RET(g_ui.viewDraft.Jql.c_str(), "(status = Open"); // kept, to be fixed
    ClickSidebarRow(ctx, b);
    ClickClearOfToasts(ctx, "//$FOCUSED/Save & switch");
    ctx->Yield(3);
    IM_CHECK_EQ_NO_RET(ToastsTitled("View not saved"), 2);
    IM_CHECK_STR_EQ_NO_RET(CurrentViewId(ctx, app).c_str(), a.c_str());
    IM_CHECK_EQ_NO_RET(ToastsTitled("View saved"), 0);

    const std::string longQuery = "summary ~ zqxlong OR summary ~ " + std::string(600, 'q');
    TypeEditorQuery(ctx, longQuery);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    IM_CHECK(YieldUntil(ctx, [] { return ToastsTitled("View saved") > 0; }, 120));
    ctx->Yield(3);
    IM_CHECK_EQ_NO_RET(ToastsTitled("View saved"), 1);
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return ViewOnDisk(a).Jql == longQuery; }));
    ctx->SetRef(FindLiveEditorPane());
    ClickClearOfToasts(ctx, "**/##JQLEmbedded");
    ctx->KeyPress(ImGuiKey_End);
    ctx->KeyChars("x");
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.cfg.JqlQuery == longQuery + "x"; }, 60));
    IM_CHECK_NO_RET(!WaitWallClock(ctx, [&] { return ViewOnDisk(a).Jql != longQuery; }, 1)); // Enter saved nothing
}

void RegisterEditorQueryKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "Query_EnterRunsUnsavedCtrlEnterSaves");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app,
                     [&](const std::string& a, const std::string& b) { CheckEditorQueryKeys(ctx, app, a, b); });
    };
}

// A query run and not saved never becomes the view's saved query (the store writes a view whole): not by going to
// another view, and not by deleting the view and undoing that. The deleted view's editor keeps what was typed.
void CheckUnsavedQueryIsNotSaved(ImGuiTestContext* ctx, AppController* app, const std::string& a,
                                 const std::string& b) {
    if (!OpenEditorTab(ctx, app, a, "Filter")) {
        return;
    }
    const std::string saved = g_ui.viewDraft.Jql;
    const std::string typed = "summary ~ zqxunsaved";
    IM_CHECK(WaitWallClock(ctx, [&] { return ViewOnDisk(a).Id == a; }));
    TypeEditorQuery(ctx, typed);
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK(YieldUntil(ctx, [&] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == typed; }));
    // An apply leaves the draft equal to the live view, so the switch asks nothing.
    nlohmann::json toB;
    toB["id"] = b;
    IM_CHECK(RunCommand(ctx, app, "view.activate", toB).Ok);
    IM_CHECK(WaitForCurrentView(ctx, app, b));
    IM_CHECK_NO_RET(!g_ui.viewsDirty);
    IM_CHECK_NO_RET(!WaitWallClock(ctx, [&] { return ViewOnDisk(a).Jql == typed; }, 1));
    IM_CHECK_STR_EQ_NO_RET(ViewOnDisk(a).Jql.c_str(), saved.c_str());

    // The same by the view picker above the grid.
    if (!OpenEditorTab(ctx, app, a, "Filter")) {
        return;
    }
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), saved.c_str());
    TypeEditorQuery(ctx, typed);
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK(YieldUntil(ctx, [&] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == typed; }));
    ctx->SetRef("Smatchet - Active Project");
    ctx->ItemClick("##ViewSelectorCombo");
    ctx->Yield(3); // the filter box takes the keyboard
    ctx->KeyCharsReplaceEnter("zz editor tabs B");
    IM_CHECK(WaitForCurrentView(ctx, app, b));
    IM_CHECK_NO_RET(!g_ui.viewsDirty);
    IM_CHECK_NO_RET(!WaitWallClock(ctx, [&] { return ViewOnDisk(a).Jql == typed; }, 1));
    IM_CHECK_STR_EQ_NO_RET(ViewOnDisk(a).Jql.c_str(), saved.c_str());

    if (!OpenEditorTab(ctx, app, a, "Filter")) {
        return;
    }
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), saved.c_str());
    TypeEditorQuery(ctx, typed);
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK(YieldUntil(ctx, [&] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == typed; }));
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->Yield(2);
    IM_CHECK(DeleteThroughLatch(ctx, app, a, "zz editor tabs A"));
    IM_CHECK_NO_RET(!g_ui.viewsDirty);
    IM_CHECK(SmatchetToastManager::Instance().UndoNewest());
    IM_CHECK(WaitForCurrentView(ctx, app, a));
    ctx->Yield(3);
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), saved.c_str());
    IM_CHECK_STR_EQ_NO_RET(g_ui.viewDraft.Jql.c_str(), typed.c_str());
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return ViewOnDisk(a).Id == a; }));
    IM_CHECK_STR_EQ_NO_RET(ViewOnDisk(a).Jql.c_str(), saved.c_str());
}

void RegisterUnsavedQueryIsNotSaved(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "UnsavedQuery_NotSavedBySwitchOrDeleteUndo");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app,
                     [&](const std::string& a, const std::string& b) { CheckUnsavedQueryIsNotSaved(ctx, app, a, b); });
        g_ui.viewsPendingRestoreDraft = ViewDefinition();
    };
}

// A command that writes the store while a query is unsaved changes what it names and nothing else.
void CheckCommandsKeepUnsavedQueryUnsaved(ImGuiTestContext* ctx, AppController* app, const std::string& a,
                                          const std::string& b) {
    if (!OpenEditorTab(ctx, app, a, "Filter")) {
        return;
    }
    const std::string saved = g_ui.viewDraft.Jql;
    const std::string typed = "summary ~ zqxunsaved";
    TypeEditorQuery(ctx, typed);
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK(YieldUntil(ctx, [&] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == typed; }));
    // The view the user is on already, by the command and by the picker above the grid: no switch, so the query stays.
    nlohmann::json same;
    same["id"] = a;
    const smatchet::cmd::CommandResult again = RunCommand(ctx, app, "view.activate", same);
    IM_CHECK_NO_RET(again.Ok && again.Data && again.Data->value("unchanged", false));
    ctx->SetRef("Smatchet - Active Project");
    ctx->ItemClick("##ViewSelectorCombo");
    ctx->Yield(3); // the filter box takes the keyboard
    ctx->KeyCharsReplaceEnter("zz editor tabs A");
    ctx->Yield(5);
    IM_CHECK_NO_RET(g_ui.viewsDirty);
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), typed.c_str());
    nlohmann::json width;
    width["key"] = "id";
    width["width"] = 137.0;
    IM_CHECK_NO_RET(RunCommand(ctx, app, "view.set_column_width", width).Ok);
    nlohmann::json rename;
    rename["name"] = "zz editor tabs A2";
    IM_CHECK_NO_RET(RunCommand(ctx, app, "view.update", rename).Ok);
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return ViewOnDisk(a).Name == "zz editor tabs A2"; }));
    IM_CHECK_STR_EQ_NO_RET(ViewOnDisk(a).Jql.c_str(), saved.c_str());
    IM_CHECK_NO_RET(g_ui.viewsDirty);
    // Deleting another view leaves the user on this one, its query still unsaved.
    nlohmann::json del;
    del["id"] = b;
    IM_CHECK_NO_RET(RunCommand(ctx, app, "view.delete", del).Ok);
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return ViewOnDisk(b).Id.empty(); }));
    IM_CHECK_STR_EQ_NO_RET(CurrentViewId(ctx, app).c_str(), a.c_str());
    IM_CHECK_STR_EQ_NO_RET(ViewOnDisk(a).Jql.c_str(), saved.c_str());
    IM_CHECK_NO_RET(g_ui.viewsDirty);
    // A query the caller names is saved, and ends the unsaved one.
    const std::string named = "summary ~ zqxnamed";
    nlohmann::json query;
    query["jql"] = named;
    IM_CHECK_NO_RET(RunCommand(ctx, app, "view.update", query).Ok);
    IM_CHECK_NO_RET(!g_ui.viewsDirty);
    IM_CHECK_NO_RET(WaitWallClock(ctx, [&] { return ViewOnDisk(a).Jql == named; }));
}

void RegisterCommandsKeepUnsavedQueryUnsaved(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "UnsavedQuery_NotSavedByViewCommands");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string& b) {
            CheckCommandsKeepUnsavedQueryUnsaved(ctx, app, a, b);
        });
    };
}

// The editor pane of the mobile Views page, which has no window of its own (nullptr when it is not drawn).
ImGuiWindow* FindMobileEditorPane() {
    for (ImGuiWindow* window : GImGui->Windows) {
        if (window->Active && !window->SkipItems && std::strstr(window->Name, "##MobileShell") != nullptr &&
            std::strstr(window->Name, "/ViewsEditor_") != nullptr) {
            return window;
        }
    }
    return nullptr;
}

// A query run on the mobile Views page, where no grid is drawn, is still unsaved once the grid shows the view: its
// Save / Discard strip stays, and leaving the view does not save the query.
void CheckUnsavedQueryOutlivesHiddenGrid(ImGuiTestContext* ctx, AppController* app, const std::string& a,
                                         const std::string& b) {
    struct MobileGuard {
        MobilePage page = g_ui.mobilePage;
        ~MobileGuard() {
            g_ui.mobilePage = page;
            g_ui.cfg.UiMode = UiMode::Desktop;
        }
    } mobileGuard;
    IM_CHECK(WaitWallClock(ctx, [&] { return ViewOnDisk(a).Id == a; }));
    const std::string saved = ViewOnDisk(a).Jql;
    const std::string typed = "summary ~ zqxhidden";
    g_ui.cfg.UiMode = UiMode::Mobile;
    g_ui.mobilePageSeeded = true;
    g_ui.mobilePage = MobilePage::Views;
    ctx->Yield(3);
    nlohmann::json view;
    view["id"] = a;
    IM_CHECK(RunCommand(ctx, app, "view.activate", view).Ok);
    g_ui.viewDraftId = kReseedSentinel;
    IM_CHECK(YieldUntil(ctx, [&] { return FindMobileEditorPane() != nullptr && g_ui.viewDraftId == a; }));
    IM_CHECK_STR_NE(g_ui.focusedPane().lastGridActiveViewId.c_str(), a.c_str()); // the grid has not shown it yet
    ctx->SetRef(FindMobileEditorPane());
    ClickClearOfToasts(ctx, "##ViewsEditorTabs/Filter");
    ctx->Yield(2);
    ctx->SetRef(FindMobileEditorPane());
    ClickClearOfToasts(ctx, "**/##JQLEmbedded");
    ctx->KeyCharsReplace(typed.c_str());
    ctx->Yield(2);
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK(YieldUntil(ctx, [&] { return g_ui.viewsDirty && g_ui.cfg.JqlQuery == typed; }));

    g_ui.mobilePage = MobilePage::Grid;
    IM_CHECK(YieldUntil(ctx, [&] { return g_ui.focusedPane().lastGridActiveViewId == a; }));
    ctx->Yield(2);
    IM_CHECK_NO_RET(g_ui.viewsDirty);
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.JqlQuery.c_str(), typed.c_str());

    view["id"] = b;
    IM_CHECK(RunCommand(ctx, app, "view.activate", view).Ok);
    IM_CHECK_NO_RET(!g_ui.viewsDirty);
    IM_CHECK_NO_RET(!WaitWallClock(ctx, [&] { return ViewOnDisk(a).Jql == typed; }, 1));
    IM_CHECK_STR_EQ_NO_RET(ViewOnDisk(a).Jql.c_str(), saved.c_str());
}

void RegisterUnsavedQueryOutlivesHiddenGrid(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "UnsavedQuery_AppliedWhileTheGridIsHidden");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        WithTwoViews(ctx, app, [&](const std::string& a, const std::string& b) {
            CheckUnsavedQueryOutlivesHiddenGrid(ctx, app, a, b);
        });
    };
}

// The sidebar's width is the user's: dragging the splitter saves it for the next launch.
void CheckSidebarSplitter(ImGuiTestContext* ctx, AppController* app) {
    ViewsDashboardStateGuard guard;
    g_ui.cfg.UiMode = UiMode::Desktop;
    const float before = g_ui.cfg.ViewsSidebarWidth;
    const bool opened = OpenDashboardOn(ctx, app, CurrentViewId(ctx, app)) != nullptr;
    IM_CHECK(opened);
    g_ui.cfg.ViewsSidebarWidth = 200.0f;
    ctx->Yield(2);
    ctx->SetRef(kViewsWindow);
    const float shown = g_ui.cfg.ViewsSidebarWidth; // clamped to what the window leaves room for
    ctx->ItemDragWithDelta("##ViewsSidebarSplitter", ImVec2(-15.0f, 0.0f));
    const float dragged = g_ui.cfg.ViewsSidebarWidth;
    IM_CHECK_LT_NO_RET(dragged, shown - 5.0f);
    IM_CHECK_NO_RET(
        WaitWallClock(ctx, [&] { return ImFabs(ConfigManager::LoadSaved().ViewsSidebarWidth - dragged) < 0.5f; }));
    g_ui.cfg.ViewsSidebarWidth = before;
    ConfigManager::Update([before](TrackerConfig& c) { c.ViewsSidebarWidth = before; });
}

void RegisterSidebarSplitter(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsEditorHeader", "SidebarSplitter_DragIsSaved");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        CheckSidebarSplitter(ctx, app);
        ctx->Yield();
    };
}

// ---- "Open in browser" on the Filter tab ----------------------------------------------------------------

// The button is on only while the tracker has a search page for the query. Never clicked: that would open a browser.
void CheckOpenInBrowserFollowsTracker(ImGuiTestContext* ctx, AppController* app,
                                      smatchet_tests::FakeTrackerClient& tracker) {
    ViewsDashboardStateGuard guard;
    g_ui.cfg.UiMode = UiMode::Desktop;
    g_ui.cfg.BackendHasBeenReachable = true;
    IM_CHECK(OpenEditorTab(ctx, app, CurrentViewId(ctx, app), "Filter"));

    // 1 on, 0 off, -1 not shown.
    const auto button = [ctx] {
        ImGuiWindow* pane = FindLiveEditorPane();
        if (pane == nullptr) {
            return -1;
        }
        ctx->SetRef(pane);
        const ImGuiTestItemInfo item =
            ctx->ItemInfo("##ViewsEditorTabs/Filter/Open in browser", ImGuiTestOpFlags_NoError);
        return item.ID == 0 ? -1 : (IsDisabled(item) ? 0 : 1);
    };
    const auto becomes = [&](int want) {
        return YieldUntil(ctx, [&] {
            g_ui.requestViewsDashboardFocus = true;
            return button() == want;
        });
    };
    IM_CHECK_NO_RET(becomes(0)); // no search page, as on Plane and Linear
    tracker.SetQueryBrowseUrlBase("https://tracker.example.test/search?q=");
    IM_CHECK_NO_RET(becomes(1));
    tracker.SetQueryBrowseUrlBase(std::string());
    IM_CHECK_NO_RET(becomes(0));
}

void RegisterOpenInBrowserFollowsTracker(ImGuiTestEngine* engine) {
    // Its own group: scripts/dev/test-ui-grid-search-apply.sh runs it with the fixture that supplies the fake tracker.
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ViewsQueryTab", "OpenInBrowser_OffWithoutASearchPage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const std::shared_ptr<ITrackerBackend> backend = app != nullptr ? app->BackendShared() : nullptr;
        auto* tracker = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get());
        if (tracker == nullptr) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — fixture backend absent");
            return;
        }
        CheckOpenInBrowserFollowsTracker(ctx, app, *tracker);
        ctx->Yield();
    };
}

} // namespace

extern "C" void SmatchetRegisterViewsEditorHeaderTests(ImGuiTestEngine* engine) {
    RegisterOpenInBrowserFollowsTracker(engine);
    RegisterEditorTabs(engine);
    RegisterEditorQueryKeys(engine);
    RegisterUnsavedQueryIsNotSaved(engine);
    RegisterCommandsKeepUnsavedQueryUnsaved(engine);
    RegisterUnsavedQueryOutlivesHiddenGrid(engine);
    RegisterSidebarSplitter(engine);
    RegisterDashboardKeysAndStrip(engine);
    RegisterActionButtonOrder(engine);
    RegisterViewSwitchKeys(engine);
    RegisterSidebarSearchAndRename(engine);
    RegisterViewDeleteUndo(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
