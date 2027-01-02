#include "SmatchetGridUiSupport.h"
#include "SmatchetGridHeaderUi_detail.h"

#include "Ui/GestureKeys.h"
#include "Ui/GridSearchBoxPure.h"
#include "Ui/GridSearchInputClassifier.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "FilterDropdown.h"
#include "RecentSelections.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "SmatchetTheme.h"
#include "SmatchetViewsDashboardUi_detail.h"
#include "StringUtil.h"
#include "TicketGridModel.h"
#include "ViewColumnsPure.h"
#include "Views.h"
#include "IssueDraft.h"
#include "ProjectResolver.h"
#include "SmatchetLocalization.h"
#include "Ui/ActionKeysPure.h"
#include "Ui/NewIssueDraftBuffers.h"
#include "Ui/PaneBackendTargetsPure.h"
#include "Ui/SmatchetIconButtons.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetAutocompleteUi.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetUnsavedQuery.h"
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
    bool trackerTrouble = false; // the phone shows the chip only then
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

// The phone toolbar's sort button: the arrows of the desktop's "Sort By" button without the words.
const char* const kPhoneSortLabel = "\xE2\x86\x95###SortByPhone";
// The phone's Clear button, a cross for the same reason: the row has to fit the screen.
const char* const kPhoneClearLabel = "\xC3\x97###ClearPhone";

// Both are one glyph wide; on the phone they are at least as wide as they are high, for a finger.
ImVec2 PhoneGlyphButtonSize(const char* label) {
    const float textW = ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    return ImVec2(ImMax(textW, ImGui::GetFrameHeight()), 0.0f);
}

// What the New Issue button draws: the glyph when the icon font is loaded, else the words.
const char* NewIssueButtonText() {
    return SmatchetAreFaIconsLoaded() ? ICON_FA_PEN_TO_SQUARE
                                      : SmatchetLocalization::T("new_issue.add_button", "+ New Issue");
}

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

// The label of column `key`, or the key itself for a column the grid no longer draws.
std::string SortColumnLabel(const std::vector<TicketGridColumn>& columns, const std::string& key) {
    const auto it = std::find_if(columns.begin(), columns.end(), [&](const auto& c) { return c.Key == key; });
    return it == columns.end() ? key : it->Label;
}

// The ui.list.* commands on the selected sort rule, while the popup has the keyboard: the keyboard equivalents of
// removing a rule with its X, and the only way to change which key sorts first. True when the rules changed.
bool HandleSortRuleKeys(GridPane& pane, std::vector<ViewSortSpec>& specs) {
    using smatchet::ui::GestureKey;
    using smatchet::ui::TakeGestureKeyForCurrentWindow;
    int direction = 0;
    if (TakeGestureKeyForCurrentWindow(GestureKey::ListMoveUp)) {
        direction = -1;
    } else if (TakeGestureKeyForCurrentWindow(GestureKey::ListMoveDown)) {
        direction = 1;
    }
    int& selected = pane.selectedSortRule;
    if (direction != 0) {
        const int moved = MoveSortRule(specs, selected, direction);
        if (moved < 0) {
            return false;
        }
        const bool changed = moved != selected;
        selected = moved;
        pane.pendingSortRuleFocus = moved; // ImGui's own Alt+arrow moved the cursor too: take it back
        return changed;
    }
    if (!TakeGestureKeyForCurrentWindow(GestureKey::ListRemove) || selected < 0 ||
        selected >= static_cast<int>(specs.size())) {
        return false;
    }
    specs.erase(specs.begin() + selected);
    selected = std::min(selected, static_cast<int>(specs.size()) - 1);
    pane.pendingSortRuleFocus = selected;
    return true;
}

// One row per sort rule: remove, direction, column. The rule the keyboard cursor is in is the selected one, and no
// rule is selected while the cursor is elsewhere in the popup, so ui.list.* never acts on a rule out of sight of it.
// True on a change.
bool DrawSortRuleRows(GridPane& pane, std::vector<ViewSortSpec>& specs, const std::vector<TicketGridColumn>& columns) {
    bool sortChanged = false;
    bool keepSelection = pane.pendingSortRuleFocus >= 0; // focus asked for now lands next frame
    for (int i = 0; i < static_cast<int>(specs.size());) {
        ViewSortSpec& spec = specs[static_cast<std::size_t>(i)];
        ImGui::PushID(i);

        const bool removeSortClicked = ImGui::Button("X");
        ImGui::SetItemTooltip("%s", SmatchetLocalization::T("grid.sort.remove_key", "Remove this sort key"));
        bool rowFocused = ImGui::IsItemFocused();
        if (removeSortClicked) {
            specs.erase(specs.begin() + i);
            if (pane.selectedSortRule > i) {
                --pane.selectedSortRule; // the same rule stays selected
            }
            keepSelection = true;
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
        rowFocused = rowFocused || ImGui::IsItemFocused();
        ImGui::SameLine();
        if (pane.pendingSortRuleFocus == i) {
            ImGui::SetKeyboardFocusHere();
            pane.pendingSortRuleFocus = -1;
        }
        const std::string row = SortColumnLabel(columns, spec.ColumnKey) + "###rule";
        if (ImGui::Selectable(row.c_str(), pane.selectedSortRule == i, ImGuiSelectableFlags_NoAutoClosePopups)) {
            pane.selectedSortRule = i;
        }
        // The keyboard cursor selects the row. Not under Alt: ImGui's own Alt+arrow navigation would move the
        // selection before the move command reads it.
        rowFocused = rowFocused || ImGui::IsItemFocused();
        keepSelection = keepSelection || rowFocused;
        if (rowFocused && !ImGui::GetIO().KeyAlt) {
            pane.selectedSortRule = i;
        }
        ImGui::PopID();
        ++i;
    }
    if (!keepSelection && !ImGui::GetIO().KeyAlt) {
        pane.selectedSortRule = -1;
    }
    return sortChanged;
}

// "+ Add Sort Rule": the shared filter list over the columns that do not sort yet. True when one was added.
bool DrawAddSortRule(GridPane& pane, std::vector<ViewSortSpec>& specs, const std::vector<TicketGridColumn>& columns) {
    // With no rule to start on, the keyboard starts here.
    if (ImGui::IsWindowAppearing() && specs.empty()) {
        ImGui::SetKeyboardFocusHere();
    }
    if (ImGui::Button(SmatchetLocalization::T("grid.sort.add_rule", "+ Add Sort Rule"))) {
        ImGui::OpenPopup("##addSortRule");
    }
    if (!ImGui::BeginPopup("##addSortRule")) {
        return false;
    }
    std::vector<smatchet::dropdown::Item> items;
    for (const TicketGridColumn& column : columns) {
        const bool sorted =
            std::any_of(specs.begin(), specs.end(), [&](const ViewSortSpec& s) { return s.ColumnKey == column.Key; });
        if (!sorted) {
            smatchet::dropdown::Item item;
            item.Id = column.Key.c_str();
            item.Label = column.Label.c_str();
            items.push_back(item);
        }
    }
    smatchet::dropdown::Options options;
    options.Hint = SmatchetLocalization::T("grid.sort.find_column", "Find column");
    options.EmptyText = SmatchetLocalization::T("grid.sort.all_sorted", "Every column already sorts");
    const smatchet::dropdown::Event event = smatchet::dropdown::DrawBody(items, options);
    ImGui::EndPopup();
    if (event.Kind != smatchet::dropdown::EventKind::Picked) {
        return false;
    }
    ViewSortSpec added;
    added.ColumnKey = event.Id;
    added.Direction = 1; // Ascending
    specs.push_back(added);
    pane.selectedSortRule = static_cast<int>(specs.size()) - 1;
    pane.pendingSortRuleFocus = pane.selectedSortRule;
    return true;
}

// Body of the "Sort By" popup: the hierarchy toggles, the sort rules and the add-rule list.
void DrawSortByPopupBody(UiDrawSession& d, ViewDefinition*& activeViewForGrid,
                         const std::vector<TicketGridColumn>& columns) {
    bool sortChanged = false;
    GridPane& pane = d.pane();
    std::vector<ViewSortSpec>& specs = activeViewForGrid->SortSpecs;
    if (ImGui::IsWindowAppearing()) {
        pane.selectedSortRule = specs.empty() ? -1 : 0;
        pane.pendingSortRuleFocus = pane.selectedSortRule;
    }
    sortChanged |= HandleSortRuleKeys(pane, specs);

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
    sortChanged |= DrawSortRuleRows(pane, specs, columns);
    if (specs.empty()) {
        ImGui::TextDisabled("  No sort active.");
    }

    ImGui::Separator();
    sortChanged |= DrawAddSortRule(pane, specs, columns);

    if (sortChanged) {
        pane.forceApplySortSpecs = true; // per-pane since Slice 2
        smatchet::ui::FlagSortSpecsForPanesOnSameView(d.gridPanes, pane);
        // Autosaved (column-view-save-simplification): no dirty flag, no strip. See
        // ActiveProjectDrawCtx::requestedColumnWidths / the grid-table write-back for the
        // sibling width/order autosave; this popup edits SortSpecs/HideParents/StoryGroupSort
        // directly on the same live ViewDefinition* the grid table renders.
        d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    }
}

// Starts a new pane-add request from `sourceId`, replacing the whole latch: a field-by-field write would keep a
// stale targetTitle from a pane.reopen armed earlier in the same frame.
void ArmPaneAdd(UiDrawSession& d, const std::string& sourceId) {
    d.paneAddRequest = PaneAddRequest();
    d.paneAddRequest.sourceId = sourceId;
}

// Header "+" / "▾" split-button (pane-backend-picker Slice 2; moved from the pane
// strip to the left of the view selector). Bare "+" always duplicates this pane (no
// backend arg = same-backend path). "▾" caret renders only when the picker has ≥2 rows
// (PaneBackendTargetsPure: one per credentialed backend, one per Jira site when 2+ sites
// are usable); a Jira site row switches the global active site before the pane opens.
// Selecting a backend (with no specific view) opens its default/active view; an
// optional view submenu lists saved views. The host applies requests after the pane
// loop (never mutates gridPanes mid-iteration).
void DrawNewPaneMenu(UiDrawSession& d, const GridPane& pane,
                     const std::unordered_map<std::string, ViewWorkspaceState>& diskBackends) {
    if (ImGui::Button("+##PaneAdd")) {
        ArmPaneAdd(d, pane.id);
    }
    if (ImGui::IsItemHovered()) {
        const std::string tip = smatchet::ui::WithKeyLine(
            SmatchetLocalization::T("pane.add.tooltip", "New grid pane (duplicates this pane; dock it as a tab or "
                                                        "drag its tab to an edge for a side-by-side split)"),
            "Keys: ", BoundHotkeyDisplayAll(d.cfg.Keybindings.Bindings, "pane.new", "{}"));
        ImGui::SetTooltip("%s", tip.c_str());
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
                        ArmPaneAdd(d, pane.id);
                        d.paneAddRequest.targetBackendKey = target.BackendKey;
                        d.paneAddRequest.targetViewId = v.Id;
                        d.paneAddRequest.targetJiraDomain = target.SwitchToJiraDomain;
                    }
                }
                ImGui::EndMenu();
            } else if (!hasViews) {
                if (ImGui::MenuItem(target.Label.c_str())) {
                    ArmPaneAdd(d, pane.id);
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

// Drops the tracker's answer to the box's last apply and stops waiting for it: an edit, Esc, Clear, a view switch or
// another change of the view's query make it describe a query that is no longer there.
void ClearGridSearchRejection(GridPane& pane) {
    pane.gridSearchRejection = TrackerParseExplain::ParseMessage();
    pane.gridSearchRejectWatch.Armed = false;
    pane.gridSearchRejectWatch.Refused = false;
}

// The box was emptied by Clear or Esc: the answer to its last apply goes with the text, and so does the query that
// apply put on the view, unless something else has replaced or saved it since. The view is re-run after the pane
// loop, like the Enter that applied it.
void NoteGridSearchCleared(UiDrawSession& d, GridPane& pane) {
    ClearGridSearchRejection(pane);
    if (GridSearchClearRevertsQuery(d, pane)) {
        d.paneDeferredActionPaneId = pane.id;
        d.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::GridSearchRevert;
        d.paneDeferredWaitFrames = 0;
    }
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
// another tracker's answer). A view switch drops a pending or shown answer: it was about another view's query. So
// does any other change of the view's query once the answer shows (a Discard, the Views editor, User Info's "add to
// query"), read from the chip row's memo of the pane's own view when that memo came from the loaded view, not from the
// stored bucket a pane on another tracker reads, which holds the confirmed query; a
// pending answer is left alone, because that memo catches up with an apply only when the chip row next draws. An empty
// box is no reason to drop it, because a facet chip applies from an empty box and arms this same watch; Esc, Clear and
// an edit drop the answer where they change the box.
void PollGridSearchRejectWatch(const AppController& app, GridPane& pane) {
    namespace gs = smatchet::gridsearch;
    gs::QueryRejectWatch& watch = pane.gridSearchRejectWatch;
    const bool shownForOldQuery = !watch.Armed && pane.gridSearchRejection.IsError() && pane.facetParsed &&
                                  pane.facetFromLiveView && pane.facetViewId == watch.ViewId &&
                                  pane.facetSource != watch.Query;
    if (((watch.Armed || pane.gridSearchRejection.IsError()) && watch.ViewId != pane.viewId) || shownForOldQuery) {
        ClearGridSearchRejection(pane);
        return;
    }
    if (!watch.Armed && !watch.Refused) {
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

// The box holding the caret owns the session's one suggestion state. A new owner (another pane's box, or this pane
// after it moved to another tracker instance) clears it field by field and never replaces it: a running future is
// left to finish, and its answer is dropped. The recents rows are read again for the new owner.
void ClaimGridSearchAcp(const AppController& app, UiDrawSession& d, const GridPane& pane) {
    const std::string cacheKey = app.PaneCacheBackendKey(pane.id);
    if (d.gridSearchAcpPaneId == pane.id && d.gridSearchAcpCacheKey == cacheKey) {
        return;
    }
    TrackerQueryAcp_ResetForNewOwner(d.gridSearchAcp);
    d.gridSearchAcpPaneId = pane.id;
    d.gridSearchAcpCacheKey = cacheKey;
    d.gridSearchRecentsBuild = QuerySuggestBuild();
}

// The rows an empty box lists: this tracker's recent queries, newest first. A pick replaces the whole text and
// applies it. Read when the box gains the caret, so the store is not read once a frame.
void RefillGridSearchRecents(const AppController& app, UiDrawSession& d, const GridPane& pane) {
    QuerySuggestBuild build;
    build.ReplaceStart = 0;
    build.ReplaceEnd = 0;
    const std::string scope =
        smatchet::recents::MakeScopeKey(app.PaneCacheBackendKey(pane.id), smatchet::recents::kQueryScopeFieldId);
    for (const std::string& q : smatchet::recents::SharedGet(scope)) {
        QuerySuggestion row;
        row.Label = q;
        row.Insert = q;
        row.CommitOnPick = true;
        build.Items.push_back(std::move(row));
    }
    d.gridSearchRecentsBuild = std::move(build);
}

// Esc while this box's list shows closes the list and keeps the caret and the text. The key is locked away from
// every other reader for this frame, so ImGui neither reverts the edit nor leaves the field; the lock also hides the
// press from the shell, so the list is dismissed here. With no list showing, Esc clears the box as before, and with
// it the tracker's answer to the box's last apply.
void HandleGridSearchEscape(UiDrawSession& d, GridPane& pane, bool ownsAcp) {
    JqlEditorState& acp = d.gridSearchAcp;
    const bool listShowing = ownsAcp && acp.jqlAcpPopupMax.y > acp.jqlAcpPopupMin.y;
    if (listShowing && pane.gridSearchInputId != 0 && ImGui::GetActiveID() == pane.gridSearchInputId &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##GridFilterListEsc"), ImGuiInputFlags_LockThisFrame);
        acp.jqlAcpListDismissed = true;
        acp.jqlAcpListSelected = -1;
        return;
    }
    if (SmatchetInput::ClearSearchOnEscape(pane.gridSearchInputId, pane.gridSearchBuf)) {
        NoteGridSearchCleared(d, pane);
    }
}

// Draws the suggestion list under the box when it has rows (or a pending user search in query mode), and returns
// whether it is showing. `modeNow` is the mode for the text after this frame's keystrokes: when it differs from the
// mode the rows were built for, the rows are a frame stale and nothing is drawn.
bool DrawGridSearchSuggestions(const AppController& app, UiDrawSession& d, const QuerySuggestBuild& build,
                               const QuerySuggestMeta& meta, smatchet::gridsearch::GridSearchSuggestMode built,
                               smatchet::gridsearch::GridSearchSuggestMode modeNow, TrackerQuerySuggestKind kind,
                               const ImVec2& rectMin, const ImVec2& rectSize, bool boxHot) {
    namespace gs = smatchet::gridsearch;
    JqlEditorState& acp = d.gridSearchAcp;
    // A press on the list ends the box's edit in this same frame, before the list is drawn: without this last draw no
    // row would ever see the click. The second press of a double click picks nothing more; it only keeps the caret.
    const bool pressInList = ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                             acp.jqlAcpPopupMax.y > acp.jqlAcpPopupMin.y &&
                             ImGui::IsMouseHoveringRect(acp.jqlAcpPopupMin, acp.jqlAcpPopupMax, false);
    if (pressInList && ImGui::GetMouseClickedCount(ImGuiMouseButton_Left) > 1) {
        acp.jqlAcpWantsJqlInputFocus = true;
        return false;
    }
    TrackerQueryAcp_TickPaneUserSearch(app, d.gridSearchAcpCacheKey, acp, meta, kind);
    if ((!boxHot && !pressInList) || acp.jqlAcpListDismissed || built != modeNow ||
        modeNow == gs::GridSearchSuggestMode::Off) {
        return false;
    }
    std::vector<QuerySuggestion> merged = build.Items;
    const bool query = modeNow == gs::GridSearchSuggestMode::Query;
    if (query) {
        for (const QuerySuggestion& a : acp.jqlAcpAsyncUserItems) {
            const bool seen = std::any_of(merged.begin(), merged.end(),
                                          [&a](const QuerySuggestion& s) { return s.Insert == a.Insert; });
            if (!seen) {
                merged.push_back(a);
            }
        }
    }
    const bool waitingUser = query && meta.UserValueToken && meta.UserSearchPrefix.size() >= 2 &&
                             acp.jqlAcpUserSearchFireAt > 0.0 && ImGui::GetTime() < acp.jqlAcpUserSearchFireAt;
    const bool footer = query && (waitingUser || acp.jqlAcpUserSearchPaused ||
                                  (!acp.jqlAcpAsyncUserError.empty() && meta.UserValueToken));
    if (merged.empty() && !footer) {
        return false;
    }
    TrackerQueryAcpPopupOptions popup;
    popup.kind = kind;
    popup.hoverSelects = false; // a bare Enter keeps the box's own route; only Down picks a row for Enter
    if (!query) {
        popup.header = SmatchetLocalization::T("gridsearch.recent_queries", "Recent queries");
    }
    TrackerQueryAcp_DrawPopup(acp, rectMin, rectSize, build, merged, popup);
    return acp.jqlAcpPopupMax.y > acp.jqlAcpPopupMin.y;
}

// The line under the box while the rows shown are only close matches of the typed words.
const char* GridSearchCloseMatchesText() {
    return SmatchetLocalization::T("gridsearch.close_matches",
                                   "No title has every word as typed: showing close matches");
}

// The funnel glyph before the box: the mode the text reads as, with the line's message in its tooltip.
void DrawGridSearchModeGlyph(smatchet::gridsearch::GridSearchInputKind kind,
                             const smatchet::gridsearch::GridSearchLine& line) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(GridSearchModeGlyph(kind)); // falls back to text if the FA glyph is absent
    if (ImGui::IsItemHovered()) {
        if (line.Msg.IsError()) {
            ImGui::SetTooltip("%s\n%s", GridSearchModeTooltip(kind),
                              TrackerParseExplain::DescribeParseMessage(line.Msg).c_str());
        } else if (line.Kind == smatchet::gridsearch::GridSearchLineKind::Hint) {
            ImGui::SetTooltip("%s\n%s", GridSearchModeTooltip(kind), GridSearchCloseMatchesText());
        } else {
            ImGui::SetTooltip("%s", GridSearchModeTooltip(kind));
        }
    }
    ImGui::SameLine();
}

// grid.search.focus (Ctrl+F or /) asked for the caret here, or a pick from this box's list wants it back: bring
// this pane forward and focus the box this frame. A focus request is consumed either way, but only honoured while
// no popup is open: SetWindowFocus() runs ClosePopupsOverWindow, so focusing the grid would close the bulk-edit
// dialog, an open FilterDropdown or a "Discard draft?" prompt along with its picks. A pick's request is honoured
// only by the box it came from.
void TakeGridSearchFocusRequests(UiDrawSession& d, GridPane& pane, bool ownsAcp) {
    if (ownsAcp && d.gridSearchAcp.jqlAcpWantsJqlInputFocus) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            return; // still the pick's press: the box would read a small move of the mouse as selecting its text
        }
        d.gridSearchAcp.jqlAcpWantsJqlInputFocus = false;
        ImGui::SetKeyboardFocusHere();
        return;
    }
    if (pane.gridSearchFocusFramesLeft > 0) {
        pane.gridSearchFocusFramesLeft = 0;
        if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            ImGui::SetWindowFocus();
            ImGui::SetKeyboardFocusHere();
        }
    }
}

// The search box's width on the phone: the row less every button drawn after it, so the last one ends at the screen
// edge. The Clear button is counted while there is text to clear.
float PhoneSearchBoxWidth(const TrackerConfig& cfg, const GridPane& pane) {
    const ImGuiStyle& style = ImGui::GetStyle();
    float taken = style.ItemSpacing.x + PhoneGlyphButtonSize(kPhoneSortLabel).x;
    if (smatchet::ui::NewIssueButtonShown(cfg.BackendHasBeenReachable, cfg.ReadOnlyMode)) {
        taken += style.ItemSpacing.x + ImGui::CalcTextSize(NewIssueButtonText()).x + style.FramePadding.x * 2.0f;
    }
    if (pane.gridSearchBuf[0] != '\0') {
        taken += style.ItemSpacing.x + PhoneGlyphButtonSize(kPhoneClearLabel).x;
    }
    return ImMax(ImGui::GetFontSize() * 4.0f, ImGui::GetContentRegionAvail().x - taken);
}

// The pane's ONE search input. It carries the whole input range the removed global omnibox
// used to: plain words filter the loaded rows as they are typed (GridSearchRowFilterText gates
// that on the same classification), while a bare issue key or a structured query commits on
// Enter. The Enter is only LATCHED here — drawGridPaneWindows replays it after the pane loop,
// because a query apply re-runs the view and must not fire mid-table-submit.
//
// While it holds the caret the box offers a list (GridSearchBoxPure.h SuggestModeFor): this tracker's recent
// queries when it is empty, the Jira suggestion engine when a Jira pane's text reads as a query, nothing for a title
// search. No row is highlighted until Down, and pointing at a row does not select it, so a bare Enter keeps the
// box's route; Enter and Tab accept a highlighted row only.
//
// Under the box, one line says what is wrong with the query before Enter (a blocking fault, an unknown field, a
// part a GitHub or Linear pane will ignore), what the tracker said about the last one applied from here, or that the
// rows shown are only close matches of a title search (no row held every word as typed). The line is an overlay: it
// takes no layout room and may cover the start of whatever is drawn under the box. While the list is open the line
// moves under the list.
void DrawGridSearchBox(const AppController& app, UiDrawSession& d, GridPane& pane, bool embedded) {
    namespace gs = smatchet::gridsearch;
    const gs::GridSearchBackend backend = gs::GridSearchBackendFromKey(pane.backendKey);
    const gs::GridSearchInputKind kind = gs::ClassifyGridSearchInput(pane.gridSearchBuf, backend);
    RefreshGridSearchValidation(app, pane, kind);
    PollGridSearchRejectWatch(app, pane);
    // The projection that sets the flag runs after the header, and is debounced while a sync streams: read it only
    // while the text still filters rows, so the hint never outlives a cleared box or a query typed over it.
    const bool closeMatches =
        pane.gridFilterCloseMatches && pane.gridSearchBuf[0] != '\0' && gs::AppliesAsRowFilter(kind);
    const gs::GridSearchLine line =
        gs::PickGridSearchLine(pane.gridSearchTyped, pane.gridSearchRejection, closeMatches);
    if (!embedded) {
        DrawGridSearchModeGlyph(kind, line); // on the phone its width goes to the box, which says what it searches
    }

    const bool boxWasActive = pane.gridSearchInputId != 0 && ImGui::GetActiveID() == pane.gridSearchInputId;
    if (boxWasActive) {
        ClaimGridSearchAcp(app, d, pane);
    }
    const bool ownsAcp = d.gridSearchAcpPaneId == pane.id;
    TakeGridSearchFocusRequests(d, pane, ownsAcp);
    HandleGridSearchEscape(d, pane, ownsAcp);

    // Only the box that owns the suggestion state and already held the caret builds a list, so every other pane's
    // box (and an idle owner) reads no catalog and runs no mode test on its frame. The catalog snapshot outlives the
    // box: the input callback reads it.
    const bool drivesList = ownsAcp && boxWasActive;
    const std::shared_ptr<const std::vector<TrackerField>> fields =
        drivesList && backend == gs::GridSearchBackend::Jira ? app.GetPaneAvailableFields(pane.id) : nullptr;
    static const std::vector<TrackerField> kNoFields;
    const gs::GridSearchSuggestMode mode =
        drivesList ? gs::SuggestModeFor(pane.gridSearchBuf, d.gridSearchAcp.jqlAcpLastCursor, backend, fields.get())
                   : gs::GridSearchSuggestMode::Off;
    QuerySuggestBuild build;
    QuerySuggestMeta meta;
    TrackerQueryAcpCallbackUserData cb{};
    cb.session = &d;
    cb.editor = &d.gridSearchAcp;
    cb.fields = fields ? fields.get() : &kNoFields;
    cb.users = &app.GetPaneAvailableUsers(pane.id);
    cb.suggestBuild = &build;
    cb.meta = &meta;
    cb.kind = backend == gs::GridSearchBackend::Jira ? TrackerQuerySuggestKind::JiraJql
                                                     : TrackerQuerySuggestKind::PlaneFilter;
    cb.runEngine = mode == gs::GridSearchSuggestMode::Query;
    cb.presetBuild = mode == gs::GridSearchSuggestMode::Recents ? &d.gridSearchRecentsBuild : nullptr;

    ImGui::SetNextItemWidth(embedded ? PhoneSearchBoxWidth(d.cfg, pane) : 260.0f);
    SmatchetInput::TextOptions opts;
    // The placeholder distinguishes this ISSUE-search box from the command-search entry points (menu-bar box /
    // Ctrl+Shift+P palette), shows a query, and names the key that jumps here. The ##GridFilter id is unchanged: it
    // is the grid-rendered probe several UI tests key on.
    const std::string hint = smatchet::ui::KeyNamedText(SmatchetLocalization::T(
        "gridsearch.hint_keys", "Search issues: key, query (status = Done), or title text (Ctrl+F)"));
    opts.hint = hint.c_str();
    if (ownsAcp) {
        // Only the owner's box drives the shared state; another pane's box gets it once it holds the caret.
        opts.flags = ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_CallbackHistory;
        opts.callback = &TrackerQueryAcp_InputTextCallback;
        opts.callbackUserData = &cb;
    }
    const SmatchetInput::TextResult r =
        SmatchetInput::TextBuf("##GridFilter", pane.gridSearchBuf, sizeof(pane.gridSearchBuf), opts);
    pane.gridSearchInputId = ImGui::GetItemID();
    // The list follows the caret: a box that only keeps nav focus after Esc or Enter shows none, and its next
    // activation starts with the list undismissed.
    const bool boxHot = ImGui::IsItemActive();
    const ImVec2 rectMin = ImGui::GetItemRectMin();
    const ImVec2 rectMax = ImGui::GetItemRectMax();
    if (ImGui::IsItemActivated()) {
        ClaimGridSearchAcp(app, d, pane);
        RefillGridSearchRecents(app, d, pane);
        d.gridSearchAcp.jqlAcpListSelected = -1; // a new caret starts with no row highlighted
        // The list rect of the last time this box drove it is stale; Esc reads it before the list draws again.
        d.gridSearchAcp.jqlAcpPopupMin = ImVec2(0, 0);
        d.gridSearchAcp.jqlAcpPopupMax = ImVec2(0, 0);
    }
    if (r.edited) {
        ClearGridSearchRejection(pane); // the answer was about the text that was there
    }
    // Enter on a highlighted row picks it; only an Enter the shell passed on applies the box.
    bool commit = false;
    if (ownsAcp) {
        commit = d.gridSearchAcp.jqlWantsApplyFromEnter;
        d.gridSearchAcp.jqlWantsApplyFromEnter = false;
        if (!boxHot) {
            d.gridSearchAcp.jqlAcpListDismissed = false;
        }
    } else {
        commit = r.enterCommitted;
    }
    if (commit) {
        d.paneDeferredActionPaneId = pane.id;
        d.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::GridSearchCommit;
        d.paneDeferredWaitFrames = 0;
        d.paneDeferredSearchText.assign(pane.gridSearchBuf);
    }

    bool listShowing = false;
    if (drivesList) {
        const gs::GridSearchSuggestMode modeNow =
            gs::SuggestModeFor(pane.gridSearchBuf, d.gridSearchAcp.jqlAcpLastCursor, backend, fields.get());
        listShowing = DrawGridSearchSuggestions(app, d, build, meta, mode, modeNow, cb.kind, rectMin,
                                                ImVec2(rectMax.x - rectMin.x, rectMax.y - rectMin.y), boxHot);
    }
    const JqlEditorState& acp = d.gridSearchAcp;
    const ImVec2 lineMin = listShowing ? acp.jqlAcpPopupMin : rectMin;
    const ImVec2 lineMax = listShowing ? acp.jqlAcpPopupMax : rectMax;
    if (line.Msg.IsError()) {
        smatchet::ui::DrawInlineParseErrorBelowRect(line.Msg, lineMin, lineMax);
    } else if (line.Kind == gs::GridSearchLineKind::Hint) {
        smatchet::ui::DrawInlineParseHintBelowRect(GridSearchCloseMatchesText(), lineMin, lineMax);
    }
    if (pane.gridSearchBuf[0] != '\0') {
        ImGui::SameLine();
        const bool clearClicked =
            embedded ? ImGui::Button(kPhoneClearLabel, PhoneGlyphButtonSize(kPhoneClearLabel)) : ImGui::Button("Clear");
        if (clearClicked) {
            pane.gridSearchBuf[0] = '\0';
            NoteGridSearchCleared(d, pane);
        }
        if (ImGui::IsItemHovered()) {
            const char* const tip = GridSearchClearRevertsQuery(d, pane)
                                        ? SmatchetLocalization::T("gridsearch.clear_tip_revert",
                                                                  "Empty the box and go back to the view's saved "
                                                                  "query (Esc in the box)")
                                        : SmatchetLocalization::T("gridsearch.clear_tip", "Empty the box (Esc in it)");
            ImGui::SetTooltip("%s", smatchet::ui::KeyNamedText(tip).c_str());
        }
    }
}

// The header's Refresh and New Issue buttons. Each hover text ends in the keys of its command, read live so a
// rebind shows at once.
bool DrawRefreshViewButton(const std::vector<Keybinding>& bindings) {
    const bool clicked = SmatchetIconButton(ICON_FA_ARROWS_ROTATE, "Refresh View", nullptr);
    if (ImGui::IsItemHovered()) {
        std::string tip = smatchet::ui::ForKeyboard(
            SmatchetLocalization::TranslateSource(
                "Re-run this view's query and refresh the grid. Only issues that changed are downloaded; Shift+click "
                "re-downloads everything."),
            SmatchetLocalization::T(
                "grid.refresh_tip_no_keys",
                "Re-run this view's query and refresh the grid. Only issues that changed are downloaded."));
        tip = smatchet::ui::WithKeyLine(
            tip, "Keys: ", smatchet::ui::ShownKeys(BoundHotkeyDisplayAll(bindings, "view.refresh_active", "{}")));
        tip = smatchet::ui::WithKeyLine(
            tip, "Download everything: ",
            smatchet::ui::ShownKeys(BoundHotkeyDisplayAll(bindings, "view.refresh_active", "{\"full\":true}")));
        ImGui::SetTooltip("%s", tip.c_str());
    }
    return clicked;
}

bool DrawNewIssueButton(const std::vector<Keybinding>& bindings) {
    const bool clicked = SmatchetIconButton(ICON_FA_PEN_TO_SQUARE, "+ New Issue", nullptr);
    if (ImGui::IsItemHovered()) {
        const std::string tip = smatchet::ui::WithKeyLine(
            SmatchetLocalization::TranslateSource("Create a new issue draft and scroll grid to bottom"),
            "Keys: ", smatchet::ui::ShownKeys(BoundHotkeyDisplayAll(bindings, "issue.new_draft", "{}")));
        ImGui::SetTooltip("%s", tip.c_str());
    }
    return clicked;
}

// The view selector. The phone has the view tabs above the list instead.
void DrawHeaderViewSelector(AppController& app, UiDrawSession& d, const GridPane& pane,
                            ViewDefinition*& activeViewForGrid, Views& viewState) {
    // Header view-identity text (Slice 4 fallback-leak fix): for a non-owned pane,
    // activeViewForGrid is the FOCUSED view standing in as a render fallback (cross-backend
    // unfocused pane whose own bucket isn't loaded). Showing its Name leaked the focused
    // view's identity into the wrong pane's header. Strict-Id ownership (same discipline as
    // the columns/widths/sort gates): when not the pane's own, show the pane's OWN persisted
    // view name (pane.title) and never highlight a focused-bucket view as this pane's.
    const bool headerViewIsPanesOwn = PaneOwnsView(pane, activeViewForGrid);
    const char* headerViewLabel = headerViewIsPanesOwn
                                      ? activeViewForGrid->Name.c_str()
                                      : (!pane.title.empty() ? pane.title.c_str() : "(no active view)");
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
        // The view the pane already shows: picking it is no switch, and must not drop an unsaved query.
        const bool samePick = headerViewIsPanesOwn && activeViewForGrid->Id == ev.Id;
        // `items` points into the store Activate may change: nothing reads it past this line.
        if (ev.Kind == smatchet::dropdown::EventKind::Picked && !samePick && viewState.Find(ev.Id) != nullptr) {
            SmatchetViewsDashboardUiDetail::DropUnsavedQuery(app, d, viewState);
            viewState.Activate(ev.Id);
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
}

// Sort By button and its popup.
void DrawHeaderSortBy(UiDrawSession& d, GridPane& pane, ViewDefinition* activeViewForGrid,
                      const std::vector<TicketGridColumn>& columns, bool embedded) {
    ImGui::SameLine(0, embedded ? -1.0f : 30.0f);
    const bool sortClicked = embedded ? ImGui::Button(kPhoneSortLabel, PhoneGlyphButtonSize(kPhoneSortLabel))
                                      : ImGui::Button("Sort By \xE2\x86\x95");
    if (embedded && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("grid.sort_by.tooltip", "Sort by"));
    }
    // grid.sort.edit opens the same popup, under the button rather than at the pointer.
    const bool sortRequested = GridKeyRequestLive(pane.sortPopupRequestFrame, ImGui::GetFrameCount());
    if (sortRequested) {
        pane.sortPopupRequestFrame = -1;
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y));
    }
    if (sortClicked || sortRequested) {
        ImGui::OpenPopup("SortByPopup");
    }
    if (sortRequested) {
        // Opened from the keyboard: show the cursor, so Enter acts on the row or button that has it.
        ImGui::SetNavCursorVisible(true);
    }
    if (ImGui::BeginPopup("SortByPopup")) {
        DrawSortByPopupBody(d, activeViewForGrid, columns);
        ImGui::EndPopup();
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
    if (!embedded) {
        ImGui::Separator();
    }
    // "+" (new grid pane) sits immediately left of the view selector; its backend
    // picker caret rides along when the picker has ≥2 rows. Suppressed on the
    // embedded (mobile) draw: mobile is single-pane and its shell never runs
    // ApplyPaneAddAndCloseRequests, so a click would latch a paneAddRequest that only
    // a later desktop frame could (stale) apply.
    if (!embedded) {
        DrawNewPaneMenu(d, pane, viewState.GetDiskBackends());
        ImGui::SameLine();
    }
    if (!embedded) {
        DrawHeaderViewSelector(app, d, pane, activeViewForGrid, viewState);
    }

    // Refresh View — re-runs the active view's query and refreshes the grid.
    // Sort/layout edits surface in the unsaved-layout strip below this toolbar; no
    // separate green "Save View" chip is needed.
    if (activeViewForGrid) {
        if (!embedded) {
            ImGui::SameLine();
        }
        if (DrawRefreshViewButton(d.cfg.Keybindings.Bindings)) {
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
    if (!embedded || activeViewForGrid != nullptr) {
        ImGui::SameLine(0, embedded ? -1.0f : 30.0f);
    }
    DrawGridSearchBox(app, d, pane, embedded);

    if (activeViewForGrid) {
        DrawHeaderSortBy(d, pane, activeViewForGrid, columns, embedded);
    }
}

// Resolve the tracker connectivity chip label/color/tip from banner + connectivity state.
void ResolveTrackerChip(AppController& app, const TrackerConnectivityBannerForUi& trackerBanner,
                        GridHeaderRightChips& c) {
    c.trackerTrouble = true;
    if (trackerBanner.Kind == TrackerConnectivityBannerForUi::Level::Error) {
        c.trLabel = "● TRACKER ERROR";
        c.trColor = ImVec4(1.0f, 0.35f, 0.35f, 1.0f);
        c.trTip = trackerBanner.Message;
    } else if (trackerBanner.Kind == TrackerConnectivityBannerForUi::Level::Warning) {
        c.trLabel = trackerBanner.WarningChipLabel(app.GetLastTrackerConnectivityState() ==
                                                   AppController::TrackerConnectivityState::ReachableAuthOrConfigError);
        c.trColor = ImVec4(1.0f, 0.82f, 0.22f, 1.0f);
        c.trTip = trackerBanner.Message;
    } else {
        const AppController::TrackerConnectivityState connSt = app.GetLastTrackerConnectivityState();
        switch (connSt) {
        case AppController::TrackerConnectivityState::Unknown:
            c.trLabel = "● TRACKER …";
            c.trColor = ImVec4(0.55f, 0.58f, 0.62f, 1.0f);
            c.trTip = "Checking tracker reachability.";
            c.trackerTrouble = false;
            break;
        case AppController::TrackerConnectivityState::AuthenticatedReachable:
            c.trLabel = "● TRACKER OK";
            c.trColor = ImVec4(0.2f, 0.82f, 0.38f, 1.0f);
            c.trTip = "Live tracker connection.";
            c.trackerTrouble = false;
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
                const std::string tw = app.GetLastTicketSyncWarning();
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
    FollowNewIssueRowPane(app, d); // the row may not have been drawn since its pane closed
    if (TellNewIssueRowIsBusy(app, d)) {
        return;
    }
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
        smatchet::newissue::ClearDraftEditBuffers(d.newIssueDraftEditBufs);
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
                          const std::vector<CachedTicket>& tickets, std::chrono::steady_clock::time_point nowChip,
                          const GridHeaderRightChips& c) {
    const bool showNewIssue = smatchet::ui::NewIssueButtonShown(d.cfg.BackendHasBeenReachable, d.cfg.ReadOnlyMode);
    const float totalRightW = AccumulateRightWidth(c, /*readOnlyMode=*/!showNewIssue);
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
                ImGui::SetTooltip("MCP server is disabled. Enable it under Preferences → Connections → MCP server.");
            }
        }
    }
#else
    (void)nowChip;
#endif

    if (showNewIssue) {
        if (c.showTrackerChip || c.showReadOnlyChip || c.showMcpHeaderChip) {
            ImGui::SameLine(0.0f, c.between);
        }
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.88f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.58f, 0.98f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.08f, 0.38f, 0.78f, 1.0f));
        // Icon-only "compose new issue" button (FA pen-to-square). Falls back to the
        // "+ New Issue" text label when the FA font is missing and keeps the hover
        // tooltip in both paths (Pillar 4 — never a naked unlabelled glyph).
        if (DrawNewIssueButton(d.cfg.Keybindings.Bindings)) {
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

// The chip row's view of the app (SmatchetGridUiSupport.h): forwards each read to AppController.
class AppFacetPaneSource final : public GridFacetPaneSource {
  public:
    AppFacetPaneSource(const AppController& app, const Views& views) : app_(app), views_(views) {}
    const ViewDefinition* StoredView(const GridPane& pane) const override {
        return views_.FindInBucket(pane.backendKey, pane.viewId);
    }
    const std::vector<TrackerUser>& Roster(const std::string& paneId) const override {
        return app_.GetPaneAvailableUsers(paneId);
    }
    std::shared_ptr<const std::vector<TrackerField>> Catalog(const std::string& paneId) const override {
        return app_.GetPaneAvailableFields(paneId);
    }
    std::string CacheBackendKey(const std::string& paneId) const override { return app_.PaneCacheBackendKey(paneId); }
    bool TrackerOffline() const override { return app_.IsTrackerOffline(); }

  private:
    const AppController& app_;
    const Views& views_;
};

// The phone's filter row: tracker trouble and read-only first, then the facet chips. One line that scrolls sideways
// under the finger, so chips past the screen edge can be reached.
void DrawPhoneFilterRow(AppController& app, UiDrawSession& d, const Views& viewState,
                        const ViewDefinition* activeViewForGrid, const GridHeaderRightChips& c) {
    if (ImGui::BeginChild("##PhoneFilterRow", ImVec2(0.0f, ImGui::GetFrameHeight()), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollbar)) {
        ImGui::AlignTextToFramePadding();
        // "OK" is no news, and for its ten seconds it would push the filters out of a phone's width.
        if (c.showTrackerChip && c.trackerTrouble) {
            ImGui::TextColored(LerpTowardBackground(c.trColor, c.headerBgCol, c.trackerChipFade01), "%s", c.trLabel);
            if (!c.trTip.empty() && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", c.trTip.c_str());
            }
            ImGui::SameLine();
        }
        if (c.showReadOnlyChip) {
            ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().WarningText, "%s", c.readOnlyLabel);
            ImGui::SameLine();
        }
        DrawGridFacetChips(AppFacetPaneSource(app, viewState), d, d.pane(), activeViewForGrid);
    }
    ImGui::EndChild();
}

} // namespace

void DrawGridHeaderToolbar(AppController& app, UiDrawSession& d, ViewDefinition*& activeViewForGrid,
                           const std::vector<TicketGridColumn>& columns, const std::vector<CachedTicket>& tickets,
                           Views& viewState, const TrackerConnectivityBannerForUi& trackerBanner, bool embedded) {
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
    chips.btnW = ImGui::CalcTextSize(NewIssueButtonText()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    chips.between = ImGui::GetStyle().ItemSpacing.x * 2.5f;

    if (embedded) {
        // The phone's toolbar has room for its buttons only; a problem worth a chip leads the filter row below.
        GridHeaderRightChips buttonOnly = chips;
        buttonOnly.showTrackerChip = buttonOnly.showReadOnlyChip = buttonOnly.showMcpHeaderChip = false;
        DrawHeaderRightChips(app, d, activeViewForGrid, tickets, nowChip, buttonOnly);
        DrawPhoneFilterRow(app, d, viewState, activeViewForGrid, chips);
        return;
    }
    DrawHeaderRightChips(app, d, activeViewForGrid, tickets, nowChip, chips);

    // The facet chips are their own row, so the toolbar above keeps its layout; the line under the search box is an
    // overlay and may cover the row's start while it shows.
    DrawGridFacetChips(AppFacetPaneSource(app, viewState), d, d.pane(), activeViewForGrid);

    ImGui::Separator();
}
