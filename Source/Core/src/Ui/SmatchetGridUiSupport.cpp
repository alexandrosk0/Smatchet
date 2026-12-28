#include "SmatchetGridUiSupport.h"
#include "SmatchetCommentsModalUi.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"

#include "AppController.h"
#include "AnnotateAnalysisUi.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "ITrackerBackend.h"
#include "ITrackerCollaboration.h"
#include "Logger.h"
#include "PendingActionTypes.h"
#include "SmatchetInputModifierBridge.h"
#include "StringUtil.h"
#include "Tracker/GitHubIssueSearchMapping.h" // IsCommitRow
#include "Ui/GridCopyPure.h"
#include "Ui/GridPastePure.h"
#include "Ui/GridSelectionRowsPure.h"
#include "Ui/PendingActionSubmitAsync.h"
#include "Ui/SmatchetUserInfoUi.h"
#include "Ui/UserInfoTargetPure.h"

#include "imgui.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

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
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string JoinCsvLocal(const std::vector<std::string>& values) {
    std::string out;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out += ", ";
        }
        out += values[i];
    }
    return out;
}

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
static void DrawLuaTicketActionMenuItems(AppController* app, const UiDrawSession* ui, const std::string& issueKey) {
    if (!app || !ui || issueKey.empty()) {
        return;
    }
    const auto luaActions = app->GetLuaTicketActionNames();
    if (luaActions.empty()) {
        return;
    }
    ImGui::Separator();
    ImGui::TextDisabled("Lua Actions");
    for (const auto& name : luaActions) {
        if (ImGui::MenuItem(name.c_str())) {
            app->ExecuteLuaTicketAction(name, issueKey);
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.lua_action", "Lua Action"),
                SmatchetLocalization::Format("toast.lua_queued", "Queued: %s", name.c_str()), ToastType::Success);
        }
    }
}
#endif

static std::string ReplaceStringPlaceholder(std::string str, const std::string& placeholder,
                                            const std::string& replacement) {
    size_t pos = 0;
    while ((pos = str.find(placeholder, pos)) != std::string::npos) {
        str.replace(pos, placeholder.length(), replacement);
        pos += replacement.length();
    }
    return str;
}

static std::string ResolveCommentTemplate(std::string text, const std::string& issueKey) {
    text = ReplaceStringPlaceholder(text, "{key}", issueKey);
    text = ReplaceStringPlaceholder(text, "{issueKey}", issueKey);
    return text;
}

static std::string BuildTemplateCommentBody(const std::string& issueKey, const std::string& templateId,
                                            const std::vector<CommentTemplate>& templates) {
    auto it =
        std::find_if(templates.begin(), templates.end(), [&templateId](const auto& t) { return t.Id == templateId; });
    if (it != templates.end()) {
        return ResolveCommentTemplate(it->Text, issueKey);
    }
    if (templateId == "need_repro") {
        return ResolveCommentTemplate("Need reproduction details for {key}:\n- Repro steps\n- Expected vs actual "
                                      "result\n- Branch / CL / build\n- Environment details",
                                      issueKey);
    }
    if (templateId == "need_logs") {
        return ResolveCommentTemplate("Please attach diagnostic data for {key}:\n- Relevant logs\n- Callstack / crash "
                                      "context\n- Local repro notes",
                                      issueKey);
    }
    return ResolveCommentTemplate("Triage handoff for {key}:\n- Current owner: \n- Next action: \n- ETA: \n- Blockers:",
                                  issueKey);
}

static void DrawAnnotateFromCallstackMenuIfAny(AppController* app, UiDrawSession* ui, const CachedTicket* row,
                                               const std::string& issueKey) {
    if (!app || !ui || !row || issueKey.empty()) {
        return;
    }
    if (!AnnotateRowHasNonEmptyCallstackField(*app->GetAvailableFields(), *row)) {
        return;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Annotate...")) {
        // pane(): the pane whose window hosts this right-click popup (Slice 2).
        OpenAnnotateAnalysisForGridIssue(*app->GetAvailableFields(), ui->showAnnotateAnalysis, ui->pane().gridState,
                                         issueKey);
    }
}

// "User Info..." on cells that name people (assignee/reporter/...): opens the dockable
// User Info window targeted at the cell's user (user-info-window.md, Slice 5).
static void DrawUserInfoMenuItemIfUserField(AppController* app, UiDrawSession* ui, const std::string& fieldId,
                                            const std::string& rawValue) {
    if (!app || !ui || fieldId.empty() || rawValue.empty()) {
        return;
    }
    const std::shared_ptr<const TrackerField> field = app->FindFieldSnapshotById(fieldId);
    if (!field || !smatchet::ui::OffersUserInfo(*field)) {
        return;
    }
    ImGui::Separator();
    if (!ImGui::MenuItem("User Info...")) {
        return;
    }
    const TrackerUser person = smatchet::ui::UserInfoTarget(rawValue, *field, app->GetAvailableUsers());
    SmatchetUserInfoUi::Open(*ui, ui->pane().id, person.DisplayName, person.EmailAddress, person.AccountId);
}

// One key a right-click on a key cell acts on.
struct KeyTarget {
    std::string Id;
    const CachedTicket* Row = nullptr;
};

// The keys a right-click on a key cell acts on: every selected key when the clicked one is among two or more selected
// rows (selecting keys selects the rows), in on-screen row order; the clicked key alone otherwise (also when it is not
// part of the selection). Built only while the popup is open.
std::vector<KeyTarget> KeyMenuTargets(const std::string& issueKey, const CachedTicket* clicked,
                                      const GridKeyCellMenuCtx* keyMenu) {
    std::vector<KeyTarget> targets;
    if (keyMenu && keyMenu->sel && keyMenu->tickets && keyMenu->sortedIdx && keyMenu->sel->Rows.size() >= 2 &&
        keyMenu->sel->RowSelected(keyMenu->clickedRow)) {
        for (size_t ticketIdx :
             ResolveGridRowsToTicketIndices(keyMenu->sel->Rows, *keyMenu->sortedIdx, keyMenu->tickets->size())) {
            const CachedTicket& ticket = (*keyMenu->tickets)[ticketIdx];
            targets.push_back(KeyTarget{ticket.id, &ticket});
        }
    }
    if (targets.size() < 2) {
        targets.assign(1, KeyTarget{issueKey, clicked});
    }
    return targets;
}

// The browse URL of one key. The row's own cached url (only Linear writes fieldValues["url"]; its BuildBrowseUrl
// needs the workspace address from the settings) wins first: it is bound to that row. BuildIssueBrowseUrl uses the
// focused pane's backend and the session config, which describe a different tracker when this row is in another pane of
// a split view, so it is used only for the focused pane's rows: a link to the wrong tracker is worse than none.
std::string KeyTargetUrl(AppController* app, UiDrawSession* ui, const KeyTarget& target) {
    std::string url = target.Row ? target.Row->GetFieldValue("url") : std::string();
    if (url.empty() && app && ui && ui->pane().focused && !target.Id.empty()) {
        url = app->BuildIssueBrowseUrl(ui->cfg, target.Id);
    }
    return url;
}

// "Copy link" is drawn disabled when the click would copy nothing. Any row's cached url says yes without building a
// URL; otherwise the first key's URL decides (a tracker links every key or none), so the cost per frame is one URL
// however many keys are selected. The rest are built on the click.
bool KeyLinksAvailable(AppController* app, UiDrawSession* ui, const std::vector<KeyTarget>& targets) {
    for (const KeyTarget& target : targets) {
        if (target.Row && !target.Row->GetFieldValueRef("url").empty()) {
            return true;
        }
    }
    return !targets.empty() && !KeyTargetUrl(app, ui, targets.front()).empty();
}

// Key-cell items of the "cell_copy_quick" popup: "Copy", "Copy link" and, when the clicked row is part of a multi-row
// whole-row selection, "Copy N selected rows as CSV". Copy and Copy link act on every selected key, one per line.
void DrawKeyCellCopyMenuItems(AppController* app, UiDrawSession* ui, const std::string& issueKey,
                              const CachedTicket* row, const GridKeyCellMenuCtx* keyMenu) {
    const std::vector<KeyTarget> targets = KeyMenuTargets(issueKey, row, keyMenu);
    if (ImGui::MenuItem("Copy")) {
        std::vector<std::string> ids;
        ids.reserve(targets.size());
        for (const KeyTarget& target : targets) {
            ids.push_back(target.Id);
        }
        ImGui::SetClipboardText(JoinLines(ids).c_str());
    }
    if (app && ui && !issueKey.empty()) {
        if (ImGui::MenuItem("Copy link", nullptr, false, KeyLinksAvailable(app, ui, targets))) {
            std::vector<std::string> urls;
            for (const KeyTarget& target : targets) {
                std::string url = KeyTargetUrl(app, ui, target);
                if (!url.empty()) {
                    urls.push_back(std::move(url));
                }
            }
            if (!urls.empty()) {
                ImGui::SetClipboardText(JoinLines(urls).c_str());
            }
        }
    }
    if (!keyMenu || !keyMenu->sel || !keyMenu->sel->RowSelected(keyMenu->clickedRow) || keyMenu->sel->Rows.size() < 2) {
        return;
    }
    // Keyed Format: a pre-formatted label never matches the source-text catalog lookup.
    const std::string csvLabel = SmatchetLocalization::Format("grid.key.copy_rows_csv", "Copy %d selected rows as CSV",
                                                              static_cast<int>(keyMenu->sel->Rows.size()));
    if (ImGui::MenuItem(csvLabel.c_str())) {
        ImGui::SetClipboardText(BuildGridRowsCsv(*keyMenu->tickets, *keyMenu->sortedIdx, *keyMenu->columns,
                                                 *keyMenu->catalog, keyMenu->sel->Rows)
                                    .c_str());
    }
}

bool WatchIsQueued(const AppController& app, const std::string& backendKey, const std::string& issueKey) {
    const std::shared_ptr<const PendingActionsSnapshot> snapshot = app.GetPendingActionsSnapshot();
    const std::string wire = PendingActionKindWire(PendingActionKind::WatchAdd);
    return std::any_of(snapshot->Pending.begin(), snapshot->Pending.end(), [&](const PendingActionRecord& row) {
        return row.IssueKey == issueKey && row.Kind == wire && row.BackendKey == backendKey;
    });
}

void ToastWatchResult(const std::string& issueKey, const PendingActionSubmitResult& result) {
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    switch (result.K) {
    case PendingActionSubmitResult::Kind::Sent:
        toasts.Push(SmatchetLocalization::T("grid.watch.sent", "Watching"), issueKey.c_str(), ToastType::Success);
        return;
    case PendingActionSubmitResult::Kind::Queued: {
        const std::string text =
            issueKey + ": " +
            smatchet::ui::QueuedWriteText(
                result, SmatchetLocalization::T("grid.watch.queued_body",
                                                "Saved offline; you will watch it when the tracker is reachable."));
        toasts.Push(SmatchetLocalization::T("grid.watch.queued", "Watch queued"), text.c_str(),
                    result.HeldForAccount || result.HeldForSite ? ToastType::Warning : ToastType::Info);
        return;
    }
    case PendingActionSubmitResult::Kind::Failed:
        break;
    }
    const std::string text = result.Error.empty() ? issueKey : issueKey + ": " + result.Error;
    toasts.Push(SmatchetLocalization::T("grid.watch.failed", "Watch failed"), text.c_str(), ToastType::Error);
}

// Key-cell item "Watch <KEY>": subscribes the user to the clicked issue on this pane's tracker, now or, offline, once
// it is reachable. Not drawn for a tracker that cannot do it, nor for a commit (`row` may be null). Acts on the clicked
// key alone, so the label names it.
void DrawWatchMenuItem(AppController* app, UiDrawSession* ui, const std::string& issueKey, const CachedTicket* row) {
    if (!app || !ui || issueKey.empty() || (row != nullptr && smatchet::github::IsCommitRow(*row))) {
        return;
    }
    const LatchedBackend pane = app->LatchPaneBackend(ui->pane().id);
    const ITrackerCollaboration* const collaboration = pane.Backend ? pane.Backend->Collaboration() : nullptr;
    if (collaboration == nullptr || !collaboration->SupportsWatch()) {
        return;
    }
    const bool queued = WatchIsQueued(*app, pane.CacheKey, issueKey);
    const std::string label =
        queued ? SmatchetLocalization::Format("grid.watch.menu_queued", "Watch %s (queued)", issueKey.c_str())
               : SmatchetLocalization::Format("grid.watch.menu", "Watch %s", issueKey.c_str());
    // The Read-only preference alone, not a tracker that is down: a watch made offline is queued.
    if (!ImGui::MenuItem(label.c_str(), nullptr, false, !queued && !ui->cfg.ReadOnlyMode)) {
        return;
    }
    try {
        const PendingActionTarget target = app->LatchPendingActionTargetForPane(ui->pane().id);
        smatchet::ui::SubmitPendingActionAsync(
            *app, [app, target, issueKey]() { return app->SubmitOrQueueWatch(target, issueKey); },
            [issueKey](const PendingActionSubmitResult& result) { ToastWatchResult(issueKey, result); });
    } catch (const std::exception& ex) {
        LOG_ERROR("Grid: could not start watching %s: %s", issueKey.c_str(), ex.what());
        ToastWatchResult(issueKey, PendingActionSubmitResult());
    }
}

// True when the clicked column takes part in a bulk edit: a choice field (the picker), or a date / text / number /
// duration field typed in. A typed field needs a column with an editor, the rule a paste follows (a created / updated
// date is display-only).
bool ColumnTakesBulkEdit(const GridKeyCellMenuCtx& menu) {
    if (smatchet::grid::bulk::ClassifyBulkField(*menu.field) != smatchet::grid::bulk::BulkFieldKind::Unsupported) {
        return true;
    }
    if (!smatchet::grid::paste::IsBulkFreeValueField(*menu.field) || !menu.columns || menu.clickedCol < 0 ||
        static_cast<size_t>(menu.clickedCol) >= menu.columns->size()) {
        return false;
    }
    const TicketGridColumn& column = (*menu.columns)[static_cast<size_t>(menu.clickedCol)];
    return column.ColumnKind != TicketGridColumn::Kind::Id && column.NeedsAllowEditsCheck;
}

// Data-cell item "Set <Field> for N rows..." (bulk edit, docs/plans/bulk-edit-rows.md): shown when the clicked cell
// is inside a selection of two or more whole rows, or inside a cell range over two or more rows (the clicked column
// is the one set), and the column is a field the bulk edit can set (a choice field, or a typed date / text / number /
// duration). The click only files a request; the pane draws the popup (SmatchetBulkFieldEditPopup.cpp) and hands the
// pick to StartBulkFieldEdit. Built inside the open menu only, so the label formatting costs nothing while it is
// closed.
void DrawBulkEditMenuItem(UiDrawSession* ui, const std::string& issueKey, bool readOnlyMode,
                          const GridKeyCellMenuCtx* keyMenu) {
    if (!ui || readOnlyMode || !keyMenu || !keyMenu->sel || !keyMenu->field || !keyMenu->tickets ||
        !keyMenu->sortedIdx || !ColumnTakesBulkEdit(*keyMenu)) {
        return;
    }
    const int shownRows =
        static_cast<int>(keyMenu->sortedIdx->empty() ? keyMenu->tickets->size() : keyMenu->sortedIdx->size());
    const std::set<int> rows = ResolveBulkRows(*keyMenu->sel, keyMenu->clickedRow, keyMenu->clickedCol, shownRows);
    const std::vector<size_t> ticketIdxs =
        ResolveGridRowsToTicketIndices(rows, *keyMenu->sortedIdx, keyMenu->tickets->size());
    if (ticketIdxs.size() < 2) {
        return;
    }
    const TrackerField& field = *keyMenu->field;
    const std::string fieldName = field.Name.empty() ? field.Id : field.Name;
    // Keyed Format: a pre-formatted label never matches the source-text catalog lookup.
    const std::string label = SmatchetLocalization::Format("grid.bulk.menu_set", "Set %s for %d rows...",
                                                           fieldName.c_str(), static_cast<int>(ticketIdxs.size()));
    if (!ImGui::MenuItem(label.c_str())) {
        return;
    }
    BulkEditPopupRequest request;
    request.Active = true;
    request.OpenPending = true;
    request.PaneId = ui->pane().id;
    request.ClickedIssueId = issueKey;
    request.Field = field;
    // Captured with the field it describes: the popup's component options stay bound to this scope even if the
    // pane's catalog moves to another project while it is open.
    if (keyMenu->catalogProjectKey) {
        request.FieldCatalogProjectKey = *keyMenu->catalogProjectKey;
    }
    if (keyMenu->paneCacheKey) {
        request.PaneCacheKey = *keyMenu->paneCacheKey;
    }
    for (size_t ticketIdx : ticketIdxs) {
        request.IssueIds.push_back((*keyMenu->tickets)[ticketIdx].id);
    }
    ui->bulkEditPopupRequest = std::move(request);
}

// Data-cell item "Undo <Field> on <KEY> (Ctrl+Z)" (input UX Wave 3, S3): undoes this pane's newest grid edit, the same
// action as Ctrl+Z on the grid. Shown only while there is one to undo.
void DrawUndoMenuItem(AppController* app, UiDrawSession* ui, bool readOnlyMode) {
    if (!app || !ui || readOnlyMode) {
        return;
    }
    // The click drops the entries of a tracker the pane has left, so the item must not name one of those.
    if (ImGui::IsWindowAppearing()) {
        ReconcileUndoTargets(*app, *ui, ui->pane().id);
    }
    const smatchet::grid::undo::Entry* newest = ui->gridUndo.PeekNewest(ui->pane().id);
    if (newest == nullptr || newest->Changes.empty()) {
        return;
    }
    const std::map<std::uint64_t, GridUndoContext>::const_iterator ctx = ui->gridUndoContext.find(newest->Id);
    if (ctx == ui->gridUndoContext.end()) {
        return;
    }
    const std::string fieldName = ctx->second.Field.Name.empty() ? ctx->second.Field.Id : ctx->second.Field.Name;
    const std::size_t cells = ui->gridUndo.CellsUndoneWith(*newest);
    std::string label;
    if (cells > newest->Changes.size()) {
        // One key press wrote several columns, and one undo takes them all back.
        label = SmatchetLocalization::Format("grid.undo.menu_group", "Undo %d changed cells (Ctrl+Z)",
                                             static_cast<int>(cells));
    } else if (cells == 1) {
        label = SmatchetLocalization::Format("grid.undo.menu_one", "Undo %s on %s (Ctrl+Z)", fieldName.c_str(),
                                             newest->Changes.front().IssueId.c_str());
    } else {
        label = SmatchetLocalization::Format("grid.undo.menu_many", "Undo %s on %d rows (Ctrl+Z)", fieldName.c_str(),
                                             static_cast<int>(cells));
    }
    if (ImGui::MenuItem(label.c_str())) {
        UndoNewestGridEntry(*app, *ui, ui->pane().id);
    }
}

// Data-cell item "Revert last bulk edit (N rows)": takes back this pane's newest bulk job even under newer single
// edits, through the same history entry Ctrl+Z and the toast's Undo use. Disabled while the job is still saving.
void DrawRevertBulkMenuItem(AppController* app, UiDrawSession* ui, bool readOnlyMode) {
    if (!app || !ui || readOnlyMode) {
        return;
    }
    const smatchet::grid::undo::Entry* bulk = ui->gridUndo.PeekNewestBulk(ui->pane().id);
    if (bulk == nullptr) {
        return;
    }
    const std::uint64_t entryId = bulk->Id;
    const int rows = static_cast<int>(ui->gridUndo.StepIssueCount(entryId));
    const std::string label =
        rows == 1
            ? std::string(SmatchetLocalization::T("grid.undo.menu_last_bulk_one", "Revert last bulk edit (1 row)"))
            : SmatchetLocalization::Format("grid.undo.menu_last_bulk", "Revert last bulk edit (%d rows)", rows);
    if (ImGui::MenuItem(label.c_str(), nullptr, false, !ui->gridUndo.StepPending(entryId))) {
        UndoGridEntryById(*app, *ui, entryId);
    }
}

// Data-cell items "Paste (Ctrl+V)" and "Fill down (Ctrl+D)" (input UX Wave 3, S4). Each leaves the request its key
// leaves, and the pane's key handler runs it on its next draw. Paste names the clicked cell, so it lands there when
// that cell is outside the cell range.
void DrawPasteMenuItems(UiDrawSession* ui, const std::string& issueKey, const std::string& fieldId, bool readOnlyMode,
                        const GridKeyCellMenuCtx* keyMenu) {
    if (!ui || readOnlyMode || !keyMenu || !keyMenu->sel) {
        return;
    }
    SpreadsheetState& gs = ui->pane().gridState;
    if (ImGui::MenuItem(SmatchetLocalization::T("grid.paste.menu_paste", "Paste (Ctrl+V)"))) {
        gs.ClearBulkCommand();
        gs.BulkCommand = GridBulkCommand::Paste;
        gs.BulkIssueId = issueKey;
        gs.BulkFieldId = fieldId;
    }
    const bool hasRange = keyMenu->sel->Active && keyMenu->sel->RangeMulti;
    if (ImGui::MenuItem(SmatchetLocalization::T("grid.paste.menu_fill_down", "Fill down (Ctrl+D)"), nullptr, false,
                        hasRange)) {
        gs.ClearBulkCommand();
        gs.BulkCommand = GridBulkCommand::FillDown;
    }
}

smatchet::grid::paste::CopyRecord& GridCopyRecord() {
    static smatchet::grid::paste::CopyRecord record;
    return record;
}

} // namespace

const smatchet::grid::paste::CopyRecord& LastGridCopy() { return GridCopyRecord(); }

/**
 * Right-click on the cell group: Copy (plain RMB). Shift+RMB: full raw cached value panel.
 * Uses OpenPopup — not BeginPopupContextItem — so Shift+RMB is not swallowed by the Copy menu.
 */
void DrawGridCellRightClickPopups(const std::string& imguiStackId, const std::string& issueKey,
                                  const std::string& fieldId, const std::string& fieldLabel,
                                  const std::string& rawValue, const std::string& richValue, AppController* app,
                                  UiDrawSession* ui, bool readOnlyMode, const CachedTicket* rowForAnnotateMenu,
                                  const GridKeyCellMenuCtx* keyMenu) {
    ImGui::PushID(imguiStackId.c_str());
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        ImGui::SetNextWindowPos(ImGui::GetMousePos(), ImGuiCond_Appearing, ImVec2(0.0f, 0.0f));
        if (ImGui::GetIO().KeyShift) {
            ImGui::SetNextWindowSize(ImVec2(520.0f, 300.0f), ImGuiCond_FirstUseEver);
            ImGui::OpenPopup("cell_raw_cached");
        } else {
            ImGui::OpenPopup("cell_copy_quick");
        }
    }
    if (ImGui::BeginPopup("cell_raw_cached")) {
        ImGui::TextUnformatted("Raw cached value");
        ImGui::Separator();
        ImGui::Text("Issue: %s", issueKey.c_str());
        if (!fieldId.empty()) {
            ImGui::Text("Field: %s (%s)", fieldLabel.c_str(), fieldId.c_str());
        } else {
            ImGui::Text("Field: %s", fieldLabel.c_str());
        }
        ImGui::TextUnformatted("Value:");
        if (rawValue.empty()) {
            ImGui::TextDisabled("-");
        } else {
            ImGui::BeginChild("cell_raw_cached_body", ImVec2(0, 140.0f), true, ImGuiWindowFlags_HorizontalScrollbar);
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
            ImGui::TextUnformatted(rawValue.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndChild();
        }
        if (ImGui::MenuItem("Copy value")) {
            ImGui::SetClipboardText(rawValue.c_str());
        }
        DrawAnnotateFromCallstackMenuIfAny(app, ui, rowForAnnotateMenu, issueKey);
        DrawUserInfoMenuItemIfUserField(app, ui, fieldId, rawValue);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        DrawLuaTicketActionMenuItems(app, ui, issueKey);
#endif
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("cell_copy_quick")) {
        if (fieldId.empty()) {
            // Key cell: Copy / Copy link act on every selected key; there is no "Copy raw" (the key is the raw value).
            DrawKeyCellCopyMenuItems(app, ui, issueKey, rowForAnnotateMenu, keyMenu);
            DrawWatchMenuItem(app, ui, issueKey, rowForAnnotateMenu);
        } else {
            if (ImGui::MenuItem("Copy")) {
                // A click inside a selection of more than one cell copies the selection (as Ctrl+C does); a click
                // outside it, or a single cell, copies that cell.
                if (keyMenu && keyMenu->sel && keyMenu->tickets && keyMenu->sortedIdx && keyMenu->columns &&
                    keyMenu->catalog && CopyActsOnSelection(*keyMenu->sel, keyMenu->clickedRow, keyMenu->clickedCol)) {
                    CopyGridRectAsTsv(*keyMenu->tickets, *keyMenu->sortedIdx, *keyMenu->columns, *keyMenu->catalog,
                                      *keyMenu->sel);
                } else {
                    ImGui::SetClipboardText(rawValue.c_str());
                }
            }
            // "Copy raw" — copies the unprocessed backend value. For ADF (Jira description /
            // environment / custom doc fields) and HTML (Plane description) the rich payload is
            // captured separately in CachedTicket.fieldRichValues and surfaced here. For all other
            // fields the cached display value already IS the raw backend value, so we fall back to
            // rawValue and the menu item still works as expected.
            const std::string& rawForCopy = !richValue.empty() ? richValue : rawValue;
            if (ImGui::MenuItem("Copy raw")) {
                ImGui::SetClipboardText(rawForCopy.c_str());
            }
            DrawPasteMenuItems(ui, issueKey, fieldId, readOnlyMode, keyMenu);
            DrawBulkEditMenuItem(ui, issueKey, readOnlyMode, keyMenu);
            DrawUndoMenuItem(app, ui, readOnlyMode);
            DrawRevertBulkMenuItem(app, ui, readOnlyMode);
        }
        DrawAnnotateFromCallstackMenuIfAny(app, ui, rowForAnnotateMenu, issueKey);
        DrawUserInfoMenuItemIfUserField(app, ui, fieldId, rawValue);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
        DrawLuaTicketActionMenuItems(app, ui, issueKey);
#endif
        if (app && ui && fieldId.empty() && !issueKey.empty()) {
            ImGui::Separator();
            ImGui::TextDisabled("Quick comment templates");
            if (readOnlyMode) {
                ImGui::TextDisabled("(disabled while offline/read-only)");
            } else {
                for (const auto& t : ui->cfg.QuickCommentTemplates) {
                    if (ImGui::MenuItem(t.Title.c_str())) {
                        // P2-M2: templates are fill-in-the-blanks skeletons ("- Current
                        // owner: ", ...) — posting one to the tracker straight from the
                        // click published the blanks verbatim, team-visible, with no
                        // preview or undo. Open the comments modal seeded with the
                        // resolved template instead; the user fills it in and posts from
                        // there (or discards).
                        OpenCommentsModal(*app, issueKey,
                                          BuildTemplateCommentBody(issueKey, t.Id, ui->cfg.QuickCommentTemplates),
                                          CommentsOpenFocus::Composer);
                    }
                }
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

void DrawTicketGridHeaderContextMenu(const TicketGridColumn& col, const TrackerField* meta) {
    // Power-user only: Shift + right-click on header. A plain right-click keeps ImGui's table
    // context menu (sizing, Reset order) plus Remove column (DrawHeaderRemoveColumnMenuItem).
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::GetIO().KeyShift) {
        ImGui::SetNextWindowPos(ImGui::GetMousePos(), ImGuiCond_Appearing, ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(520.0f, 420.0f), ImGuiCond_FirstUseEver);
        ImGui::OpenPopup("grid_hdr_meta");
    }
    if (!ImGui::BeginPopup("grid_hdr_meta")) {
        return;
    }

    if (col.ColumnKind == TicketGridColumn::Kind::Id) {
        ImGui::TextUnformatted("Issue key column (not a tracker field)");
        ImGui::Separator();
        ImGui::Text("Key: %s", col.Key.c_str());
        ImGui::Text("Label: %s", col.Label.c_str());
        if (ImGui::MenuItem("Copy column key")) {
            ImGui::SetClipboardText(col.Key.c_str());
        }
        ImGui::EndPopup();
        return;
    }

    ImGui::TextUnformatted("Tracker field (catalog)");
    ImGui::Separator();

    const std::string& fieldIdForCopy = meta ? meta->Id : col.FieldId;
    if (ImGui::MenuItem("Copy field id")) {
        ImGui::SetClipboardText(fieldIdForCopy.c_str());
    }

    if (meta) {
        ImGui::Text("Id: %s", meta->Id.c_str());
        ImGui::Text("Name: %s", meta->Name.c_str());
        ImGui::Text("Type: %s", meta->Type.c_str());
        ImGui::Text("ReadOnly: %s", meta->ReadOnly ? "true" : "false");
        ImGui::Text("IsCustom: %s", meta->IsCustom ? "true" : "false");
        ImGui::Text("IsArray: %s", meta->IsArray ? "true" : "false");
        ImGui::Text("ItemsType: %s", meta->ItemsType.empty() ? "(none)" : meta->ItemsType.c_str());
        ImGui::Text("IsUserType: %s", meta->IsUserType ? "true" : "false");
        ImGui::Text("AllowedValues count: %d", static_cast<int>(meta->AllowedValues.size()));
        ImGui::Text("AllowedValueOptions count: %d", static_cast<int>(meta->AllowedValueOptions.size()));

        const int optCount = static_cast<int>(meta->AllowedValueOptions.size());
        if (optCount > 0) {
            ImGui::Separator();
            ImGui::TextUnformatted("AllowedValueOptions (scroll)");
            ImGui::BeginChild("hdr_allowed_opts", ImVec2(0, 100.0f), true);
            const int show = (std::min)(optCount, 200);
            for (int i = 0; i < show; ++i) {
                const TrackerFieldOption& o = meta->AllowedValueOptions[static_cast<size_t>(i)];
                ImGui::BulletText("id=%s  value=%s", o.Id.c_str(), o.Value.c_str());
            }
            if (optCount > 200) {
                ImGui::TextDisabled("... %d more", optCount - 200);
            }
            ImGui::EndChild();
        }

        const int valCount = static_cast<int>(meta->AllowedValues.size());
        if (valCount > 0 && meta->AllowedValueOptions.empty()) {
            ImGui::Separator();
            ImGui::TextUnformatted("AllowedValues (scroll)");
            ImGui::BeginChild("hdr_allowed_vals", ImVec2(0, 80.0f), true);
            const int show = (std::min)(valCount, 200);
            for (int i = 0; i < show; ++i) {
                ImGui::BulletText("%s", meta->AllowedValues[static_cast<size_t>(i)].c_str());
            }
            if (valCount > 200) {
                ImGui::TextDisabled("... %d more", valCount - 200);
            }
            ImGui::EndChild();
        }
    } else {
        ImGui::TextDisabled("No catalog entry for field id: %s", col.FieldId.c_str());
        ImGui::Text("Column key: %s", col.Key.c_str());
        ImGui::Text("Header label: %s", col.Label.c_str());
    }

    ImGui::Separator();
    ImGui::TextUnformatted("GET /rest/api/3/field (raw object)");
    if (meta && !meta->RawFieldDefinitionJson.empty()) {
        if (ImGui::MenuItem("Copy raw JSON")) {
            ImGui::SetClipboardText(meta->RawFieldDefinitionJson.c_str());
        }
        ImGui::BeginChild("hdr_raw_json", ImVec2(0, 140.0f), true, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
        ImGui::TextUnformatted(meta->RawFieldDefinitionJson.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
    } else {
        ImGui::TextDisabled("(not available — refresh field catalog or synthetic field)");
    }

    ImGui::EndPopup();
}

std::string GetCellRawForCopy(const CachedTicket& ticket, const TicketGridColumn& column,
                              const TrackerField* fieldMeta) {
    if (column.ColumnKind == TicketGridColumn::Kind::Id) {
        return ticket.id;
    }
    const std::string raw = ticket.GetFieldValue(column.FieldId);
    if (IsTrackerDateOrDateTimeField(column.FieldId, fieldMeta)) {
        return DisplayValueForTrackerDateField(column.FieldId, fieldMeta, raw);
    }
    return raw;
}

std::vector<TrackerIssueTypeCreateMeta> CopyIssueTypeCreateMeta(const AppController& app) {
    return app.CopyIssueTypeCreateMeta();
}

void CopyGridRectAsTsv(const std::vector<CachedTicket>& tickets, const std::vector<size_t>& sortedIdx,
                       const std::vector<TicketGridColumn>& columns, const TrackerFieldCatalogIndex& catalog,
                       const GridRectSelection& sel) {
    if (!sel.HasAnySelection() || columns.empty()) {
        return;
    }
    const int lastColIdx = static_cast<int>(columns.size()) - 1;
    const bool useSorted = !sortedIdx.empty();

    // Union of rows touched by either the rectangle or the whole-row set.
    // Using std::set keeps the output in ascending sort-order, matching the
    // visual order in the grid.
    std::set<int> allRows;
    if (sel.Active) {
        for (int r = sel.MinRow(); r <= sel.MaxRow(); ++r) {
            if (r >= 0)
                allRows.insert(r);
        }
    }
    for (int r : sel.Rows) {
        if (r >= 0)
            allRows.insert(r);
    }

    std::string out;
    // The stored date behind each date cell, cell for cell as the text is written: the text shows a date in its
    // display form, which a paste cannot read back.
    std::vector<std::vector<std::string>> exact;
    for (int r : allRows) {
        const size_t logicalRow = static_cast<size_t>(r);
        size_t ticketIdx = logicalRow;
        if (useSorted) {
            if (logicalRow >= sortedIdx.size())
                continue;
            ticketIdx = sortedIdx[logicalRow];
        }
        if (ticketIdx >= tickets.size())
            continue;
        const CachedTicket& t = tickets[ticketIdx];

        int c0 = -1;
        int c1 = -1;
        if (sel.RowSelected(r)) {
            c0 = 0;
            c1 = lastColIdx;
        } else if (sel.RectContains(r, sel.MinCol())) {
            c0 = sel.MinCol();
            c1 = sel.MaxCol();
        }
        if (c0 < 0 || c1 < c0)
            continue;

        exact.emplace_back();
        for (int c = c0; c <= c1; ++c) {
            if (c < 0 || c >= static_cast<int>(columns.size()))
                continue;
            const TicketGridColumn& col = columns[static_cast<size_t>(c)];
            const bool isKey = col.ColumnKind == TicketGridColumn::Kind::Id;
            const TrackerField* meta = isKey ? nullptr : catalog.Find(col.FieldId);
            out += TsvCopyCell(GetCellRawForCopy(t, col, meta));
            exact.back().push_back(!isKey && IsTrackerDateOrDateTimeField(col.FieldId, meta)
                                       ? t.GetFieldValue(col.FieldId)
                                       : std::string());
            if (c < c1)
                out.push_back('\t');
        }
        out.push_back('\n');
    }
    ImGui::SetClipboardText(out.c_str());
    smatchet::grid::paste::CopyRecord& record = GridCopyRecord();
    record.Tsv = std::move(out);
    record.Exact = std::move(exact);
}

std::string BuildGridRowsCsv(const std::vector<CachedTicket>& tickets, const std::vector<size_t>& sortedIdx,
                             const std::vector<TicketGridColumn>& columns, const TrackerFieldCatalogIndex& catalog,
                             const std::set<int>& rows) {
    std::vector<std::string> cells;
    cells.reserve(columns.size());
    std::transform(columns.begin(), columns.end(), std::back_inserter(cells),
                   [](const TicketGridColumn& col) { return col.Label; });
    std::string out = BuildCsvLine(cells);
    for (size_t ticketIdx : ResolveGridRowsToTicketIndices(rows, sortedIdx, tickets.size())) {
        const CachedTicket& t = tickets[ticketIdx];
        cells.clear();
        for (const TicketGridColumn& col : columns) {
            const TrackerField* meta =
                (col.ColumnKind == TicketGridColumn::Kind::Id) ? nullptr : catalog.Find(col.FieldId);
            cells.push_back(GetCellRawForCopy(t, col, meta));
        }
        out += BuildCsvLine(cells);
    }
    return out;
}

// Derives a session-local identifier for the current sort/tickets state; used
// to invalidate the rectangular selection when the row order or contents
// change (sort re-applied, tickets reloaded, etc.).
std::uint64_t ComputeGridSortSignature(const std::string& sortFingerprint, std::uint64_t ticketsRevision,
                                       std::size_t ticketCount) {
    auto mix = [](std::uint64_t h, std::uint64_t v) {
        v += 0x9e3779b97f4a7c15ULL;
        v ^= h;
        v *= 0xff51afd7ed558ccdULL;
        v ^= v >> 33;
        return v;
    };
    std::uint64_t h = std::hash<std::string>{}(sortFingerprint);
    h = mix(h, static_cast<std::uint64_t>(ticketsRevision));
    h = mix(h, static_cast<std::uint64_t>(ticketCount));
    if (h == 0)
        h = 1; // reserve 0 for "cleared"
    return h;
}

void GridSelectAllRows(GridPane& pane, const std::vector<CachedTicket>& tickets) {
    GridRectSelection& sel = pane.gridState.RectSel;
    sel.ClearAll();
    const size_t rowCount = !pane.filteredIndices.empty() ? pane.filteredIndices.size() : tickets.size();
    for (size_t row = 0; row < rowCount; ++row) {
        sel.Rows.insert(static_cast<int>(row));
    }
    if (rowCount > 0) {
        sel.PrimaryRow = 0;
        sel.SortSignature = ComputeGridSortSignature(pane.cachedSortFingerprint, pane.snapshotRevision, tickets.size());
        const size_t firstTicketIndex = !pane.filteredIndices.empty() ? pane.filteredIndices.front() : 0;
        if (firstTicketIndex < tickets.size()) {
            pane.gridState.ActiveIssueId = tickets[firstTicketIndex].id;
        }
    }
}

std::string BuildGridContextSignature(const ViewDefinition* view, const std::string& jqlQuery) {
    std::string s;
    if (!view) {
        s = "@\x1e";
    } else {
        s = view->Id;
        s.push_back('\x1e');
        s += JoinCsvLocal(view->Fields);
        s.push_back('\x1e');
        std::vector<std::string> columnKeys;
        columnKeys.reserve(view->Columns.size());
        for (const ViewColumn& col : view->Columns) {
            columnKeys.push_back(col.Key);
        }
        s += JoinCsvLocal(columnKeys);
        s.push_back('\x1e');
    }
    s += jqlQuery;
    return s;
}

namespace {

bool HasNonWhitespaceChar(const char* text, std::size_t len) {
    for (std::size_t i = 0; i < len && text[i] != '\0'; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            return true;
        }
    }
    return false;
}

} // namespace

void RefreshPendingOverlay(AppController& app, UiDrawSession& d) {
    // Two atomic shared_ptr loads of snapshots the queue workers already published (no SQLite, no lock the worker
    // holds); the index is rebuilt only when one was replaced.
    (void)smatchet::sync::RefreshPendingOverlayIfChanged(d.pendingOverlay, d.pendingOverlayQueueSnap,
                                                         d.pendingOverlayActionsSnap, app.GetOfflineQueueSnapshot(),
                                                         app.GetPendingActionsSnapshot());
}

#if defined(SMATCHET_BUILD_UI_TESTS)
namespace {
std::map<std::string, int>& PendingRowCuesDrawn() {
    static std::map<std::string, int> drawn;
    return drawn;
}
} // namespace

void NotePendingRowCueDrawn(const std::string& issueKey, bool needsAttention) {
    std::map<std::string, int>& drawn = PendingRowCuesDrawn();
    const int value = needsAttention ? 2 : 1;
    const std::map<std::string, int>::iterator it = drawn.find(issueKey);
    if (it != drawn.end()) {
        it->second = value;
    } else if (drawn.size() < 64) {
        drawn.emplace(issueKey, value);
    }
}

int PendingRowCueDrawnForTests(const std::string& issueKey) {
    const std::map<std::string, int>& drawn = PendingRowCuesDrawn();
    const std::map<std::string, int>::const_iterator it = drawn.find(issueKey);
    return it == drawn.end() ? 0 : it->second;
}

void ResetPendingRowCuesDrawnForTests() { PendingRowCuesDrawn().clear(); }
#endif // SMATCHET_BUILD_UI_TESTS

bool NewIssueDraftHasUserContent(const UiDrawSession& d) {
    if (!d.newIssueDraft.StagedAttachments.empty()) {
        return true;
    }
    static const char* const kContentFields[] = {"summary", "description"};
    for (const char* fieldId : kContentFields) {
        const auto it = d.newIssueDraft.FieldValues.find(fieldId);
        if (it != d.newIssueDraft.FieldValues.end() && HasNonWhitespaceChar(it->second.data(), it->second.size())) {
            return true;
        }
        // The committed FieldValues lag the live InputText buffers (text lands there on
        // Enter/deactivate), so a typed-but-unsubmitted summary must count as content too.
        const auto bufIt = d.newIssueDraftEditBufs.find(fieldId);
        if (bufIt != d.newIssueDraftEditBufs.end() && !bufIt->second.empty() &&
            HasNonWhitespaceChar(bufIt->second.data(), bufIt->second.size())) {
            return true;
        }
    }
    return false;
}

namespace {

// Why the row closed, and what became of its text.
const char* RowClosedText(RowCloseOutcome outcome) {
    if (outcome == RowCloseOutcome::StillCreating) {
        return SmatchetLocalization::T("draft.still_creating",
                                       "The issue is still being created. The result will be shown here.");
    }
    return outcome == RowCloseOutcome::Kept
               ? SmatchetLocalization::T("draft.kept_on_view_change",
                                         "The view change closed your new-issue draft. + New Issue brings it back.")
               : SmatchetLocalization::T("draft.discarded_on_view_change",
                                         "The in-progress new-issue draft was discarded by the view change.");
}

} // namespace

void CancelUnfinishedNewIssueForGridChange(UiDrawSession& d) {
    if (!d.newIssueDraftActive && !d.newIssueCreateInFlight) {
        return;
    }
    // The grid path has no confirmation seam (the view/query is already switching), so a
    // draft with real content says where it went instead of vanishing silently (P2-H4). A row
    // opened with "+ New Issue" keeps its typed text in the draft store (audit #51).
    const RowCloseOutcome outcome = KeepNewIssueRowDraftOnClose(d);
    if (d.newIssueDraftActive && NewIssueDraftHasUserContent(d)) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.new_issue", "New issue"),
                                              RowClosedText(outcome),
                                              outcome == RowCloseOutcome::Lost ? ToastType::Warning : ToastType::Info);
    }
    ForgetNewIssueRowDraft();
    d.newIssueDraftActive = false;
    d.newIssueScrollDraftRowIntoViewPending = false;
    d.newIssueFocusSummaryPending = false;
    d.newIssueDraft = IssueDraft{};
    d.newIssueDraftEditBufs.clear();
    d.newIssueMissingFieldIds.clear();
    d.newIssueQueueFallbackVisible = false;
    d.newIssueQueueFallbackError.clear();
    if (d.newIssueCreateInFlight) {
        d.newIssueDiscardAsyncCreateResult = true;
    }
}

#if defined(_WIN32)
bool ImGuiEffectiveKeyCtrl() {
    const ImGuiIO& io = ImGui::GetIO();
    const bool pushed = SmatchetInput_GetPluginModifiersPushedCtrl();
    const bool async =
        ((::GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0) || ((::GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0);
    return io.KeyCtrl || pushed || async;
}
bool ImGuiEffectiveKeyShift() {
    const ImGuiIO& io = ImGui::GetIO();
    const bool pushed = SmatchetInput_GetPluginModifiersPushedShift();
    const bool async =
        ((::GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0) || ((::GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0);
    return io.KeyShift || pushed || async;
}
#else
bool ImGuiEffectiveKeyCtrl() { return ImGui::GetIO().KeyCtrl; }
bool ImGuiEffectiveKeyShift() { return ImGui::GetIO().KeyShift; }
#endif

std::string BuildCellKey(const std::string& issueId, const std::string& fieldId) { return issueId + "|" + fieldId; }

std::string CellWriteKey(const std::string& backendKey, const std::string& issueId, const std::string& fieldId) {
    return backendKey + '\x1f' + issueId + '\x1f' + fieldId;
}

// Persist the current view's JQL query to history and trigger a backend sync with deferred config write.
// The configuration is persisted through the coalescing config-save worker to avoid blocking the UI thread.
void SyncWithCurrentView(AppController& app, UiDrawSession& d, const ViewsStore& store, bool pushHistory,
                         smatchet::sync::SyncMode mode) {
    // Pillar 2 (#2145): `ConfigManager::Save` funnels into `WriteConfigJson` (io mutex +
    // ScopedFileLock + atomic whole-file replace). This helper sits on the view/sync path and ran
    // that write inline on the frame thread every time a view was synced — the repeating half of
    // the #2026 violation pair that was missed there. Route it through the coalescing config-save
    // worker (started/stopped by AppController, so nothing outlives it). `d.cfg` is already
    // up to date in memory and `SyncWithBackend` reads it by pointer, so the sync below and every
    // downstream fetcher see exactly the same values as before; only the disk write is deferred.
    smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    if (pushHistory)
        d.navHistory.Push(NavigationEntry{d.cfg.JqlQuery});
    if (app.IsPaneSyncLive(d.focusedPaneId) || app.GetPaneLastSyncSessionStats(d.focusedPaneId).RequestId != 0) {
        // The pane's rows answer this query from now on: a focus switch back compares it with the view's. After a
        // failed sync this also stops the timed retry, which would run the saved query over it. A pane that never ran
        // a sync is left to its first one, which also loads its saved rows.
        app.RecordPaneSyncKick(d.focusedPaneId, d.cfg.JqlQuery);
    }
    app.SyncWithBackendMode(&d.cfg, &store, mode);
}
