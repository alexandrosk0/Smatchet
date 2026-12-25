#include "SmatchetViewsDashboardUi_detail.h"
#include "SmatchetJqlProjectPill_detail.h"

#include "AppController.h"
#include "Config/KeybindingsConfig.h" // BoundHotkeyDisplay
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "ITrackerBackend.h"
#include "JqlProjectScope.h"
#include "PlaneProjectScope.h"
#include "FieldCatalogCache.h"
#include "FilterDropdown.h"
#include "RecentSelections.h"
#include "SmatchetAutocompleteUi.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "Views.h"

#include "Ui/GestureKeys.h"
#include "Ui/TouchInputRouter.h"
#include "imgui.h"
#include "imgui_internal.h" // MarkItemEdited
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace SmatchetViewsDashboardUiDetail {

bool QuerySnapshotIsOf(const UiDrawSession& d, const ViewDefinition* view) {
    return view != nullptr && d.viewsHasOriginalSnapshot && d.viewsOriginalSnapshot.Id == view->Id &&
           d.viewsOriginalSnapshotBackendKey == ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
}

bool DropUnsavedQuery(UiDrawSession& d, Views& views) {
    const bool dropped =
        d.viewsDirty && d.viewsHasOriginalSnapshot &&
        views.RestoreQuery(d.viewsOriginalSnapshotBackendKey, d.viewsOriginalSnapshot.Id, d.viewsOriginalSnapshot.Jql);
    d.viewsDirty = false;
    d.viewsHasOriginalSnapshot = false;
    return dropped;
}

bool SaveViewsKeepingConfirmedQuery(UiDrawSession& d, Views& views) {
    if (!d.viewsDirty) {
        views.Save();
        return true;
    }
    // An unconfirmed query edit sits in the same live ViewDefinition that Save() serializes whole,
    // so write the view with the query the strip would restore on Discard, then put the live one
    // back. Save() copies the store before returning; nothing keeps the swapped value.
    ViewDefinition* active = views.GetActiveViewMutable();
    if (!QuerySnapshotIsOf(d, active)) {
        return false;
    }
    std::string liveJql = active->Jql;
    active->Jql = d.viewsOriginalSnapshot.Jql;
    views.Save();
    active->Jql = std::move(liveJql);
    return true;
}

void KeepUnsavedQueryOutOfFile(UiDrawSession& d, Views& views) {
    if (d.viewsDirty) {
        SaveViewsKeepingConfirmedQuery(d, views);
    }
}

void NotifyUnsavedQueryDropped() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("toast.search", "Search"),
        SmatchetLocalization::T("grid.query.dropped", "The unsaved query was dropped. The view shows its saved query."),
        ToastType::Info);
}

bool SwitchToView(UiDrawSession& d, Views& views, const std::string& id) {
    if (views.Find(id) == nullptr) {
        return false;
    }
    if (DropUnsavedQuery(d, views)) {
        NotifyUnsavedQueryDropped();
    }
    return views.Activate(id);
}

void FlagSortSpecsOfView(UiDrawSession& d, const ViewDefinition& view) {
    const std::string backendKey = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    for (GridPane& pane : d.gridPanes) {
        if (pane.viewId == view.Id && pane.backendKey == backendKey) {
            pane.forceApplySortSpecs = true;
        }
    }
}

// Capture the active view state on first access to enable detecting user changes.
void SnapshotActiveViewIfNeeded(UiDrawSession& d, const ViewDefinition& view) {
    if (QuerySnapshotIsOf(d, &view)) {
        return;
    }
    d.viewsOriginalSnapshot = view;
    d.viewsOriginalSnapshotBackendKey = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    d.viewsHasOriginalSnapshot = true;
}

// Persist the current view's JQL query to history and trigger a backend sync with deferred config write.
// The configuration is persisted through the coalescing config-save worker to avoid blocking the UI thread.
void SyncWithCurrentView(AppController& app, UiDrawSession& d, const ViewsStore& store, bool pushHistory) {
    // Pillar 2 (#2145): `ConfigManager::Save` funnels into `WriteConfigJson` (io mutex +
    // ScopedFileLock + atomic whole-file replace). This helper sits on the view/sync path and ran
    // that write inline on the frame thread every time a view was synced — the repeating half of
    // the #2026 violation pair that was missed there. Route it through the coalescing config-save
    // worker (started/stopped by AppController, so nothing outlives it). `d.cfg` is already
    // up to date in memory and `SyncWithBackend` reads it by pointer, so the sync below and every
    // downstream fetcher see exactly the same values as before; only the disk write is deferred.
    smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    if (pushHistory) {
        d.navHistory.Push(NavigationEntry{d.cfg.JqlQuery});
    }
    app.SyncWithBackend(&d.cfg, &store);
}

bool DrawHorizontalSplitter(const char* id, float* widthLeft, float minLeft, float maxLeft) {
    if (!widthLeft) {
        return false;
    }
    ImGui::InvisibleButton(id, ImVec2(6.0f, -FLT_MIN));
    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    if (ImGui::IsItemActive() && ImGui::GetIO().MouseDelta.x != 0.0f) {
        *widthLeft = (std::max)(minLeft, (std::min)(maxLeft, *widthLeft + ImGui::GetIO().MouseDelta.x));
        // An invisible button never counts as edited by itself, so the release would go unreported.
        ImGui::MarkItemEdited(ImGui::GetItemID());
    }
    const bool finished = ImGui::IsItemDeactivatedAfterEdit();
    ImVec2 pMin = ImGui::GetItemRectMin();
    ImVec2 pMax = ImGui::GetItemRectMax();
    pMin.x += 2.0f;
    pMax.x -= 2.0f;
    ImGui::GetWindowDrawList()->AddRectFilled(pMin, pMax, ImGui::GetColorU32(ImGuiCol_Separator));
    return finished;
}

void DrawDragHandle(const char* id, int rowIndex, const char* payloadType) {
    // Render the handle as a small invisible button so it has its own hit rect
    // (separate from the row body). The visual is six dots drawn manually.
    ImGui::PushID(id);
    const float handleWidth = ImGui::GetFontSize() * 0.75f;
    const float handleHeight = ImGui::GetFrameHeight();
    ImVec2 cursor = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##handle", ImVec2(handleWidth, handleHeight));
    smatchet::ui::touch::MarkLastItemAsTouchDragSurface(); // finger drag moves the row, not the list
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    // keyboard-equivalent: ui.list.move_up, ui.list.move_down
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
        ImGui::SetDragDropPayload(payloadType, &rowIndex, sizeof(int));
        ImGui::TextDisabled("Move row %d", rowIndex);
        ImGui::EndDragDropSource();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 col = ImGui::GetColorU32(hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    const float cx = cursor.x + handleWidth * 0.5f;
    const float cy0 = cursor.y + handleHeight * 0.25f;
    const float cy1 = cursor.y + handleHeight * 0.50f;
    const float cy2 = cursor.y + handleHeight * 0.75f;
    const float r = 1.5f;
    const float dx = 2.5f;
    dl->AddCircleFilled(ImVec2(cx - dx, cy0), r, col);
    dl->AddCircleFilled(ImVec2(cx + dx, cy0), r, col);
    dl->AddCircleFilled(ImVec2(cx - dx, cy1), r, col);
    dl->AddCircleFilled(ImVec2(cx + dx, cy1), r, col);
    dl->AddCircleFilled(ImVec2(cx - dx, cy2), r, col);
    dl->AddCircleFilled(ImVec2(cx + dx, cy2), r, col);
    ImGui::PopID();
    ImGui::SameLine();
}

std::string ColumnOrderHint(const std::vector<Keybinding>& bindings) {
    const std::string up = BoundHotkeyDisplay(bindings, "ui.list.move_up");
    const std::string down = BoundHotkeyDisplay(bindings, "ui.list.move_down");
    if (up.empty() || down.empty()) {
        return SmatchetLocalization::T("views.columns.drag_hint", "— drag the handle");
    }
    return SmatchetLocalization::Format("views.columns.drag_or_keys_hint",
                                        "— drag the handle, or select a row and press %s / %s", up.c_str(),
                                        down.c_str());
}

bool HandleRowReorder(int rowIndex, std::vector<std::string>& order, int* keyboardFocusRow, const char* payloadType) {
    bool mutated = false;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(payloadType)) {
            if (payload->DataSize == static_cast<int>(sizeof(int))) {
                int src = *static_cast<const int*>(payload->Data);
                if (src >= 0 && src < static_cast<int>(order.size()) && rowIndex >= 0 &&
                    rowIndex < static_cast<int>(order.size()) && src != rowIndex) {
                    std::string moved = order[static_cast<size_t>(src)];
                    order.erase(order.begin() + src);
                    int dst = rowIndex;
                    if (src < dst) {
                        --dst; // adjust for erase
                    }
                    order.insert(order.begin() + dst, std::move(moved));
                    if (keyboardFocusRow) {
                        *keyboardFocusRow = dst;
                    }
                    mutated = true;
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    // Keyboard reorder: ui.list.move_up / ui.list.move_down on the row whose index matches `keyboardFocusRow`. The test
    // is window-level focus, not IsItemFocused: after a swap the row at this index is another widget, so an item test
    // would fail on every press after the first. A request is taken by the first row that asks, so a row moved down,
    // which is drawn again later in this same frame, does not move twice.
    if (!keyboardFocusRow || *keyboardFocusRow != rowIndex) {
        return mutated;
    }
    const int count = static_cast<int>(order.size());
    int target = rowIndex;
    if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::ListMoveUp)) {
        target = rowIndex - 1;
    } else if (smatchet::ui::TakeGestureKeyForCurrentWindow(smatchet::ui::GestureKey::ListMoveDown)) {
        target = rowIndex + 1;
    }
    if (target != rowIndex && target >= 0 && target < count && rowIndex >= 0 && rowIndex < count) {
        std::swap(order[static_cast<size_t>(rowIndex)], order[static_cast<size_t>(target)]);
        *keyboardFocusRow = target;
        mutated = true;
    }
    return mutated;
}

void TickDragDropAutoScroll() {
    // Nudge ScrollY when a drag-drop payload is in flight and the mouse is hovering
    // near the top or bottom edge of the current (scrollable) window. Public-API only
    // so it works inside any BeginChild block. Call once per frame near the end of
    // the scrollable region (before EndChild).
    // Stable-API check: GetDragDropPayload returns non-null whenever a payload is in
    // flight (it does NOT require being inside a BeginDragDropTarget block, unlike
    // AcceptDragDropPayload). IsDragDropActive() is imgui_internal-only.
    if (ImGui::GetDragDropPayload() == nullptr) {
        return;
    }
    const ImVec2 windowPos = ImGui::GetWindowPos();
    const ImVec2 windowSize = ImGui::GetWindowSize();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (mouse.x < windowPos.x || mouse.x > windowPos.x + windowSize.x || mouse.y < windowPos.y ||
        mouse.y > windowPos.y + windowSize.y) {
        return;
    }
    constexpr float kEdgeBand = 32.0f;
    constexpr float kMaxSpeed = 18.0f;
    const float topEdge = windowPos.y;
    const float bottomEdge = windowPos.y + windowSize.y;
    float delta = 0.0f;
    if (mouse.y < topEdge + kEdgeBand) {
        const float t = (topEdge + kEdgeBand - mouse.y) / kEdgeBand;
        delta = -kMaxSpeed * t;
    } else if (mouse.y > bottomEdge - kEdgeBand) {
        const float t = (mouse.y - (bottomEdge - kEdgeBand)) / kEdgeBand;
        delta = kMaxSpeed * t;
    }
    if (delta != 0.0f) {
        const float maxY = ImGui::GetScrollMaxY();
        const float newY = (std::max)(0.0f, (std::min)(maxY, ImGui::GetScrollY() + delta));
        ImGui::SetScrollY(newY);
    }
}

namespace {
// Project pill: clickable label under the query bar whose popup clamps the active view to
// a single project. Jira uses JQL `project = …`; Plane stores `project_id` in structured JSON.
void DrawJqlProjectPill(AppController& app, UiDrawSession& d) {
    const std::string currentJql(d.viewJqlEditor.buf);
    const ITrackerBackend* backend = app.GetTrackerBackend();
    const bool isPlane = smatchet::tracker::IsPlaneBackendType(d.cfg.TrackerType);
    const FieldCatalogCache::FieldCatalogIndexIdentity cacheIndex =
        FieldCatalogCache::BuildFieldCatalogIndexIdentity(d.cfg);
    const std::string& backendKind = cacheIndex.backend;
    const std::string& endpoint = cacheIndex.endpoint;
    const bool pillScopesQuery = isPlane || SmatchetJqlProjectPill::detail::PillOffersRecentProjects(backendKind);
    const std::string scopeProj = backend ? backend->Connectivity().ExtractProjectFromQuery(currentJql) : std::string();
    const bool single = !scopeProj.empty();
    const char* pillLabel = nullptr;
    std::string pillBuf;
    if (single) {
        // The loc fmt is "Project: %s"; one snprintf per frame is fine — this is header chrome,
        // not per-row hot path.
        const char* fmt = SmatchetLocalization::T("view.projectPill.single", "Project: %s");
        char tmp[128];
        std::snprintf(tmp, sizeof(tmp), fmt, scopeProj.c_str());
        pillBuf = tmp;
        pillLabel = pillBuf.c_str();
    } else {
        pillLabel = SmatchetLocalization::T("view.projectPill.multi", "Project: multi");
    }
    ImGui::PushStyleColor(ImGuiCol_Button,
                          single ? ImVec4(0.18f, 0.40f, 0.66f, 0.65f) : ImVec4(0.50f, 0.42f, 0.18f, 0.65f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          single ? ImVec4(0.24f, 0.50f, 0.78f, 0.85f) : ImVec4(0.62f, 0.52f, 0.22f, 0.85f));
    if (ImGui::SmallButton(pillLabel)) {
        ImGui::OpenPopup("##ProjectPillPopup");
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T(
                                    single ? "view.projectPill.tooltip.single" : "view.projectPill.tooltip.multi",
                                    single ? "Active view is scoped to a single project. Click to switch project."
                                           : "Active view spans multiple projects. Click to pick a single project."));
    }
    // Pillar 2 (#767): snapshot the cached-project list on the popup open-edge instead of
    // re-reading disk every frame the popup is open. The popup's live open-state drives the
    // helper, which refreshes the shared UiDrawSession snapshot only on the closed→open edge.
    RefreshCachedProjectsSnapshotOnOpen(d, ImGui::IsPopupOpen("##ProjectPillPopup"), d.projectPillPopupWasOpen);
    if (ImGui::BeginPopup("##ProjectPillPopup")) {
        // The shared dropdown body: filter, the last picked projects (the pickers' "project" scope for
        // this tracker instance), then every project whose field catalog is saved on this machine.
        std::vector<smatchet::dropdown::Item> items;
        if (pillScopesQuery) {
            for (const auto& e : d.cachedProjectsSnapshot) {
                if (!SmatchetJqlProjectPill::detail::EntryPassesPillFilter(e, backendKind, endpoint)) {
                    continue;
                }
                smatchet::dropdown::Item item;
                item.Id = e.projectKey.c_str();
                item.Label = e.projectKey.c_str();
                item.Checked = e.projectKey == scopeProj;
                items.push_back(item);
            }
        }
        const std::string recentsScope = smatchet::recents::MakeScopeKey(app.FocusedCacheBackendKey(), "project");
        smatchet::dropdown::Options options = smatchet::dropdown::SingleSelect(recentsScope);
        options.RecentsMinOptions = -1; // always: the last picks are the point, however short the list
        options.EmptyText = SmatchetLocalization::T("view.projectPill.empty", "(no cached projects)");
        const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, options);
        if (ev.Kind == smatchet::dropdown::EventKind::Picked && !ev.Id.empty()) {
            const std::string newJql = isPlane ? PlaneProjectScope::SetProjectInQuery(currentJql, ev.Id)
                                               : JqlProjectScope::SetProjectClause(currentJql, ev.Id);
            CopyStringToBuffer(d.viewJqlEditor.buf, newJql);
            // Only ever reached from the dashboard's Filter tab (drawProjectPill is
            // hard-bound to it) — its own before/after buffer diff picks up this mutation
            // and writes d.viewDraft.Jql; no flag to set here (column-view-save-
            // simplification).
        }
        ImGui::EndPopup();
    }
}

// The rows an empty Views editor lists: the recent queries of the focused pane's tracker, newest first. A row fills
// the editor (the buffer is empty, so the insert spans nothing) and does not apply.
void RefillViewQueryRecents(const AppController& app, UiDrawSession& d) {
    QuerySuggestBuild build;
    build.ReplaceStart = 0;
    build.ReplaceEnd = 0;
    const std::string scope =
        smatchet::recents::MakeScopeKey(app.FocusedCacheBackendKey(), smatchet::recents::kQueryScopeFieldId);
    for (const std::string& q : smatchet::recents::SharedGet(scope)) {
        QuerySuggestion row;
        row.Label = q;
        row.Insert = q;
        build.Items.push_back(std::move(row));
    }
    d.viewJqlRecentsBuild = std::move(build);
}

} // namespace

void DrawJqlQueryEditorEmbedded(AppController& app, UiDrawSession& d, JqlEditorState& st, bool drawProjectPill,
                                const char* hint) {
    // Lightweight variant of DrawJqlQueryEditor — used when the surrounding tab
    // already provides the label / open-in-browser chrome. Reuses the same
    // autocomplete machinery (TrackerQueryAcp_*) and the JqlEditorState buffer so the
    // legacy flow and modern flow stay in lock-step.
    QuerySuggestBuild jqlSuggestBuild;
    QuerySuggestMeta jqlMeta;
    TrackerQueryAcpCallbackUserData jqlCb{};
    jqlCb.session = &d;
    jqlCb.editor = &st;
    // jqlCb outlives this statement (the input-text callback reads it), so hold the catalog snapshot here.
    const std::shared_ptr<const std::vector<TrackerField>> fieldsSnapshot = app.GetAvailableFields();
    jqlCb.fields = fieldsSnapshot.get();
    jqlCb.users = &app.GetAvailableUsers();
    jqlCb.suggestBuild = &jqlSuggestBuild;
    jqlCb.meta = &jqlMeta;
    jqlCb.kind = smatchet::tracker::IsPlaneBackendType(d.cfg.TrackerType) ? TrackerQuerySuggestKind::PlaneFilter
                                                                          : TrackerQuerySuggestKind::JiraJql;
    // An empty editor lists the recent queries of the focused pane's tracker, the ones its grid box applied. A pick
    // fills the editor and does not apply: Enter here saves the view. With no recent query, the engine's rows show.
    const bool listRecents = st.buf[0] == '\0' && !d.viewJqlRecentsBuild.Items.empty();
    if (listRecents) {
        jqlCb.presetBuild = &d.viewJqlRecentsBuild;
    }

    if (st.jqlAcpWantsJqlInputFocus) {
        ImGui::SetKeyboardFocusHere(0);
        st.jqlAcpWantsJqlInputFocus = false;
    }

    const float clearBtnW = ImGui::CalcTextSize("x").x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float inputW = ImGui::GetContentRegionAvail().x - clearBtnW - spacing;
    ImGui::SetNextItemWidth((std::max)(120.0f, inputW));
    // Optional placeholder (callers that share the widget pass one) so each of the app's search entry points
    // states what it searches; the dashboard editor keeps its surrounding label chrome.
    if (hint != nullptr) {
        ImGui::InputTextWithHint("##JQLEmbedded", hint, st.buf, sizeof(st.buf),
                                 ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_CallbackHistory,
                                 &TrackerQueryAcp_InputTextCallback, &jqlCb);
    } else {
        ImGui::InputText("##JQLEmbedded", st.buf, sizeof(st.buf),
                         ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_CallbackHistory,
                         &TrackerQueryAcp_InputTextCallback, &jqlCb);
    }
    const bool jqlInputHot = ImGui::IsItemActive() || ImGui::IsItemFocused();
    if (ImGui::IsItemActivated()) {
        RefillViewQueryRecents(app, d);
    } else if (!ImGui::IsItemActive()) {
        // Without the caret the list is dropped, so the next activation frame (read before the refill) never shows
        // another tracker's recents.
        d.viewJqlRecentsBuild.Items.clear();
    }
    const ImVec2 jqlFieldRectMin = ImGui::GetItemRectMin();
    const ImVec2 jqlFieldRectSize = ImGui::GetItemRectSize();
    if (!jqlInputHot) {
        st.jqlAcpListDismissed = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("x##ClearQueryEmbedded")) {
        std::memset(st.buf, 0, sizeof(st.buf));
        st.jqlAcpAsyncUserItems.clear();
        st.jqlAcpAsyncUserError.clear();
        st.jqlAcpUserSearchFireAt = 0.0;
        st.jqlAcpUserSearchQuery.clear();
        ++st.jqlAcpUserSearchRequestId;
        st.jqlAcpListDismissed = false;
        st.jqlAcpCaretSnapFramesRemaining = 0;
        // Only the dashboard/views editor's caller (drawViewsFilterTab) does a before/after
        // buffer diff and writes d.viewDraft.Jql from it — a transient-search caller
        // (drawProjectPill=false) has no draft to write and must not touch one (#4). No flag
        // to set here either way (column-view-save-simplification).
    }
    ImGui::SetItemTooltip("Clear query");

    // This editor belongs to the focused pane's view.
    TrackerQueryAcp_TickPaneUserSearch(app, app.FocusedCacheBackendKey(), st, jqlMeta, jqlCb.kind);
    // Name the ids already IN the query (saved view, restored session, pasted clause) —
    // the search above only fires while typing a value token, so it never covers these.
    // Jira-only: it is the one backend with a by-accountId lookup.
    if (smatchet::tracker::BackendIndexFromType(d.cfg.TrackerType) == smatchet::tracker::kBackendJira) {
        TrackerQueryAcp_TickPaneAccountIdResolve(app, app.FocusedCacheBackendKey(), app.GetAvailableUsers(), st);
    }

    std::vector<QuerySuggestion> merged = jqlSuggestBuild.Items;
    if (!st.jqlAcpAsyncUserItems.empty()) {
        std::unordered_set<std::string> seen;
        for (const auto& s : merged) {
            seen.insert(s.Insert);
        }
        std::copy_if(st.jqlAcpAsyncUserItems.begin(), st.jqlAcpAsyncUserItems.end(), std::back_inserter(merged),
                     [&](const auto& a) { return seen.insert(a.Insert).second; });
    }

    const bool waitingUser = !smatchet::tracker::IsPlaneBackendType(d.cfg.TrackerType) && jqlMeta.UserValueToken &&
                             jqlMeta.UserSearchPrefix.size() >= 2 && st.jqlAcpUserSearchFireAt > 0.0 &&
                             ImGui::GetTime() < st.jqlAcpUserSearchFireAt;
    const bool jqlAcpOpen = jqlInputHot && !st.jqlAcpListDismissed &&
                            (!merged.empty() || waitingUser || st.jqlAcpUserSearchPaused ||
                             (!st.jqlAcpAsyncUserError.empty() && jqlMeta.UserValueToken));
    if (jqlAcpOpen) {
        TrackerQueryAcpPopupOptions popupOptions;
        popupOptions.kind = jqlCb.kind;
        if (listRecents) {
            popupOptions.header = SmatchetLocalization::T("gridsearch.recent_queries", "Recent queries");
        }
        TrackerQueryAcp_DrawPopup(st, jqlFieldRectMin, jqlFieldRectSize, jqlSuggestBuild, merged, popupOptions);
    }
    TrackerQueryAcp_FlushPendingReplace(st);

    // The input shows user display names, not opaque account ids: while the input is idle
    // (not focused, no replace pending) rewrite any account id a known user can name into
    // that user's display name. Jira-only; the apply boundaries reverse-map names back to
    // ids (TrackerQueryAcp_CanonicalQueryForApply) so the wire/disk query stays id-canonical.
    if (smatchet::tracker::BackendIndexFromType(d.cfg.TrackerType) == smatchet::tracker::kBackendJira && !jqlInputHot &&
        !st.jqlAcpApplyReplace) {
        TrackerQueryAcp_ApplyUserNamesToBuffer(*app.GetAvailableFields(), app.GetAvailableUsers(), st);
    }

    // Project pill beneath the query bar — pick a single project scope for the active view.
    // Dashboard-only: the pill is hard-bound to d.viewJqlEditor, so other callers opt out.
    if (drawProjectPill) {
        DrawJqlProjectPill(app, d);
    }
}

} // namespace SmatchetViewsDashboardUiDetail
