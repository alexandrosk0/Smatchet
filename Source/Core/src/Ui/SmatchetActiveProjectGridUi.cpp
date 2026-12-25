#include "SmatchetUI.h"
#include "SmatchetActiveProjectGridUi_Internal.h"
#include "SmatchetGridPaneWindows.h" // detail::PaneViewSelfRepairAllowed (HIGH-1) + ChoosePaneColumnsSource
#include "SmatchetGridUiSupport.h"
#include "Ui/SmatchetDialogScope.h"
#include "SmatchetDockNodeIds.h" // central-node re-dock for extra panes on a layout reset
#include "SmatchetViewsDashboardUi_detail.h"
#include "SmatchetAutocompleteUi.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Config/KeybindingsConfig.h" // BoundHotkeyDisplay
#include "IssueDraft.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerHttpUtils.h"
#include "Logger.h"
#include "SmatchetFieldRender.h"
#include "SmatchetInputModifierBridge.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "SmatchetTheme.h"
#include "SmatchetToast.h"
#include "StringUtil.h"
#include "TicketFieldEditor.h"
#include "TicketGridModel.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetTooltipWheelRouter.h"
#include "UiPerfMonitor.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui
#include <ghc/filesystem.hpp>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iterator>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace {

// Pre-Begin placement for an EXTRA (non-bootstrap) pane. Extra panes deliberately do not
// share the bootstrap pane's "active" layout key: d.pendingReDockWindows is keyed by that
// string, so the first pane in the loop consumes the arm and a later floating pane re-inserts
// it — N windows fighting over one latch written for exactly one window. The static "active"
// dock slot would also scatter every new pane into the default grid node instead of the tab
// bar whose "+" the user actually clicked. Placement comes from the source pane's live node
// instead (seeded at creation by ApplyPaneAddAndCloseRequestsCore).
void PrepareExtraPaneWindow(UiDrawSession& d, GridPane& pane, bool wantFocus) {
    // Layout reset (#2082): an extra pane's window name carries a "###GridPane:<id>" settings
    // id the default-layout ini has no entry for, so LoadIniSettingsFromMemory clears its
    // DockId and NOTHING re-docks it — pendingReDockWindows is keyed by the layout-key table,
    // which extra panes deliberately stay out of. Every extra pane was therefore left floating
    // and then snapped by repairTopLevelWindow's forced-defaults branch to the same centred
    // fallback rect, i.e. "all but one pane undocked in the middle of the screen". The policy
    // (reset → central node, else the one-shot "+" hand-off) is the pure core below.
    const bool layoutResetSettling = d.layoutForceDefaultsFrames > 0;
    const ImGuiID liveCentral =
        layoutResetSettling ? SmatchetDockNodeIds::EnsureDockSlotAlive(SmatchetDockNodeIds::kCentralNode) : 0;
    const unsigned int forcedDock = SmatchetGridPaneWindows::detail::ResolveExtraPaneDockTarget(
        pane.pendingDockId, static_cast<unsigned int>(liveCentral), layoutResetSettling);
    if (forcedDock != 0) {
        ImGui::SetNextWindowDockID(static_cast<ImGuiID>(forcedDock), ImGuiCond_Always);
    }
    ImGui::SetNextWindowSize(ImVec2(900.0f, 620.0f), ImGuiCond_FirstUseEver);
    if (wantFocus) {
        ImGui::SetNextWindowFocus();
    }
}

// ExtraPaneRectRepairSkippedDuringLayoutReset — why drawActiveProjectWindow skips an extra
// pane's repairTopLevelWindow call while d.layoutForceDefaultsFrames > 0. That path FORCES the
// fallback rect, and for an unregistered layout key ("grid-pane") the fallback IS the centred
// one: it is what piled every extra pane in the middle of the screen (#2082). It would also
// fire on exactly the frames a pane is legitimately still floating, waiting for the rebuilt
// central node to come alive so the re-dock above can land. Normal off-screen / degenerate-rect
// rescue resumes the frame the countdown expires.

// One log line per change of a pane's catalog cue. Waiting on a fetch is the normal cold-start state and logs at
// INFO. A failed fetch, or a catalog that knows none of the view's fields, needs the user and logs at WARN.
void LogCatalogCueChange(GridPane& pane, GridCatalogCue cue, const GridCatalogCoverage& coverage,
                         const AppController::PaneCatalogFetchStatus& status) {
    const char* const id = pane.id.c_str();
    switch (cue) {
    case GridCatalogCue::None:
        pane.catalogCueLoggedError.clear();
        if (coverage.FieldColumns == 0) {
            LOG_INFO("Grid pane='%s' view shows no field columns; the catalog read-only cue is cleared.", id);
        } else {
            LOG_INFO("Grid pane='%s' field catalog resolves %zu of %zu field column(s); cells are editable again.", id,
                     coverage.ResolvedFieldColumns, coverage.FieldColumns);
        }
        break;
    case GridCatalogCue::Loading:
        LOG_INFO("Grid pane='%s' cells are read-only for a catalog reason: waiting for its field catalog fetch "
                 "(%zu field column(s), focused=%s).",
                 id, coverage.FieldColumns, pane.focused ? "yes" : "no");
        break;
    case GridCatalogCue::AwaitingBackend:
        LOG_INFO("Grid pane='%s' cells are read-only for a catalog reason: its field catalog fetch waits for the "
                 "pane's tracker backend (%zu field column(s), focused=%s).",
                 id, coverage.FieldColumns, pane.focused ? "yes" : "no");
        break;
    case GridCatalogCue::NotLoaded:
        LOG_INFO("Grid pane='%s' cells are read-only for a catalog reason: no field catalog loaded yet and no fetch "
                 "running (%zu field column(s), focused=%s).",
                 id, coverage.FieldColumns, pane.focused ? "yes" : "no");
        break;
    case GridCatalogCue::Unavailable:
        // Offline, every sync retry flips Loading -> Unavailable with the same error: WARN once per distinct error.
        if (!status.LastError.empty() && status.LastError == pane.catalogCueLoggedError) {
            LOG_INFO("Grid pane='%s' field catalog still not available (%s).", id, status.LastError.c_str());
        } else {
            pane.catalogCueLoggedError = status.LastError;
            LOG_WARN("Grid pane='%s' cells are read-only for a catalog reason: its field catalog could not be "
                     "loaded (%s).",
                     id, status.LastError.c_str());
        }
        break;
    case GridCatalogCue::Unresolved:
        LOG_WARN("Grid pane='%s' cells are read-only for a catalog reason: its field catalog has none of the view's "
                 "%zu field column(s).",
                 id, coverage.FieldColumns);
        break;
    }
}

const char* CatalogCueText(GridCatalogCue cue) {
    switch (cue) {
    case GridCatalogCue::Loading:
        return SmatchetLocalization::T("grid.catalog_loading", "Loading the field catalog for this grid \xE2\x80\x94 "
                                                               "cells are read-only until it loads.");
    case GridCatalogCue::AwaitingBackend:
        return SmatchetLocalization::T("grid.catalog_awaiting_backend", "Waiting for this grid's tracker connection "
                                                                        "\xE2\x80\x94 cells are read-only until its "
                                                                        "field catalog loads.");
    case GridCatalogCue::NotLoaded:
        return SmatchetLocalization::T("grid.catalog_read_only", "Field catalog not loaded for this grid yet "
                                                                 "\xE2\x80\x94 cells are read-only until it loads.");
    case GridCatalogCue::Unavailable:
        return SmatchetLocalization::T("grid.catalog_unavailable", "Field catalog not available for this grid "
                                                                   "\xE2\x80\x94 cells are read-only.");
    case GridCatalogCue::Unresolved:
        return SmatchetLocalization::T("grid.catalog_unresolved", "None of this view's fields are in this grid's "
                                                                  "field catalog \xE2\x80\x94 cells are read-only.");
    case GridCatalogCue::None:
        break;
    }
    return "";
}

void DrawCatalogCueTooltip(GridCatalogCue cue, const GridCatalogCoverage& coverage,
                           const AppController::PaneCatalogFetchStatus& status) {
    const int columns = static_cast<int>(coverage.FieldColumns);
    if (cue == GridCatalogCue::Unavailable) {
        ImGui::SetTooltip("%s", SmatchetLocalization::Format("grid.catalog_unavailable_tip",
                                                             "The field catalog could not be loaded, so no cell can "
                                                             "be edited. Last error: %s",
                                                             status.LastError.c_str()));
    } else if (cue == GridCatalogCue::Unresolved) {
        ImGui::SetTooltip("%s", SmatchetLocalization::Format("grid.catalog_unresolved_tip",
                                                             "This grid's field catalog has none of this view's %d "
                                                             "field column(s), so no cell can be edited.",
                                                             columns));
    } else {
        ImGui::SetTooltip("%s", SmatchetLocalization::Format(
                                    "grid.catalog_read_only_tip",
                                    "None of this view's %d field column(s) is in the field catalog this grid "
                                    "resolved, so no cell can be edited. Editing comes back once the catalog loads.",
                                    columns));
    }
}

// Draws the cue's Retry button after the cue text whose right edge is `cueTextRight`. The cue text does not wrap, so
// Retry stays beside it only when both fit the pane and otherwise goes on the next line: a narrow docked pane never
// clips the one action that recovers the catalog.
void DrawCatalogCueRetry(AppController& app, const std::string& paneId, float cueTextRight) {
    const char* retryLabel = SmatchetLocalization::T("grid.catalog_retry", "Retry");
    const ImGuiStyle& style = ImGui::GetStyle();
    const float retryWidth = ImGui::CalcTextSize(retryLabel).x + style.FramePadding.x * 2.0f;
    const float contentRight = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (cueTextRight + style.ItemSpacing.x + retryWidth <= contentRight) {
        ImGui::SameLine();
    }
    if (ImGui::SmallButton(retryLabel)) {
        app.RetryPaneFieldCatalog(paneId);
    }
}

// Binds each edit that names no pane yet to `paneId`, so it is sent to, queued for and applied in that pane even if
// focus moves before the pump reaches it (#2260). An edit that already names its pane keeps it: the long-text editor
// binds to the pane that opened it, which need not be the focused pane hosting the modal (#2504). Same "unbound" rule
// as DiscardQueuedGridFieldEditsOnBackendSwitch. The pane target is latched once, and only when there is an edit.
void BindUnboundEditsToPane(AppController& app, const std::string& paneId, std::vector<PendingFieldEdit>& edits) {
    if (edits.empty()) {
        return;
    }
    const PendingActionTarget paneTarget = app.LatchPendingActionTargetForPane(paneId);
    for (PendingFieldEdit& edit : edits) {
        if (edit.Target.PaneId.empty()) {
            edit.Target = paneTarget;
        }
    }
}

} // namespace

// A pane whose column set resolved no field in its catalog renders every cell as plain text, with
// no edit affordance and no banner: the Read-only preference and the tracker error banner are both
// off. Log each change of that state once and, while it holds, say why above the table and offer
// Retry when the catalog fetch can run again (Pillar 6: never a silent degraded state, a failed read
// offers Retry). Declared in SmatchetActiveProjectGridUi_Internal.h. Steady state (editable pane):
// O(columns) per visible pane per frame and nothing else. While the pane is blocked, the fetch status
// is read each frame without its error text, which is copied only when the cue changes or its tooltip
// is open.
void NoteAndCueCatalogReadOnly(AppController& app, const UiDrawSession& d, GridPane& pane,
                               const std::vector<TicketGridColumn>& columns, bool readOnlyMode) {
    const GridCatalogCoverage coverage = MeasureGridCatalogCoverage(columns);
    const bool blocked = GridCellsReadOnlyForCatalog(coverage);
    if (!blocked && pane.catalogCue == GridCatalogCue::None) {
        return;
    }
    AppController::PaneCatalogFetchStatus status;
    bool loading = false;
    if (blocked) {
        status = app.GetPaneCatalogFetchStatus(pane.id, /*withLastError=*/false);
        // The pane's catalog can also be on its way through the session's grid fetch (keyed on the pane it was latched
        // for, which keeps its loading cue after focus moves on), a refetch queued for the focused pane that starts
        // next frame, or a saved-catalog restore. All are loads in flight: the cue says loading and offers no Retry of
        // the pane's own fetch beside them.
        const bool sessionFetchForPane =
            d.fieldCatalogLoading && app.IsGridCatalogFetchForPane(d.fieldCatalogFetchLatch, pane.id);
        const bool refetchQueuedForPane = d.triggerCatalogRefetch && pane.focused;
        loading =
            status.InFlight || sessionFetchForPane || refetchQueuedForPane || app.IsFieldCatalogRestoring(pane.id);
    }
    const GridCatalogCue cue =
        ChooseGridCatalogCue(blocked, status.OwnCatalogPopulated, loading, status.AwaitingBackend, status.Failed);
    if (cue != pane.catalogCue) {
        pane.catalogCue = cue;
        if (cue == GridCatalogCue::Unavailable) {
            status.LastError = app.GetPaneCatalogFetchStatus(pane.id).LastError; // the log names it
        }
        LogCatalogCueChange(pane, cue, coverage, status);
    }
    if (cue == GridCatalogCue::None || readOnlyMode) {
        return; // the Read-only preference / error banner already says why nothing is editable
    }
    ImGui::PushID("catalogCue");
    ImGui::TextDisabled("%s", CatalogCueText(cue));
    const float cueTextRight = ImGui::GetItemRectMax().x;
    if (ImGui::IsItemHovered()) {
        if (cue == GridCatalogCue::Unavailable && status.LastError.empty()) {
            status.LastError = app.GetPaneCatalogFetchStatus(pane.id).LastError; // only while the tooltip is open
        }
        DrawCatalogCueTooltip(cue, coverage, status);
    }
    const bool canRetry =
        (cue == GridCatalogCue::NotLoaded || cue == GridCatalogCue::Unavailable) && status.CanRetry && !loading;
    if (canRetry) {
        DrawCatalogCueRetry(app, pane.id, cueTextRight);
    }
    ImGui::PopID();
}

// Re-entrant per-pane grid window (multi-grid-tabs Slice 2, plan item 14). Called once
// per visible GridPane per frame by drawGridPaneWindows (SmatchetGridPaneWindows.cpp),
// which owns pane bootstrap / focus tracking / the min-1-pane close invariant and sets
// d.activePaneForDraw around this call. Slice 3: EVERY visible pane is live — each
// tracks its own GridLiveContext's published snapshot (the focused pane through the
// focused-context delegators); session-level mutation paths (view edits, new-issue
// draft, modals, toasts) stay gated on pane.focused.
void SmatchetUI::drawActiveProjectWindow(AppController& app, UiDrawSession& d, GridPane& pane,
                                         const TrackerConnectivityBannerForUi& TrackerBanner, bool embedded) {
    const bool wantFocus = pane.focused && d.requestActiveProjectFocus;
    // embedded (dual-ui slice 4): the mobile Grid page draws the focused pane's body
    // directly into the page child; skip the dock-window chrome (prepareTopLevelWindow/
    // Begin/End/focus-report) and the multi-pane "+" strip (mobile is single-pane). The
    // desktop path below is byte-identical to the pre-slice-4 flow.
    const bool isBootstrapPane = (pane.id == "main");
    if (!embedded) {
        if (isBootstrapPane) {
            prepareTopLevelWindow(d, "active", 900.0f, 620.0f, wantFocus);
        } else {
            PrepareExtraPaneWindow(d, pane, wantFocus);
        }
        // The bootstrap pane keeps the legacy window name so existing imgui.ini dock
        // geometry and the default-layout ini keep applying; extra panes carry their
        // title with a stable ###GridPane:<id> settings id (cached — no per-frame build).
        if (pane.cachedWindowName.empty() || pane.cachedWindowNameTitle != pane.title) {
            pane.cachedWindowNameTitle = pane.title;
            pane.cachedWindowName =
                (pane.id == "main") ? std::string("Smatchet - Active Project") : pane.title + "###GridPane:" + pane.id;
        }
        // Close button only when another pane remains (min-1-pane invariant; the host
        // applies the actual close after the pane loop).
        bool* paneOpen = (d.gridPanes.size() > 1) ? &pane.open : nullptr;
        ImGuiWindowFlags paneFlags = ImGuiWindowFlags_NoCollapse;
        // The main pane normally hides its title bar (docked, it shows only its tab).
        // Expanded it is floating, and a floating window with no title bar has nowhere
        // to put the minimize half of the toggle — so the flag lifts for those frames.
        if (isBootstrapPane && !SmatchetWindowExpand::IsWindowExpanded(d, pane.cachedWindowName.c_str())) {
            paneFlags |= ImGuiWindowFlags_NoTitleBar;
        }
        SmatchetWindowExpand::BeginWindow(d, pane.cachedWindowName.c_str());
        const bool paneVisible = ImGui::Begin(pane.cachedWindowName.c_str(), paneOpen, paneFlags);
        // Record where this pane ended up EVERY frame, including the clipped/unselected-tab
        // frames that return false — a pane sitting behind its sibling's tab is still docked,
        // and it is exactly the pane a later "+" needs to hand its node to.
        pane.lastDockId = static_cast<unsigned int>(ImGui::GetWindowDockID());
        // Fire the tab-select arm BEFORE the visibility early-return. A pane that docked
        // behind its sibling is exactly the case this fixes, and Begin returns false for it —
        // gating on paneVisible would leave the arm set forever on the one frame it matters.
        if (pane.selectTabFrames > 0) {
            --pane.selectTabFrames;
            selectCurrentDockedTab();
        }
        if (!paneVisible) {
            // A bulk write the Edit menu left for this pane would otherwise wait for the tab to be shown again and
            // then write whatever the clipboard holds by then.
            pane.gridState.ClearBulkCommand();
            ImGui::End();
            return;
        }
        SmatchetWindowExpand::DrawToggle(d);
        if (isBootstrapPane) {
            repairTopLevelWindow(d, "active", 420.0f, 300.0f);
        } else if (d.layoutForceDefaultsFrames <= 0) {
            // Rect-repair-only (unregistered key = no dock slot), and skipped while a layout
            // reset settles — see ExtraPaneRectRepairSkippedDuringLayoutReset above for why.
            repairTopLevelWindow(d, "grid-pane", 420.0f, 300.0f);
        }
        if (wantFocus) {
            ImGui::SetWindowFocus();
            d.requestActiveProjectFocus = false;
        }
        // Report window focus to the pane host (consumed after the pane loop). Focus is
        // what flips which pane drives the single Slice-2 live context.
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
            d.paneWindowFocusedThisFrame = pane.id;
        }
    }
    // Banner resolved once per frame by the pane-window host and passed in.
    if (pane.focused) {
        MaybeToastTrackerConnectivityBanner(app, d, TrackerBanner);
    }
    const bool readOnlyMode =
        d.cfg.ReadOnlyMode || (TrackerBanner.Kind == TrackerConnectivityBannerForUi::Level::Error);

    // Visibility-driven context lifecycle (multi-grid Slice 3, plan item 17): this code
    // runs only when ImGui::Begin returned true — i.e. the pane is VISIBLE (a docked-behind
    // tab returns false and skips it, so its lastVisibleAt stops advancing and the context
    // retires after the grace window in TickAllContexts). EnsurePaneContextLive is an O(map
    // lookup) stamp per visible pane per frame — not per cell.
    app.EnsurePaneContextLive(pane.id, pane.backendKey);
    TrackerConfig paneCfg = d.cfg;
    if (!pane.backendKey.empty()) {
        paneCfg.TrackerType = pane.backendKey;
    }
    if (!pane.focused) {
        // Non-focused visible pane is LIVE too: kick its first sync against its own
        // (config, views) pair (one-shot per context generation; views-bucket load runs on
        // a worker — Pillar 2). The focused pane uses the same kick when not sync-live yet.
        app.EnsurePaneLiveSyncStarted(pane.id, paneCfg, pane.viewId);
    } else if (!app.IsPaneSyncLive(pane.id)) {
        app.EnsurePaneLiveSyncStarted(pane.id, paneCfg, pane.viewId);
        if (!d.initialTicketSyncStarted) {
            d.initialTicketSyncStarted = true;
            d.appliedInitialView = true;
        }
    }

    // Snapshot policy (Slice 3): the focused pane tracks the focused live context every
    // frame (cheap shared_ptr copy); a non-focused VISIBLE pane tracks its OWN context's
    // published snapshot, falling back to its cached snapshot until the first sync lands.
    if (pane.focused) {
        pane.ticketsSnapshot = app.GetActiveTicketsSnapshot();
        pane.snapshotRevision = app.GetActiveTicketsRevision();
    } else {
        std::shared_ptr<const std::vector<CachedTicket>> live = app.GetPaneTicketsSnapshot(pane.id);
        if (live) {
            pane.ticketsSnapshot = live;
            pane.snapshotRevision = app.GetPaneTicketsRevision(pane.id);
        } else if (!pane.ticketsSnapshot) {
            pane.ticketsSnapshot = app.GetActiveTicketsSnapshot();
            pane.snapshotRevision = app.GetActiveTicketsRevision();
        }
    }
    const auto ticketsSnap = pane.ticketsSnapshot; // keep alive across the draw
    const auto& tickets = *ticketsSnap;

    ViewDefinition* activeViewForGrid = resolvePaneView(d, pane);
    // Per-pane catalog READ routing + column resolution in one helper (shared with the mobile
    // shell): routes the pane's cell option labels / display names through its OWN context
    // catalog when populated, and keys the column cache on the routed revision. See
    // resolvePaneCatalogAndColumns_.
    const TrackerFieldCatalogIndex* catalogIndexPtr = nullptr;
    const std::vector<TicketGridColumn>& columns =
        resolvePaneCatalogAndColumns_(app, pane, activeViewForGrid, &catalogIndexPtr);
    const TrackerFieldCatalogIndex& catalogIndex = *catalogIndexPtr;

    // Orchestrator-owned cross-section state (was function-local in the monolith). These
    // outlive every section helper and are bound by reference into the DrawCtx below.
    std::vector<PendingFieldEdit> pendingEdits;
    bool rectCellClickedThisFrame = false;
    bool ticketGridLeftClickInsideTableHit = false;
    std::uint64_t gridSortSig = 0;
    bool gridSortEnvironmentChanged = false;

    ActiveProjectDrawCtx ctx{app,
                             d,
                             pane,
                             tickets,
                             catalogIndex,
                             columns,
                             TrackerBanner,
                             activeViewForGrid,
                             readOnlyMode,
                             embedded,
                             gridSortEnvironmentChanged,
                             pendingEdits,
                             rectCellClickedThisFrame,
                             ticketGridLeftClickInsideTableHit,
                             gridSortSig};

    drawActiveProjectHeader(ctx);

    applyActiveProjectViewChange(ctx);

    // Unsaved-layout strip + offline-queues panel (the unscoped "above the table"
    // header UI). All BeginChild/EndChild + BeginPopupModal/EndPopup pairs stay inside
    // the helper — never split across this boundary. Focused pane only (session-level
    // view-edit state + global offline queues).
    if (pane.focused) {
        drawActiveProjectUnsavedStrip(ctx);
    }

    drawActiveProjectTable(ctx);

    // Google-Sheets-style selection: end drag on mouse release, clear on outside
    // click, and service Ctrl+C (copy as TSV) / Escape (clear) / Shift+Space (whole
    // row) while focused, then the cell-cursor keys. The helper early-returns when no grid was drawn this frame.
    drawActiveProjectGridRectSelKeys(ctx);

    // Long-text / ADF modal editor lives at top-level so it survives the originating cell scrolling out
    // of view. Edits accepted in the modal are appended to `pendingEdits` and flow through the same
    // EnqueueGridFieldEdits path below (host pumps once per frame). The popup stack is global —
    // render once, from the focused pane.
    if (pane.focused) {
        TicketFieldEditor::RenderLongTextModal(pendingEdits);
        // Generic field-viewer modal (Comments read/post, History). Top-level so it survives the
        // originating cell scrolling out of view; the popup stack is global, so render once from the
        // focused pane. readOnlyMode disables the Comments post box.
        RenderFieldViewerModal(app, readOnlyMode);
    }

    // Enqueue only — the pane-window host runs the dispatch pump + chip decay ONCE per
    // frame (review MEDIUM-1: a per-pane pump faded chips N× faster).
    BindUnboundEditsToPane(app, pane.id, pendingEdits);
    EnqueueGridFieldEdits(d, pendingEdits, readOnlyMode);
    DrawGridBulkDialogs(app, d, pane, readOnlyMode);
    if (pane.focused) {
        MaybeToastGridBannerFromSession(d);
    }
    if (!embedded) {
        ImGui::End();
    }
}

// Resolve the pane's view inside the (focused-backend) views bucket. A SAME-backend
// pane referencing a deleted/unknown view falls back to the ACTIVE view and
// self-repairs its viewId (Pillar 3 — never dangle). A CROSS-backend pane's viewId
// lives in ITS OWN backend's bucket — the loaded slice simply can't see it — so it
// returns the active-view FALLBACK without any identity write (review HIGH-1: the
// unconditional repair rebound such panes to the focused view every frame, and the
// debounced PersistPanes made the loss durable). Callers must treat the fallback as
// NOT the pane's own view (strict id-vs-pane.viewId match): the sort mirror refuses
// to write through it, and resolvePaneColumns refuses to render its field set
// (per-pane column isolation — the frozen bind-time capture wins). Returns null only
// when the loaded bucket has no views at all.
ViewDefinition* SmatchetUI::resolvePaneView(UiDrawSession& d, GridPane& pane) {
    // Two trackers' buckets can hold the same id ("New View" is new_view in each), so an id match counts only in the
    // pane's own bucket; elsewhere the active view is returned as the fallback and PaneOwnsView says it is not owned.
    pane.viewBucketIsOwn = SmatchetGridPaneWindows::detail::PaneViewSelfRepairAllowed(
        pane.backendKey, ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType));
    if (pane.viewBucketIsOwn) {
        for (auto& view : ViewState.GetStoreMutable().Views) {
            if (view.Id == pane.viewId) {
                return &view;
            }
        }
    }
    ViewDefinition* active = ViewState.GetActiveViewMutable();
    if (pane.viewBucketIsOwn) {
        pane.viewId = active ? active->Id : std::string();
    }
    return active;
}

// Catalog INDEX a pane resolves its cell option labels / display names through
// (per-pane-catalog-value-read-routing). Source policy is the pure ChoosePaneCatalogSource
// core: the focused pane (and any pane whose own context catalog isn't populated yet) uses
// the shared per-frame focused index; a non-focused pane whose OWN context catalog is
// populated (same-backend seed OR the per-pane fetch in populatePaneCatalogAfterSync_) gets
// a per-pane index. That index is built ONCE and rebuilt only when the pane's own context
// catalog REVISION changes — so a same-backend duplicate pane re-seeded by a focused refetch
// picks up the fresh catalog (staleness invalidation) and a cross-backend pane picks up its
// own fetched catalog, all without a per-cell rebuild (Pillar 1).
const TrackerFieldCatalogIndex& SmatchetUI::resolvePaneCatalog(AppController& app, GridPane& pane,
                                                               const TrackerFieldCatalogIndex& sharedFocusedIndex) {
    typedef SmatchetGridPaneWindows::detail::PaneCatalogSource PaneCatalogSource;
    const bool populated = !pane.focused && app.IsPaneFieldCatalogPopulated(pane.id);
    const PaneCatalogSource source = SmatchetGridPaneWindows::detail::ChoosePaneCatalogSource(pane.focused, populated);
    if (source == PaneCatalogSource::SharedFocused) {
        // Focused / unpopulated pane: the shared per-frame focused index is exactly the data
        // the pre-routing shared read used — never worse. Keep the per-pane cache marked stale
        // so a later focus flip back to OwnContext rebuilds against the current revision.
        pane.cachedPaneCatalogValid = false;
        return sharedFocusedIndex;
    }
    // OwnContext: build/refresh the per-pane index only when this context's catalog revision
    // moved (or the cache is empty). O(map lookup) + a bounded field-list copy on CHANGE only —
    // steady-state re-renders hit the cached index with zero allocation, so never per cell.
    const std::uint64_t rev = app.GetPaneFieldCatalogRevision(pane.id);
    if (!pane.cachedPaneCatalogValid || !pane.cachedPaneCatalogIndex || pane.cachedPaneCatalogRevision != rev) {
        // Hold the catalog snapshot so the index's raw TrackerField* stay valid (the index points
        // INTO this immutable vector; a catalog swap publishes a new one instead of rewriting it).
        pane.cachedPaneCatalogFields = app.GetPaneAvailableFields(pane.id, pane.cachedPaneCatalogProjectKey);
        pane.cachedPaneCatalogIndex = std::make_shared<const TrackerFieldCatalogIndex>(*pane.cachedPaneCatalogFields);
        pane.cachedPaneCatalogRevision = rev;
        pane.cachedPaneCatalogValid = true;
    }
    return *pane.cachedPaneCatalogIndex;
}

// Combined per-pane catalog route + column resolve (per-pane-catalog-value-read-routing).
// Shared by the desktop grid and the mobile shell (DRY Pillar 5) so the routing + effective-
// revision + own-view-fetch + column-cache sequence lives in ONE place. Returns the resolved
// column set; when outCatalogIndex is non-null, also hands back the routed catalog index (the
// desktop cell path needs it — mobile passes null). Resolved ONCE per pane per frame.
const std::vector<TicketGridColumn>&
SmatchetUI::resolvePaneCatalogAndColumns_(AppController& app, GridPane& pane, ViewDefinition* activeView,
                                          const TrackerFieldCatalogIndex** outCatalogIndex) {
    const TrackerFieldCatalogIndex& catalogIndex = resolvePaneCatalog(app, pane, *gridFrameCtx_.catalogIndex);
    if (outCatalogIndex != nullptr) {
        *outCatalogIndex = &catalogIndex;
    }
    // Effective catalog revision: the OWN context revision when the pane routed to its own
    // catalog, else the focused revision — keys the column cache so a per-pane catalog refetch
    // invalidates the header labels (which come from catalog.DisplayName). Equal to the focused
    // revision for a shared-index pane, so the pre-routing behaviour is preserved.
    const std::uint64_t effectiveCatalogRevision =
        pane.cachedPaneCatalogValid ? pane.cachedPaneCatalogRevision : gridFrameCtx_.catalogRevision;
    // Cross-backend cold-start defense (Slice 4): the pane's OWN view resolved by its context
    // sync lets resolvePaneColumns build the pane's OWN column SET even when the focused
    // ViewState bucket can't see it and no session capture exists yet (after a restart).
    std::shared_ptr<const ViewDefinition> paneOwnResolvedView =
        pane.focused ? nullptr : app.GetPaneResolvedView(pane.id);
    return resolvePaneColumns(pane, catalogIndex, activeView, paneOwnResolvedView.get(), effectiveCatalogRevision);
}

// Stores `columns`, built from `view` with the catalog the pane reads this frame, as the pane's own column set.
static void CapturePaneColumns(GridPane& pane, std::vector<TicketGridColumn> columns, const ViewDefinition& view,
                               std::uint64_t catalogRevision, std::uint64_t viewsRevision) {
    pane.cachedColumns = std::move(columns);
    pane.cachedColumnsCatalogRevision = catalogRevision;
    pane.cachedColumnsViewsRevision = viewsRevision;
    pane.cachedColumnsViewId = view.Id;
    pane.cachedColumnsValid = true;
    pane.cachedColumnsFromOwnCatalog = pane.cachedPaneCatalogValid;
}

// Column set for a pane (per-pane column isolation — the unfocused pane must keep ITS
// OWN view's field set across focus switches). Source policy is the pure
// ChoosePaneColumnsSource core (bucket-A covered): the shared per-frame GridFrameContext
// only when the pane's OWN view (strict id match — same discipline as the sort-mirror
// gate) is the active one; an own-but-inactive view uses the per-pane cached build; a
// fallback-resolved view (cross-backend pane whose views bucket isn't loaded) renders
// the FROZEN bind-time capture instead of leaking the focused view's columns (user
// defect: focusing pane B changed unfocused pane A's columns). The capture below is
// keyed on catalog/views revisions + viewId — refreshed on change only, never per frame.
const std::vector<TicketGridColumn>& SmatchetUI::resolvePaneColumns(GridPane& pane,
                                                                    const TrackerFieldCatalogIndex& catalogIndex,
                                                                    const ViewDefinition* paneView,
                                                                    const ViewDefinition* paneOwnResolvedView,
                                                                    std::uint64_t effectiveCatalogRevision) {
    // effectiveCatalogRevision is the revision of the catalog `catalogIndex` was resolved from
    // (per-pane-catalog-value-read-routing): the pane's OWN context revision when it routed to
    // its own catalog, else the focused revision. Keying the column cache on it invalidates the
    // header labels (built from catalog.DisplayName) when the routed catalog changes — for a
    // shared-index pane it equals gridFrameCtx_.catalogRevision, so behaviour is preserved.
    typedef SmatchetGridPaneWindows::detail::PaneColumnsSource PaneColumnsSource;
    const PaneColumnsSource source = SmatchetGridPaneWindows::detail::ChoosePaneColumnsSource(
        pane.viewId, PaneOwnsView(pane, paneView) ? paneView->Id : std::string(), gridFrameCtx_.activeViewId,
        pane.cachedColumnsValid, pane.cachedColumnsViewId);
    // A capture whose own tracker's catalog lands or changes later is rebuilt once from the pane's own view, or its
    // headers would keep the raw ids it was built with (#3222). Without its own catalog the capture stays as it is.
    if (source == PaneColumnsSource::CachedFrozen && pane.cachedPaneCatalogValid &&
        (!pane.cachedColumnsFromOwnCatalog || pane.cachedColumnsCatalogRevision != effectiveCatalogRevision)) {
        const ViewDefinition* ownView = ViewState.FindInBucket(pane.backendKey, pane.viewId);
        if (ownView == nullptr && paneOwnResolvedView != nullptr && paneOwnResolvedView->Id == pane.viewId) {
            ownView = paneOwnResolvedView;
        }
        if (ownView != nullptr) {
            CapturePaneColumns(pane, TicketGridColumnsBuilder::Build(*ownView, catalogIndex), *ownView,
                               effectiveCatalogRevision, gridFrameCtx_.viewsRevision);
        }
        return pane.cachedColumns;
    }
    // Cold-start frozen-capture hole (Slice 4): a cross-backend pane with no session capture
    // would render the focused view's column set (SharedFallback). Its OWN view, resolved by
    // its context sync (paneOwnResolvedView, matched on viewId), builds the pane's real
    // columns here through the pane's OWN catalog (catalogIndex is already pane-routed). The
    // result is captured below so subsequent frames hit CachedFrozen — never per cell.
    if (paneOwnResolvedView != nullptr && SmatchetGridPaneWindows::detail::ShouldBuildColumnsFromOwnResolvedView(
                                              source, pane.viewId, paneOwnResolvedView->Id)) {
        CapturePaneColumns(pane, TicketGridColumnsBuilder::Build(*paneOwnResolvedView, catalogIndex),
                           *paneOwnResolvedView, effectiveCatalogRevision, gridFrameCtx_.viewsRevision);
        return pane.cachedColumns;
    }
    if (source == PaneColumnsSource::SharedFallback) {
        return gridFrameCtx_.columns;
    }
    if (source == PaneColumnsSource::CachedFrozen) {
        return pane.cachedColumns;
    }
    // Own view resolved (SharedActive / OwnViewBuild): keep the per-pane capture fresh.
    // SharedActive copies the shared build (no second TicketGridColumnsBuilder run) so a
    // later cross-backend focus switch still finds this pane's own column set cached.
    if (!pane.cachedColumnsValid || pane.cachedColumnsCatalogRevision != effectiveCatalogRevision ||
        pane.cachedColumnsViewsRevision != gridFrameCtx_.viewsRevision || pane.cachedColumnsViewId != paneView->Id) {
        CapturePaneColumns(pane,
                           (source == PaneColumnsSource::SharedActive)
                               ? gridFrameCtx_.columns
                               : TicketGridColumnsBuilder::Build(*paneView, catalogIndex),
                           *paneView, effectiveCatalogRevision, gridFrameCtx_.viewsRevision);
    }
    return (source == PaneColumnsSource::SharedActive) ? gridFrameCtx_.columns : pane.cachedColumns;
}

// View-switch + grid-context-change bookkeeping. Split out of drawActiveProjectWindow under the
// function-size cap; behaviour-identical (the body moved verbatim, writing gridSortEnvironmentChanged
// back through the ctx reference instead of the former orchestrator local).
void SmatchetUI::applyActiveProjectViewChange(ActiveProjectDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    GridPane& pane = ctx.pane;
    ViewDefinition* activeViewForGrid = ctx.activeViewForGrid;

    // Sort-read ownership gate (same class as the columns fix):
    // for a pane whose resolved view is the FALLBACK (cross-backend unfocused pane —
    // resolvePaneView returned the other backend's active view), tracking that fallback
    // id in lastGridActiveViewId flipped viewChanged on every focus switch, which reset
    // the pane's sort and applied the FOCUSED view's SortSpecs onto it. A non-owned
    // resolution leaves the pane's view-change tracking and sort environment untouched.
    const bool viewIsPanesOwn = PaneOwnsView(pane, activeViewForGrid);
    const bool viewChanged = viewIsPanesOwn && (activeViewForGrid->Id != pane.lastGridActiveViewId);
    if (viewChanged) {
        pane.lastGridActiveViewId = activeViewForGrid->Id;
        // Session-level unsaved-edit state belongs to the focused pane's view only. Layout
        // (widths/order/sort/hide-parents/story-group) autosaves and carries no such state to
        // abandon here — only a not-yet-saved query-apply does (applyQueryToPaneView).
        if (pane.focused) {
            // Active view switched — abandon an unsaved query edit that belonged to the old
            // view (no confirmation in the grid path; Views editor has its own modal). A new pane on the
            // view the query was typed over ("+") shows that query and its strip, so nothing ends there.
            if (!SmatchetViewsDashboardUiDetail::QuerySnapshotIsOf(d, activeViewForGrid)) {
                SmatchetViewsDashboardUiDetail::DropUnsavedQuery(d, ViewState);
            }
        }
    }
    if (!activeViewForGrid) {
        pane.lastGridActiveViewId.clear();
        if (pane.focused) {
            SmatchetViewsDashboardUiDetail::DropUnsavedQuery(d, ViewState);
        }
    }

    // Signature keyed on the pane's OWN identity (review HIGH-2 second part): using the
    // session JQL (d.cfg.JqlQuery) for every pane meant each focus switch rewrote every
    // pane's signature → cachedSortValid invalidated across all panes (resort cascade).
    // Focused pane: session JQL (tracks ad-hoc JQL edits, the original behaviour).
    // Unfocused owned pane: the view's saved JQL (its query of record — stable across
    // focus switches). Non-owned (fallback) resolution: freeze on the pane's stored
    // identity so the signature can't follow the other backend's active view.
    std::string gridContextSignature;
    if (viewIsPanesOwn) {
        gridContextSignature =
            BuildGridContextSignature(activeViewForGrid, pane.focused ? d.cfg.JqlQuery : activeViewForGrid->Jql);
    } else {
        gridContextSignature = std::string("frozen\x1e") + pane.viewId;
    }
    const bool gridContextChanged =
        !pane.lastGridContextSignature.empty() && gridContextSignature != pane.lastGridContextSignature;
    // The draft belongs to the view and its query. A column moved, added or removed changes the signature too (the
    // sort cache needs that) but leaves the draft open.
    static const std::string kNoQuery;
    const std::string& draftQuery =
        !viewIsPanesOwn ? kNoQuery : (pane.focused ? d.cfg.JqlQuery : activeViewForGrid->Jql);
    if (UpdateDraftContext(pane, draftQuery) && pane.focused) {
        CancelUnfinishedNewIssueForGridChange(d);
    }
    pane.lastGridContextSignature = gridContextSignature;

    ctx.gridSortEnvironmentChanged = viewChanged || gridContextChanged;
}

// Section helpers for drawActiveProjectWindow (monoliths Slice 1b). Each owns one
// pre-existing SMATCHET_UI_PERF_SCOPE seam verbatim. Bodies are byte-for-byte copies of
// the former inline blocks; the local-alias preamble re-binds the orchestrator-owned ctx
// members to the bare names the moved code already used, leaving the logic untouched.
void SmatchetUI::drawActiveProjectHeader(ActiveProjectDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    const std::vector<CachedTicket>& tickets = ctx.tickets;
    const std::vector<TicketGridColumn>& columns = ctx.columns;
    ViewDefinition* activeViewForGrid = ctx.activeViewForGrid;
    const bool readOnlyMode = ctx.readOnlyMode;
    const TrackerConnectivityBannerForUi& TrackerBanner = ctx.trackerBanner;

    SMATCHET_UI_PERF_SCOPE("activeProject:header");
    DrawGridHeaderToolbar(app, d, activeViewForGrid, columns, tickets, readOnlyMode, ViewState, TrackerBanner,
                          ctx.embedded);
}

void SmatchetUI::drawActiveProjectUnsavedStrip(ActiveProjectDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    ViewDefinition* activeViewForGrid = ctx.activeViewForGrid;

    // -------- Unsaved-query strip --------
    // column-view-save-simplification: layout (column widths/order/sort, hide-parents,
    // story-group) autosaves straight to disk — see the grid-table write-back and
    // DrawSortByPopupBody — and never sets d.viewsDirty, so it can no longer appear here.
    // The ONLY remaining producer of d.viewsDirty is applyQueryToPaneView (the grid search
    // box / User-Info "add to query" path): a query-apply is a bigger behavioural change
    // than a layout tweak (it changes WHICH ROWS the saved view shows) and stays a
    // deliberate, confirmable edit — the UX-critique P2-H1 fix this strip already was for.
    // No frame fence needed: applyQueryToPaneView only ever runs from an explicit user
    // action, never passively per-frame, so there is no phantom-dirty case to fence out here
    // (unlike the old width/sort write-back this strip used to also gate).
    if (d.viewsDirty && activeViewForGrid) {
        // The Save / Save as new... keys (view.save_active, view.save_as_new) leave a request here; this strip is
        // the one place that knows the view is unsaved, so it consumes it the frame it draws.
        const bool saveKey = d.viewSaveRequestFrames > 0;
        const bool saveAsKey = d.viewSaveAsRequestFrames > 0;
        d.viewSaveRequestFrames = 0;
        d.viewSaveAsRequestFrames = 0;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.32f, 0.27f, 0.10f, 0.35f));
        ImGui::BeginChild("##UnsavedQueryStrip", ImVec2(0, ImGui::GetFrameHeightWithSpacing() + 4.0f), true,
                          ImGuiWindowFlags_NoScrollbar);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.20f, 1.0f), "●");
        ImGui::SameLine();
        ImGui::Text("Query changed but not saved to \"%s\"", activeViewForGrid->Name.c_str());
        ImGui::SameLine();
        const float saveW = ImGui::CalcTextSize("Save").x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
        const float saveAsW = ImGui::CalcTextSize("Save as new...").x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
        const float discardW = ImGui::CalcTextSize("Discard").x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const std::string saveKeyName = BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "view.save_active");
        const std::string saveAsKeyName = BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "view.save_as_new");
        // Each button prints its key while the three still fit beside the message; a narrow pane keeps the plain
        // buttons (the key stays in the tooltip) so Discard is never pushed out of the strip.
        const auto hintWidth = [](const std::string& key) {
            return key.empty() ? 0.0f : ImGui::GetFontSize() + ImGui::CalcTextSize(key.c_str()).x;
        };
        const float plainCluster = saveW + saveAsW + discardW + spacing * 2.0f;
        const float hintedCluster = plainCluster + hintWidth(saveKeyName) + hintWidth(saveAsKeyName);
        const float avail = ImGui::GetContentRegionAvail().x;
        const bool showHints = avail >= hintedCluster;
        const float cluster = showHints ? hintedCluster : plainCluster;
        if (avail > cluster) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - cluster));
        }
        const bool saveClicked = smatchet::ui::KeyHintButton("Save", showHints ? saveKeyName.c_str() : nullptr);
        if (ImGui::IsItemHovered() && !saveKeyName.empty()) {
            ImGui::SetTooltip("Save the query to this view (%s)", saveKeyName.c_str());
        }
        if (saveClicked || saveKey) {
            // applyQueryToPaneView already committed the new Jql straight into this same
            // live ViewDefinition* (ViewState.GetActiveViewMutable(), same target the grid
            // renders from) — there is no separate buffer to reconcile. Save just persists.
            d.cfg.JqlQuery = activeViewForGrid->Jql;
            d.cfg.SelectedFields = activeViewForGrid->Fields;
            d.viewsDirty = false;
            d.viewsHasOriginalSnapshot = false;
            // Off the frame thread, like SyncWithCurrentView and Views::Save: a synchronous config write here
            // is a UI-thread file write (Pillar 2).
            smatchet::config_save::EnqueueTrackerConfig(d.cfg);
            ViewState.Save();
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.view_saved", "View saved"),
                                                  activeViewForGrid->Name, ToastType::Success, 1500);
        }
        ImGui::SameLine();
        const bool saveAsClicked =
            smatchet::ui::KeyHintButton("Save as new...", showHints ? saveAsKeyName.c_str() : nullptr);
        if (ImGui::IsItemHovered() && !saveAsKeyName.empty()) {
            ImGui::SetTooltip("Save the query as a new view (%s)", saveAsKeyName.c_str());
        }
        if (saveAsClicked || saveAsKey) {
            activeProjectState_.openSaveAsNewModal = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard")) {
            // Restore only the Jql this strip actually gates, from the pre-dirty snapshot
            // taken when the query-apply first dirtied it (SnapshotActiveViewIfNeeded, in
            // applyQueryToPaneView). A wholesale `*mutableActiveForDiscard = snapshot`
            // clobbers any layout (column width/order, sort, hide-parents, story-group) that
            // autosaved into this same live ViewDefinition after the snapshot was taken —
            // the snapshot is a point-in-time full copy, but layout keeps writing after it's
            // taken (Cursor Bugbot finding). Narrowing the restore to Jql keeps Discard
            // meaning exactly "undo the query edit", matching what the strip displays.
            ViewDefinition* mutableActiveForDiscard = ViewState.GetActiveViewMutable();
            if (SmatchetViewsDashboardUiDetail::QuerySnapshotIsOf(d, mutableActiveForDiscard)) {
                mutableActiveForDiscard->Jql = d.viewsOriginalSnapshot.Jql;
            }
            const ViewDefinition* restoreSource = mutableActiveForDiscard ? mutableActiveForDiscard : activeViewForGrid;
            d.viewsDirty = false;
            d.viewsHasOriginalSnapshot = false;
            ViewState.BumpRevision(); // force grid to redraw columns/rows from the restored view
            // The query is what this strip gates, so restoring the definition must also
            // restore the visible rows: re-adopt the saved JQL and re-run it.
            if (d.cfg.JqlQuery != restoreSource->Jql) {
                d.cfg.JqlQuery = restoreSource->Jql;
                SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
            }
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.reverted_layout", "Reverted query"),
                                                  restoreSource->Name, ToastType::Info, 1500);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        drawActiveProjectSaveAsNewModal(ctx);
    }

    const bool drewOfflineSection = DrawUnifiedOfflineQueuesPanel(app, d);
    if (drewOfflineSection) {
        ImGui::Spacing();
        ImGui::SeparatorText("Issue grid"); // P2-M15
        ImGui::Spacing();
    }
}

void SmatchetUI::drawActiveProjectSaveAsNewModal(ActiveProjectDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    ViewDefinition* activeViewForGrid = ctx.activeViewForGrid;
    char* s_newViewName = activeProjectState_.newViewNameBuf; // hoisted from `static char s_newViewName[128]`

    if (activeProjectState_.openSaveAsNewModal) {
        ImGui::OpenPopup("Save view as new");
        activeProjectState_.openSaveAsNewModal = false;
    }

    // Save-as-new modal: name input + Save / Cancel. Keys (smatchet::ui dialog contract): the caret starts in
    // the name, Enter or Ctrl+Enter saves, Esc cancels (a first Esc only leaves a name that was changed).
    static smatchet::ui::DialogScopeState s_saveAsNewDialog;
    if (smatchet::ui::BeginDialog(s_saveAsNewDialog, "Save view as new", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const std::string suggestedName = activeViewForGrid->Name + " (copy)";
        if (ImGui::IsWindowAppearing()) {
            std::snprintf(s_newViewName, sizeof(activeProjectState_.newViewNameBuf), "%s", suggestedName.c_str());
        }
        const smatchet::ui::DialogKeys keys =
            smatchet::ui::DialogReadKeys(s_saveAsNewDialog, suggestedName == s_newViewName);
        if (keys.Esc == smatchet::dialogkeys::EscapeAction::Cancel) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::TextUnformatted("New view name");
        ImGui::SetNextItemWidth(300.0f);
        smatchet::ui::DialogFocusHere(s_saveAsNewDialog);
        const bool committed =
            ImGui::InputText("##NewViewName", s_newViewName, sizeof(activeProjectState_.newViewNameBuf),
                             ImGuiInputTextFlags_EnterReturnsTrue);
        const bool disabled = s_newViewName[0] == '\0';
        if (disabled) {
            ImGui::BeginDisabled();
        }
        const bool saveClicked = ImGui::Button("Save") || committed || keys.Submit;
        if (disabled) {
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        if (saveClicked && !disabled) {
            // DEFERRED create (Pillar 3 crash fix): ViewState.Create here would reallocate
            // store.Views mid-frame, dangling ctx.activeViewForGrid for every section drawn
            // after this strip (table, sort block, post block) — the June 2026 view-create
            // crash. Copy the payload while the pointer is valid; applyPendingViewCreate
            // consumes the latch at the top of next frame (AdoptCfg reloads buffers + adopts
            // Jql/fields into cfg + saves, replacing the former inline post-create block).
            // *activeViewForGrid already carries everything: layout autosaves straight into
            // it, and a query-apply (if any) already landed its Jql there too — no separate
            // buffers to reconcile (column-view-save-simplification).
            ViewDefinition created = *activeViewForGrid;
            created.Name = s_newViewName;
            created.Id.clear();
            d.viewsPendingCreate = true;
            d.viewsPendingCreatePayload = std::move(created);
            d.viewsPendingCreateToastTitle = "View created";
            d.viewsPendingCreateToastMs = 1500;
            d.viewsPendingCreateAdoptCfg = true;
            // The query moved to the new view: this one goes back to its saved query, before the create saves both.
            SmatchetViewsDashboardUiDetail::DropUnsavedQuery(d, ViewState);
            ImGui::CloseCurrentPopup();
        }
        smatchet::ui::EndDialog(s_saveAsNewDialog);
    }
}
