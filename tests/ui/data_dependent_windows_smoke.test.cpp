// data_dependent_windows_smoke.test.cpp — bucket-E render-smoke tests for the
// 8 data-dependent UI windows identified in plan #12 (batches 1 + 2, complete).
//
// PURPOSE — STRUCTURAL coverage for ImGui window-draw functions whose body
// depends on tracker/config/plan data. Each test opens the target window with
// the minimum state required to tick the real draw body (some windows render a
// graceful empty-state with zero backend data; those are still covered here
// because the Begin/End pair and push/pop balance is what we are protecting).
// The ImGui Test Engine traps any in-frame IM_ASSERT (e.g. a Begin/End or
// PushID/PopID imbalance introduced by a future decomposition) and fails the
// test. There is NO checked-in pixel golden — the live tick IS the coverage.
//
// Pattern: same as funcsize_window_render_smoke.test.cpp (green pilot) and
// funcsize_grid_render.test.cpp (fixture-coupled yellow pilot). See the REUSABLE
// PATTERN comments in those files.
//
// Windows covered in this file (plan #12 batch 1):
//
//   1. Views Dashboard (drawViewsDashboardWindow, SmatchetViewsDashboardUi.cpp)
//      Title: "###SmatchetViewsDashboard" — the constant id suffix; the visible
//      portion varies with tracker type. Gated behind cfg.BackendHasBeenReachable;
//      we set that flag directly, which is exactly what the connectivity-probe
//      path does in SmatchetUI.cpp:502. Without any views loaded the window
//      renders "No views available." and returns — Begin/End balanced, draw body
//      ticked, enough for Pillar-3 structural coverage.
//
//   2. Bulk Export window (drawBulkExportWindow, SmatchetBulkTicketsUi.cpp)
//      Title: "Bulk export tickets". Opens via showBulkExport + requestBulkExportFocus.
//      Body submits "##bulkExportPath" InputText unconditionally after Begin(),
//      no backend needed.
//
//   3. Plan Doc Viewer (DrawPlanDocViewer, SmatchetPlanDocViewerUi.cpp)
//      Title: "Plan Docs". Opens via showPlanDocViewer + requestPlanDocViewerFocus.
//      Under the test harness the doc-scanner finds no files (the repo root is
//      not the working dir at runtime) so the viewer renders
//      "No plan docs found..." + a "Rescan" button. Both paths are covered:
//      the index-in-flight path (immediately after open) and the empty-result
//      path (after PollIndexResult). "Rescan" is the robust always-present probe.
//
//   4. Performance Window (SmatchetPerfUi::DrawWindow, SmatchetPerfUi.cpp)
//      Title: "Performance". Opens via showPerformance + requestPerformanceFocus.
//      Body renders the "FPS:" Text + a tab bar unconditionally — zero backend.
//      The tab bar ID "PerformanceTabs" is the robust probe.
//
//   5. Annotate Analysis Window (AnnotateAnalysisUi::DrawWindow,
//      AnnotateAnalysisUi_Window.cpp)
//      Title: "Annotate###AnnotateAnalysisModal". The window is shown when
//      g_ui.showAnnotateAnalysis = true AND a non-empty issue key is provided
//      via gridState.ActiveIssueId. Setting it to a synthetic key ("SMAT-1")
//      is enough to open the window; the inner DrawContent reads the worker
//      State(), which starts with an empty result set (no p4 data) — so all
//      "no data" paths run and the Begin/End pair is balanced. The toolbar's
//      "##annotate_export_csv" Button is submitted unconditionally once Begin()
//      succeeds and is the robust probe.
//
// Windows covered in this file (plan #12 batch 2 — completes 8/8):
//
//   6. Attachment Preview (drawAttachmentPreviewWindow, SmatchetAttachmentPreviewUi.cpp)
//      Title: "Attachment Preview". The draw fn early-returns BEFORE Begin() when
//      attachmentWindowEntries is empty (the "no entries" guard), so the window
//      object never materialises. We inject one synthetic non-image entry directly
//      into g_ui.attachmentWindowEntries + set attachmentPreviewWindowOpen — the
//      same post-state IngestAttachmentCollection produces from the collection
//      queue, minus the mutex/AttachmentCollectionRequest plumbing and with a
//      non-image MIME so no download/decode is kicked. Because Begin() only runs
//      PAST the entries guard, WindowIsLive("Attachment Preview") is itself proof
//      the draw body ticked on real entry data — the robust structural probe. The
//      empty path (no window) is covered too: with entries cleared the window
//      must NOT be live.
//
//   7. New Issue Draft inline row (RenderNewIssueDraftRow, SmatchetNewIssueDraftUi.cpp)
//      Embedded in the active-project grid table (drawActiveProjectGridNewIssue),
//      NOT a standalone window. The draft row only renders inside the live ticket
//      table, which short-circuits on an empty tickets snapshot — so this is the
//      same FIXTURE-COUPLED recipe funcsize_grid_render.test.cpp pilots: boot with
//      the deterministic Jira fixture, sync, wait for tickets, focus the
//      always-drawn "Smatchet - Active Project" window, then flip
//      newIssueDraftActive + seed a synthetic draft so RenderNewIssueDraftRow runs
//      its ACTIVE branch (DrawDraftIdColumnCell Create/Cancel + per-field cells)
//      instead of the inactive "[+ new]" cell. The inactive branch is exercised
//      for free every frame before activation. SKIPS without the fixture env.
//      Structural probe: the draft stays active across frames AND the host window
//      is live — the engine traps any Begin/End or PushID/PopID imbalance the
//      draft row's grouped cells introduce.
//
//   8. Offline Queue panel (DrawUnifiedOfflineQueuesPanel, SmatchetOfflineQueueUi.cpp)
//      Embedded inline in drawActiveProjectUnsavedStrip (focused pane only), NOT a
//      standalone window — invoked every frame from the docked "Smatchet - Active
//      Project" host window. FIXTURE-GATED (same as case 7): that host window is a
//      docked NoTitleBar pane that only becomes Active once its dock tab is selected,
//      which the minimal no-fixture boot never reaches (no tickets, pane never
//      forwarded) — so the inline panel is unreachable without the fixture. With the
//      fixture: sync loads tickets, the host pane docks + activates, and the panel's
//      branches become reachable.
//      EMPTY path: host window live ⇒ the panel's total==0 early-return branch ticked
//      under the engine's assert trap.
//      POPULATED path (needs SMATCHET_UITEST_WITH_LOCAL_CACHE=1): enqueue one synthetic create via
//      AppController::QueueCreateOffline (a pure local-SQLite write — no backend) so
//      total>0 forces the panel body (header + toolbar + table) to render. Without that
//      setting a QueueCreateOffline that returns 0 is a skip. The synthetic row is
//      removed via DeletePendingCreates so it never leaks.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/CommandRegistry.h"
#include "Diagnostics/EngineHostContext.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "SmatchetLocalizedImGui.h" // InsertDictatedText
#include "DictationInsertionRouter.h"
#include "DraftStore.h"        // the Quick Create and draft-row drafts (audit #51)
#include "FakeNetworkSwitch.h" // keeps the queued create from being sent before the panel draws it (case 8)
#include "IssueDraft.h"        // synthetic offline-create enqueue (case 8)
#include "RecentSelections.h"  // the project picker lists a recent project before any fetch
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "TicketGridModel.h" // TicketGridColumn — the draft-row keys host table (case 7b)
#include "ToastHistoryTestHelpers.h"
#include "Tracker/IssueCreatePipeline.h" // IssueCreateResult — a finished create handed to the draft row
#include "Ui/PendingActionSubmitAsync.h" // WaitsForSettingsText
#include "Ui/SmatchetGridUiSupport.h"    // RenderNewIssueDraftRow
#include "Ui/SmatchetUI.h"               // the shutdown wait for running creates
#include "Ui/SmatchetSubmitKeys.h"       // KeyHintDrawnForTest
#include "UiTestWriteScope.h"            // the fresh profile is read-only, which refuses a create
#include "two_tracker_panes.h"           // a second pane on another tracker

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName — proven real-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib> // getenv — fixture-env gate (case 7)
#include <future>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

// Yield frames until predicate returns true or the frame budget is exhausted.
// Returns true if the predicate became true within the budget.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// True once a top-level window with `title` exists and is Active (Begin()
// returned true this frame, so its children were submitted). FindWindowByName
// resolves docked windows by plain title where ctx->WindowInfo() does not, and
// silently returns nullptr on a miss so the polling loop does not mark the
// context errored.
bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

// True if the deterministic-Jira-backend fixture env var is set. Case 7 (New Issue
// Draft row) needs loaded tickets for the grid table — and therefore the draft row —
// to render; without the fixture no tickets ever load, so the test SKIPS with a log
// rather than asserting on an empty grid. Same gate as funcsize_grid_render.test.cpp.
bool FixtureEnvSet() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const bool set = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE") != nullptr;
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return set;
}

// True when the bucket-E spawn child opted into a live local cache via
// SMATCHET_UITEST_WITH_LOCAL_CACHE=1 (mirrors UiTestScenario::UiTestWantsLocalCache).
// Under this opt-in EnsureLocalCacheForUiTest() stands up a live cache AND clears the
// first-run ReadOnlyMode default, so the case-8 offline-create populated path MUST
// activate — its skip becomes a hard failure (locks the #1521 fix against regression).
bool UiTestWithLocalCache() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* v = std::getenv("SMATCHET_UITEST_WITH_LOCAL_CACHE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return v != nullptr && v[0] == '1' && v[1] == '\0';
}

// Shared body for the standard docked-window smoke recipe:
//   open via flag pair → re-arm focus latch each frame → wait for Active →
//   assert child widget → close.
//
// `openFlag`  — member pointer for the g_ui.show* visibility bool.
// `focusFlag` — member pointer for the g_ui.request*Focus one-frame latch.
// `windowTitle` — the full ImGui window title (plain for floating, plain for
//                 docked windows without the "###id" suffix as FindWindowByName
//                 uses the full buffer; for windows with "###id" only the suffix
//                 matters for FindWindowByName).
// `childItemRef` — bare item label (resolved relative to SetRef(windowTitle)).
void RunWindowRenderSmoke(ImGuiTestContext* ctx, bool UiDrawSession::*openFlag, bool UiDrawSession::*focusFlag,
                          const char* windowTitle, const char* childItemRef) {
    const AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo(
            "SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted under UiTestScenario");
        return;
    }

    g_ui.*openFlag = true;
    g_ui.*focusFlag = true;

    ctx->SetRef(windowTitle);
    const bool visible = YieldUntil(ctx, [&] {
        // Re-arm each frame until the docked tab activates. The draw fn clears
        // the flag once consumed; we re-arm so inactive tabs get activated.
        g_ui.*focusFlag = true;
        return WindowIsLive(windowTitle);
    });
    IM_CHECK_NO_RET(visible);

    if (visible) {
        const bool itemPresent = ctx->ItemExists(childItemRef);
        IM_CHECK_NO_RET(itemPresent);
    }

    g_ui.*openFlag = false;
    ctx->Yield();
}

// ============================================================================
// 1. Views Dashboard
// ============================================================================
// drawViewsDashboardWindow (SmatchetViewsDashboardUi.cpp).
// The window id is the constant "###SmatchetViewsDashboard" suffix;
// FindWindowByName looks up by full title buffer including the "###" id portion,
// so we probe with the id-only form "###SmatchetViewsDashboard" which is how
// ImGui stores the lookup key for windows that use the "label###id" syntax.
//
// The draw function is gated behind cfg.BackendHasBeenReachable. We set that
// flag directly — the same mutation SmatchetUI.cpp performs at line ~502 when
// the connectivity probe first succeeds. Once inside Begin(), the window renders
// "No views available." (ViewState has no loaded views) — the TextDisabled and
// ImGui::End() are both called, so the Begin/End pair is balanced.
//
// Robust probe: "No views available." — submitted via ImGui::TextDisabled()
// which creates an item; ItemExists resolves it against SetRef.
void RegisterViewsDashboardWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "ViewsDashboard_RendersEmptyStateWithoutViews");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        // Unlock the draw path — same mutation the connectivity-probe fires on first success.
        g_ui.cfg.BackendHasBeenReachable = true;
        g_ui.showViewsDashboard = true;
        g_ui.requestViewsDashboardFocus = true;

        // The window uses a "label###id" title. FindWindowByName uses only the
        // "###id" portion as the lookup key. Probe with the stable id suffix.
        const char* kWindowId = "###SmatchetViewsDashboard";
        ctx->SetRef(kWindowId);
        const bool visible = YieldUntil(ctx, [&] {
            g_ui.requestViewsDashboardFocus = true;
            return WindowIsLive(kWindowId);
        });
        IM_CHECK_NO_RET(visible);

        // The structural assertion is the window being Active: the draw function ran
        // its Begin/End pair without an ImGui assertion (which the engine traps).
        // The views dashboard empty-state renders only ImGui::TextDisabled +
        // ImGui::End() — no Button/InputText with a queryable ID. WindowIsLive
        // already proved Begin() returned true and the body ticked.
        (void)visible;

        g_ui.showViewsDashboard = false;
        g_ui.cfg.BackendHasBeenReachable = false;
        ctx->Yield();
    };
}

// ============================================================================
// 2. Bulk Export window
// ============================================================================
// drawBulkExportWindow (SmatchetBulkTicketsUi.cpp). Title "Bulk export tickets".
// Docked window, so the focus re-arm recipe applies. The body submits
// "##bulkExportPath" InputText and "Copy to clipboard" button unconditionally
// once Begin() succeeds — zero backend required.
//
// Robust probe: "##bulkExportPath" InputText — submitted immediately after Begin().
void RegisterBulkExportWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "BulkExportWindow_RendersAndShowsPathInput");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunWindowRenderSmoke(ctx, &UiDrawSession::showBulkExport, &UiDrawSession::requestBulkExportFocus,
                             "Bulk export tickets", "##bulkExportPath");
    };
}

// ============================================================================
// 3. Plan Doc Viewer
// ============================================================================
// DrawPlanDocViewer (SmatchetPlanDocViewerUi.cpp). Title "Plan Docs".
// Opens via showPlanDocViewer + requestPlanDocViewerFocus.
//
// Under the test harness the async file scanner runs but finds no .md files
// (the repo root is not the CWD at runtime). Two sub-paths run:
//   a) indexInFlight == true  → "Scanning plan docs..." Text — immediately
//   b) indexInFlight == false && files.empty() → "No plan docs found..." Text
//      + "Rescan" Button
//
// We wait for the window to be live (covers path a), then wait for the scan to
// complete (covers path b). The "Rescan" Button is the robust always-present
// probe once the scan is done. Both paths exercise the Begin/End pair.
void RegisterPlanDocViewerWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "PlanDocViewer_RendersEmptyStateAndRescanButton");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        g_ui.showPlanDocViewer = true;
        g_ui.requestPlanDocViewerFocus = true;

        ctx->SetRef("Plan Docs");
        const bool visible = YieldUntil(ctx, [&] {
            g_ui.requestPlanDocViewerFocus = true;
            return WindowIsLive("Plan Docs");
        });
        IM_CHECK_NO_RET(visible);

        if (visible) {
            // Wait for the async file scan to complete (up to 200 more frames).
            // Once the index attempt finishes with an empty result, "Rescan" appears.
            // If files ARE found (e.g. if the CWD happens to contain a docs/ tree),
            // the combo picker appears instead — ItemExists("Rescan") returns false
            // but that is not a failure: the window drew correctly. We accept both
            // outcomes as pass because the structural assertion is that Begin/End
            // ran without an ImGui assertion; the "Rescan" probe is best-effort.
            ctx->Yield(); // let scan start
            for (int i = 0; i < 200; ++i) {
                ctx->Yield();
                if (ctx->ItemExists("Rescan") || ctx->ItemExists("##plan_doc_picker")) {
                    break;
                }
            }
            // Primary assertion: either "Rescan" (empty) or the combo picker (has files).
            const bool rescanPresent = ctx->ItemExists("Rescan");
            const bool pickerPresent = ctx->ItemExists("##plan_doc_picker");
            IM_CHECK_NO_RET(rescanPresent || pickerPresent);
        }

        g_ui.showPlanDocViewer = false;
        ctx->Yield();
    };
}

// ============================================================================
// 4. Performance Window
// ============================================================================
// SmatchetPerfUi::DrawWindow (SmatchetPerfUi.cpp). Title "Performance".
// Opens via showPerformance + requestPerformanceFocus. The body renders
// "FPS: ... Frame: ... ms" Text + a BeginTabBar("PerformanceTabs") on every
// frame, zero backend required.
//
// Robust probe: "PerformanceTabs/CPU" — the first BeginTabItem("CPU") inside the
// BeginTabBar("PerformanceTabs"), always active on first open. A tab item's
// ImGui ID is seeded inside the tab-bar scope, so the engine ref must be
// tab-bar-qualified ("<TabBarID>/<label>"). A bare "CPU" resolves against the
// window root, where no such item exists.
void RegisterPerformanceWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "PerformanceWindow_RendersAndShowsTabBar");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunWindowRenderSmoke(ctx, &UiDrawSession::showPerformance, &UiDrawSession::requestPerformanceFocus,
                             "Performance", "PerformanceTabs/CPU");
    };

    // The FPS overlay drawn alongside it stays inside the work area, so it never covers the status bar (#2852).
    ImGuiTest* overlay = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "FpsOverlay_StaysAboveStatusBar");
    overlay->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const bool showBackup = g_ui.showPerformance;
        g_ui.showPerformance = true;
        const bool live = YieldUntil(ctx, [] { return WindowIsLive("##SmatchetFpsOverlay"); });
        IM_CHECK_NO_RET(live);
        if (live) {
            ctx->Yield(3); // let the auto-resize settle
            const ImGuiWindow* win = ImGui::FindWindowByName("##SmatchetFpsOverlay");
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            const float workBottom = vp->WorkPos.y + vp->WorkSize.y;
            IM_CHECK_LT_NO_RET(workBottom, vp->Pos.y + vp->Size.y); // a status bar is there to cover
            IM_CHECK_LE_NO_RET(win->Pos.y + win->Size.y, workBottom);
        }
        g_ui.showPerformance = showBackup;
        ctx->Yield();
    };
}

// ============================================================================
// 5. Annotate Analysis Window
// ============================================================================
// AnnotateAnalysisUi::DrawWindow (AnnotateAnalysisUi_Window.cpp).
// Title: "Annotate###AnnotateAnalysisModal". The draw function is called when
// g_ui.showAnnotateAnalysis == true, which SmatchetUI::Draw checks before
// calling annotateAnalysisUi_.DrawWindow(). The third argument is
// g_ui.gridState.ActiveIssueId — setting it to a synthetic non-empty key is
// sufficient to open the window (the inner DrawContent reads worker State()
// which starts empty, so the "no data" paths run and all Begin/End pairs are
// balanced). The window is docked to the bottom panel, so the focus-re-arm
// recipe applies.
//
// The "###AnnotateAnalysisModal" id suffix is the stable FindWindowByName key.
//
// Robust probe: "Export CSV" Button — submitted unconditionally in the Annotate
// header toolbar (DrawContent → DrawAnnotateHeaderToolbar) once Begin() returns
// true, independent of whether p4 data or a Jira issue record has loaded.
void RegisterAnnotateAnalysisWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "AnnotateAnalysis_RendersHeaderWithSyntheticIssueKey");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        // Provide a synthetic issue key — the draw function calls
        // annotateAnalysisUi_.DrawWindow(app, &g_ui.showAnnotateAnalysis,
        //   g_ui.gridState.ActiveIssueId), so a non-empty string is all that is
        // needed to proceed past the early-return guard inside DrawWindow.
        g_ui.focusedPane().gridState.ActiveIssueId = "SMAT-TEST-1"; // per-pane since multi-grid Slice 2
        g_ui.showAnnotateAnalysis = true;

        // "###AnnotateAnalysisModal" is the stable id suffix — FindWindowByName
        // uses only this portion as the lookup key. The window docks to
        // kBottomPanel (ImGuiCond_FirstUseEver) and has no requestFocus latch,
        // so it can open as an inactive docked tab. We re-set showAnnotateAnalysis
        // each frame to keep the draw path active; the engine advances the tab to
        // Active within a few frames as part of normal dock layout resolution.
        const char* kWindowId = "###AnnotateAnalysisModal";
        ctx->SetRef(kWindowId);
        const bool visible = YieldUntil(ctx, [&] {
            g_ui.showAnnotateAnalysis = true; // re-arm visibility each frame
            return WindowIsLive(kWindowId);
        });
        IM_CHECK_NO_RET(visible);

        if (visible) {
            // "Export CSV" is a plain Button in DrawAnnotateHeaderToolbar,
            // submitted unconditionally once Begin() returns true — independent
            // of whether p4 data or a Jira issue record has loaded.
            const bool csvExportPresent = ctx->ItemExists("Export CSV");
            IM_CHECK_NO_RET(csvExportPresent);
        }

        // Restore: clear the synthetic key and close the window.
        g_ui.showAnnotateAnalysis = false;
        g_ui.focusedPane().gridState.ActiveIssueId = "";
        ctx->Yield();
    };
}

// ============================================================================
// 6. Attachment Preview window
// ============================================================================
// drawAttachmentPreviewWindow (SmatchetAttachmentPreviewUi.cpp). Title
// "Attachment Preview". Called unconditionally every frame from drawSecondaryWindows,
// but the body early-returns BEFORE prepareTopLevelWindow/Begin() when
// attachmentWindowEntries is empty (the "no entries" guard) — so the window object
// only ever exists once entries are present. We inject one synthetic non-image entry
// directly into g_ui.attachmentWindowEntries and flip attachmentPreviewWindowOpen,
// reproducing IngestAttachmentCollection's post-state without the mutex /
// AttachmentCollectionRequest plumbing. The non-image MIME ("text/plain") keeps
// IsSupportedImageMime false so no download or thumbnail decode is kicked.
//
// Robust probe: because Begin("Attachment Preview") only runs PAST the entries
// guard, WindowIsLive("Attachment Preview") being true is itself proof the draw
// body ticked on real entry data (the list + details panes both submit). The empty
// path (entries cleared → no window) is covered too.
void RegisterAttachmentPreviewWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "AttachmentPreview_RendersWithSyntheticEntry");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        // Empty path first: with no entries the window must NOT be live (the guard
        // returns before Begin). This is the cheap "no data" coverage.
        g_ui.attachmentWindowEntries.clear();
        g_ui.attachmentPreviewWindowOpen = false;
        ctx->Yield();
        ctx->Yield();
        const char* kWindowTitle = "Attachment Preview";
        IM_CHECK_NO_RET(!WindowIsLive(kWindowTitle));

        // Inject one synthetic non-image entry + open the window. This is the exact
        // post-state IngestAttachmentCollection leaves, minus the network plumbing.
        AttachmentWindowEntry entry;
        entry.Filename = "synthetic-smoke.txt";
        entry.Url = "smatchet-test://synthetic-smoke";
        entry.MimeType = "text/plain"; // non-image: no preview/thumbnail work kicked
        g_ui.attachmentWindowEntries.clear();
        g_ui.attachmentWindowEntries.push_back(entry);
        g_ui.attachmentWindowSelectedIndex = 0;
        g_ui.attachmentPreviewWindowOpen = true;

        ctx->SetRef(kWindowTitle);
        const bool visible = YieldUntil(ctx, [&] { return WindowIsLive(kWindowTitle); });
        // Structural assertion: Begin() ran past the entries guard and the list +
        // details panes ticked without an ImGui assertion (the engine traps one).
        IM_CHECK_NO_RET(visible);
        if (visible) {
            // Best-effort body probe: the details pane submits a "Close" Button
            // unconditionally once a selected entry exists. It lives inside the
            // AttachmentDetailsPane child window, so address it through that scope.
            // Logged (not asserted) — WindowIsLive is the hard past-guard proof.
            const bool closePresent = ctx->ItemExists("AttachmentDetailsPane/Close");
            ctx->LogInfo("AttachmentPreview details-pane Close button reachable: %d", closePresent ? 1 : 0);
        }

        // Restore: clear the synthetic entry and close the window.
        g_ui.attachmentPreviewWindowOpen = false;
        g_ui.attachmentWindowEntries.clear();
        g_ui.attachmentWindowSelectedIndex = 0;
        ctx->Yield();
    };
}

// ============================================================================
// 7. New Issue Draft inline row
// ============================================================================
// RenderNewIssueDraftRow (SmatchetNewIssueDraftUi.cpp), drawn inside the
// active-project grid table by drawActiveProjectGridNewIssue — NOT a standalone
// window. The draft row's ACTIVE branch (DrawDraftIdColumnCell Create/Cancel +
// per-field cells) only runs when newIssueDraftActive is true AND the grid table
// is rendering, which requires loaded tickets/columns. This is the same
// fixture-coupled recipe funcsize_grid_render.test.cpp pilots; without the fixture
// the test SKIPS.
//
// Structural probe: with the draft armed across frames, the host window stays live
// and newIssueDraftActive stays true (proving the row drew its active branch
// without firing Cancel / crashing). The engine traps any Begin/End or PushID/PopID
// imbalance the grouped draft cells introduce — that is the coverage.
const char* const kActiveProjectTitle = "Smatchet - Active Project";

// Boot the fixture grid: sync, then wait for tickets so the table (and thus the draft row)
// renders, and bring the Active Project pane up. Inactive-branch coverage ("[+ new]" cell)
// runs for free every frame before a test activates the draft. True once the pane is live.
bool BootFixtureActiveProjectGrid(ImGuiTestContext* ctx, AppController& app) {
    app.SyncWithBackend();
    const bool syncDone = YieldUntil(ctx, [&] { return !app.IsSyncPendingOrActive(); });
    IM_CHECK_NO_RET(syncDone);
    const auto tickets = app.GetActiveTickets();
    IM_CHECK_NO_RET(!tickets.empty());

    ctx->SetRef(kActiveProjectTitle);
    const bool visible = YieldUntil(ctx, [&] {
        g_ui.requestActiveProjectFocus = true;
        return WindowIsLive(kActiveProjectTitle);
    });
    IM_CHECK_NO_RET(visible);
    return visible;
}

// Set by DeactivateFieldForTest: the next frame drops the caret from whichever field holds it, as a click
// elsewhere does. Hiding a window while its field still holds the caret is not something a user can do, and
// ImGui then writes that field's old text back when it next draws.
bool s_clearActiveIdNextFrame = false;

void ClearActiveIdIfAsked() {
    if (s_clearActiveIdNextFrame) {
        s_clearActiveIdNextFrame = false;
        ImGui::ClearActiveID();
    }
}

void ClearActiveIdGui(ImGuiTestContext* /*ctx*/) { ClearActiveIdIfAsked(); }

void DeactivateFieldForTest(ImGuiTestContext* ctx) {
    s_clearActiveIdNextFrame = true;
    ctx->Yield(2);
}

// The draft-store scope of the draft row's kept entry (audit #51).
std::string RowDraftScope() {
    const AppController* app = SmatchetActiveUiTestAppController();
    return app != nullptr ? NewIssueRowDraftScope(*app) : std::string("grid");
}

void ClearNewIssueDraftForTest() {
    g_ui.newIssueDraftActive = false;
    g_ui.newIssueFocusSummaryPending = false;
    g_ui.newIssueDraft = IssueDraft{};
    g_ui.newIssueDraftEditBufs.clear();
    g_ui.newIssueMissingFieldIds.clear();
    g_ui.gridEditError.clear();
    g_ui.gridEditSuccess.clear();
    // A row a case opened keeps what it typed: drop it, so it never comes back in a later case.
    ForgetNewIssueRowDraft();
    smatchet::drafts::Erase("newissue.row", RowDraftScope());
    smatchet::drafts::Erase("newissue.row.maybe_created", RowDraftScope());
}

// The draft row's keys are exercised in a host table of their own, drawn only while a DraftRowHostScope lives.
bool s_drawDraftRowHost = false;
// The host's view shows the summary only: a kept description / environment has no column.
bool s_draftRowHostSummaryOnly = false;
// The host shows the project and the issue type instead of the text fields.
bool s_draftRowHostProject = false;
// Not 0: the host table scrolls, is this high and has rows above the draft, like the grid.
float s_draftRowHostScrollHeight = 0.0f;

// Draws the host table and keeps the real grid from drawing the same draft: two rows would share one draft and one
// caret. A read-only grid draws no draft row; the host passes its own settings, which are not read-only.
class DraftRowHostScope {
  public:
    DraftRowHostScope() : readOnlyBefore_(g_ui.cfg.ReadOnlyMode) {
        g_ui.cfg.ReadOnlyMode = true;
        s_drawDraftRowHost = true;
    }
    ~DraftRowHostScope() {
        s_drawDraftRowHost = false;
        s_draftRowHostScrollHeight = 0.0f;
        g_ui.cfg.ReadOnlyMode = readOnlyBefore_;
    }
    DraftRowHostScope(const DraftRowHostScope&) = delete;
    DraftRowHostScope& operator=(const DraftRowHostScope&) = delete;

  private:
    bool readOnlyBefore_;
};

std::vector<TicketGridColumn> DraftRowHostColumns() {
    std::vector<TicketGridColumn> cols(4);
    cols[0].ColumnKind = TicketGridColumn::Kind::Id;
    cols[0].FieldId = "id";
    cols[1].ColumnKind = TicketGridColumn::Kind::FieldValue;
    cols[1].FieldId = "summary";
    cols[2].ColumnKind = TicketGridColumn::Kind::FieldValue;
    cols[2].FieldId = "description";
    cols[3].ColumnKind = TicketGridColumn::Kind::FieldValue;
    cols[3].FieldId = "environment";
    return cols;
}

void DrawDraftRowHost(ImGuiTestContext* /*ctx*/) {
    ClearActiveIdIfAsked();
    if (!s_drawDraftRowHost) {
        return;
    }
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        return;
    }
    static const std::vector<TicketGridColumn> kAllCols = DraftRowHostColumns();
    static const std::vector<TicketGridColumn> kSummaryCols(kAllCols.begin(), kAllCols.begin() + 2);
    static const std::vector<TicketGridColumn> kProjectCols = [] {
        std::vector<TicketGridColumn> cols = DraftRowHostColumns();
        cols[2].FieldId = "project";
        cols[3].FieldId = "issuetype";
        return cols;
    }();
    const std::vector<TicketGridColumn>& kCols = s_draftRowHostProject       ? kProjectCols
                                                 : s_draftRowHostSummaryOnly ? kSummaryCols
                                                                             : kAllCols;
    ImGui::SetNextWindowSize(ImVec2(900.0f, 400.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("Draft row keys host", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        const bool scrolls = s_draftRowHostScrollHeight > 0.0f;
        const ImGuiTableFlags flags = ImGuiTableFlags_Borders | (scrolls ? ImGuiTableFlags_ScrollY : 0);
        if (ImGui::BeginTable("draft_host", static_cast<int>(kCols.size()), flags,
                              ImVec2(0.0f, s_draftRowHostScrollHeight))) {
            if (scrolls) {
                ImGui::TableSetupScrollFreeze(0, 1);
                for (int row = 0; row < 8; ++row) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted("above");
                }
            }
            TrackerConfig hostCfg = g_ui.cfg;
            hostCfg.ReadOnlyMode = false;
            RenderNewIssueDraftRow(*app, g_ui, kCols, hostCfg, nullptr);
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

// Open a draft row with `projectKey` and put the caret in its summary field, the way
// "+ New Issue" does. True once a text field is active.
bool OpenDraftWithCaretInSummary(ImGuiTestContext* ctx, const char* projectKey) {
    ClearNewIssueDraftForTest();
    g_ui.newIssueDraft.ProjectKey = projectKey;
    g_ui.newIssueDraftActive = true;
    g_ui.newIssueFocusSummaryPending = true;
    const bool active = YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60);
    if (!active) {
        ctx->LogInfo("draft caret not placed: ActiveId=0x%08X focusPending=%d editBufs=%d", GImGui->ActiveId,
                     g_ui.newIssueFocusSummaryPending ? 1 : 0, static_cast<int>(g_ui.newIssueDraftEditBufs.size()));
    }
    return active;
}

// Close the popups the test opened, if it opened any (ClosePopupToLevel asserts on a level
// that is not below the stack size).
void ClosePopupsAbove(int level) {
    if (GImGui->OpenPopupStack.Size > level) {
        ImGui::ClosePopupToLevel(level, true);
    }
}

std::string DraftEditBufText(const char* fieldId) {
    const auto it = g_ui.newIssueDraftEditBufs.find(fieldId);
    return it == g_ui.newIssueDraftEditBufs.end() || it->second.empty() ? std::string()
                                                                        : std::string(it->second.data());
}

// Audit #49: the inline draft row is worked from the keyboard. Esc in a field with text in the
// draft leaves the field with the text kept and asks before discarding; Esc in an empty draft
// closes it; Ctrl+Enter submits through the Create path, and without a project says why
// instead of doing nothing.
void RegisterNewIssueDraftRowKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_EscAndCtrlEnterKeys");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // Fixture-gated so the draft's project catalog refresh talks to the fixture backend,
        // never a live tracker.
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — keep the draft off a live backend");
            return;
        }
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const DraftRowHostScope host;
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");

        // Typed summary + Esc: the draft stays, the text stays, the discard question opens.
        IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, "SMAT"));
        ctx->KeyChars("Typed summary");
        ctx->Yield(2);
        const int popupsBefore = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Typed summary");
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsBefore + 1);
        ClosePopupsAbove(popupsBefore);
        ctx->Yield(2);
        DeactivateFieldForTest(ctx); // the question gave the caret back to its field

        // Ctrl+Enter without a project: nothing is sent, the draft stays, the row says why.
        IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, ""));
        ctx->KeyChars("No project yet");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "Pick a project");
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "No project yet");

        // Text typed only into another free-text field (not summary or description): Esc asks too.
        IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, "SMAT"));
        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->KeyPress(ImGuiKey_Tab); // description -> environment
        ctx->KeyChars("Windows 11");
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("environment").c_str(), "Windows 11");
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "");
        const int popupsOther = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsOther + 1);
        ClosePopupsAbove(popupsOther);
        ctx->Yield(2);
        DeactivateFieldForTest(ctx); // the question gave the caret back to its field

        // Nothing typed + Esc: the draft closes without a question.
        IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, "SMAT"));
        const int popupsEmpty = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsEmpty);

        ClearNewIssueDraftForTest();
        ctx->Yield();
    };
}

// Audit #53: a field a Create flagged as missing loses its mark as soon as it holds a value, and the
// "Missing required fields" banner shrinks to the fields still empty, then goes. A banner the tracker
// raised is left for the next Create to settle.
void RegisterNewIssueDraftRowMissingMarksClear(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_MissingMarksClearWhenFilled");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — keep the draft off a live backend");
            return;
        }
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const DraftRowHostScope host;
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");

        // What a Create with an empty summary and environment leaves behind.
        IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, "SMAT"));
        g_ui.newIssueMissingFieldIds = {"summary", "environment"};
        g_ui.gridEditError = "Missing required fields: Summary, Environment";
        ctx->KeyChars("Filled");
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueMissingFieldIds.size() == 1U);
        IM_CHECK_NO_RET(!g_ui.newIssueMissingFieldIds.empty() && g_ui.newIssueMissingFieldIds[0] == "environment");
        IM_CHECK_NO_RET(g_ui.gridEditError.rfind("Missing required fields: ", 0) == 0);
        IM_CHECK_NO_RET(g_ui.gridEditError.find("Summary") == std::string::npos);

        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->KeyPress(ImGuiKey_Tab); // description -> environment
        ctx->KeyChars("Windows 11");
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueMissingFieldIds.empty());
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "");
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);

        // A tracker refusal names its own cause: filling the field drops the mark, not that banner.
        // The environment field still has the caret: take it out, or the wait below sees it as the summary's.
        DeactivateFieldForTest(ctx);
        IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, "SMAT"));
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "");
        g_ui.newIssueMissingFieldIds = {"summary"};
        g_ui.gridEditError = "Create issue failed: Summary is required.";
        ctx->KeyChars("Filled");
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueMissingFieldIds.empty());
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "Create issue failed: Summary is required.");

        // Enter in Summary with no project sends nothing and says why, like Ctrl+Enter.
        DeactivateFieldForTest(ctx);
        IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, ""));
        ctx->KeyChars("No project");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "Pick a project");

        ClearNewIssueDraftForTest();
        ctx->Yield();
    };
}

// The text the draft store keeps for (surface, scope); empty when none.
std::string KeptDraftText(const char* surface, const char* scope) {
    smatchet::drafts::DraftEntry kept;
    return smatchet::drafts::Get(surface, scope, kept) ? kept.Text : std::string();
}

// Click "+ New Issue" in the host (the row is inactive) and wait for the caret in the summary field.
bool OpenDraftWithNewIssueButton(ImGuiTestContext* ctx) {
    ctx->SetRef("Draft row keys host");
    ctx->ItemClick("**/+ New Issue");
    const bool active = YieldUntil(
        ctx, [] { return g_ui.newIssueDraftActive && GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60);
    IM_CHECK_NO_RET(active);
    return active;
}

// Audit #51: what is typed in the draft row is kept when a view change closes the row; "+ New Issue"
// brings it back, the text still counts as typed (Esc asks), and a confirmed discard drops it.
void RegisterNewIssueDraftRowDraftKept(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_DraftKeptAndRestored");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — keep the draft off a live backend");
            return;
        }
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        ClearNewIssueDraftForTest();
        const DraftRowHostScope host;
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");

        if (!OpenDraftWithNewIssueButton(ctx)) {
            return;
        }
        ctx->KeyChars("Kept summary");
        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->KeyPress(ImGuiKey_Tab); // description -> environment
        ctx->KeyChars("Linux");
        ctx->Yield(2);
        const std::string kept = KeptDraftText("newissue.row", RowDraftScope().c_str());
        IM_CHECK_NO_RET(kept.find("Kept summary") != std::string::npos);
        IM_CHECK_NO_RET(kept.find("Linux") != std::string::npos);

        // A view change closes the row; the typed text stays kept.
        CancelUnfinishedNewIssueForGridChange(g_ui);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("newissue.row", RowDraftScope().c_str()).c_str(), kept.c_str());

        // The header's "+ New Issue" brings both fields back, with the restored line.
        static const std::vector<CachedTicket> kNoTickets;
        StartNewIssueDraft(*SmatchetActiveUiTestAppController(), g_ui, nullptr, kNoTickets);
        const bool reopened = YieldUntil(
            ctx, [] { return g_ui.newIssueDraftActive && GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; },
            60);
        IM_CHECK_NO_RET(reopened);
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Kept summary");
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("environment").c_str(), "Linux");
        IM_CHECK_NO_RET(g_ui.gridEditSuccess.find("Restored") != std::string::npos);

        // The restored text counts as typed: Esc asks, and the confirmed discard drops the kept entry.
        const int popupsBefore = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsBefore + 1);
        ctx->ItemClick("//$FOCUSED/Discard draft");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("newissue.row", RowDraftScope().c_str()).c_str(), "");

        ClosePopupsAbove(popupsBefore);
        ClearNewIssueDraftForTest();
        ctx->Yield();
    };
}

// A finished create the draft row will read on its next frame.
std::future<IssueCreateResult> ReadyCreateResult(const IssueCreateResult& r) {
    std::promise<IssueCreateResult> done;
    done.set_value(r);
    return done.get_future();
}

// #3581: the app closes while a create runs. No frame reads the result any more, so the shutdown settles the kept
// entry: gone once the issue is created or queued, kept with its mark when it may have been created. All checks are
// _NO_RET, so the tick comes back.
void RegisterNewIssueDraftRowQuitWhileCreating(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_QuitWhileCreating");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* const app = SmatchetActiveUiTestAppController();
        if (!FixtureEnvSet() || app == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        ClearNewIssueDraftForTest();
        const DraftRowHostScope host;
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        const std::string scope = RowDraftScope();
        const auto kept = [&scope](const char* surface) { return KeptDraftText(surface, scope.c_str()); };
        const bool tickBefore = g_ui.cfg.CreateAnotherIssue;
        // No frame between the start of the create and the shutdown, nor between that and the checks.
        const auto quitWith = [&](std::future<IssueCreateResult> result) {
            smatchet::drafts::Put("newissue.row.maybe_created", scope, "1"); // as Create does
            g_ui.newIssueCreateFuture = std::move(result);
            g_ui.newIssueCreateInFlight = true;
            DrainUiDrawSessionFuturesBeforeAppTeardown(*app);
            g_ui.bulkImportCancel.Reset(); // this app goes on
            IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        };
        IssueCreateResult created;
        created.Ok = true;
        created.IssueKey = "TEST-1";
        IssueCreateResult queued;
        queued.QueuedOfflineId = 7;

        g_ui.cfg.CreateAnotherIssue = false;
        IM_CHECK_NO_RET(OpenDraftWithNewIssueButton(ctx));
        ctx->KeyChars("Sent at quit");
        for (const IssueCreateResult& result : {created, queued}) {
            ctx->Yield(2); // the open row keeps its text again
            IM_CHECK_NO_RET(kept("newissue.row").find("Sent at quit") != std::string::npos);
            quitWith(ReadyCreateResult(result));
            IM_CHECK_STR_EQ_NO_RET(kept("newissue.row").c_str(), "");
            IM_CHECK_STR_EQ_NO_RET(kept("newissue.row.maybe_created").c_str(), "");
        }

        // No result: it may have been created.
        ctx->Yield(2);
        std::future<IssueCreateResult> noResult;
        {
            std::promise<IssueCreateResult> dropped;
            noResult = dropped.get_future();
        }
        quitWith(std::move(noResult));
        IM_CHECK_NO_RET(kept("newissue.row").find("Sent at quit") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(kept("newissue.row.maybe_created").c_str(), "1");

        // Text typed for the next issue while the create ran is the user's, and was not sent.
        g_ui.cfg.CreateAnotherIssue = true;
        ctx->Yield(2);
        quitWith(ReadyCreateResult(created));
        IM_CHECK_NO_RET(kept("newissue.row").find("Sent at quit") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(kept("newissue.row.maybe_created").c_str(), "");

        g_ui.cfg.CreateAnotherIssue = tickBefore;
        ClearNewIssueDraftForTest();
        smatchet::drafts::Erase("newissue.row", scope);
        ctx->Yield(2);
    };
}

// Audit #51: a create settles the kept entry. Created drops it; a failure that may have created the issue
// marks it, also after a view change closed the row, and the next "+ New Issue" says to check. Typed
// bytes that are not UTF-8 are still kept. A row the offline queue loaded is never kept.
void RegisterNewIssueDraftRowKeptDraftSettled(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_KeptDraftSettledByCreate");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — keep the draft off a live backend");
            return;
        }
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        ClearNewIssueDraftForTest();
        const DraftRowHostScope host;
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        const std::string scope = RowDraftScope();

        // Not UTF-8 in one field: the entry is still written, with the bad bytes replaced.
        if (!OpenDraftWithNewIssueButton(ctx)) {
            return;
        }
        ctx->KeyChars("Created summary");
        ctx->Yield(2);
        std::string& desc = g_ui.newIssueDraftEditBufs["description"];
        IM_CHECK_NO_RET(desc.size() > 3);
        desc[0] = static_cast<char>(0xC3);
        desc[1] = '(';
        desc[2] = '\0';
        ctx->KeyChars("!");
        ctx->Yield(2);
        IM_CHECK_NO_RET(KeptDraftText("newissue.row", scope.c_str()).find("Created summary!") != std::string::npos);

        // Created: the row closes and the kept entry goes.
        IssueCreateResult created;
        created.Ok = true;
        created.IssueKey = "TEST-1";
        g_ui.newIssueCreateFuture = ReadyCreateResult(created);
        g_ui.newIssueCreateInFlight = true;
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("newissue.row", scope.c_str()).c_str(), "");

        // Queued because the settings changed: a warning says so, and the row closes like a sent one.
        const char* const reasons[] = {nullptr, smatchet::ui::WaitsForSettingsText(true, false),
                                       smatchet::ui::WaitsForSettingsText(false, true)};
        for (int n = 0; n < 6; ++n) {
            const char* const reason = reasons[n % 3];
            const bool closedMeanwhile = n >= 3; // by a view change: then a toast is all the user sees
            if (!OpenDraftWithNewIssueButton(ctx)) {
                s_drawDraftRowHost = false;
                return;
            }
            SmatchetToastManager::Instance().ClearHistory();
            std::promise<IssueCreateResult> create;
            g_ui.newIssueCreateFuture = create.get_future();
            g_ui.newIssueCreateInFlight = true;
            ctx->Yield();
            if (closedMeanwhile) {
                CancelUnfinishedNewIssueForGridChange(g_ui);
                ctx->Yield();
            }
            IssueCreateResult queued;
            queued.QueuedOfflineId = 7;
            queued.HeldForAccount = reason == reasons[1];
            queued.HeldForSite = reason == reasons[2];
            create.set_value(queued);
            ctx->Yield(2);
            IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
            for (const char* const text : {reasons[1], reasons[2]}) {
                const ToastHistoryEntry* const toast = toast_ui_test::FindToast(text);
                IM_CHECK_EQ_NO_RET(toast != nullptr, text == reason);
                IM_CHECK_NO_RET(toast == nullptr || toast->Type == ToastType::Warning);
            }
            const bool saysOffline = toast_ui_test::FindToast("Offline detected") != nullptr;
            IM_CHECK_EQ_NO_RET(saysOffline, reason == nullptr);
        }

        // A create that may have gone through, finishing after a view change closed the row.
        if (!OpenDraftWithNewIssueButton(ctx)) {
            return;
        }
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), ""); // nothing kept came back
        ctx->KeyChars("Maybe summary");
        ctx->Yield(2);
        std::promise<IssueCreateResult> running;
        g_ui.newIssueCreateFuture = running.get_future();
        g_ui.newIssueCreateInFlight = true;
        ctx->Yield();
        CancelUnfinishedNewIssueForGridChange(g_ui);
        ctx->Yield();
        IssueCreateResult maybe;
        maybe.Error = "Create issue failed: timed out";
        maybe.ReplayMayDuplicate = true;
        running.set_value(maybe);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        IM_CHECK_NO_RET(KeptDraftText("newissue.row", scope.c_str()).find("Maybe summary") != std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("newissue.row.maybe_created", scope.c_str()).c_str(), "1");
        if (!OpenDraftWithNewIssueButton(ctx)) {
            return;
        }
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Maybe summary");
        IM_CHECK_NO_RET(g_ui.gridEditError.find("may have gone through") != std::string::npos);

        // A row the offline queue loads ("Open as draft": no caret request) is neither restored nor kept.
        // Its project change would rewrite a kept entry if it were. The user clicks in the queue panel
        // first, so the row's field has left the caret.
        DeactivateFieldForTest(ctx);
        CancelUnfinishedNewIssueForGridChange(g_ui);
        const std::string keptBefore = KeptDraftText("newissue.row", scope.c_str());
        IM_CHECK_NO_RET(!keptBefore.empty());
        g_ui.newIssueDraft = IssueDraft{};
        g_ui.newIssueDraft.FieldValues["summary"] = "From queue";
        g_ui.newIssueDraftActive = true;
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "From queue");
        g_ui.newIssueDraft.ProjectKey = "QUEUEPROJ";
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("newissue.row", scope.c_str()).c_str(), keptBefore.c_str());

        ClearNewIssueDraftForTest();
        ctx->Yield();
    };
}

// The tracker client the app's focused pane uses, when it is the test fake.
std::shared_ptr<smatchet_tests::FakeTrackerClient> FocusedFakeClient(const AppController& app) {
    return std::dynamic_pointer_cast<smatchet_tests::FakeTrackerClient>(app.BackendShared());
}

// #3180: a row restored in a view without the Description column sends the kept description, not the one it inherited.
void RegisterNewIssueDraftRowSendsHiddenKeptText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_SendsKeptTextWithoutColumn");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto fake = app != nullptr ? FocusedFakeClient(*app) : nullptr;
        if (!FixtureEnvSet() || fake == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ClearNewIssueDraftForTest();
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        if (OpenDraftWithNewIssueButton(ctx)) {
            ctx->KeyChars("Hidden column");
            ctx->KeyPress(ImGuiKey_Tab);
            ctx->KeyChars("the typed description");
            ctx->Yield(2);
            DeactivateFieldForTest(ctx);
            CancelUnfinishedNewIssueForGridChange(g_ui); // the switch to a view without the column
            s_draftRowHostSummaryOnly = true;
            ctx->Yield(2);
            if (OpenDraftWithNewIssueButton(ctx)) {
                g_ui.newIssueDraft.ProjectKey = "SMAT";
                g_ui.newIssueDraft.IssueTypeName = "Bug";
                g_ui.newIssueDraft.FieldValues["description"] = "another ticket's description";
                const std::size_t before = fake->CreateIssueCallCount();
                fake->EnqueueCreateIssueSuccess("SMAT-900");
                ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
                IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueDraftActive; }, 600));
                IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditError.c_str(), "");
                IM_CHECK_NO_RET(fake->CreateIssueCallCount() == before + 1);
                if (fake->CreateIssueCallCount() == before + 1) {
                    const auto& sent = fake->LastCreateFieldValues();
                    const auto description = sent.find("description");
                    IM_CHECK_STR_EQ_NO_RET(description != sent.end() ? description->second.c_str() : "(none)",
                                           "the typed description");
                }
            }
        }
        ClearNewIssueDraftForTest();
        s_draftRowHostSummaryOnly = false;
        host.reset();
        ctx->Yield();
    };
}

// The fixture file scripts some create replies. Uses them up, so the next one enqueued is the next one used;
// the fake's own default answer says that none is left.
void DropScriptedCreateReplies(smatchet_tests::FakeTrackerClient& fake) {
    for (int i = 0; i < 100; ++i) {
        const auto reply = fake.CreateIssue(nlohmann::json::object());
        if (reply.has_value() && reply.value() == "FAKE-1") {
            break;
        }
    }
}

// #3254: a create that fails leaves the row as it was, so a second Create sends the same parent.
void RegisterNewIssueDraftRowKeepsParent(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_SecondCreateKeepsParent");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto fake = app != nullptr ? FocusedFakeClient(*app) : nullptr;
        if (!FixtureEnvSet() || fake == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ClearNewIssueDraftForTest();
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        if (OpenDraftWithNewIssueButton(ctx)) {
            ctx->KeyChars("A child issue");
            g_ui.newIssueDraft.ProjectKey = "SMAT";
            g_ui.newIssueDraft.IssueTypeName = "Bug";
            g_ui.newIssueDraft.FieldValues["parent"] = "SMAT-1 - The parent";
            DropScriptedCreateReplies(*fake);
            fake->EnqueueCreateIssueFailure("Component is required.");
            fake->EnqueueCreateIssueSuccess("SMAT-901");
            for (int attempt = 0; attempt < 2; ++attempt) {
                const std::size_t before = fake->CreateIssueCallCount();
                ctx->ItemClick("**/Create");
                IM_CHECK_NO_RET(YieldUntil(
                    ctx, [&] { return fake->CreateIssueCallCount() == before + 1 && !g_ui.newIssueCreateInFlight; },
                    600));
                IM_CHECK_NO_RET(g_ui.newIssueDraftActive == (attempt == 0));
                if (attempt == 0) { // the next Create reads the parent from here (NewIssueDraftPure.test.cpp)
                    IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.FieldValues["parent"].c_str(), "SMAT-1 - The parent");
                }
            }
        }
        ClearNewIssueDraftForTest();
        host.reset();
        ctx->Yield();
    };
}

// Puts the configured Jira site back and waits for the sync that follows.
struct JiraSiteSwitch {
    AppController& app;
    TrackerConfig before = g_ui.cfg;
    explicit JiraSiteSwitch(AppController& a) : app(a) {}
    JiraSiteSwitch(const JiraSiteSwitch&) = delete;
    JiraSiteSwitch& operator=(const JiraSiteSwitch&) = delete;

    // Makes `host` the live Jira site, as the Views window's Domain picker does.
    bool To(ImGuiTestContext* ctx, const char* host) const {
        g_ui.cfg.JiraBackends.clear();
        g_ui.cfg.ActiveJiraDomain.clear();
        g_ui.cfg.Domain = host;
        return Sync(ctx) && app.FocusedCacheBackendKey().find(host) != std::string::npos;
    }
    // No Jira site configured, as before the first setup.
    bool ToNone(ImGuiTestContext* ctx) const { return To(ctx, "") && app.FocusedCacheBackendKey() == "Jira"; }
    bool Restore(ImGuiTestContext* ctx) const {
        g_ui.cfg = before;
        return Sync(ctx);
    }

  private:
    bool Sync(ImGuiTestContext* ctx) const {
        ConfigManager::Save(g_ui.cfg);
        app.SyncWithBackend(&g_ui.cfg);
        return YieldUntil(ctx, [this] { return !app.IsSyncPendingOrActive(); }, 600);
    }
};

// #3178: the row belongs to the tracker site it was started on. Another site taking over in its pane locks it, one
// "+ New Issue" opened and one the offline queue loaded alike, until its own site is back.
void RegisterNewIssueDraftRowClosesOnSiteChange(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_LockedWhileTheSiteDiffers");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!FixtureEnvSet() || app == nullptr || FocusedFakeClient(*app) == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        const JiraSiteSwitch site(*app);
        ClearNewIssueDraftForTest();
        IM_CHECK_NO_RET(site.To(ctx, "first.invalid"));
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        const std::string firstScope = RowDraftScope();
        if (OpenDraftWithNewIssueButton(ctx)) {
            ctx->KeyChars("For the first site");
            ctx->Yield(2);
            DeactivateFieldForTest(ctx);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(site.To(ctx, "second.invalid"));
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            ctx->SetRef("Draft row keys host");
            IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) != 0);
            IM_CHECK_NO_RET(KeptDraftText("newissue.row", firstScope.c_str()).find("For the first site") !=
                            std::string::npos);
            IM_CHECK_NO_RET(site.To(ctx, "first.invalid"));
            ctx->Yield(2);
            IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) == 0);
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "For the first site");
            ClearNewIssueDraftForTest();
            ctx->Yield(2);
            IM_CHECK_NO_RET(site.To(ctx, "second.invalid"));
        }
        g_ui.newIssueDraft = IssueDraft{}; // "Open as draft" in the offline queue: no caret request, nothing kept
        g_ui.newIssueDraft.FieldValues["summary"] = "From queue";
        g_ui.newIssueDraft.ProjectKey = "SMAT";
        g_ui.newIssueDraft.IssueTypeName = "Bug";
        g_ui.newIssueDraftActive = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        const std::string secondScope = RowDraftScope();
        IM_CHECK_NO_RET(site.To(ctx, "first.invalid"));
        ctx->Yield(2);
        // Nothing else holds its edits, so it stays, but nothing is sent to the other site.
        const auto firstFake = FocusedFakeClient(*app);
        IM_CHECK_NO_RET(firstFake != nullptr);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        ctx->SetRef("Draft row keys host");
        IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) != 0);
        IM_CHECK_NO_RET((ctx->ItemInfo("**/Cancel").ItemFlags & ImGuiItemFlags_Disabled) == 0);
        IM_CHECK_NO_RET(firstFake != nullptr && firstFake->CreateIssueCallCount() == 0);
        IM_CHECK_NO_RET(site.To(ctx, "second.invalid"));
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "From queue");
        IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) == 0);

        smatchet::drafts::Erase("newissue.row", firstScope);
        smatchet::drafts::Erase("newissue.row", secondScope);
        ClearNewIssueDraftForTest();
        host.reset();
        IM_CHECK_NO_RET(site.Restore(ctx));
    };
}

// Audit #60: Ctrl+F (the grid.search.focus default binding) puts the caret in the focused pane's
// search box; Esc there clears the search and leaves the box.
void RegisterGridSearchFocusKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "GridSearch_CtrlFFocusesAndEscClears");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — the grid header does not draw");
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        if (!BootFixtureActiveProjectGrid(ctx, *app)) {
            return;
        }
        GridPane& pane = g_ui.focusedPane();
        pane.gridSearchBuf[0] = '\0';
        ImGui::ClearActiveID();
        ctx->Yield(2);

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_F);
        const bool focused = YieldUntil(ctx, [] { return GImGui->ActiveId != 0; }, 10);
        if (!focused) {
            ctx->LogInfo("Ctrl+F: ActiveId=0x%08X framesLeft=%d paneFocused=%d", GImGui->ActiveId,
                         g_ui.focusedPane().gridSearchFocusFramesLeft, g_ui.focusedPane().focused ? 1 : 0);
        }
        IM_CHECK_NO_RET(focused);
        IM_CHECK_NO_RET(g_ui.focusedPane().gridSearchFocusFramesLeft == 0);
        ctx->KeyChars("zz-no-such-title");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "zz-no-such-title");

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPane().gridSearchBuf, "");
        IM_CHECK_NO_RET(GImGui->ActiveId == 0);

        g_ui.focusedPane().gridSearchBuf[0] = '\0';
        ctx->Yield();
    };
}

std::string QuickCreateSummaryText() {
    return g_ui.quickCreateSummaryBuf.empty() ? std::string() : std::string(g_ui.quickCreateSummaryBuf.data());
}

// Open the quick-create popup the way issue.quick_create.open does. True once the summary
// field (focused on open) holds the caret.
bool OpenQuickCreateWithCaret(ImGuiTestContext* ctx) {
    g_ui.showQuickCreateIssue = true;
    g_ui.quickCreateOpenLatch = true;
    return YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch && GImGui->ActiveId != 0; }, 30);
}

void EraseQuickCreateDraftForTest() {
    smatchet::drafts::Erase("quickcreate.summary", "popup");
    smatchet::drafts::Erase("quickcreate.description", "popup");
    smatchet::drafts::Erase("quickcreate.maybe_created", "popup");
}

std::string QuickCreateDescriptionText() {
    return g_ui.quickCreateDescBuf.empty() ? std::string() : std::string(g_ui.quickCreateDescBuf.data());
}

// #3300: both discard questions answer the keyboard as every other one does. Opens the question with Esc, answers it
// with `key`, and checks that it is gone.
void AskAndAnswerDiscard(ImGuiTestContext* ctx, ImGuiKey key) {
    const int before = GImGui->OpenPopupStack.Size;
    ctx->KeyPress(ImGuiKey_Escape); // asks
    ctx->Yield(3);
    IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == before + 1);
    ctx->KeyPress(key);
    ctx->Yield(3);
    IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == before);
}

// A table lower than the draft row's stacked buttons (a short window with a panel docked under the grid) scrolls to
// Create when the row opens, not past it to the last button. A higher one shows the whole cell.
void RegisterDraftRowOpensOnCreate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_LowTableShowsCreate");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet() || SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        const DraftRowHostScope host;
        const float line = ImGui::GetTextLineHeightWithSpacing();
        for (const float height : {line * 3.5f, line * 5.0f, line * 14.0f}) {
            ClearNewIssueDraftForTest();
            s_draftRowHostScrollHeight = height;
            ctx->Yield(3);
            g_ui.newIssueDraft.ProjectKey = "SMAT";
            g_ui.newIssueDraftActive = true; // as "+ New Issue" does: the row in view, the caret in Summary
            g_ui.newIssueScrollDraftRowIntoViewPending = true;
            g_ui.newIssueFocusSummaryPending = true;
            ctx->Yield(6);
            IM_CHECK_NO_RET(!g_ui.newIssueScrollDraftRowIntoViewPending); // or the grid could not be scrolled any more
            const ImGuiTestItemInfo create = ctx->ItemInfo("**/newissue_draft_id/Create", ImGuiTestOpFlags_NoError);
            if (create.ID == 0) { // the engine looks nothing up after an error, so the other heights would tell nothing
                ctx->LogError("Create is not drawn in a table %.0f px high", height);
                IM_CHECK_NO_RET(create.ID != 0);
                break;
            }
            const ImRect body = create.Window->InnerRect;
            IM_CHECK_GE_NO_RET(create.RectFull.Min.y, body.Min.y + create.Window->DecoInnerSizeY1);
            IM_CHECK_LE_NO_RET(create.RectFull.Max.y, body.Max.y);
        }
        ClearNewIssueDraftForTest();
        ctx->Yield(2);
    };
}

void RegisterRowDiscardQuestionKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_DiscardQuestionEnterAndEsc");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet() || SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        const DraftRowHostScope host;
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Escape}) {
            IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, "SMAT"));
            ctx->KeyChars("Row text");
            ctx->Yield(2);
            AskAndAnswerDiscard(ctx, key);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Row text");
            IM_CHECK_NO_RET(KeptDraftText("newissue.row", RowDraftScope().c_str()).find("Row text") !=
                            std::string::npos);
            DeactivateFieldForTest(ctx); // or ImGui hands its copy of the text to the next row's field
        }
        ClearNewIssueDraftForTest();
        ctx->Yield(2);
    };
}

void RegisterQuickCreateDiscardQuestionKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_DiscardQuestionEnterAndEsc");
    t->GuiFunc = ClearActiveIdGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Escape}) {
            EraseQuickCreateDraftForTest();
            IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
            ctx->KeyChars("Popup text");
            ctx->Yield(2);
            AskAndAnswerDiscard(ctx, key);
            IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
            IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Popup text");
            IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Popup text");
            DeactivateFieldForTest(ctx);
            g_ui.showQuickCreateIssue = false;
            ctx->Yield(2);
        }
        EraseQuickCreateDraftForTest();
    };
}

// Audit #51: what is typed in Quick Create survives closing the window. It comes back at the next open
// with the restored line; Clear drops it, and so does a confirmed Discard.
void RegisterQuickCreateDraftKept(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_DraftKeptAndRestored");
    t->GuiFunc = ClearActiveIdGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Kept title");
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyChars("Kept body");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Kept title");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.description", "popup").c_str(), "Kept body");

        // Closed the way the window's X closes it, then reopened: both come back, with the restored line.
        DeactivateFieldForTest(ctx); // the X is clicked: the field leaves the caret first
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Kept title");
        IM_CHECK_STR_EQ_NO_RET(QuickCreateDescriptionText().c_str(), "Kept body");
        IM_CHECK_NO_RET(g_ui.quickCreateDescUserEdited); // the context prefill must not replace it
        ctx->SetRef("Quick Create Issue");
        IM_CHECK_NO_RET(ctx->ItemExists("Clear"));

        // Clear empties both fields and the kept entry.
        ctx->ItemClick("Clear");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(QuickCreateDescriptionText().c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.description", "popup").c_str(), "");

        // Typed again, then a confirmed Discard: nothing is kept.
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("Throwaway");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Throwaway");
        const int popupsBefore = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsBefore + 1);
        ctx->ItemClick("//$FOCUSED/Discard");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "");

        ClosePopupsAbove(popupsBefore);
        EraseQuickCreateDraftForTest();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield();
    };
}

#if defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper
// Text dictated into the description, with nothing typed after it, is kept like typed text and makes Esc ask before
// it is lost, also with an empty summary (Issue #3321). A summary the caller passed becomes the user's text, and is
// kept, also when the field had only the keyboard cursor.
void RegisterQuickCreateKeepsDictatedText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_DictatedDescriptionIsKept");
    t->GuiFunc = ClearActiveIdGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->Yield(2);
        g_ui.quickCreateDescUserEdited = false;
        SmatchetLocalizedImGui::InsertDictatedText("Said body");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateDescriptionText().c_str(), "Said body");
        IM_CHECK_NO_RET(g_ui.quickCreateDescUserEdited); // the context prefill must not replace it
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.description", "popup").c_str(), "Said body");

        const int popupsBefore = GImGui->OpenPopupStack.Size;
        DeactivateFieldForTest(ctx);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsBefore + 1);
        ClosePopupsAbove(popupsBefore);
        EraseQuickCreateDraftForTest();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);

        g_ui.quickCreateArgSummary = "From the caller";
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->SetRef("Quick Create Issue");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "");
        DeactivateFieldForTest(ctx);
        IM_CHECK_EQ_NO_RET(ImGui::GetFocusID(), ctx->GetID("##quickcreate_summary"));
        SmatchetLocalizedImGui::InsertDictatedText(" said");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "From the caller said");
        EraseQuickCreateDraftForTest();
        g_ui.quickCreateArgSummary.clear();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield();
    };
}
// The row closes with the caret in its description: the freed text leaves the dictation router at once, not only when
// the next frame finds the field gone (#3319).
void RegisterDraftRowCloseEndsItsDictationTarget(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_CloseEndsDictationTarget");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet() || SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: needs the booted app and SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
            return;
        }
        ClearNewIssueDraftForTest();
        DeactivateFieldForTest(ctx);
        const DraftRowHostScope host;
        ctx->Yield(2);
        const std::size_t before = g_dictationRouter.RegisteredCountForTest();
        ctx->WindowFocus("Draft row keys host");
        IM_CHECK(OpenDraftWithNewIssueButton(ctx));
        ctx->KeyPress(ImGuiKey_Tab); // summary -> description
        ctx->Yield(2);
        const std::size_t withCaret = g_dictationRouter.RegisteredCountForTest();
        CancelUnfinishedNewIssueForGridChange(g_ui);
        const std::size_t closed = g_dictationRouter.RegisteredCountForTest(); // in the same frame
        ClearNewIssueDraftForTest();
        ctx->Yield(2);
        IM_CHECK_EQ(withCaret, before + 1);
        IM_CHECK_EQ(closed, before);
    };
}
#endif

// Audit #51: an open that passes its own text (summary=) neither restores nor rewrites the kept entry until
// the user edits; a create that may have gone through marks the entry, and the next open says to check.
void RegisterQuickCreateDraftArgsAndMaybeCreated(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_DraftArgsAndMaybeCreated");
    t->GuiFunc = ClearActiveIdGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Mine");
        ctx->Yield(2);
        DeactivateFieldForTest(ctx); // the X is clicked: the field leaves the caret first
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);

        // Opened with summary=: the caller's text shows, and the kept entry stays as it was.
        g_ui.quickCreateArgSummary = "From the caller";
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "From the caller");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Mine");
        ctx->SetRef("Quick Create Issue");
        IM_CHECK_NO_RET(!ctx->ItemExists("Clear"));

        // Discarded without an edit: the kept draft this open never showed stays kept.
        const int popupsBefore = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsBefore + 1);
        ctx->ItemClick("//$FOCUSED/Discard");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Mine");
        ClosePopupsAbove(popupsBefore);

        // Sent with the caller's text and edited while that create runs: its result still leaves the kept draft
        // alone. (Every check in the block is _NO_RET, so the promise always gets its value.)
        g_ui.quickCreateArgSummary = "From the caller";
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->Yield(2);
        {
            std::promise<IssueCreateResult> sent;
            g_ui.quickCreateFuture = sent.get_future();
            g_ui.quickCreateInFlight = true; // what Submit does
            ctx->KeyPress(ImGuiKey_End);
            ctx->KeyChars(" too");
            ctx->Yield(2);
            IssueCreateResult landed;
            landed.Ok = true;
            landed.IssueKey = "TEST-2";
            sent.set_value(landed);
            // The result closes the window with the caret still in the summary. ImGui hands that field's edited
            // text back to an input drawn within a frame of its deactivation, which no user reopen is fast enough
            // to hit, so let those frames pass before the next open.
            ctx->Yield(4);
        }
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Mine");

        g_ui.quickCreateArgSummary = "From the caller";
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->Yield(2);
        // Once the user edits, the popup's text is theirs and is kept. (The open selects the summary; End
        // keeps it.)
        ctx->KeyPress(ImGuiKey_End);
        ctx->KeyChars("!");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "From the caller!");

        // A create that may have gone through: the entry is marked; the next open restores it and says so.
        IssueCreateResult maybe;
        maybe.Error = "Create issue failed: timed out";
        maybe.ReplayMayDuplicate = true;
        std::promise<IssueCreateResult> done;
        done.set_value(maybe);
        g_ui.quickCreateFuture = done.get_future();
        g_ui.quickCreateInFlight = true;
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.maybe_created", "popup").c_str(), "1");
        DeactivateFieldForTest(ctx); // the X is clicked: the field leaves the caret first
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "From the caller!");
        ctx->SetRef("Quick Create Issue");
        IM_CHECK_NO_RET(ctx->ItemExists("Clear"));
        ctx->ItemClick("Clear");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.maybe_created", "popup").c_str(), "");

        // Reopened while its create still runs: the sent text shows as sent, nothing is restored over it, the
        // create is still polled, and its result erases the entry. (Every check below is _NO_RET, so the promise
        // always gets its value: a broken promise would throw from the poll.)
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Sent");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Sent");
        std::promise<IssueCreateResult> running;
        g_ui.quickCreateFuture = running.get_future();
        g_ui.quickCreateInFlight = true; // what Submit does
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        ctx->Yield(4); // no caret: the fields take no text while the create runs (#3268)
        IM_CHECK_NO_RET(!g_ui.quickCreateOpenLatch);
        IM_CHECK_NO_RET(g_ui.quickCreateInFlight);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Sent");
        ctx->SetRef("Quick Create Issue");
        IM_CHECK_NO_RET(!ctx->ItemExists("Clear"));
        IssueCreateResult created;
        created.Ok = true;
        created.IssueKey = "TEST-1";
        running.set_value(created);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "");

        EraseQuickCreateDraftForTest();
        g_ui.quickCreateError.clear();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield();
    };
}

// An entry this process never synced (read from the file at start) is replaced whole once the user edits a
// summary= open: the old description and the old may-have-been-created marker do not stay under the new
// summary (#2508).
void RegisterQuickCreateCallerTextReplacesKeptDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_CallerTextEditReplacesKeptDraft");
    t->GuiFunc = ClearActiveIdGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // A plain open over an empty store: the popup's memory of what it synced is empty, as after a restart.
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);

        // The store holds an entry the popup never handed it, as the file load leaves it.
        smatchet::drafts::Put("quickcreate.summary", "popup", "Old title");
        smatchet::drafts::Put("quickcreate.description", "popup", "Old body");
        smatchet::drafts::Put("quickcreate.maybe_created", "popup", "1");

        // Opened with summary= and not edited: the kept entry stays whole.
        g_ui.quickCreateArgSummary = "From the caller";
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "Old title");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.description", "popup").c_str(), "Old body");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.maybe_created", "popup").c_str(), "1");

        // The user edits the caller's summary: it replaces the kept entry, description and marker included.
        ctx->KeyPress(ImGuiKey_End);
        ctx->KeyChars("!");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.summary", "popup").c_str(), "From the caller!");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.description", "popup").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("quickcreate.maybe_created", "popup").c_str(), "");

        // The next plain open restores the edited summary only, with no old description behind it.
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "From the caller!");
        IM_CHECK_NO_RET(!g_ui.quickCreateDescUserEdited);

        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        EraseQuickCreateDraftForTest();
        ctx->Yield();
    };
}

// Audit #50: Esc in the quick-create popup with a summary typed keeps the text and asks before
// discarding; Esc with nothing typed closes it.
void RegisterQuickCreateEscKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_EscAsksWhenTyped");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Typed title");
        ctx->Yield(2);
        const int popupsBefore = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Typed title");
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsBefore + 1);
        // Esc on the question closes it, and only it: the popup stays open with the text, and
        // the question does not come straight back.
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsBefore);
        IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Typed title");
        ClosePopupsAbove(popupsBefore);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);

        // Reopened with nothing typed (the kept draft is dropped; QuickCreate_DraftKeptAndRestored covers it):
        // Esc closes it without a question.
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "");
        const int popupsEmpty = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == popupsEmpty);

        g_ui.showQuickCreateIssue = false;
        ctx->Yield();
    };
}

// The Create button prints the key that submits (INPUT_UX_AUDIT.md § 4.4, finding #59), like every other submit button.
void RegisterQuickCreateCreateNamesItsKey(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_CreateNamesItsKey");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(smatchet::ui::KeyHintDrawnForTest("Create").c_str(), "Ctrl+Enter");
        g_ui.showQuickCreateIssue = false;
        EraseQuickCreateDraftForTest();
        ctx->Yield();
    };
}

// Audit #58: Create that cannot run yet names only what is missing (the disabled button's tooltip
// and a Ctrl+Enter share the text): the summary, the project, or both.
void RegisterQuickCreateSaysWhatIsMissing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_SaysWhatIsMissing");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        const std::string savedProject = g_ui.quickCreateDraft.ProjectKey;

        g_ui.quickCreateDraft.ProjectKey = "SMAT";
        g_ui.quickCreateError.clear();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "Type a summary to create the issue.");

        g_ui.quickCreateDraft.ProjectKey.clear();
        g_ui.quickCreateError.clear();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "Type a summary and pick a project to create the issue.");

        // Ctrl+Enter took the caret out of the summary; put it back to type one.
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("Has a title");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Has a title");
        g_ui.quickCreateDraft.ProjectKey.clear();
        g_ui.quickCreateError.clear();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "Pick a project to create the issue.");

        g_ui.quickCreateDraft.ProjectKey = savedProject;
        g_ui.quickCreateError.clear();
        g_ui.showQuickCreateIssue = false;
        EraseQuickCreateDraftForTest();
        ctx->Yield();
    };
}

// The popup of a window that is not quick-create, opened without taking the keyboard.
const char* kOtherWindow = "Quick-create test: other window";
const char* kOtherPopup = "other_popup";
bool g_otherWindowShown = false;
bool g_otherPopupRequested = false;
bool g_otherPopupDrawn = false;

void OtherWindowGuiFunc(ImGuiTestContext* /*ctx*/) {
    g_otherPopupDrawn = false;
    if (!g_otherWindowShown) {
        return;
    }
    if (ImGui::Begin(kOtherWindow, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
        if (g_otherPopupRequested) {
            g_otherPopupRequested = false;
            ImGui::OpenPopup(kOtherPopup);
        }
        if (ImGui::BeginPopup(kOtherPopup, ImGuiWindowFlags_NoFocusOnAppearing)) {
            g_otherPopupDrawn = true;
            ImGui::TextUnformatted("popup of another window");
            ImGui::EndPopup();
        }
    }
    ImGui::End();
}

// A popup that belongs to another window is open: Esc in quick-create still closes quick-create. Only the popups
// quick-create opened itself (a dropdown) hold the Esc back for the frame that closes them.
void RegisterQuickCreateEscIgnoresOtherWindowsPopups(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_EscIgnoresOtherWindowsPopups");
    t->GuiFunc = OtherWindowGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        g_otherWindowShown = true;
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        g_otherPopupRequested = true;
        ctx->Yield(2);
        IM_CHECK_NO_RET(g_otherPopupDrawn); // open beside quick-create, which kept the keyboard
        const ImGuiWindow* quickCreate = ImGui::FindWindowByName("Quick Create Issue");
        IM_CHECK_NO_RET(quickCreate != nullptr && GImGui->NavWindow != nullptr &&
                        GImGui->NavWindow->RootWindow == quickCreate->RootWindow);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        g_ui.showQuickCreateIssue = false;
        g_otherWindowShown = false;
        ctx->Yield(2);
    };
}

// A create already sent went to the row's own site: the row stays through a site change until its result is told, and
// "+ New Issue" says to wait. The row is still there after that, and can be sent again once its site is back.
void RegisterNewIssueDraftRowWaitsForRunningCreate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_SiteChangeWaitsForCreate");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!FixtureEnvSet() || app == nullptr || FocusedFakeClient(*app) == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        const JiraSiteSwitch site(*app);
        ClearNewIssueDraftForTest();
        IM_CHECK_NO_RET(site.To(ctx, "first.invalid"));
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        const std::string firstScope = RowDraftScope();
        if (OpenDraftWithNewIssueButton(ctx)) {
            ctx->KeyChars("Sent before the change");
            g_ui.newIssueDraft.ProjectKey = "SMAT";
            g_ui.newIssueDraft.IssueTypeName = "Bug";
            ctx->Yield(2);
            std::promise<IssueCreateResult> running; // every check in this block is _NO_RET, so it gets its value
            g_ui.newIssueCreateFuture = running.get_future();
            g_ui.newIssueCreateInFlight = true; // what Create does
            IM_CHECK_NO_RET(site.To(ctx, "second.invalid"));
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive && g_ui.newIssueCreateInFlight);
            StartNewIssueDraft(*app, g_ui, nullptr, {});
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Sent before the change");
            IssueCreateResult refused;
            refused.Error = "Component is required.";
            running.set_value(refused);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
            IM_CHECK_NO_RET(g_ui.gridEditError.find("Component is required.") != std::string::npos);
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            ctx->SetRef("Draft row keys host");
            IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) != 0);
            IM_CHECK_NO_RET(site.To(ctx, "first.invalid"));
            ctx->Yield(2);
            IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) == 0);
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Sent before the change");
        }
        smatchet::drafts::Erase("newissue.row", firstScope);
        ClearNewIssueDraftForTest();
        host.reset();
        IM_CHECK_NO_RET(site.Restore(ctx));
    };
}

// The same with a pane of another tracker taking the focus, which a grid also sees as a change of its own: that pane
// does not draw the row and says where it is, the row comes back unlocked with its text, a running create's result is
// told, and a row whose pane is closed is not lost.
void RegisterNewIssueDraftRowOverTwoTrackers(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_OtherTrackerTakesTheFocus");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto jira = app != nullptr ? FocusedFakeClient(*app) : nullptr;
        if (!FixtureEnvSet() || jira == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        if (!BootFixtureActiveProjectGrid(ctx, *app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ClearNewIssueDraftForTest();
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        g_ui.newIssueDraft.FieldValues["summary"] = "Corrected in the row";
        g_ui.newIssueDraft.FieldValues["environment"] = "Linux";
        g_ui.newIssueDraft.ProjectKey = "SMAT";
        g_ui.newIssueDraft.IssueTypeName = "Bug";
        g_ui.newIssueDraftActive = true;
        ctx->Yield(3);
        {
            two_tracker::GitHubPane gitHub;
            const bool opened = gitHub.Open(ctx, *app);
            IM_CHECK_NO_RET(opened);
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            ctx->SetRef("Draft row keys host");
            IM_CHECK_NO_RET(!ctx->ItemExists("**/Create"));
            // No input either: one made from this tracker's field list would replace a later pick.
            g_ui.newIssueDraftEditBufs.clear();
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueDraftEditBufs.empty());
            SmatchetToastManager& toasts = SmatchetToastManager::Instance();
            toasts.DismissAllLive(); // they can lie over the button
            ctx->Yield(2);
            toasts.ClearHistory();
            ctx->ItemClick("**/+ New Issue");
            IM_CHECK_NO_RET(toast_ui_test::CountToasts("This issue is for ") == 1u); // the row names its tracker
            IM_CHECK_NO_RET(opened && gitHub.Client()->CreateIssueCallCount() == 0);
            IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
        }
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Corrected in the row");
        ctx->SetRef("Draft row keys host");
        IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) == 0);

        std::promise<IssueCreateResult> running; // every check below is _NO_RET, so it gets its value
        g_ui.newIssueCreateFuture = running.get_future();
        g_ui.newIssueCreateInFlight = true; // what Create does
        two_tracker::GitHubPane gitHub;
        IM_CHECK_NO_RET(gitHub.Open(ctx, *app));
        IM_CHECK_NO_RET(g_ui.newIssueCreateInFlight);
        IssueCreateResult created;
        created.Ok = true;
        created.IssueKey = "SMAT-3178";
        running.set_value(created);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
        IM_CHECK_STR_EQ_NO_RET(g_ui.gridEditSuccess.c_str(), "Created SMAT-3178.");

        // A row opened in the GitHub pane, which is then closed: the pane left shows it, locked, and it can be
        // cancelled.
        ctx->SetRef("Draft row keys host");
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
        ctx->ItemClick("**/+ New Issue");
        ctx->KeyChars("In the closed pane");
        ctx->Yield(2);
        DeactivateFieldForTest(ctx);
        const std::string gitHubScope = RowDraftScope();
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        ctx->SetRef("Draft row keys host");
        IM_CHECK_NO_RET((ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) != 0);
        IM_CHECK_NO_RET((ctx->ItemInfo("**/Cancel").ItemFlags & ImGuiItemFlags_Disabled) == 0);
        smatchet::drafts::Erase("newissue.row", gitHubScope);
        ClearNewIssueDraftForTest();
        host.reset();
        ctx->Yield(2);
    };
}

smatchet::cmd::CommandResult RunCommand(ImGuiTestContext* ctx, AppController& app, const std::string& name,
                                        const nlohmann::json& args = nlohmann::json::object()) {
    std::future<smatchet::cmd::CommandResult> pending = std::async(std::launch::async, [&app, name, args] {
        smatchet::cmd::CommandContext commandContext;
        commandContext.ConfirmedDestructive = true;
        return app.Commands().Dispatch(name, args, commandContext);
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    return pending.get();
}

bool RowCreateIsLocked(ImGuiTestContext* ctx) {
    ctx->SetRef("Draft row keys host");
    return (ctx->ItemInfo("**/Create").ItemFlags & ImGuiItemFlags_Disabled) != 0;
}

// Two panes of one tracker with different queries. The row is neither closed when pane.next leaves its pane and comes
// back, nor when its pane is closed: the pane left takes it over. Another tracker in that pane, or a grid that takes no
// edits, locks it and leaves Cancel.
void RegisterNewIssueDraftRowStaysWithItsPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_StaysWithItsPane");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!FixtureEnvSet() || app == nullptr || FocusedFakeClient(*app) == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        if (!BootFixtureActiveProjectGrid(ctx, *app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ClearNewIssueDraftForTest();
        const std::string homeId = g_ui.focusedPaneId;
        const std::string homeViewId = g_ui.focusedPane().viewId;
        const smatchet::cmd::CommandResult created =
            RunCommand(ctx, *app, "view.create", {{"name", "Row pane test"}, {"jql", "project = OTHER ORDER BY key"}});
        IM_CHECK(created.Ok && created.Data != nullptr);
        const std::string otherViewId = created.Data->value("id", std::string());
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.focusedPane().viewId == otherViewId; }, 300));
        g_ui.paneAddRequest.sourceId = homeId;
        g_ui.paneAddRequest.targetViewId = homeViewId;
        const bool opened = YieldUntil(
            ctx,
            [&] { return g_ui.gridPanes.size() == 2 && g_ui.focusedPaneId != homeId && !app->IsSyncPendingOrActive(); },
            600);
        IM_CHECK_NO_RET(opened);
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(5);
        ctx->SetRef("Draft row keys host");
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
        const std::string scope = RowDraftScope();
        if (opened && OpenDraftWithNewIssueButton(ctx)) {
            const std::string rowPaneId = g_ui.focusedPaneId;
            ctx->KeyChars("Stays here");
            ctx->Yield(2);
            DeactivateFieldForTest(ctx);
            IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), rowPaneId.c_str());

            IM_CHECK_NO_RET(RunCommand(ctx, *app, "pane.next").Ok);
            ctx->Yield(6);
            IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), homeId.c_str());
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            ctx->SetRef("Draft row keys host");
            IM_CHECK_NO_RET(!ctx->ItemExists("**/Create"));
            IM_CHECK_NO_RET(RunCommand(ctx, *app, "pane.next").Ok);
            ctx->Yield(6);
            IM_CHECK_STR_EQ_NO_RET(g_ui.focusedPaneId.c_str(), rowPaneId.c_str());
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive && !RowCreateIsLocked(ctx));

            if (GridPane* pane = FindGridPaneById(g_ui.gridPanes, rowPaneId)) {
                pane->open = false;
            }
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.gridPanes.size() == 1; }, 120));
            ctx->Yield(6);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive && !RowCreateIsLocked(ctx));
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Stays here");

            // Closed and restored in a view without the text's column: Cancel still asks, for the kept text would go
            // with it.
            CancelUnfinishedNewIssueForGridChange(g_ui);
            ctx->Yield(2);
            s_draftRowHostProject = true;
            g_ui.newIssueDraft.ProjectKey = "SMAT";
            g_ui.newIssueDraftActive = true;
            g_ui.newIssueFocusSummaryPending = true;
            ctx->Yield(3);
            ctx->ItemClick("**/Cancel");
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(KeptDraftText("newissue.row", scope.c_str()).find("Stays here") != std::string::npos);
            ctx->ItemClick("//$FOCUSED/Keep editing");
            s_draftRowHostProject = false;
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Stays here");
            DeactivateFieldForTest(ctx);

            const JiraSiteSwitch jira(*app); // only for putting the configuration back
            g_ui.cfg.GitHubPat = "ui-test-token";
            g_ui.cfg.GitHubOwner = "ui-test-owner";
            g_ui.cfg.GitHubRepo = "ui-test-repo";
            g_ui.cfg.TrackerType = "GitHub";
            ConfigManager::Save(g_ui.cfg);
            app->SyncWithBackend(&g_ui.cfg);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.focusedPane().backendKey == "GitHub"; }, 600));
            ctx->Yield(6);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive && RowCreateIsLocked(ctx));
            IM_CHECK_NO_RET((ctx->ItemInfo("**/Cancel").ItemFlags & ImGuiItemFlags_Disabled) == 0);
            // Another query in that pane under the other tracker: the row still waits.
            g_ui.cfg.JqlQuery = "is:open label:other";
            ctx->Yield(4);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(jira.Restore(ctx));
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.focusedPane().backendKey == "Jira"; }, 600));
            ctx->Yield(6);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive && !RowCreateIsLocked(ctx));
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Stays here");
        }
        smatchet::drafts::Erase("newissue.row", scope);
        ClearNewIssueDraftForTest();
        host.reset();
        IM_CHECK_NO_RET(RunCommand(ctx, *app, "view.activate", {{"id", homeViewId}}).Ok);
        IM_CHECK_NO_RET(RunCommand(ctx, *app, "view.delete", {{"id", otherViewId}}).Ok);
        ctx->Yield(3);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }, 600));
    };
}

// A row and Quick Create opened before a tracker was set up belong to the first site set up: both stay open, Create is
// not held back, and the row's text is kept under that site.
void RegisterDraftsAdoptTheFirstSite(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "Drafts_BelongToTheFirstSiteSetUp");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!FixtureEnvSet() || app == nullptr || FocusedFakeClient(*app) == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        const JiraSiteSwitch site(*app);
        ClearNewIssueDraftForTest();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(site.ToNone(ctx));
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        const std::string noSiteScope = RowDraftScope();
        IM_CHECK_NO_RET(OpenDraftWithNewIssueButton(ctx));
        ctx->KeyChars("Before the setup");
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Quick, before the setup");
        ctx->Yield(2);
        DeactivateFieldForTest(ctx);

        IM_CHECK_NO_RET(site.To(ctx, "first.invalid"));
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(KeptDraftText("newissue.row", RowDraftScope().c_str()).find("Before the setup") !=
                        std::string::npos);
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("newissue.row", noSiteScope.c_str()).c_str(), "");
        ctx->SetRef("Quick Create Issue");
        IM_CHECK_NO_RET(!ctx->ItemExists("Move to the active tracker"));
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Quick, before the setup");

        g_ui.showQuickCreateIssue = false;
        EraseQuickCreateDraftForTest();
        ClearNewIssueDraftForTest();
        host.reset();
        ctx->Yield(2);
        IM_CHECK_NO_RET(site.Restore(ctx));
    };
}

// #3177: Quick Create opened on the Jira pane, then a GitHub pane takes the focus. Nothing is created on GitHub: the
// popup names the tracker the issue is for, and Create works again once the user moves the issue.
void RegisterQuickCreateWaitsForItsTracker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_WaitsForItsTracker");
    t->GuiFunc = ClearActiveIdGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto jira = app != nullptr ? FocusedFakeClient(*app) : nullptr;
        if (!FixtureEnvSet() || jira == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Two trackers");
        ctx->Yield(2);
        DeactivateFieldForTest(ctx);
        g_ui.quickCreateDraft.ProjectKey = "SMAT";
        const std::size_t jiraBefore = jira->CreateIssueCallCount();

        two_tracker::GitHubPane gitHub;
        const bool opened = gitHub.Open(ctx, *app);
        IM_CHECK_NO_RET(opened);
        if (opened) {
            ctx->SetRef("Quick Create Issue");
            ctx->WindowFocus("");
            IM_CHECK_NO_RET(ctx->ItemExists("Move to the active tracker"));
            // The shortcut again: only the button moves an issue with a text to the other tracker.
            IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
            IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "SMAT");
            IM_CHECK_NO_RET(ctx->ItemExists("Move to the active tracker"));
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ctx->Yield(3);
            IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
            IM_CHECK_NO_RET(!g_ui.quickCreateError.empty());
            IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "SMAT");
            IM_CHECK_NO_RET(gitHub.Client()->CreateIssueCallCount() == 0);

            ctx->ItemClick("Move to the active tracker");
            ctx->Yield(2);
            IM_CHECK_NO_RET(!ctx->ItemExists("Move to the active tracker"));
            IM_CHECK_NO_RET(g_ui.quickCreateDraft.ProjectKey != "SMAT"); // the other site's project is gone
            IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "");
            IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Two trackers");
            g_ui.quickCreateDraft.ProjectKey = "ui-test-owner/ui-test-repo";
            g_ui.quickCreateDraft.IssueTypeName = "Task"; // asked for on every tracker but Plane (#2882)
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.quickCreateInFlight || !g_ui.showQuickCreateIssue; }, 10));
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
            IM_CHECK_NO_RET(gitHub.Client()->CreateIssueCallCount() == 1);
        }
        IM_CHECK_NO_RET(jira->CreateIssueCallCount() == jiraBefore);
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        EraseQuickCreateDraftForTest();
        const std::string gitHubKey = app->FocusedCacheBackendKey();
        IM_CHECK_NO_RET(gitHub.Close(ctx, *app));

        // Open and empty for Jira while GitHub has the focus: a draft that turns up now is read for Jira, so the
        // people of GitHub in it are plain text.
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch; }, 30));
        DeactivateFieldForTest(ctx);
        two_tracker::GitHubPane again;
        if (again.Open(ctx, *app)) {
            smatchet::drafts::Put("quickcreate.mention_site", "popup", gitHubKey);
            smatchet::drafts::Put("quickcreate.description", "popup", "Ask [@Ann](mention:ann-id)");
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(QuickCreateDescriptionText().c_str(), "Ask @Ann");
        }
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(again.Close(ctx, *app));
    };
}

// Watched on every frame, since a create of the fake can be over a frame after it started: whether the kept text was
// marked as maybe created while one ran (#3255), and a write to the sent draft that must not reach the queue (#3268).
struct RunningCreateWatch {
    std::string Scope; // of the row's kept draft
    bool RowMarked = false;
    bool PopupMarked = false;
};
RunningCreateWatch s_createWatch;

void WatchRunningCreate() {
    if (g_ui.newIssueCreateInFlight) {
        s_createWatch.RowMarked = s_createWatch.RowMarked ||
                                  !KeptDraftText("newissue.row.maybe_created", s_createWatch.Scope.c_str()).empty();
    }
    if (g_ui.quickCreateInFlight) {
        s_createWatch.PopupMarked =
            s_createWatch.PopupMarked || !KeptDraftText("quickcreate.maybe_created", "popup").empty();
        g_ui.quickCreateDraft.FieldValues["summary"] = "Changed later"; // a picker's late write
    }
}

// What both draft windows do around a create (#3255 #3258 #3266 #3267 #3268): one case per window, each step a result.
IssueCreateResult RefusedCreate() {
    IssueCreateResult refused;
    refused.Error = "Component is required.";
    return refused;
}

bool ToastSaid(const char* text) {
    for (const auto& toast : SmatchetToastManager::Instance().History()) {
        if (toast.Message.find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void RegisterNewIssueDraftRowCreateOutcomes(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_EveryCreateOutcomeIsTold");
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        DrawDraftRowHost(ctx);
        WatchRunningCreate();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto fake = app != nullptr ? FocusedFakeClient(*app) : nullptr;
        if (!FixtureEnvSet() || fake == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ClearNewIssueDraftForTest();
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        const std::string scope = RowDraftScope();
        const auto marked = [&scope] { return !KeptDraftText("newissue.row.maybe_created", scope.c_str()).empty(); };

        // #3255: marked as maybe created from the send on (a crash now must not lose that), and no longer once the
        // tracker has refused it.
        IM_CHECK_NO_RET(OpenDraftWithNewIssueButton(ctx));
        ctx->KeyChars("Told either way");
        g_ui.newIssueDraft.ProjectKey = "SMAT";
        g_ui.newIssueDraft.IssueTypeName = "Bug";
        DropScriptedCreateReplies(*fake);
        fake->EnqueueCreateIssueFailure("Component is required.");
        s_createWatch = RunningCreateWatch();
        s_createWatch.Scope = scope;
        const std::size_t before = fake->CreateIssueCallCount();
        ctx->ItemClick("**/Create");
        IM_CHECK_NO_RET(YieldUntil(
            ctx, [&] { return fake->CreateIssueCallCount() == before + 1 && !g_ui.newIssueCreateInFlight; }, 600));
        IM_CHECK_NO_RET(s_createWatch.RowMarked);
        IM_CHECK_NO_RET(!marked());

        // #3266: a create worker that ends without a result. The row is usable again and says to check first.
        {
            std::promise<IssueCreateResult> dropped;
            g_ui.newIssueCreateFuture = dropped.get_future();
            g_ui.newIssueCreateInFlight = true;
        }
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        IM_CHECK_NO_RET(g_ui.gridEditError.find(kAmbiguousCreateHint) != std::string::npos);

        // #3258: a view change closes the row while its create runs; how it ended is told in a toast.
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        const auto finishClosed = [&](const IssueCreateResult& result) {
            std::promise<IssueCreateResult> running;
            g_ui.newIssueCreateFuture = running.get_future();
            g_ui.newIssueCreateInFlight = true;
            toasts.ClearHistory();
            CancelUnfinishedNewIssueForGridChange(g_ui);
            ctx->Yield(2);
            IM_CHECK_NO_RET(ToastSaid("still being created"));
            // A row opened now would share the running one's kept entry: its text could be neither kept nor told apart.
            toasts.DismissAllLive();
            ctx->Yield(2);
            ctx->SetRef("Draft row keys host");
            ctx->ItemClick("**/+ New Issue");
            IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(ToastSaid("Wait until the issue being created is done."));
            running.set_value(result);
            ctx->Yield(2);
        };
        finishClosed(RefusedCreate());
        IM_CHECK_NO_RET(ToastSaid("Component is required."));
        IM_CHECK_NO_RET(ToastSaid("brings your text back"));
        toasts.DismissAllLive(); // they can lie over the button
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenDraftWithNewIssueButton(ctx));
        IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Told either way");
        IssueCreateResult created;
        created.Ok = true;
        created.IssueKey = "SMAT-3258";
        finishClosed(created);
        IM_CHECK_NO_RET(ToastSaid("Created SMAT-3258."));
        IM_CHECK_STR_EQ_NO_RET(KeptDraftText("newissue.row", scope.c_str()).c_str(), "");

        toasts.DismissAllLive();
        ClearNewIssueDraftForTest();
        host.reset();
        ctx->Yield(2);
    };
}

void RegisterQuickCreateCreateOutcomes(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_EveryCreateOutcomeIsTold");
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        ClearActiveIdGui(ctx);
        WatchRunningCreate();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (!FixtureEnvSet() || app == nullptr || FocusedFakeClient(*app) == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Sent as typed");
        ctx->Yield(2);
        g_ui.quickCreateDraft.ProjectKey = "SMAT";
        g_ui.quickCreateDraft.IssueTypeName = "Bug";
        const std::size_t queuedBefore = app->GetPendingCreates().size();
        s_createWatch = RunningCreateWatch();
        {
            smatchet_tests::ScopedFakeNetworkReset network;
            smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(YieldUntil(
                ctx, [&] { return app->GetPendingCreates().size() > queuedBefore && !g_ui.quickCreateInFlight; }, 600));
            IM_CHECK_NO_RET(s_createWatch.PopupMarked);
            IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
            const std::vector<PendingCreate> queued = app->GetPendingCreates();
            IM_CHECK_NO_RET(queued.size() == queuedBefore + 1);
            for (const PendingCreate& row : queued) {
                IM_CHECK_NO_RET(row.Payload.find("Changed later") == std::string::npos);
            }
            IM_CHECK_NO_RET(!queued.empty() && queued.back().Payload.find("Sent as typed") != std::string::npos);
            if (queued.size() == queuedBefore + 1) {
                app->DeletePendingCreates({queued.back().Id});
            }
        } // back online

        // #3266: no result at all. The popup is usable again and says to check first.
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        ctx->KeyChars("Fails later");
        ctx->Yield(2);
        {
            std::promise<IssueCreateResult> dropped;
            g_ui.quickCreateFuture = dropped.get_future();
            g_ui.quickCreateInFlight = true;
        }
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
        IM_CHECK_NO_RET(g_ui.quickCreateError.find(kAmbiguousCreateHint) != std::string::npos);

        // #3267: closed while the create runs, which then fails: a toast tells it, and so does the next open.
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.ClearHistory();
        std::promise<IssueCreateResult> running;
        g_ui.quickCreateFuture = running.get_future();
        g_ui.quickCreateInFlight = true;
        DeactivateFieldForTest(ctx);
        ctx->SetRef("Quick Create Issue"); // no field takes a change that would not be sent (#3268)
        IM_CHECK_NO_RET((ctx->ItemInfo("##quickcreate_desc").ItemFlags & ImGuiItemFlags_Disabled) != 0);
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        running.set_value(RefusedCreate());
        ctx->Yield(2);
        IM_CHECK_NO_RET(ToastSaid("Component is required."));
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Fails later");
        IM_CHECK_NO_RET(g_ui.quickCreateError.find("Component is required.") != std::string::npos);

        // Emptied while the create ran: no text comes back, so the next issue does not show that error.
        std::promise<IssueCreateResult> emptied;
        g_ui.quickCreateFuture = emptied.get_future();
        g_ui.quickCreateInFlight = true;
        DeactivateFieldForTest(ctx);
        g_ui.quickCreateSummaryBuf[0] = '\0';
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        emptied.set_value(RefusedCreate());
        ctx->Yield(2);
        EraseQuickCreateDraftForTest();
        smatchet::drafts::Put("quickcreate.summary", "popup", "Another issue");
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Another issue");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "");

        toasts.DismissAllLive();
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        g_ui.quickCreateError.clear();
        EraseQuickCreateDraftForTest();
        ctx->Yield(2);
    };
}

// #3300: the discard questions answer the keyboard as every other one does. Enter and Esc keep the text.
void RegisterDraftDiscardQuestionsKeepOnEnter(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "Drafts_DiscardQuestionKeepsOnEnterAndEsc");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet() || SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        const auto answer = [ctx](ImGuiKey key) {
            const int before = GImGui->OpenPopupStack.Size;
            ctx->KeyPress(ImGuiKey_Escape); // asks
            ctx->Yield(3);
            IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == before + 1);
            ctx->KeyPress(key);
            ctx->Yield(3);
            IM_CHECK_NO_RET(GImGui->OpenPopupStack.Size == before);
        };
        ClearNewIssueDraftForTest();
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Escape}) {
            IM_CHECK_NO_RET(OpenDraftWithCaretInSummary(ctx, "SMAT"));
            ctx->KeyChars("Row text");
            ctx->Yield(2);
            answer(key);
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_STR_EQ_NO_RET(DraftEditBufText("summary").c_str(), "Row text");
            DeactivateFieldForTest(ctx); // or ImGui hands its copy of the text to the next row's field
        }
        ClearNewIssueDraftForTest();
        host.reset();
        ctx->Yield(2);
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Escape}) {
            EraseQuickCreateDraftForTest();
            IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
            ctx->KeyChars("Popup text");
            ctx->Yield(2);
            answer(key);
            IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
            IM_CHECK_STR_EQ_NO_RET(QuickCreateSummaryText().c_str(), "Popup text");
            DeactivateFieldForTest(ctx);
            g_ui.showQuickCreateIssue = false;
            ctx->Yield(2);
        }
        EraseQuickCreateDraftForTest();
    };
}

// Puts `catalog` in place of the focused fake's for the scope of a case.
struct CatalogSwap {
    AppController& app;
    smatchet_tests::FakeTrackerClient& fake;
    TrackerFieldCatalogResult before;
    CatalogSwap(AppController& a, smatchet_tests::FakeTrackerClient& f) : app(a), fake(f) {
        const auto now = fake.FetchFieldCatalog(g_ui.cfg, std::string());
        if (now.has_value()) {
            before = now.value();
        }
    }
    CatalogSwap(const CatalogSwap&) = delete;
    CatalogSwap& operator=(const CatalogSwap&) = delete;
    ~CatalogSwap() { Use(before); }
    void Use(const TrackerFieldCatalogResult& catalog) {
        fake.SetFieldCatalogResult(catalog);
        app.RefreshFieldCatalog(g_ui.cfg);
    }
};

TrackerField SelectField(const char* id, TrackerFieldFamily family, const char* optionId, const char* optionName) {
    TrackerField field;
    field.Id = id;
    field.Name = id;
    field.Family = family;
    TrackerFieldOption option;
    option.Id = optionId;
    option.Value = optionName;
    field.AllowedValueOptions.push_back(option);
    return field;
}

// #3259: a paste longer than the old 511 bytes reaches the field whole. #3253: a field that drew as text before its
// options were known sends what is picked later, not the old text. #3269: another project takes the type by name.
void RegisterDraftFieldsKeepWhatIsGiven(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "Drafts_FieldsKeepWhatIsGiven");
    t->GuiFunc = DrawDraftRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto fake = app != nullptr ? FocusedFakeClient(*app) : nullptr;
        if (!FixtureEnvSet() || fake == nullptr) {
            ctx->LogInfo("SKIP: the fixture backend is not running");
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        CatalogSwap catalogs(*app, *fake);
        TrackerFieldCatalogResult noOptions;
        noOptions.Fields.push_back(SelectField("issuetype", TrackerFieldFamily::IssueType, "10001", "Bug"));
        catalogs.Use(noOptions);
        ClearNewIssueDraftForTest();
        std::unique_ptr<DraftRowHostScope> host = std::make_unique<DraftRowHostScope>();
        ctx->Yield(2);
        ctx->WindowFocus("Draft row keys host");
        IM_CHECK_NO_RET(OpenDraftWithNewIssueButton(ctx));
        ctx->KeyChars("Fields");
        ctx->Yield(2);
        ctx->ItemClick("**/environment/##input"); // not by Tab: this catalog lets the app's own grid draw the row too
        const std::string pasted(900, 'x');
        ctx->KeyChars(pasted.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(DraftEditBufText("environment") == pasted);
        DeactivateFieldForTest(ctx);

        TrackerFieldCatalogResult withOptions = noOptions;
        withOptions.Fields.push_back(SelectField("environment", TrackerFieldFamily::SelectSingle, "77", "Linux"));
        catalogs.Use(withOptions);
        ctx->Yield(2);
        const std::string rowScope = RowDraftScope();
        g_ui.newIssueDraft.IssueTypeName = "Task"; // a change that saves the kept text again
        ctx->Yield(2);
        IM_CHECK_NO_RET(KeptDraftText("newissue.row", rowScope.c_str()).find(pasted) != std::string::npos);
        // A text field again: the text is back in it, still counts as typed, and what is typed over it is kept.
        catalogs.Use(noOptions);
        ctx->Yield(2);
        IM_CHECK_NO_RET(DraftEditBufText("environment") == pasted);
        g_ui.newIssueDraft.IssueTypeName = "Bug";
        ctx->Yield(2);
        IM_CHECK_NO_RET(KeptDraftText("newissue.row", rowScope.c_str()).find(pasted) != std::string::npos);
        ctx->SetRef("Draft row keys host");
        ctx->ItemClick("**/environment/##input");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("Newer");
        ctx->Yield(2);
        IM_CHECK_NO_RET(KeptDraftText("newissue.row", rowScope.c_str()).find("Newer") != std::string::npos);
        IM_CHECK_NO_RET(KeptDraftText("newissue.row", rowScope.c_str()).find(pasted) == std::string::npos);
        DeactivateFieldForTest(ctx);
        catalogs.Use(withOptions);
        ctx->Yield(2);
        g_ui.newIssueDraft.FieldValues["environment"] = "77"; // what a pick stores
        g_ui.newIssueDraft.ProjectKey = "SMAT";
        g_ui.newIssueDraft.IssueTypeName = "Bug";
        ctx->Yield(2);
        DropScriptedCreateReplies(*fake);
        fake->EnqueueCreateIssueSuccess("SMAT-3253");
        const std::size_t before = fake->CreateIssueCallCount();
        ctx->SetRef("Draft row keys host");
        ctx->ItemClick("**/Create");
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return fake->CreateIssueCallCount() == before + 1; }, 600));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
        if (fake->CreateIssueCallCount() == before + 1) {
            const auto& sent = fake->LastCreateFieldValues();
            const auto it = sent.find("environment");
            IM_CHECK_STR_EQ_NO_RET(it != sent.end() ? it->second.c_str() : "(not sent)", "77");
        }
        ClearNewIssueDraftForTest();

        // #3269: another project picked in the row. Its "Bug" has an id of its own, and the row takes that one.
        TrackerFieldCatalogResult picked;
        picked.Fields.push_back(SelectField("issuetype", TrackerFieldFamily::IssueType, "30009", "Bug"));
        smatchet::recents::BeginSharedTestScope();
        smatchet::recents::RecordAndPersist(smatchet::recents::MakeScopeKey(app->FocusedCacheBackendKey(), "project"),
                                            "PICKED");
        s_draftRowHostProject = true;
        ctx->Yield(2);
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenDraftWithNewIssueButton(ctx));
        ctx->KeyChars("Another project");
        DeactivateFieldForTest(ctx);
        g_ui.newIssueDraft.ProjectKey = "SMAT";
        g_ui.newIssueDraft.IssueTypeId = "10001";
        g_ui.newIssueDraft.IssueTypeName = "Bug";
        ctx->Yield(2);
        fake->SetFieldCatalogResult(picked);
        ctx->ItemClick("draft_host/project/draft_project/##projectpicker");
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Enter); // the first recent project
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.ProjectKey == "PICKED"; }, 60));
        IM_CHECK_NO_RET(g_ui.newIssueDraft.IssueTypeId != "10001"); // never the old project's id with the new project
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.newIssueDraft.IssueTypeId == "30009"; }, 600));
        IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.IssueTypeName.c_str(), "Bug");
        ClearNewIssueDraftForTest();
        smatchet::recents::EndSharedTestScope();
        s_draftRowHostProject = false;
        host.reset();

        // #3269: opened for another project, whose "Bug" has an id of its own.
        TrackerFieldCatalogResult other;
        other.Fields.push_back(SelectField("issuetype", TrackerFieldFamily::IssueType, "20007", "Bug"));
        fake->SetFieldCatalogResult(other);
        EraseQuickCreateDraftForTest();
        g_ui.quickCreateArgProject = "OTHER";
        g_ui.quickCreateArgIssueType = "Bug";
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "OTHER");
        IM_CHECK_NO_RET(g_ui.quickCreateDraft.IssueTypeId != "10001");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.quickCreateDraft.IssueTypeId == "20007"; }, 600));
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), "Bug");
        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        EraseQuickCreateDraftForTest();
        ctx->Yield(2);
    };
}

// #3285: the host pushes a newer snapshot while Quick Create is open: the prefilled description follows it, until the
// user edits the description.
void RegisterQuickCreateFollowsHostContext(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "QuickCreate_DescriptionFollowsTheHost");
    t->GuiFunc = ClearActiveIdGui;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string snapshotBefore = smatchet::hostctx::GetSnapshotJson();
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        EraseQuickCreateDraftForTest();
        smatchet::hostctx::SetSnapshotJson(R"({"engineVersion":"5.6","mapName":"LevelOne"})");
        IM_CHECK_NO_RET(OpenQuickCreateWithCaret(ctx));
        const auto shows = [ctx](const char* map) {
            return YieldUntil(ctx, [map] { return QuickCreateDescriptionText().find(map) != std::string::npos; }, 600);
        };
        IM_CHECK_NO_RET(shows("LevelOne"));
        smatchet::hostctx::SetSnapshotJson(R"({"engineVersion":"5.6","mapName":"LevelTwo"})");
        IM_CHECK_NO_RET(shows("LevelTwo"));
        IM_CHECK_NO_RET(QuickCreateDescriptionText().find("LevelOne") == std::string::npos);

        // The caret in the box is no edit: ImGui must not write its own copy of the old text back.
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->Yield(2);
        smatchet::hostctx::SetSnapshotJson(R"({"engineVersion":"5.6","mapName":"LevelCaret"})");
        IM_CHECK_NO_RET(shows("LevelCaret"));
        ctx->Yield(5);
        IM_CHECK_NO_RET(QuickCreateDescriptionText().find("LevelCaret") != std::string::npos);
        IM_CHECK_NO_RET(!g_ui.quickCreateDescUserEdited);
        ctx->KeyChars("mine");
        ctx->Yield(2);
        smatchet::hostctx::SetSnapshotJson(R"({"engineVersion":"5.6","mapName":"LevelThree"})");
        ctx->Yield(30);
        IM_CHECK_NO_RET(QuickCreateDescriptionText().find("LevelThree") == std::string::npos);
        IM_CHECK_NO_RET(QuickCreateDescriptionText().find("mine") != std::string::npos);

        DeactivateFieldForTest(ctx);
        g_ui.showQuickCreateIssue = false;
        smatchet::hostctx::SetSnapshotJson(snapshotBefore);
        EraseQuickCreateDraftForTest();
        ctx->Yield(2);
    };
}

void RegisterNewIssueDraftRowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "NewIssueDraftRow_RendersActiveBranchOnFixtureData");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo(
                "SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — no tickets load, grid table short-circuits");
            return;
        }
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        const char* kWindowTitle = kActiveProjectTitle;
        const bool visible = BootFixtureActiveProjectGrid(ctx, *app);

        if (visible) {
            // Arm the draft. Seed a synthetic project + summary so the active branch
            // has content; re-arm newIssueDraftActive each frame (a grid-context
            // change frame could otherwise clear it) and let the row tick.
            g_ui.newIssueDraft = IssueDraft{};
            g_ui.newIssueDraft.ProjectKey = "SMAT";
            g_ui.newIssueDraft.FieldValues["summary"] = "Draft row render smoke";
            g_ui.newIssueDraftActive = true;
            for (int i = 0; i < 30; ++i) {
                g_ui.newIssueDraftActive = true;
                ctx->Yield();
            }
            // The active draft row drew across all those frames without the engine
            // trapping an in-frame assertion. newIssueDraftActive surviving proves the
            // row ran its active branch (Cancel would have cleared it).
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
            IM_CHECK_NO_RET(WindowIsLive(kWindowTitle));
        }

        // Restore: disarm the draft and clear the synthetic payload.
        g_ui.newIssueDraftActive = false;
        g_ui.newIssueDraft = IssueDraft{};
        g_ui.newIssueDraftEditBufs.clear();
        g_ui.newIssueMissingFieldIds.clear();
        ctx->Yield();
    };
}

// ============================================================================
// 8. Offline Queue panel
// ============================================================================
// DrawUnifiedOfflineQueuesPanel (SmatchetOfflineQueueUi.cpp), drawn inline by
// drawActiveProjectUnsavedStrip (focused pane only) — NOT a standalone window. The
// panel is invoked every frame from the docked "Smatchet - Active Project" window;
// it early-returns when the offline queue is empty (total==0).
//
// FIXTURE-GATED setup (mirrors grid_pane_windows + case 7): "Smatchet - Active
// Project" is the main grid pane, drawn with ImGuiWindowFlags_NoTitleBar and docked
// (SmatchetActiveProjectGridUi.cpp:455-471). Its Begin() only returns true — making
// the window Active / WindowIsLive — once its dock tab is the selected one, which
// the minimal no-fixture boot never reaches (no tickets ⇒ pane never forwarded ⇒
// SetWindowFocus() at line 469-471 is skipped because Begin() bailed first: a
// catch-22). So like every sibling that drives this window we gate on the fixture
// env + run a real backend sync to load tickets before asserting the window live.
//
// Two paths, both covered (post-fixture):
//   a) EMPTY (always): the host window being live proves the panel's empty-guard
//      branch (FetchOfflineQueueData → total==0 → return false) ticked under the
//      engine's in-frame assert trap. This is the HARD assertion.
//   b) POPULATED: we enqueue one synthetic create via
//      AppController::QueueCreateOffline (a pure local-SQLite write — no backend) so
//      total>0 forces the panel BODY (header + toolbar + table) to render. The
//      OfflineQueueService is only constructed when the local cache is live, which
//      test-ui-data-dependent-windows.sh asks for with SMATCHET_UITEST_WITH_LOCAL_CACHE=1.
//      Without it a QueueCreateOffline that returns 0 is a skip; with it, a failure.
//      The row is removed again via DeletePendingCreates so it never leaks into a later test.
void RegisterOfflineQueuePanelRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "DataDependentWindowsSmoke", "OfflineQueuePanel_RendersInlineInActiveProject");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureEnvSet()) {
            ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — the docked Active Project host "
                         "window does not become live under the minimal boot (same gate as NewIssueDraftRow / "
                         "grid_pane_windows); the inline offline-queue panel is unreachable without it");
            return;
        }

        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        // Load the fixture grid so the host pane docks + activates (mirrors case 7).
        app->SyncWithBackend();
        const bool syncDone = YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); });
        IM_CHECK_NO_RET(syncDone);
        IM_CHECK_NO_RET(!app->GetActiveTickets().empty());

        const char* kWindowTitle = "Smatchet - Active Project";
        ctx->SetRef(kWindowTitle);
        const bool visible = YieldUntil(ctx, [&] {
            g_ui.requestActiveProjectFocus = true;
            return WindowIsLive(kWindowTitle);
        });
        // Empty-path coverage: the host window ticked, so the inline panel's
        // total==0 early-return branch ran without an ImGui assertion.
        IM_CHECK_NO_RET(visible);
        if (!visible) {
            return;
        }

        // Populated-path coverage (needs a live local cache). The network goes down first: with it up the queued issue
        // is created at once, and its row is gone before the panel draws it.
        const smatchet_tests::ScopedFakeNetworkReset networkReset;
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IssueDraft draft;
        draft.ProjectKey = "SMAT";
        draft.IssueTypeName = "Task";
        draft.FieldValues["summary"] = "Offline queue panel render smoke";
        const std::int64_t queuedId = app->QueueCreateOffline(draft);
        const bool withLocalCache = UiTestWithLocalCache();
        if (queuedId <= 0) {
            if (withLocalCache) {
                // Opt-in is set: EnsureLocalCacheForUiTest() stood up a live cache AND
                // cleared the first-run ReadOnlyMode default, so QueueCreateOffline MUST
                // have returned a real pending-create id. A 0/negative return here means
                // a guard re-fired (read-only default crept back, or the cache is dead) —
                // the exact #1521 regression. Hard-fail so it can never silently SKIP back.
                ctx->LogError("OfflineQueue populated path FAILED to activate under "
                              "SMATCHET_UITEST_WITH_LOCAL_CACHE=1: QueueCreateOffline returned %lld "
                              "(expected a positive pending-create id). Regression of #1521.",
                              static_cast<long long>(queuedId));
                IM_CHECK_NO_RET(queuedId > 0);
                return;
            }
            ctx->LogInfo("SKIP: the panel with rows needs SMATCHET_UITEST_WITH_LOCAL_CACHE=1: QueueCreateOffline "
                         "returned %lld. Only the empty panel was drawn.",
                         static_cast<long long>(queuedId));
            return;
        }
        // Populated path activated: a real pending-create exists, so the panel body must
        // render past the total==0 guard. Under the opt-in this is the locked assertion.
        ctx->LogInfo("OfflineQueue populated path ACTIVATED: QueueCreateOffline returned id=%lld "
                     "(withLocalCache=%d)",
                     static_cast<long long>(queuedId), withLocalCache ? 1 : 0);
        // Precondition for the panel body: total>0, so it must render past the guard.
        IM_CHECK_NO_RET(!app->GetPendingCreates().empty());
        const bool stillVisible = YieldUntil(ctx, [&] {
            g_ui.requestActiveProjectFocus = true;
            return WindowIsLive(kWindowTitle);
        });
        IM_CHECK_NO_RET(stillVisible);
        if (stillVisible) {
            // The toolbar is drawn only while the queue has a row, a few frames later because a worker publishes the
            // queue: finding its Copy button proves that the panel drew past its empty guard.
            IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return ctx->ItemExists("**/Copy selected##unifiedoff"); }));
        }

        // Restore: delete the synthetic row so it never leaks into a later test.
        app->DeletePendingCreates({queuedId});
        ctx->Yield();
    };
}

} // namespace

extern "C" void SmatchetRegisterDataDependentWindowsSmokeTests(ImGuiTestEngine* engine) {
    RegisterViewsDashboardWindowRenderSmoke(engine);
    RegisterBulkExportWindowRenderSmoke(engine);
    RegisterPlanDocViewerWindowRenderSmoke(engine);
    RegisterPerformanceWindowRenderSmoke(engine);
    RegisterAnnotateAnalysisWindowRenderSmoke(engine);
    RegisterAttachmentPreviewWindowRenderSmoke(engine);
    RegisterNewIssueDraftRowRenderSmoke(engine);
    RegisterNewIssueDraftRowKeys(engine);
    RegisterNewIssueDraftRowMissingMarksClear(engine);
    RegisterNewIssueDraftRowDraftKept(engine);
    RegisterNewIssueDraftRowKeptDraftSettled(engine);
    RegisterNewIssueDraftRowQuitWhileCreating(engine);
    RegisterNewIssueDraftRowSendsHiddenKeptText(engine);
    RegisterNewIssueDraftRowKeepsParent(engine);
    RegisterNewIssueDraftRowWaitsForRunningCreate(engine);
    RegisterNewIssueDraftRowOverTwoTrackers(engine);
    RegisterNewIssueDraftRowStaysWithItsPane(engine);
    RegisterNewIssueDraftRowCreateOutcomes(engine);
    RegisterQuickCreateCreateOutcomes(engine);
    RegisterDraftDiscardQuestionsKeepOnEnter(engine);
    RegisterDraftFieldsKeepWhatIsGiven(engine);
    RegisterQuickCreateFollowsHostContext(engine);
    RegisterDraftsAdoptTheFirstSite(engine);
    RegisterNewIssueDraftRowClosesOnSiteChange(engine);
    RegisterQuickCreateWaitsForItsTracker(engine);
    RegisterGridSearchFocusKeys(engine);
    RegisterQuickCreateEscKeys(engine);
    RegisterQuickCreateCreateNamesItsKey(engine);
    RegisterQuickCreateSaysWhatIsMissing(engine);
    RegisterDraftRowOpensOnCreate(engine);
    RegisterRowDiscardQuestionKeys(engine);
    RegisterQuickCreateDiscardQuestionKeys(engine);
    RegisterQuickCreateDraftKept(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterQuickCreateKeepsDictatedText(engine);
    RegisterDraftRowCloseEndsItsDictationTarget(engine);
#endif
    RegisterQuickCreateDraftArgsAndMaybeCreated(engine);
    RegisterQuickCreateCallerTextReplacesKeptDraft(engine);
    RegisterQuickCreateEscIgnoresOtherWindowsPopups(engine);
    RegisterOfflineQueuePanelRenderSmoke(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
