#include "SmatchetGridUiSupport.h"
#include "SmatchetGridHeaderUi_detail.h"

#include "Ui/GridSearchBoxPure.h"
#include "Ui/GridSearchInputClassifier.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "FilterDropdown.h"
#include "RecentSelections.h"
#include "SmatchetUiSession.h"
#include "SmatchetTheme.h"
#include "SmatchetViewsDashboardUi_detail.h"
#include "StringUtil.h"
#include "TicketGridModel.h"
#include "Views.h"
#include "IssueDraft.h"
#include "ProjectResolver.h"
#include "SmatchetLocalization.h"
#include "Ui/PaneBackendTargetsPure.h"
#include "Ui/SmatchetIconButtons.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetViewSwitchTooltip.h"
#include "SmatchetImGuiFonts.h"

#include "IconsFontAwesome6.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui
#include <algorithm>
#include <chrono>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
constexpr std::chrono::seconds kHeaderChipFadeOutDuration(5);

#if defined(SMATCHET_WITH_MCP)
/** After "TRACKER OK" auto-hides (~10s), keep MCP LIVE visible this much longer at launch. */
constexpr auto kMcpHeaderExtraAfterTrackerOkHidden = std::chrono::seconds(10);
/** When tracker is not in OK auto-hide mode, still show MCP LIVE this long from enable anchor. */
constexpr auto kMcpHeaderInitialVisibleFallback = std::chrono::seconds(20);
constexpr auto kMcpHeaderIdleHideAfter = std::chrono::milliseconds(2500);
constexpr auto kMcpHeaderFlickerRecent = std::chrono::milliseconds(350);
#endif

ImVec4 LerpTowardBackground(const ImVec4& fg, const ImVec4& bg, float fade01) {
    const float t = std::min(1.0f, std::max(0.0f, fade01));
    return ImVec4(fg.x + (bg.x - fg.x) * t, fg.y + (bg.y - fg.y) * t, fg.z + (bg.z - fg.z) * t,
                  fg.w + (bg.w - fg.w) * t);
}

using SmatchetGridHeader::detail::ChipFadeFraction;

// Holds the resolved right-side header chip widths and flags computed before layout.
struct GridHeaderRightChips {
    const char* trLabel = "";
    ImVec4 trColor{};
    std::string trTip;
    bool showTrackerChip = false;
    float trackerChipFade01 = 0.0f;
    float trW = 0.0f;

    bool showMcpHeaderChip = false;
    float mcpChipFade01 = 0.0f;
    float mcpW = 0.0f;
    std::string mcpLabelStr;

    const char* readOnlyLabel = "READ ONLY";
    bool showReadOnlyChip = false;
    float readOnlyW = 0.0f;

    float btnW = 0.0f;
    float between = 0.0f;
    ImVec4 headerBgCol{};
};

// Map the chip-state struct onto the pure width-accumulator inputs and run it.
float AccumulateRightWidth(const GridHeaderRightChips& c, bool readOnlyMode) {
    SmatchetGridHeader::detail::RightClusterWidths w;
    w.showTrackerChip = c.showTrackerChip;
    w.trackerW = c.trW;
    w.showReadOnlyChip = c.showReadOnlyChip;
    w.readOnlyW = c.readOnlyW;
    w.showMcpChip = c.showMcpHeaderChip;
    w.mcpW = c.mcpW;
    w.newIssueBtnW = c.btnW;
    w.betweenSpacing = c.between;
    return SmatchetGridHeader::detail::AccumulateRightWidth(w, readOnlyMode);
}

// Body of the "Sort By" popup: per-rule direction combos, delete buttons, add-rule menu.
void DrawSortByPopupBody(UiDrawSession& d, ViewDefinition*& activeViewForGrid,
                         const std::vector<TicketGridColumn>& columns) {
    bool sortChanged = false;

    // Parent-issue hierarchy toggles (per-view, persisted, autosaved — same as the rest of
    // this popup; column-view-save-simplification). Both re-run the sort/filter projection.
    bool storyGroup = activeViewForGrid->StoryGroupSort;
    if (ImGui::Checkbox(SmatchetLocalization::T("grid.sort.story_group", "Parent group"), &storyGroup)) {
        activeViewForGrid->StoryGroupSort = storyGroup;
        sortChanged = true;
    }
    ImGui::SetItemTooltip(
        "%s", SmatchetLocalization::T("grid.sort.story_group.tip", "Group children under their parent issue"));
    bool hideParents = activeViewForGrid->HideParents;
    if (ImGui::Checkbox(SmatchetLocalization::T("grid.sort.hide_parents", "Hide parent stories"), &hideParents)) {
        activeViewForGrid->HideParents = hideParents;
        sortChanged = true;
    }
    ImGui::SetItemTooltip(
        "%s", SmatchetLocalization::T("grid.sort.hide_parents.tip", "Hide parent stories (show only leaf tasks/bugs)"));
    ImGui::Separator();

    ImGui::TextDisabled("Active Sort Rules");

    for (size_t i = 0; i < activeViewForGrid->SortSpecs.size();) {
        ViewSortSpec& spec = activeViewForGrid->SortSpecs[i];
        ImGui::PushID(static_cast<int>(i));

        std::string colName = spec.ColumnKey;
        auto colIt =
            std::find_if(columns.begin(), columns.end(), [&](const auto& c) { return c.Key == spec.ColumnKey; });
        if (colIt != columns.end()) {
            colName = colIt->Label;
        }

        const bool removeSortClicked = ImGui::Button("X");
        ImGui::SetItemTooltip("%s", SmatchetLocalization::T("grid.sort.remove_key", "Remove this sort key"));
        if (removeSortClicked) {
            activeViewForGrid->SortSpecs.erase(activeViewForGrid->SortSpecs.begin() + i);
            sortChanged = true;
            ImGui::PopID();
            continue; // Do not increment i
        }
        ImGui::SameLine();

        const char* dirStr = (spec.Direction == 1) ? "Ascending" : "Descending";
        ImGui::SetNextItemWidth(100.0f);
        if (ImGui::BeginCombo("##dir", dirStr, ImGuiComboFlags_NoArrowButton)) {
            if (ImGui::Selectable("Ascending", spec.Direction == 1)) {
                spec.Direction = 1;
                sortChanged = true;
            }
            if (ImGui::Selectable("Descending", spec.Direction == 2)) {
                spec.Direction = 2;
                sortChanged = true;
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::Text("%s", colName.c_str());

        ImGui::PopID();
        ++i;
    }

    if (activeViewForGrid->SortSpecs.empty()) {
        ImGui::TextDisabled("  No sort active.");
    }

    ImGui::Separator();

    if (ImGui::BeginMenu("+ Add Sort Rule")) {
        for (const auto& c : columns) {
            bool alreadySorted = std::any_of(activeViewForGrid->SortSpecs.begin(), activeViewForGrid->SortSpecs.end(),
                                             [&](const auto& s) { return s.ColumnKey == c.Key; });
            if (!alreadySorted && ImGui::MenuItem(c.Label.c_str())) {
                ViewSortSpec newSpec;
                newSpec.ColumnKey = c.Key;
                newSpec.Direction = 1; // Default Ascending
                activeViewForGrid->SortSpecs.push_back(newSpec);
                sortChanged = true;
            }
        }
        ImGui::EndMenu();
    }

    if (sortChanged) {
        d.pane().forceApplySortSpecs = true; // per-pane since Slice 2
        // Autosaved (column-view-save-simplification): no dirty flag, no strip. See
        // ActiveProjectDrawCtx::requestedColumnWidths / the grid-table write-back for the
        // sibling width/order autosave; this popup edits SortSpecs/HideParents/StoryGroupSort
        // directly on the same live ViewDefinition* the grid table renders.
        d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    }
}

// Header "+" / "▾" split-button (pane-backend-picker Slice 2; moved from the pane
// strip to the left of the view selector). Bare "+" always duplicates this pane (no
// backend arg = same-backend path). "▾" caret renders only when the picker has ≥2 rows
// (PaneBackendTargetsPure: one per credentialed backend, one per Jira site when there are
// 2+ sites); a Jira site row switches the global active site before the pane opens.
// Selecting a backend (with no specific view) opens its default/active view; an
// optional view submenu lists saved views. The host applies requests after the pane
// loop (never mutates gridPanes mid-iteration).
void DrawNewPaneMenu(UiDrawSession& d, const GridPane& pane,
                     const std::unordered_map<std::string, ViewWorkspaceState>& diskBackends) {
    if (ImGui::Button("+##PaneAdd")) {
        d.paneAddRequest.sourceId = pane.id;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("pane.add.tooltip",
                                                        "New grid pane (duplicates this pane; dock it as a tab or "
                                                        "drag its tab to an edge for a side-by-side split)"));
    }

    // One row per credentialed tracker kind, one per site for Jira with 2+ sites (#2444).
    const std::vector<smatchet::pane_targets::NewPaneTarget> targets =
        smatchet::pane_targets::BuildNewPaneTargets(d.cfg);
    if (!smatchet::pane_targets::ShowNewPaneCaret(targets)) {
        return;
    }

    ImGui::SameLine(0.0f, 2.0f);
    if (ImGui::Button("\xe2\x96\xbe##PaneBackendPicker")) {
        ImGui::OpenPopup("##PaneNewOnBackend");
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("pane.backend.picker.tooltip",
                                                        "Open a new pane on a different tracker backend"));
    }

    if (ImGui::BeginPopup("##PaneNewOnBackend")) {
        for (const smatchet::pane_targets::NewPaneTarget& target : targets) {
            const auto it = diskBackends.find(target.BackendKey);
            const bool hasViews = (it != diskBackends.end() && !it->second.Views.empty());
            // The label is also the ImGui id; Jira site rows differ by host, so ids stay unique.
            if (hasViews && ImGui::BeginMenu(target.Label.c_str())) {
                const ViewWorkspaceState& ws = it->second;
                for (const auto& v : ws.Views) {
                    const bool isActive = (v.Id == ws.ActiveViewId);
                    if (ImGui::MenuItem(v.Name.c_str(), nullptr, isActive)) {
                        d.paneAddRequest.sourceId = pane.id;
                        d.paneAddRequest.targetBackendKey = target.BackendKey;
                        d.paneAddRequest.targetViewId = v.Id;
                        d.paneAddRequest.targetJiraDomain = target.SwitchToJiraDomain;
                    }
                }
                ImGui::EndMenu();
            } else if (!hasViews) {
                if (ImGui::MenuItem(target.Label.c_str())) {
                    d.paneAddRequest.sourceId = pane.id;
                    d.paneAddRequest.targetBackendKey = target.BackendKey;
                    d.paneAddRequest.targetJiraDomain = target.SwitchToJiraDomain;
                }
            }
        }
        ImGui::EndPopup();
    }
}

// Leading mode glyph for the search box, picked from the live classification so the affordance
// always previews what Enter will do: # jump-to-ticket / funnel replace-the-view-query / lens
// filter-the-loaded-rows.
const char* GridSearchModeGlyph(smatchet::gridsearch::GridSearchInputKind kind) {
    switch (kind) {
    case smatchet::gridsearch::GridSearchInputKind::TicketKey:
        return ICON_FA_HASHTAG;
    case smatchet::gridsearch::GridSearchInputKind::Jql:
        return ICON_FA_FILTER;
    case smatchet::gridsearch::GridSearchInputKind::TitleSearch:
    default:
        return ICON_FA_MAGNIFYING_GLASS;
    }
}

// Hover hint paired with the glyph — spells out the current mode in words.
const char* GridSearchModeTooltip(smatchet::gridsearch::GridSearchInputKind kind) {
    switch (kind) {
    case smatchet::gridsearch::GridSearchInputKind::TicketKey:
        return SmatchetLocalization::T("gridsearch.mode.ticket_key", "Issue key — Enter opens this issue.");
    case smatchet::gridsearch::GridSearchInputKind::Jql:
        return SmatchetLocalization::T("gridsearch.mode.jql", "Filter query — Enter replaces this view's query.");
    case smatchet::gridsearch::GridSearchInputKind::TitleSearch:
    default:
        return SmatchetLocalization::T("gridsearch.mode.title_search", "Title search — filters the loaded rows.");
    }
}

// Drops the tracker's answer to the box's last apply and stops waiting for it: the next edit and a view switch
// make it describe a query that is no longer there.
void ClearGridSearchRejection(GridPane& pane) {
    pane.gridSearchRejection = TrackerParseExplain::ParseMessage();
    pane.gridSearchRejectWatch.Armed = false;
}

// Re-validates the box's text only when it, the pane's backend or its field catalog changed since the last check.
// A steady-state frame compares three keys and runs nothing. Only text that reads as a query is validated: plain
// words and a key never reach the tracker as a query.
void RefreshGridSearchValidation(const AppController& app, GridPane& pane,
                                 smatchet::gridsearch::GridSearchInputKind kind) {
    namespace gs = smatchet::gridsearch;
    if (pane.gridSearchBuf[0] == '\0') {
        // An empty box (every unfocused pane, most of the time) costs no catalog read and no validation.
        if (!pane.gridSearchCheckedText.empty() || pane.gridSearchTyped.IsError()) {
            pane.gridSearchCheckedText.clear();
            pane.gridSearchTyped = TrackerParseExplain::ParseMessage();
        }
        return;
    }
    const std::uint64_t catalogRev = app.GetPaneFieldCatalogRevision(pane.id);
    if (!gs::GridSearchValidationStale(pane.gridSearchBuf, pane.gridSearchCheckedText, pane.backendKey,
                                       pane.gridSearchCheckedBackend, catalogRev, pane.gridSearchCheckedCatalogRev)) {
        return;
    }
    pane.gridSearchCheckedText.assign(pane.gridSearchBuf);
    pane.gridSearchCheckedBackend = pane.backendKey;
    pane.gridSearchCheckedCatalogRev = catalogRev;
    pane.gridSearchTyped = kind == gs::GridSearchInputKind::Jql
                               ? ValidateGridSearchQuery(app, pane, TrimCopyAsciiWhitespace(pane.gridSearchCheckedText))
                               : TrackerParseExplain::ParseMessage();
}

// Reads the tracker's answer to the box's last apply from this pane's own sync stats, at most every 250 ms and
// whether or not the pane is focused (each pane counts its own request ids, so the focused pane's stats would be
// another tracker's answer). A view switch drops a pending or shown answer: it was about another view's query; so
// does a box emptied by Esc or Clear.
void PollGridSearchRejectWatch(const AppController& app, GridPane& pane) {
    namespace gs = smatchet::gridsearch;
    gs::QueryRejectWatch& watch = pane.gridSearchRejectWatch;
    if ((watch.Armed || pane.gridSearchRejection.IsError()) &&
        (watch.ViewId != pane.viewId || pane.gridSearchBuf[0] == '\0')) {
        ClearGridSearchRejection(pane);
        return;
    }
    if (!watch.Armed) {
        return;
    }
    const double now = ImGui::GetTime();
    if (now < watch.NextPollAt) {
        return;
    }
    watch.NextPollAt = now + 0.25;
    bool resolved = false;
    const TrackerParseExplain::ParseMessage answer =
        gs::ResolveQueryRejectWatch(watch, app.GetPaneLastSyncSessionStats(pane.id), resolved);
    if (resolved) {
        pane.gridSearchRejection = answer;
    }
}

// The pane's ONE search input. It carries the whole input range the removed global omnibox
// used to: plain words filter the loaded rows as they are typed (GridSearchRowFilterText gates
// that on the same classification), while a bare issue key or a structured query commits on
// Enter. The Enter is only LATCHED here — drawGridPaneWindows replays it after the pane loop,
// because a query apply re-runs the view and must not fire mid-table-submit.
//
// Under the box, one line says what is wrong with the query before Enter (a blocking fault, an unknown field, a
// part a GitHub or Linear pane will ignore), or what the tracker said about the last one applied from here. The
// line is an overlay: it takes no layout room and may cover the start of whatever is drawn under the box.
void DrawGridSearchBox(const AppController& app, UiDrawSession& d, GridPane& pane) {
    namespace gs = smatchet::gridsearch;
    const gs::GridSearchInputKind kind =
        gs::ClassifyGridSearchInput(pane.gridSearchBuf, gs::GridSearchBackendFromKey(pane.backendKey));
    RefreshGridSearchValidation(app, pane, kind);
    PollGridSearchRejectWatch(app, pane);
    const gs::GridSearchLine line = gs::PickGridSearchLine(pane.gridSearchTyped, pane.gridSearchRejection, false);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(GridSearchModeGlyph(kind)); // falls back to text if the FA glyph is absent
    if (ImGui::IsItemHovered()) {
        if (line.Msg.IsError()) {
            ImGui::SetTooltip("%s\n%s", GridSearchModeTooltip(kind),
                              TrackerParseExplain::DescribeParseMessage(line.Msg).c_str());
        } else {
            ImGui::SetTooltip("%s", GridSearchModeTooltip(kind));
        }
    }
    ImGui::SameLine();
    // grid.search.focus (Ctrl+F or /) asked for the caret here: bring this pane forward and focus
    // the box this frame. The request is consumed either way, but only honoured while no popup is
    // open: SetWindowFocus() runs ClosePopupsOverWindow, so focusing the grid would close the
    // bulk-edit dialog, an open FilterDropdown or a "Discard draft?" prompt along with its picks.
    if (pane.gridSearchFocusFramesLeft > 0) {
        pane.gridSearchFocusFramesLeft = 0;
        if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            ImGui::SetWindowFocus();
            ImGui::SetKeyboardFocusHere();
        }
    }
    // Esc in the box clears the search and leaves the box: the shared helper the settings search uses.
    SmatchetInput::ClearSearchOnEscape(pane.gridSearchInputId, pane.gridSearchBuf);
    ImGui::SetNextItemWidth(260.0f);
    // The placeholder distinguishes this ISSUE-search box from the command-search entry points
    // (menu-bar box / Ctrl+Shift+P palette) and names the key that jumps here. The ##GridFilter
    // id is unchanged: it is the grid-rendered probe several UI tests key on.
    if (ImGui::InputTextWithHint(
            "##GridFilter",
            SmatchetLocalization::T("gridsearch.hint_keys", "Search issues: key, query, or title text (Ctrl+F)"),
            pane.gridSearchBuf, sizeof(pane.gridSearchBuf), ImGuiInputTextFlags_EnterReturnsTrue)) {
        d.paneDeferredActionPaneId = pane.id;
        d.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::GridSearchCommit;
        d.paneDeferredSearchText.assign(pane.gridSearchBuf);
    }
    pane.gridSearchInputId = ImGui::GetItemID();
    if (ImGui::IsItemEdited()) {
        ClearGridSearchRejection(pane); // the answer was about the text that was there
    }
    if (line.Msg.IsError()) {
        smatchet::ui::DrawInlineParseErrorBelowRect(line.Msg, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    }
    if (pane.gridSearchBuf[0] != '\0') {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            pane.gridSearchBuf[0] = '\0';
            ClearGridSearchRejection(pane);
        }
    }
}

// Left toolbar: new-pane "+", view selector combo, refresh button, search box, sort-by popup.
void DrawHeaderViewToolbar(AppController& app, UiDrawSession& d, ViewDefinition*& activeViewForGrid,
                           const std::vector<TicketGridColumn>& columns, Views& viewState, bool embedded) {
    // Live-focus gate context (review MEDIUM-2): pane.focused is LAST frame's host
    // verdict. Single-click actions ("Refresh View") fired from a not-yet-focused
    // pane must defer one frame so the host applies the focus/view switch first.
    // Multi-frame widgets (view combo, Sort By popup) self-heal: their opening click
    // moves window focus, so the mutating click lands on a post-switch frame where
    // this pane's view IS the active view.
    GridPane& pane = d.pane();
    ImGui::Separator();
    // "+" (new grid pane) sits immediately left of the view selector; its backend
    // picker caret rides along when ≥2 backends are credentialed. Suppressed on the
    // embedded (mobile) draw: mobile is single-pane and its shell never runs
    // ApplyPaneAddAndCloseRequests, so a click would latch a paneAddRequest that only
    // a later desktop frame could (stale) apply.
    if (!embedded) {
        DrawNewPaneMenu(d, pane, viewState.GetDiskBackends());
        ImGui::SameLine();
    }
    // Header view-identity text (Slice 4 fallback-leak fix): for a non-owned pane,
    // activeViewForGrid is the FOCUSED view standing in as a render fallback (cross-backend
    // unfocused pane whose own bucket isn't loaded). Showing its Name leaked the focused
    // view's identity into the wrong pane's header. Strict-Id ownership (same discipline as
    // the columns/widths/sort gates): when not the pane's own, show the pane's OWN persisted
    // view name (pane.title) and never highlight a focused-bucket view as this pane's.
    const bool headerViewIsPanesOwn = activeViewForGrid && activeViewForGrid->Id == pane.viewId;
    const char* headerViewLabel = headerViewIsPanesOwn
                                      ? activeViewForGrid->Name.c_str()
                                      : (!pane.title.empty() ? pane.title.c_str() : "(no active view)");
    // View Dropdown Selector (replaces old plain text label)
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::BeginCombo("##ViewSelectorCombo", headerViewLabel, ImGuiComboFlags_HeightLargest)) {
        // The shared dropdown body: filter, the last views switched to, then every view.
        std::vector<smatchet::dropdown::Item> items;
        items.reserve(viewState.GetStore().Views.size());
        for (const auto& view : viewState.GetStore().Views) {
            smatchet::dropdown::Item item;
            item.Id = view.Id.c_str();
            item.Label = view.Name.c_str();
            item.Checked = headerViewIsPanesOwn && (activeViewForGrid->Id == view.Id);
            items.push_back(item);
        }
        const std::string recentsScope = smatchet::recents::MakeScopeKey(app.PaneCacheBackendKey(pane.id), "view");
        const smatchet::dropdown::Event ev =
            smatchet::dropdown::DrawBody(items, smatchet::dropdown::SingleSelect(recentsScope));
        // `items` points into the store Activate may change: nothing reads it past this line.
        if (ev.Kind == smatchet::dropdown::EventKind::Picked && viewState.Activate(ev.Id)) {
            activeViewForGrid = viewState.GetActiveViewMutable();
            if (activeViewForGrid) {
                d.cfg.JqlQuery = activeViewForGrid->Jql;
                d.cfg.SelectedFields = activeViewForGrid->Fields;
                SyncWithCurrentView(app, d, viewState.GetStore(), true);
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
        // Names the view-switch keys, read live so a rebind shows at once.
        SmatchetViewSwitchTooltip::Show(
            SmatchetLocalization::T("grid.view_selector.tooltip", "Switch active grid view"),
            d.cfg.Keybindings.Bindings);
    }

    // Refresh View — re-runs the active view's query and refreshes the grid.
    // Sort/layout edits surface in the unsaved-layout strip below this toolbar; no
    // separate green "Save View" chip is needed.
    if (activeViewForGrid) {
        ImGui::SameLine();
        if (SmatchetIconButton(ICON_FA_ARROWS_ROTATE, "Refresh View",
                               "Re-run this view's query and refresh the grid. Only issues that changed are "
                               "downloaded; Shift+click re-downloads everything.")) {
            // Shift+click forces the whole-view download (the escape hatch if a cached row looks wrong).
            const bool forceFull = ImGuiEffectiveKeyShift();
            if (pane.focused) {
                d.cfg.JqlQuery = activeViewForGrid->Jql;
                d.cfg.SelectedFields = activeViewForGrid->Fields;
                SyncWithCurrentView(app, d, viewState.GetStore(), true,
                                    forceFull ? smatchet::sync::SyncMode::Full : smatchet::sync::SyncMode::Delta);
            } else {
                // Not-yet-focused pane (review MEDIUM-2): syncing NOW would re-run a
                // query against the still-focused pane's live context. Defer — the
                // host consumes this after applying the focus/view switch this click
                // triggered (drawGridPaneWindows; consume-once).
                d.paneDeferredActionPaneId = pane.id;
                d.paneDeferredActionKind = forceFull ? UiDrawSession::PaneDeferredActionKind::RefreshViewFull
                                                     : UiDrawSession::PaneDeferredActionKind::RefreshView;
            }
        }
    }

    // Search box — per-pane (Slice 2): each pane window searches alone.
    ImGui::SameLine(0, 30.0f);
    DrawGridSearchBox(app, d, pane);

    // Modern Sort By Popup UX
    if (activeViewForGrid) {
        ImGui::SameLine(0, 30.0f);
        if (ImGui::Button("Sort By \xE2\x86\x95")) {
            ImGui::OpenPopup("SortByPopup");
        }
        if (ImGui::BeginPopup("SortByPopup")) {
            DrawSortByPopupBody(d, activeViewForGrid, columns);
            ImGui::EndPopup();
        }
    }
}

// Resolve the tracker connectivity chip label/color/tip from banner + connectivity state.
void ResolveTrackerChip(AppController& app, const TrackerConnectivityBannerForUi& trackerBanner,
                        GridHeaderRightChips& c) {
    if (trackerBanner.Kind == TrackerConnectivityBannerForUi::Level::Error) {
        c.trLabel = "● TRACKER ERROR";
        c.trColor = ImVec4(1.0f, 0.35f, 0.35f, 1.0f);
        c.trTip = trackerBanner.Message;
    } else if (trackerBanner.Kind == TrackerConnectivityBannerForUi::Level::Warning) {
        c.trLabel = "● TRACKER OFFLINE";
        c.trColor = ImVec4(1.0f, 0.82f, 0.22f, 1.0f);
        c.trTip = trackerBanner.Message;
    } else {
        const AppController::TrackerConnectivityState connSt = app.GetLastTrackerConnectivityState();
        switch (connSt) {
        case AppController::TrackerConnectivityState::Unknown:
            c.trLabel = "● TRACKER …";
            c.trColor = ImVec4(0.55f, 0.58f, 0.62f, 1.0f);
            c.trTip = "Checking tracker reachability.";
            break;
        case AppController::TrackerConnectivityState::AuthenticatedReachable:
            c.trLabel = "● TRACKER OK";
            c.trColor = ImVec4(0.2f, 0.82f, 0.38f, 1.0f);
            c.trTip = "Live tracker connection.";
            break;
        case AppController::TrackerConnectivityState::ReachableAuthOrConfigError:
            c.trLabel = "● TRACKER AUTH";
            c.trColor = ImVec4(1.0f, 0.72f, 0.28f, 1.0f);
            c.trTip = "Host answered; fix credentials or Preferences → Tracker.";
            break;
        case AppController::TrackerConnectivityState::TransportDown:
        case AppController::TrackerConnectivityState::ServiceUnavailable:
            c.trLabel = "● TRACKER DOWN";
            c.trColor = ImVec4(1.0f, 0.35f, 0.35f, 1.0f);
            {
                const std::string& tw = app.GetLastTicketSyncWarning();
                c.trTip = tw.empty() ? std::string("Tracker not reachable.") : tw;
            }
            break;
        default:
            c.trLabel = "● TRACKER";
            c.trColor = ImVec4(0.65f, 0.68f, 0.72f, 1.0f);
            c.trTip = "Tracker connectivity state is indeterminate.";
            break;
        }
    }
}

// Drive the tracker-OK chip auto-hide + fade timer state machine; sets show/fade on c.
void UpdateTrackerChipVisibility(AppController& app, UiDrawSession& d,
                                 const TrackerConnectivityBannerForUi& trackerBanner,
                                 std::chrono::steady_clock::time_point nowChip, GridHeaderRightChips& c) {
    const bool connectivityGoodOk =
        (trackerBanner.Kind == TrackerConnectivityBannerForUi::Level::None) &&
        (app.GetLastTrackerConnectivityState() == AppController::TrackerConnectivityState::AuthenticatedReachable);

    c.showTrackerChip = true;
    c.trackerChipFade01 = 0.0f;
    if (connectivityGoodOk) {
        if (!d.trackerOkChipHideTimerArmed) {
            d.trackerOkChipHideTimerArmed = true;
            d.trackerOkChipHideAt = nowChip + std::chrono::seconds(10);
        }
        if (nowChip < d.trackerOkChipHideAt) {
            c.showTrackerChip = true;
            c.trackerChipFade01 = 0.0f;
        } else if (nowChip < d.trackerOkChipHideAt + kHeaderChipFadeOutDuration) {
            c.showTrackerChip = true;
            c.trackerChipFade01 =
                ChipFadeFraction(std::chrono::duration<float>(nowChip - d.trackerOkChipHideAt).count(),
                                 std::chrono::duration<float>(kHeaderChipFadeOutDuration).count());
        } else {
            c.showTrackerChip = false;
            c.trackerChipFade01 = 1.0f;
        }
    } else {
        d.trackerOkChipHideTimerArmed = false;
        c.showTrackerChip = true;
        c.trackerChipFade01 = 0.0f;
    }

    c.trW = c.showTrackerChip ? ImGui::CalcTextSize(c.trLabel).x : 0.0f;
}

#if defined(SMATCHET_WITH_MCP)
// Drive the MCP LIVE chip visibility/fade state machine and resolve its label + width.
void UpdateMcpChip(AppController& app, UiDrawSession& d, const TrackerConnectivityBannerForUi& trackerBanner,
                   std::chrono::steady_clock::time_point nowChip, GridHeaderRightChips& c) {
    const bool connectivityGoodOk =
        (trackerBanner.Kind == TrackerConnectivityBannerForUi::Level::None) &&
        (app.GetLastTrackerConnectivityState() == AppController::TrackerConnectivityState::AuthenticatedReachable);

    const auto nowMcp = nowChip;
    if (d.cfg.McpEnabled != d.mcpLiveHeaderLastCfgEnabled) {
        d.mcpLiveHeaderLastCfgEnabled = d.cfg.McpEnabled;
        d.mcpLiveHeaderAnchorAt = nowMcp;
        d.mcpLiveHeaderAnchorArmed = true;
        d.mcpHeaderFadeoutActive = false;
        d.mcpHeaderLastFrameChipShown = false;
    } else if (!d.mcpLiveHeaderAnchorArmed) {
        d.mcpLiveHeaderAnchorAt = nowMcp;
        d.mcpLiveHeaderAnchorArmed = true;
    }
    const bool mcpChipWasDrawnLastFrame = d.mcpHeaderLastFrameChipShown;

    std::chrono::steady_clock::time_point lastMcp{};
    const bool haveLastMcp = d.cfg.McpEnabled && app.TryGetMcpLastClientHttpActivity(&lastMcp);

    bool withinInitial = false;
    if (connectivityGoodOk) {
        // Stay at least until online tracker chip hides, then longer (see kMcpHeaderExtraAfterTrackerOkHidden).
        withinInitial = nowMcp < (d.trackerOkChipHideAt + kMcpHeaderExtraAfterTrackerOkHidden);
    } else {
        withinInitial = (nowMcp - d.mcpLiveHeaderAnchorAt) < kMcpHeaderInitialVisibleFallback;
    }
    bool withinIdleWindow = false;
    if (haveLastMcp) {
        withinIdleWindow = (nowMcp - lastMcp) < kMcpHeaderIdleHideAfter;
    }
    const bool mcpLogicalVisibleEnabled = withinInitial || withinIdleWindow;

    c.showMcpHeaderChip = false;
    c.mcpChipFade01 = 0.0f;

    if (mcpLogicalVisibleEnabled) {
        d.mcpHeaderFadeoutActive = false;
        c.showMcpHeaderChip = true;
        c.mcpChipFade01 = 0.0f;
    } else {
        if (mcpChipWasDrawnLastFrame && !d.mcpHeaderFadeoutActive) {
            d.mcpHeaderFadeoutActive = true;
            d.mcpHeaderFadeoutStartAt = nowMcp;
        }
        if (d.mcpHeaderFadeoutActive) {
            const float fadeSec = std::chrono::duration<float>(nowMcp - d.mcpHeaderFadeoutStartAt).count();
            const float fadeDur = std::chrono::duration<float>(kHeaderChipFadeOutDuration).count();
            if (fadeSec < fadeDur) {
                c.showMcpHeaderChip = true;
                c.mcpChipFade01 = fadeSec / fadeDur;
            } else {
                c.showMcpHeaderChip = false;
                d.mcpHeaderFadeoutActive = false;
                c.mcpChipFade01 = 1.0f;
            }
        } else {
            c.showMcpHeaderChip = false;
        }
    }

    if (c.showMcpHeaderChip) {
        if (!d.cfg.McpEnabled) {
            c.mcpLabelStr = "● MCP DISABLED";
        } else if (d.cfg.McpAllowRemote) {
            c.mcpLabelStr = "● MCP LIVE: " + std::to_string(d.cfg.McpPort) + " (LAN)";
        } else {
            c.mcpLabelStr = "● MCP LIVE: " + std::to_string(d.cfg.McpPort);
        }
    }

    d.mcpHeaderLastFrameChipShown = c.showMcpHeaderChip;

    c.mcpW = c.showMcpHeaderChip ? ImGui::CalcTextSize(c.mcpLabelStr.c_str()).x : 0.0f;
}
#endif

} // namespace

// Begin a new-issue draft seeded from the last visible ticket (or last-ticket fallback). Also
// the entry point through which the pane-window host replays a deferred "+ New Issue" from a
// not-yet-focused pane after the focus/view switch lands (multi-grid Slice 3, plan item 19).
void StartNewIssueDraft(AppController& app, UiDrawSession& d, ViewDefinition* activeViewForGrid,
                        const std::vector<CachedTicket>& tickets) {
    if (!d.newIssueDraftActive) {
        const CachedTicket* lastVisibleTicket = nullptr;
        if (!tickets.empty()) {
            size_t lastIndex = tickets.size() - 1;
            if (!d.pane().filteredIndices.empty()) {
                lastIndex = d.pane().filteredIndices.back();
            }
            if (lastIndex < tickets.size()) {
                lastVisibleTicket = &tickets[lastIndex];
            }
        }

        const std::vector<std::string>& inheritIds = smatchet::tracker::NewIssueInheritFieldIdsFor(d.cfg);
        if (lastVisibleTicket) {
            const std::string activeViewQuery = activeViewForGrid ? activeViewForGrid->Jql : std::string();
            // No global cfg.ProjectKey exists — pass "" as the legacy fallback.
            const ITrackerBackend* gb = app.GetTrackerBackend();
            const std::string resolvedProject = smatchet::ResolveProjectForDraft(
                gb ? &gb->Connectivity() : nullptr, activeViewQuery, lastVisibleTicket->id, std::string());
            d.newIssueDraft =
                IssueDraftHelpers::FromCachedTicket(*lastVisibleTicket, *app.GetAvailableFields(), resolvedProject,
                                                    d.cfg.DefaultIssueTypeId, d.cfg.DefaultIssueTypeName, inheritIds);
        } else {
            d.newIssueDraft = app.BuildDraftFromLastTicket(d.cfg);
        }
        if (!d.newIssueDraft.ParentKey.empty()) {
            d.newIssueDraft.FieldValues["parent"] = d.newIssueDraft.ParentKey;
        }
        d.newIssueDraftActive = true;
        d.newIssueDraftEditBufs.clear();
        d.newIssueMissingFieldIds.clear();
        d.newIssueQueueFallbackVisible = false;
        d.newIssueQueueFallbackError.clear();
        d.gridEditError.clear();
        d.gridEditSuccess.clear();
    }
    d.newIssueScrollDraftRowIntoViewPending = true;
    d.newIssueFocusSummaryPending = true;
}

namespace { // reopened — see the external-linkage note above StartNewIssueDraft

// Right-aligned cluster: tracker chip, READ ONLY chip, MCP chip, compose-new-issue icon button.
void DrawHeaderRightChips(AppController& app, UiDrawSession& d, ViewDefinition* activeViewForGrid,
                          const std::vector<CachedTicket>& tickets, bool readOnlyMode,
                          std::chrono::steady_clock::time_point nowChip, const GridHeaderRightChips& c) {
    const float totalRightW = AccumulateRightWidth(c, readOnlyMode);
    if (totalRightW <= 0.0f) {
        return;
    }

    ImGui::SameLine();
    const float targetX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - totalRightW;
    if (targetX > ImGui::GetCursorPosX()) {
        ImGui::SetCursorPosX(targetX);
    }

    if (c.showTrackerChip) {
        const ImVec4 trDraw = LerpTowardBackground(c.trColor, c.headerBgCol, c.trackerChipFade01);
        ImGui::TextColored(trDraw, "%s", c.trLabel);
        if (!c.trTip.empty() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", c.trTip.c_str());
        }
    }

    if (c.showReadOnlyChip) {
        if (c.showTrackerChip) {
            ImGui::SameLine(0.0f, c.between);
        }
        ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().WarningText, "%s", c.readOnlyLabel);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Read-only mode is enabled in Preferences. Tracker-changing actions are disabled.");
        }
    }
#if defined(SMATCHET_WITH_MCP)
    if ((c.showTrackerChip || c.showReadOnlyChip) && c.showMcpHeaderChip) {
        ImGui::SameLine(0.0f, c.between);
    }
    if (c.showMcpHeaderChip) {
        ImVec4 mcpBase = c.trColor;
        if (!d.cfg.McpEnabled) {
            mcpBase = ImVec4(1.0f, 0.8f, 0.25f, 1.0f);
        } else {
            std::chrono::steady_clock::time_point lastMcpDraw{};
            if (app.TryGetMcpLastClientHttpActivity(&lastMcpDraw) &&
                (nowChip - lastMcpDraw) < kMcpHeaderFlickerRecent) {
                const int phase = static_cast<int>(ImGui::GetTime() / 0.12) & 1;
                mcpBase = phase != 0 ? c.trColor : ImVec4(1.0f, 0.82f, 0.22f, 1.0f);
            }
        }
        const ImVec4 mcpDraw = LerpTowardBackground(mcpBase, c.headerBgCol, c.mcpChipFade01);
        ImGui::TextColored(mcpDraw, "%s", c.mcpLabelStr.c_str());
        if (ImGui::IsItemHovered()) {
            if (d.cfg.McpEnabled) {
                ImGui::SetTooltip("MCP on port %d. %s Auth: %s.", d.cfg.McpPort,
                                  d.cfg.McpAllowRemote ? "Bound on all interfaces." : "Localhost only.",
                                  d.cfg.McpAuthToken.empty() ? "loopback only (no token)."
                                                             : "X-Smatchet-Token required.");
            } else {
                ImGui::SetTooltip("MCP server is disabled. Enable it under Settings → Preferences → Integrations.");
            }
        }
    }
#else
    (void)nowChip;
#endif

    if (!readOnlyMode) {
        if (c.showTrackerChip || c.showReadOnlyChip || c.showMcpHeaderChip) {
            ImGui::SameLine(0.0f, c.between);
        }
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.88f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.58f, 0.98f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.08f, 0.38f, 0.78f, 1.0f));
        // Icon-only "compose new issue" button (FA pen-to-square). Falls back to the
        // "+ New Issue" text label when the FA font is missing and keeps the hover
        // tooltip in both paths (Pillar 4 — never a naked unlabelled glyph).
        if (SmatchetIconButton(ICON_FA_PEN_TO_SQUARE, "+ New Issue",
                               "Create a new issue draft and scroll grid to bottom")) {
            const GridPane& clickPane = d.pane();
            if (clickPane.focused) {
                StartNewIssueDraft(app, d, activeViewForGrid, tickets);
            } else {
                // Not-yet-focused pane (multi-grid Slice 3, plan item 19 — same shape as
                // the deferred Refresh View above): drafting NOW would seed from the
                // still-focused pane's active view/backend. Defer to the host, which
                // applies it after the focus/view switch this click triggered.
                d.paneDeferredActionPaneId = clickPane.id;
                d.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::NewIssueDraft;
            }
        }
        ImGui::PopStyleColor(3);
    }
}
} // namespace

void DrawGridHeaderToolbar(AppController& app, UiDrawSession& d, ViewDefinition*& activeViewForGrid,
                           const std::vector<TicketGridColumn>& columns, const std::vector<CachedTicket>& tickets,
                           bool readOnlyMode, Views& viewState, const TrackerConnectivityBannerForUi& trackerBanner,
                           bool embedded) {
    DrawHeaderViewToolbar(app, d, activeViewForGrid, columns, viewState, embedded);

    GridHeaderRightChips chips;
    ResolveTrackerChip(app, trackerBanner, chips);

    const auto nowChip = std::chrono::steady_clock::now();
    chips.headerBgCol = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);

    UpdateTrackerChipVisibility(app, d, trackerBanner, nowChip, chips);

#if defined(SMATCHET_WITH_MCP)
    UpdateMcpChip(app, d, trackerBanner, nowChip, chips);
#else
    chips.showMcpHeaderChip = false;
    chips.mcpW = 0.0f;
#endif

    chips.showReadOnlyChip = d.cfg.ReadOnlyMode;
    chips.readOnlyW = chips.showReadOnlyChip ? ImGui::CalcTextSize(chips.readOnlyLabel).x : 0.0f;

    // Mirror the icon-only button's rendered width: the FA glyph when the icon font
    // is loaded, else the "+ New Issue" text fallback (see DrawHeaderRightChips).
    const char* newIssueBtnVisible = SmatchetAreFaIconsLoaded() ? ICON_FA_PEN_TO_SQUARE : "+ New Issue";
    chips.btnW = ImGui::CalcTextSize(newIssueBtnVisible).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    chips.between = ImGui::GetStyle().ItemSpacing.x * 2.5f;

    DrawHeaderRightChips(app, d, activeViewForGrid, tickets, readOnlyMode, nowChip, chips);

    ImGui::Separator();
}
