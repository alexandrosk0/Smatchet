#include "SmatchetUI.h"
#include "SmatchetActiveProjectGridIds.h"
#include "SmatchetActiveProjectGridUi_Internal.h"
#include "SmatchetGridReadOnlyCue.h"
#include "SmatchetGridPaneWindows.h" // detail::PaneViewSelfRepairAllowed (HIGH-1) + ChoosePaneColumnsSource
#include "SmatchetGridUiSupport.h"
#include "SmatchetViewsDashboardUi_detail.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=this sibling TU is a byte-identical god-file-split carve-out of SmatchetActiveProjectGridUi.cpp and needs the full AppController to drive ctx.app.* on the grid table/cell paths — same shape as the AnnotateAnalysisUi_Modals/_Window split; owner=orchestrator; revisit=when the grid draw context is narrowed to an interface)
#include "AppController.h"
#include "ConfigManager.h"
#include "IssueDraft.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerHttpUtils.h"
#include "Logger.h"
#include "ITrackerCollaboration.h" // TrackerIssueComment — comments-cell lazy tooltip fetch
#include "SmatchetFieldRender.h"
#include "SmatchetInputModifierBridge.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "SmatchetTheme.h"
#include "SmatchetToast.h"
#include "StringUtil.h"
#include "TicketFieldEditor.h"
#include "TicketGridModel.h"
#include "Tracker/CommentBlobFormatPure.h"
#include "Ui/IssueWebAddress.h"
#include "Ui/SmatchetFieldViewerKindPure.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetTooltipWheelRouter.h"
#include "Ui/ActionKeysPure.h"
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

// Space was pressed this frame and is the grid's: not while a toolbar control holds the
// keyboard cursor, nor in the frame the key opened that control's popup.
bool GridTakesSpace() {
    return ImGui::IsKeyPressed(ImGuiKey_Space, false) && !GridToolbarHasKeyboardCursor() &&
           !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}

// Shift+Space gesture: promote the row containing the active cell to a whole-row
// selection (added to whatever is already selected). Extracted from
// drawActiveProjectGridRectSelKeys to keep that helper under the function-size cap.
template <class RectSelT>
static void PromoteActiveRowToSelection(GridPane& pane, RectSelT& sel, const std::vector<CachedTicket>& tickets,
                                        std::uint64_t gridSortSig) {
    int activeRow = -1;
    if (sel.PrimaryRow >= 0) {
        activeRow = sel.PrimaryRow;
    } else if (sel.Active) {
        activeRow = sel.AnchorRow;
    } else if (!pane.gridState.ActiveIssueId.empty()) {
        const auto& indices = pane.filteredIndices;
        for (size_t i = 0; i < indices.size(); ++i) {
            const size_t ti = indices[i];
            if (ti < tickets.size() && tickets[ti].id == pane.gridState.ActiveIssueId) {
                activeRow = static_cast<int>(i);
                break;
            }
        }
    }
    if (activeRow >= 0) {
        sel.Rows.insert(activeRow);
        sel.PrimaryRow = activeRow;
        sel.Clear();
        sel.SortSignature = gridSortSig;
    }
}

// Whether the tracker lets this user write the field on this issue, asked of the pane's own tracker: with another pane
// focused, the focused tracker's answer is about other issues. The row's own type is passed, so nothing scans the
// ticket list per cell.
bool PaneAllowsFieldEdit(const ActiveProjectDrawCtx& ctx, const CachedTicket& ticket, const std::string& fieldId,
                         const TrackerField* fieldMeta) {
    return ctx.app.CanEditFieldForIssueWithType(ctx.cacheBackendKey, ticket.id, fieldId, fieldMeta,
                                                ToLowerAsciiCopy(TrimCopy(ticket.GetFieldValueRef("issuetype"))));
}

// Esc was pressed and nothing else took it. A dialog over the grid counts as the grid window being focused, so without
// this the Esc that cancels the dialog also clears the selection it is about. A plain popup (a cell's right-click menu)
// is already closed by ImGui when the frame starts, so what was open last frame counts too.
bool EscapeIsTheGrids(const GridPane& pane) {
    return ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !pane.gridState.EditBusyLastFrame &&
           !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
}

// --- Comments-cell hover tooltip ------------------------------------------------------------
// The tooltip text is NEVER built during a frame: it is the precomputed fieldValues["comment"]
// blob (Jira search mapper at load / UpdateCachedCommentsFromThread post-back), referenced
// zero-copy via GetFieldValueRef. Backends whose issue-list payload carries no bodies
// (GitHub/Plane) get it from a one-shot background fetch on FIRST hover, below.

// Dedup state lives on GridPane (CommentsTooltipFetchKicked / CommentsTooltipFetchRevision,
// see GridPane.h) — per-pane because issue ids are only unique within one backend's snapshot
// and a sibling pane's hover must not reset another pane's guard, and keyed on the pane's
// monotonic snapshotRevision, never a snapshot address (allocator reuse would ABA-match a
// genuinely new snapshot and wedge the guard until restart).

// Pillar 2 — fetch the thread on a worker, format+store on the UI-thread post-back. Mirrors
// the comments modal's worker pattern (capture by value; AppController& and the UiDrawSession
// outlive the app). FetchIssueComments latches the FOCUSED backend and
// UpdateCachedCommentsFromThread writes into the FOCUSED snapshot, so callers only kick from the
// focused pane (pane.focused mirrors d.focusedPaneId), and the post-back drops the result when
// focus moved, or when that pane's cache key by then names another tracker, site or Linear user:
// issue ids are only unique within one site, and one user's answer is not another's to keep. A
// dropped id stays in the pane's kicked set; the pane's next (backendKey, revision) pair clears it
// and re-arms one fetch. Accepted residual (same class the comments modal accepts):
// a focus flip AWAY AND BACK inside the worker's flight window can still latch the other
// backend for the fetch itself — needs a backend-pinned fetch API to close fully.
void KickCommentsTooltipFetch(AppController& app, UiDrawSession& d, const std::string& paneId,
                              const std::string& paneCacheKey, const std::string& issueId) {
    AppController* appPtr = &app;
    UiDrawSession* dPtr = &d;
    const std::string capturedPaneId = paneId;
    const std::string capturedCacheKey = paneCacheKey;
    const std::string capturedIssueId = issueId;
    app.LaunchBackgroundTask([appPtr, dPtr, capturedPaneId, capturedCacheKey, capturedIssueId]() {
        std::vector<TrackerIssueComment> comments;
        std::string err;
        bool ok = false;
        UnpackResult(appPtr->FetchIssueComments(capturedIssueId), ok, comments, err);
        if (!ok) {
            return; // id stays in the kicked set — no retry until the pane's next snapshot
        }
        appPtr->PostToMainThread(
            [appPtr, dPtr, capturedPaneId, capturedCacheKey, capturedIssueId, comments = std::move(comments)]() {
                if (dPtr->focusedPaneId != capturedPaneId) {
                    return; // focus moved mid-flight — don't write into a different pane's snapshot
                }
                appPtr->UpdateCachedCommentsFromThread(capturedCacheKey, capturedIssueId, comments);
            });
    });
}

// The first-hover lazy fetch runs only for a blob not yet fetched or one an older version made from
// GitHub HTML (it stays on screen until the new one is there), from the focused pane, and never
// while the tracker is offline (Pillar 6): it would only spend the retry window, and with no kick
// recorded the first hover after reconnecting fetches.
bool ShouldLazyFetchCommentsTooltip(const AppController& app, const GridPane& pane, const std::string& backendKey,
                                    const CachedTicket& ticket) {
    static const std::string kNoThread;
    const auto thread = ticket.fieldRichValues.find(kCommentThreadRichKey);
    return smatchet::tracker::ShouldFetchCommentsForTooltip(
        pane.focused, app.IsTrackerOffline(), backendKey, ticket.GetFieldValueRef("comment"),
        thread != ticket.fieldRichValues.end() ? thread->second : kNoThread);
}

// Hover tooltip for the comments cell. `commentBlob` is the precomputed Markdown thread
// (empty → not yet fetched / no comments) — this function only references it. It renders
// through the shared description-tooltip path (RenderMarkdownTooltip), which caps a long
// thread at half the screen with the newest comments (top of the blob) on-frame.
void RenderCommentsCellTooltip(const std::string& commentBlob) {
    if (commentBlob.empty()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("comments.cell_tooltip", "View / post comments"));
        return;
    }
    // Blobs are Markdown ("**Author** ..."); one cached before that change still starts with
    // "[Author] date" and is rendered through the plain-activity conversion until it refreshes.
    if (commentBlob[0] == '[') {
        RenderPlainActivityTooltip(commentBlob);
    } else {
        RenderMarkdownTooltip(commentBlob);
    }
}

/// Which viewer cell the current left press started on, and that press's time (it identifies the
/// press: io.MouseClickedTime changes on every new press). A release opens the viewer only when this
/// press began on the same cell with no Ctrl/Shift held — so a click that merely closes a popup (the
/// press frame is blocked by it) or a press that started elsewhere never opens one.
struct ViewerCellPress {
    std::string CellKey;
    double PressTime = -1.0;
};
ViewerCellPress s_viewerCellPress;

/// Click handling for a field with a viewer window (History). The hit area is the whole cell width,
/// like the comments cell's Selectable, not only the drawn text. Call right after the cell's group.
void HandleViewerCellClick(AppController& app, const CachedTicket& ticket, const std::string& fieldId,
                           const std::string& cellKey, float cellWidth) {
    const ImVec2 groupMin = ImGui::GetItemRectMin();
    const ImVec2 groupMax = ImGui::GetItemRectMax();
    const bool hovered =
        ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(groupMin, ImVec2(groupMin.x + cellWidth, groupMax.y));
    if (!hovered) {
        return;
    }
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (!ImGuiEffectiveKeyCtrl() && !ImGuiEffectiveKeyShift()) {
            s_viewerCellPress.CellKey = cellKey;
            s_viewerCellPress.PressTime = io.MouseClickedTime[ImGuiMouseButton_Left];
        }
        return;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && s_viewerCellPress.CellKey == cellKey &&
        s_viewerCellPress.PressTime == io.MouseClickedTime[ImGuiMouseButton_Left] &&
        !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left)) {
        s_viewerCellPress = ViewerCellPress{};
        OpenFieldViewerForField(app, ticket, fieldId);
    }
}

// --- Pending-edit cue (delta sync follow-up) ---------------------------------------------------------
// A delta reload serves a row with an unconfirmed local edit as unchanged, so the grid says so: the key cell gets
// "pending" (or red "not sent" when an edit or action will not land by itself) and the cell of a queued field edit
// a "~" (or red "!") badge. Both come from the lookups of Sync/PendingOverlayPure.h on the index
// RefreshPendingOverlay keeps current (built from the in-memory queue snapshots: no SQLite on the UI thread), and
// both tooltips point at the Offline Queue panel.
const ImVec4 kPendingQueuedColor(0.95f, 0.75f, 0.35f, 1.0f);
const ImVec4 kPendingAttentionColor(1.0f, 0.35f, 0.35f, 1.0f);

void DrawPendingRowCue(const smatchet::sync::PendingRowCue& cue, float keyOriginX, float rowY, float keyIndent,
                       const std::string& issueKey, float cellWidth) {
    using smatchet::sync::PendingEditStatus;
    if (cue.Status == PendingEditStatus::None) {
        return;
    }
    const bool attention = cue.Status == PendingEditStatus::NeedsAttention;
    const char* const label = attention ? SmatchetLocalization::T("grid.pending.not_sent", "not sent")
                                        : SmatchetLocalization::T("grid.pending.queued", "pending");
    const ImVec2 labelSize = ImGui::CalcTextSize(label);
    const float rightX = keyOriginX + cellWidth;
    const float afterKeyX =
        keyOriginX + keyIndent + ImGui::CalcTextSize(issueKey.c_str()).x + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    const float labelX = (std::max)(keyOriginX, (std::min)(afterKeyX, rightX - labelSize.x));
    ImGui::SetCursorScreenPos(ImVec2(labelX, rowY));
    ImGui::PushStyleColor(ImGuiCol_Text, attention ? kPendingAttentionColor : kPendingQueuedColor);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    NotePendingRowCueDrawn(issueKey, attention);
    // The key's Selectable spans the cell and owns the hover, so the label tests its own rect.
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax())) {
        const char* const tip =
            attention ? SmatchetLocalization::Format("grid.pending.not_sent_tip",
                                                     "%d local change(s) to this issue will not be sent by "
                                                     "themselves (failed, held for review or in conflict). "
                                                     "Open the Offline Queue panel to retry, resolve or discard.",
                                                     cue.Count)
                      : SmatchetLocalization::Format("grid.pending.queued_tip",
                                                     "%d local change(s) to this issue are waiting to be sent "
                                                     "to the tracker. The values shown are yours. See the "
                                                     "Offline Queue panel.",
                                                     cue.Count);
        ImGui::SetTooltip("%s", tip);
    }
}

/// Fills the badge of a value cell whose field has an unconfirmed local edit, unless a write-state badge (saving,
/// saved, failed) is already showing (`showBadge`), which wins. A row without a cue costs one comparison per cell.
void PendingCellBadge(const ActiveProjectDrawCtx& ctx, const std::string& issueKey, const std::string& fieldId,
                      bool& showBadge, ImVec4& color, std::string& text, std::string& tooltip) {
    using smatchet::sync::PendingEditStatus;
    if (showBadge) {
        return;
    }
    const PendingEditStatus status = smatchet::sync::PendingCellCueFor(ctx.d.pendingOverlay, ctx.currentRowPending,
                                                                       ctx.cacheBackendKey, issueKey, fieldId);
    if (status == PendingEditStatus::None) {
        return;
    }
    showBadge = true;
    const bool attention = status == PendingEditStatus::NeedsAttention;
    color = attention ? kPendingAttentionColor : kPendingQueuedColor;
    text = smatchet::sync::PendingCellGlyph(status);
    tooltip = attention ? SmatchetLocalization::T("grid.pending.cell_not_sent_tip",
                                                  "This edit was not sent and needs attention. Open the Offline "
                                                  "Queue panel to retry, resolve or discard it.")
                        : SmatchetLocalization::T("grid.pending.cell_queued_tip",
                                                  "This edit is waiting to be sent to the tracker; the value shown "
                                                  "is yours. See the Offline Queue panel.");
}

// A cell whose save the tracker rejected reopens with the rejected value (#31): the text editor reads it, and the
// tracker's message, from the grid state for the span of the cell's draw. Sets nothing when the cell has no such entry.
void BindRejectedCellFeedback(SpreadsheetState& gridState,
                              const std::unordered_map<std::string, CellWriteFeedback>& feedbackByKey,
                              std::unordered_map<std::string, CellWriteFeedback>::const_iterator it) {
    if (it == feedbackByKey.end() || it->second.State != CellWriteState::Error || it->second.RejectedValue.empty()) {
        return;
    }
    gridState.CellRejectedValue = &it->second.RejectedValue;
    gridState.CellRejectedMessage = &it->second.Message;
}

// The phone's key cell opens the ticket, so it is underlined as a link is. In the text's own colour: it stays readable
// on every theme. The key's Selectable is the last item.
void DrawKeyLinkLine(const std::string& id) {
    const ImVec2 min(ImGui::GetCursorScreenPos().x, ImGui::GetItemRectMin().y);
    const float width = ImGui::CalcTextSize(id.c_str(), id.c_str() + id.size()).x;
    const float y = (min.y + ImGui::GetItemRectMax().y + ImGui::GetFontSize()) * 0.5f;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, y), ImVec2(min.x + width, y), ImGui::GetColorU32(ImGuiCol_Text),
                                        ImMax(1.0f, ImGui::GetFontSize() / 16.0f));
}

} // namespace

void SmatchetUI::drawActiveProjectGridCell(ActiveProjectDrawCtx& ctx, const CachedTicket& ticket,
                                           const TicketGridColumn& column, int clippedRow, int colIndex,
                                           bool idKeySelectableSelected, bool activeIssueWasThisRow, float rowHeight) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    GridPane& pane = ctx.pane;
    const bool readOnlyMode = ctx.readOnlyMode;

    if (!ImGui::TableSetColumnIndex(colIndex)) {
        if (!pane.gridState.IsEditingField(ticket.id, column.FieldId)) {
            // Horizontally clipped columns must still contribute layout height or row height
            // tracks only visible cells (ImGui::TableSetColumnIndex doc).
            ImGui::Dummy(ImVec2(1.0f, rowHeight));
            return;
        }
    }

    // Captured before any widget advances the cursor so rect-
    // select hit boxes cover the entire column cell area
    // (not just the rendered text / widget extent).
    const ImVec2 cellOriginForSel = ImGui::GetCursorScreenPos();
    const float cellWidthForSel = ImGui::GetContentRegionAvail().x;

    if (column.ColumnKind == TicketGridColumn::Kind::Id) {
        ImVec2 cellGroupMin(0.0f, 0.0f);
        ImVec2 cellGroupMax(0.0f, 0.0f);
        // Parent-hierarchy nesting: indent the key by depth (FS parity: 20 px per level).
        const float hierarchyIndent = static_cast<float>(ctx.currentRowDepth) * 20.0f;
        if (hierarchyIndent > 0.0f) {
            ImGui::Indent(hierarchyIndent);
        }
        ImGui::BeginGroup();
        if (ImGui::Selectable(ticket.id.c_str(), idKeySelectableSelected, ImGuiSelectableFlags_AllowDoubleClick)) {
            if (!ImGuiEffectiveKeyCtrl()) {
                pane.gridState.SetActiveIssue(ticket.id);
            }
            if (ImGui::IsMouseDoubleClicked(0)) {
                app.OpenUrl(IssueWebAddress(
                    ticket, [&app, &d](const std::string& key) { return app.BuildIssueBrowseUrl(d.cfg, key); }));
            }
        }
        if (ctx.embedded) {
            DrawKeyLinkLine(ticket.id);
        }
        DrawPendingRowCue(ctx.currentRowPending, cellOriginForSel.x, cellOriginForSel.y, hierarchyIndent, ticket.id,
                          cellWidthForSel);
        ImGui::EndGroup();
        if (hierarchyIndent > 0.0f) {
            ImGui::Unindent(hierarchyIndent);
        }
        cellGroupMin = ImGui::GetItemRectMin();
        cellGroupMax = ImGui::GetItemRectMax();
        const GridKeyCellMenuCtx keyMenu{&ctx.tickets,      &pane.filteredIndices,   &ctx.columns,
                                         &ctx.catalogIndex, &pane.gridState.RectSel, clippedRow};
        DrawGridCellRightClickPopups(BuildCellKey(ticket.id, "id"), ticket.id, std::string(), column.Label, ticket.id,
                                     std::string(), &app, &d, readOnlyMode, &ticket, &keyMenu);
        // On a phone the key is the way into Details: the whole height of the row takes the tap, not only the text.
        const float rowEdge = ctx.embedded ? ImGui::GetStyle().CellPadding.y : 0.0f;
        handleActiveProjectCellRectSel(ctx, clippedRow, colIndex, cellOriginForSel.x, cellWidthForSel,
                                       cellGroupMin.y - rowEdge, cellGroupMax.y + rowEdge, true, ticket.id,
                                       activeIssueWasThisRow);
        return;
    }

    drawActiveProjectGridValueCell(ctx, ticket, column, clippedRow, colIndex, cellOriginForSel.x, cellWidthForSel);
}

// Data (non-Id) grid-cell render: write-state badge + saving/editable value + trailing rect-select.
// Split out of drawActiveProjectGridCell under the function-size cap; behaviour-identical (cell
// geometry arrives as floats and the rect-select hit flags write back through the ctx references).
void SmatchetUI::drawActiveProjectGridValueCell(ActiveProjectDrawCtx& ctx, const CachedTicket& ticket,
                                                const TicketGridColumn& column, int clippedRow, int colIndex,
                                                float cellOriginX, float cellWidth) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    GridPane& pane = ctx.pane;
    const TrackerFieldCatalogIndex& catalogIndex = ctx.catalogIndex;
    const bool readOnlyMode = ctx.readOnlyMode;
    std::vector<PendingFieldEdit>& pendingEdits = ctx.pendingEdits;

    ImVec2 cellGroupMin(0.0f, 0.0f);
    ImVec2 cellGroupMax(0.0f, 0.0f);

    // Zero-copy view (Pillar 1): this runs for EVERY visible cell every frame, and the by-value
    // GetFieldValue copy was a heap alloc per cell per frame. Safe to hold across the cell draw:
    // `ticket` refs the pane's latched ticketsSnapshot (kept alive for the whole draw), and any
    // mid-frame UpdateTicket publishes a NEW snapshot vector rather than mutating this one.
    const std::string& currentValue = ticket.GetFieldValueRef(column.FieldId);
    const TrackerField* fieldMeta = catalogIndex.Find(column.FieldId);
    const float cellStartY = ImGui::GetCursorScreenPos().y;
    const float cellRightX = ImGui::GetCursorScreenPos().x + cellWidth;
    const float valueAvailWidth = cellRightX - ImGui::GetCursorScreenPos().x;
    const std::string cellKey = BuildCellKey(ticket.id, column.FieldId);
    // The pane's shared menu context (built once before the row loop): a cell sets only its row and field.
    ctx.cellMenu.clickedRow = clippedRow;
    ctx.cellMenu.clickedCol = colIndex;
    ctx.cellMenu.field = fieldMeta;
    // Skip map lookup when feedback map is empty (common case) — avoids the key and the hash (§3.1 item 57).
    const auto feedbackIt =
        d.cellFeedbackByKey.empty()
            ? d.cellFeedbackByKey.end()
            : d.cellFeedbackByKey.find(CellWriteKey(ctx.cacheBackendKey, ticket.id, column.FieldId));
    const bool isSavingThisCell =
        feedbackIt != d.cellFeedbackByKey.end() && feedbackIt->second.State == CellWriteState::Saving;

    bool showBadge = false;
    ImVec4 badgeColor(1.0f, 1.0f, 1.0f, 1.0f);
    std::string badgeText;
    std::string badgeTooltip;
    if (feedbackIt != d.cellFeedbackByKey.end() && feedbackIt->second.State == CellWriteState::Error &&
        !feedbackIt->second.Message.empty()) {
        showBadge = true;
        badgeColor = ImVec4(1.0f, 0.35f, 0.35f, 1.0f);
        badgeText = "!";
        badgeTooltip = feedbackIt->second.Message;
    } else if (feedbackIt != d.cellFeedbackByKey.end() && feedbackIt->second.State == CellWriteState::Success) {
        showBadge = true;
        badgeColor = ImVec4(0.55f, 0.85f, 0.55f, 1.0f);
        badgeText = "OK";
        badgeTooltip = "Saved";
    }
    PendingCellBadge(ctx, ticket.id, column.FieldId, showBadge, badgeColor, badgeText, badgeTooltip);

    if (isSavingThisCell) {
        showBadge = true;
        badgeColor = ImVec4(0.95f, 0.75f, 0.35f, 1.0f);
        badgeText = "...";
        badgeTooltip = "Saving...";
        ImGui::BeginGroup();
        const std::string saveDisplay = DisplayValueForTrackerDateField(
            column.FieldId, fieldMeta, currentValue, d.cfg.DateFormatOption, d.cfg.DateCompactRelativeThresholdDays);
        const bool isDescriptionField =
            !column.FieldId.empty() && (column.FieldId.find("description") != std::string::npos ||
                                        column.FieldId.find("Description") != std::string::npos);
        // Description tooltip needs the raw markdown source so the markdown
        // preview pipeline can parse it; date-like fields show the full ISO.
        const std::string* saveTip = (column.IsDateLike || isDescriptionField) ? &currentValue : nullptr;
        RenderClippedFieldText(saveDisplay, valueAvailWidth, d.cfg.EnableFieldOverflowTooltips, true, saveTip,
                               isDescriptionField, &column.FieldId);
        ImGui::EndGroup();
        cellGroupMin = ImGui::GetItemRectMin();
        cellGroupMax = ImGui::GetItemRectMax();
        DrawGridCellRightClickPopups(cellKey, ticket.id, column.FieldId, column.Label, currentValue,
                                     ticket.GetFieldRichValue(column.FieldId), &app, &d, readOnlyMode, &ticket,
                                     &ctx.cellMenu);
    } else if (column.FieldId == "comments") {
        // issue-comments PR-A — backend-agnostic comments cell. Comments are read-only (editmeta
        // marks the field non-editable), so this bypasses the field-edit path entirely. The count
        // comes from the cached fieldValues["comments"] — NO per-row network during sync; a backend
        // whose list payload has no count yet (Plane pre-first-hover) renders icon-only, so the
        // icon-only branch must handle empty/non-numeric.
        ImGui::BeginGroup();
        bool isNumber = !currentValue.empty();
        for (size_t ci = 0; ci < currentValue.size(); ++ci) {
            if (currentValue[ci] < '0' || currentValue[ci] > '9') {
                isNumber = false;
                break;
            }
        }
        // 0xF0 0x9F 0x92 0xAC == U+1F4AC SPEECH BALLOON (💬). Visible label built in a stack
        // buffer — no per-frame heap alloc (Pillar 1: this runs for every visible comments cell
        // every frame). Per-row uniqueness comes from PushID; the "###cmt" suffix keeps the
        // Selectable's ImGui id INDEPENDENT of the visible count, so a count update landing
        // mid-click (the lazy-fetch post-back) cannot change the id between press and release
        // and swallow the click.
        char label[32];
        if (isNumber) {
            std::snprintf(label, sizeof(label), "\xf0\x9f\x92\xac %s###cmt", currentValue.c_str());
        } else {
            std::snprintf(label, sizeof(label), "\xf0\x9f\x92\xac###cmt");
        }
        ImGui::PushID(ticket.id.c_str());
        if (ImGui::Selectable(label, false, ImGuiSelectableFlags_None, ImVec2(valueAvailWidth, 0.0f))) {
            OpenFieldViewerForField(app, ticket, column.FieldId);
        }
        ImGui::PopID();
        if (ImGui::IsItemHovered()) {
            // issue-comments fix (#1291) — on hover show the full thread, wrapped. The text is
            // fieldValues["comment"]: precomputed by the Jira search mapper at load, or stored by
            // UpdateCachedCommentsFromThread after a background fetch — referenced zero-copy here,
            // NEVER built per frame. Backends whose list payload carries no bodies (GitHub/Plane)
            // get a one-shot lazy fetch on first hover; until it lands (or when an issue simply has
            // no comments) the cheap localized static hint shows instead.
            const std::string& commentBlob = ticket.GetFieldValueRef("comment");
            // Kick only from the FOCUSED pane: the fetch resolves the focused backend and the
            // post-back writes the focused snapshot, so an unfocused pane's hover keeps the
            // static hint until the pane is focused (see KickCommentsTooltipFetch).
            if (ShouldLazyFetchCommentsTooltip(app, pane, ctx.cacheBackendKey, ticket)) {
                // New snapshot for this pane (re-sync / backend swap / project switch) → allow
                // one fresh kick per issue: the rebuilt cache may have wiped a lazily-fetched
                // blob. Keyed on the (backendKey, revision) PAIR: per-context revision counters
                // each start at 0, so a backend switch alone could land on an equal revision.
                if (pane.CommentsTooltipFetchRevision != pane.snapshotRevision ||
                    pane.CommentsTooltipFetchBackendKey != pane.backendKey) {
                    pane.CommentsTooltipFetchRevision = pane.snapshotRevision;
                    pane.CommentsTooltipFetchBackendKey = pane.backendKey;
                    pane.CommentsTooltipFetchKicked.clear();
                }
                // A cached count of "0" already proves the thread is empty — no fetch to run.
                if (currentValue != "0" && pane.CommentsTooltipFetchKicked.insert(ticket.id).second) {
                    KickCommentsTooltipFetch(app, d, pane.id, ctx.cacheBackendKey, ticket.id);
                }
            }
            RenderCommentsCellTooltip(commentBlob);
        }
        ImGui::EndGroup();
        cellGroupMin = ImGui::GetItemRectMin();
        cellGroupMax = ImGui::GetItemRectMax();
        DrawGridCellRightClickPopups(cellKey, ticket.id, column.FieldId, column.Label, currentValue,
                                     ticket.GetFieldRichValue(column.FieldId), &app, &d, readOnlyMode, &ticket,
                                     &ctx.cellMenu);
    } else {
        const bool allowEditsForCell =
            !readOnlyMode && column.NeedsAllowEditsCheck && PaneAllowsFieldEdit(ctx, ticket, column.FieldId, fieldMeta);
        ImGui::BeginGroup();
        BindRejectedCellFeedback(ctx.pane.gridState, d.cellFeedbackByKey, feedbackIt);
        TicketFieldEditor::RenderFieldCell(app, ticket, column, colIndex, fieldMeta, currentValue, valueAvailWidth,
                                           d.cfg.EnableFieldOverflowTooltips, allowEditsForCell, ctx.pane.gridState,
                                           pendingEdits, d.trackerGridAsync, d.cfg.DateFormatOption,
                                           d.cfg.DateCompactRelativeThresholdDays, d.cfg.SingleClickToEditGridCells,
                                           ctx.catalogProjectKey, ctx.cacheBackendKey);
        ctx.pane.gridState.CellRejectedValue = nullptr;
        ctx.pane.gridState.CellRejectedMessage = nullptr;
        ImGui::EndGroup();
        DrawReadOnlyCellCue(ctx, column, allowEditsForCell);
        // Fields with a viewer window (History) open it on a plain left click: the release must not end
        // a drag (rect-selection) and Ctrl/Shift stay multi-select. The hover tooltip is unchanged.
        if (SmatchetFieldViewer::HasFieldViewer(column.FieldId)) {
            HandleViewerCellClick(app, ticket, column.FieldId, cellKey, valueAvailWidth);
        }
        cellGroupMin = ImGui::GetItemRectMin();
        cellGroupMax = ImGui::GetItemRectMax();
        DrawGridCellRightClickPopups(cellKey, ticket.id, column.FieldId, column.Label, currentValue,
                                     ticket.GetFieldRichValue(column.FieldId), &app, &d, readOnlyMode, &ticket,
                                     &ctx.cellMenu);
    }

    if (showBadge) {
        const ImVec2 textSize = ImGui::CalcTextSize(badgeText.c_str());
        const float badgeX = (std::max)(ImGui::GetCursorScreenPos().x, cellRightX - textSize.x);
        ImGui::SetCursorScreenPos(ImVec2(badgeX, cellStartY));
        ImGui::PushStyleColor(ImGuiCol_Text, badgeColor);
        ImGui::TextUnformatted(badgeText.c_str());
        ImGui::PopStyleColor();
        if (!badgeTooltip.empty() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", badgeTooltip.c_str());
        }
    }

    handleActiveProjectCellRectSel(ctx, clippedRow, colIndex, cellOriginX, cellWidth, cellGroupMin.y, cellGroupMax.y,
                                   false, ticket.id, false);
}

// Whether the cell at (shown row, drawn column) opens an editor: an editor column the tracker lets this user write for
// this issue, in a view that is not read-only. The same test the cell draw makes (`allowEditsForCell`), so a key that
// starts an edit, or a commit-and-move that skips read-only cells, agrees with what a click would do.
bool GridCellEditable(ActiveProjectDrawCtx& ctx, int row, int col) {
    const auto& shown = ctx.pane.filteredIndices;
    if (ctx.readOnlyMode || row < 0 || col < 0 || static_cast<size_t>(row) >= shown.size() ||
        static_cast<size_t>(col) >= ctx.columns.size() || shown[static_cast<size_t>(row)] >= ctx.tickets.size()) {
        return false;
    }
    const TicketGridColumn& column = ctx.columns[static_cast<size_t>(col)];
    switch (column.Plan) {
    case TicketGridColumn::RenderPlan::TextEditor:
    case TicketGridColumn::RenderPlan::SingleSelect:
    case TicketGridColumn::RenderPlan::MultiSelect:
    case TicketGridColumn::RenderPlan::Cascading:
    case TicketGridColumn::RenderPlan::Labels:
    case TicketGridColumn::RenderPlan::DateTimeEditor:
        break;
    default:
        return false;
    }
    if (column.ColumnKind == TicketGridColumn::Kind::Id || !column.NeedsAllowEditsCheck) {
        return false;
    }
    const CachedTicket& ticket = ctx.tickets[shown[static_cast<size_t>(row)]];
    return PaneAllowsFieldEdit(ctx, ticket, column.FieldId, ctx.catalogIndex.Find(column.FieldId));
}

// Makes anchor..extent (shown row, drawn column; inclusive, any order) the pane's cell range, snapshotting the
// identities of its rows and columns (SpreadsheetState::SetRange). Runs on a gesture, never per cell.
static void SetPaneCellRange(ActiveProjectDrawCtx& ctx, int anchorRow, int anchorCol, int extentRow, int extentCol) {
    const GridShownRowIds shownIds{ctx.pane.filteredIndices, ctx.tickets};
    const GridDrawnColumnFieldIds columnIds{ctx.columns};
    ctx.pane.gridState.RectSel.SetRange(anchorRow, anchorCol, extentRow, extentCol,
                                        static_cast<int>(ctx.pane.filteredIndices.size()), shownIds,
                                        static_cast<int>(ctx.columns.size()), columnIds);
}

// A press on a row's key cell: the row-header gestures (Shift = range of rows, Ctrl = toggle, plain = this row). The
// key cell is also a cell, so it becomes the active cell.
static void ApplyKeyCellClick(ActiveProjectDrawCtx& ctx, int rowIdx, int colIdx, const std::string& issueId,
                              bool activeIssueWasThisRow, bool shiftHeld, bool ctrlHeld) {
    SpreadsheetState& gs = ctx.pane.gridState;
    auto& sel = gs.RectSel;
    if (!issueId.empty()) {
        gs.SetActiveCell(issueId, GridDrawnColumnFieldIds{ctx.columns}(colIdx), rowIdx, colIdx, ctx.gridSortSig);
    }
    if (shiftHeld) {
        const int anchorRow = (sel.PrimaryRow >= 0) ? sel.PrimaryRow : rowIdx;
        std::set<int> baseBefore = sel.Rows;
        const int lo = (anchorRow < rowIdx) ? anchorRow : rowIdx;
        const int hi = (anchorRow > rowIdx) ? anchorRow : rowIdx;
        for (int i = lo; i <= hi; ++i)
            sel.Rows.insert(i);
        sel.PrimaryRow = anchorRow;
        sel.DragRowMode = true;
        sel.DragStartRow = anchorRow;
        sel.DragBaseRows = std::move(baseBefore);
        sel.Clear(); // the row gesture replaces any cell range
        sel.Dragging = true;
    } else if (ctrlHeld) {
        auto it = sel.Rows.find(rowIdx);
        if (it == sel.Rows.end()) {
            sel.Rows.insert(rowIdx);
        } else {
            sel.Rows.erase(it);
            if (activeIssueWasThisRow) {
                gs.ClearActiveCell();
            }
        }
        sel.PrimaryRow = rowIdx;
        sel.DragRowMode = false;
        sel.DragStartRow = -1;
        sel.DragBaseRows.clear();
        sel.Clear();
    } else {
        sel.Rows.clear();
        sel.Rows.insert(rowIdx);
        sel.PrimaryRow = rowIdx;
        sel.DragRowMode = true;
        sel.DragStartRow = rowIdx;
        sel.DragBaseRows.clear();
        sel.Clear();
        sel.Dragging = true;
    }
}

// A press on a value cell. Shift grows the range from its anchor (from the active cell when there is no range yet; the
// active cell stays where it is, and a drag from here keeps extending it). A plain press makes the cell the active
// cell and starts a one-cell range (selecting never edits: the editor opens on the cell's own release gesture, not
// here); a drag extends the range.
static void ApplyValueCellClick(ActiveProjectDrawCtx& ctx, int rowIdx, int colIdx, const std::string& issueId,
                                bool extendRange) {
    SpreadsheetState& gs = ctx.pane.gridState;
    auto& sel = gs.RectSel;
    if (extendRange) {
        const int anchorRow = sel.Active ? sel.AnchorRow : gs.ActiveRow;
        const int anchorCol = sel.Active ? sel.AnchorCol : gs.ActiveCol;
        sel.Rows.clear();
        sel.PrimaryRow = -1;
        SetPaneCellRange(ctx, anchorRow, anchorCol, rowIdx, colIdx);
        sel.DragRowMode = false;
    } else {
        sel.ClearAll();
        if (!issueId.empty()) {
            gs.SetActiveCell(issueId, GridDrawnColumnFieldIds{ctx.columns}(colIdx), rowIdx, colIdx, ctx.gridSortSig);
        }
        SetPaneCellRange(ctx, rowIdx, colIdx, rowIdx, colIdx);
    }
    sel.Dragging = sel.Active;
}

// The mouse is held over (rowIdx, colIdx) during a drag: extend the gesture that is under way.
static void ExtendCellDrag(ActiveProjectDrawCtx& ctx, int rowIdx, int colIdx) {
    auto& sel = ctx.pane.gridState.RectSel;
    if (sel.DragRowMode) {
        const int lo = (sel.DragStartRow < rowIdx) ? sel.DragStartRow : rowIdx;
        const int hi = (sel.DragStartRow > rowIdx) ? sel.DragStartRow : rowIdx;
        sel.Rows = sel.DragBaseRows;
        for (int i = lo; i <= hi; ++i)
            sel.Rows.insert(i);
    } else if (sel.Active && (rowIdx != sel.ExtentRow || colIdx != sel.ExtentCol)) {
        SetPaneCellRange(ctx, sel.AnchorRow, sel.AnchorCol, rowIdx, colIdx);
    }
}

// What a cell shows of the selection: a multi-cell range or a selected row is filled; the active cell always gets the
// focus ring (2 px, so it is not colour-only), unless its own editor is open. Two int compares and two byte reads per
// cell, no allocation. Then the scroll request of a keyboard move: the row's ID cell is always drawn (frozen), so it
// carries the request even when the target column is scrolled out of view and its own cell is clipped.
static void DrawCellSelectionMarks(ActiveProjectDrawCtx& ctx, int rowIdx, int colIdx, bool isIdCol,
                                   const std::string& issueId, const ImVec2& hitMin, const ImVec2& hitMax) {
    SpreadsheetState& gs = ctx.pane.gridState;
    const auto& sel = gs.RectSel;
    if (sel.RowSelected(rowIdx) || (sel.RangeMulti && sel.RectContains(rowIdx, colIdx))) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(hitMin, hitMax, IM_COL32(66, 135, 245, 60));
        dl->AddRect(hitMin, hitMax, IM_COL32(66, 135, 245, 180));
    }
    if (rowIdx == gs.ActiveRow && colIdx == gs.ActiveCol &&
        !gs.IsEditingField(issueId, GridDrawnColumnFieldIds{ctx.columns}(colIdx)) &&
        !(gs.EditingId == issueId && gs.EditingColumn == colIdx)) {
        ImGui::GetWindowDrawList()->AddRect(hitMin, hitMax, ImGui::GetColorU32(ImGuiCol_NavCursor), 0.0f, 0, 2.0f);
    }
    if (gs.ScrollToRow == rowIdx && (gs.ScrollToCol == colIdx || isIdCol)) {
        ScrollGridCellIntoView(hitMin.y, hitMax.y, gs.ScrollToCol);
        gs.ScrollToRow = gs.ScrollToCol = -1;
    }
}

// Google-Sheets-style per-cell selection gesture (formerly the handleCellRectSel lambda).
// Cell geometry arrives as floats (cellOriginX / cellWidth / groupMinY / groupMaxY) so the
// declaration needs no imgui include in the header.
void SmatchetUI::handleActiveProjectCellRectSel(ActiveProjectDrawCtx& ctx, int rowIdx, int colIdx, float cellOriginX,
                                                float cellWidth, float groupMinY, float groupMaxY, bool isIdCol,
                                                const std::string& issueId, bool activeIssueWasThisRow) {
    SpreadsheetState& gs = ctx.pane.gridState;
    auto& sel = gs.RectSel;
    const ImVec2 hitMin(cellOriginX, groupMinY);
    const ImVec2 hitMax(cellOriginX + cellWidth, groupMaxY);
    // IsMouseHoveringRect is geometry-only: a click on the cell menu / a popup drawn over this cell must not count as
    // a grid click, or the mouse-down changes the selection before the menu item (which fires on release) can read it
    // — "Set <Field> for N rows..." vanished under the cursor. A popup opened from this window counts as its child
    // under ImGui's popup hierarchy, so NoPopupHierarchy is required for the hovered-popup case to fail this test.
    // The rect is clipped to the column's visible area: the part of a cell scrolled under the frozen key column, the
    // header row or the scrollbar must not take a press that belongs to them.
    const bool hovering =
        ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_NoPopupHierarchy |
                               ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseHoveringRect(hitMin, hitMax);
    const bool mouseClick = ImGui::IsMouseClicked(ImGuiMouseButton_Left);

    if (hovering && mouseClick && sel.Contains(rowIdx, colIdx)) {
        ctx.rectCellClickedThisFrame = true;
    }
    if (hovering && mouseClick) {
        const bool shiftHeld = ImGuiEffectiveKeyShift();
        const bool ctrlHeld = ImGuiEffectiveKeyCtrl();
        if (isIdCol) {
            ApplyKeyCellClick(ctx, rowIdx, colIdx, issueId, activeIssueWasThisRow, shiftHeld, ctrlHeld);
            ctx.d.mobileDetailsRequested = ctx.embedded && !shiftHeld && !ctrlHeld;
        } else {
            ApplyValueCellClick(ctx, rowIdx, colIdx, issueId,
                                shiftHeld && !ctrlHeld && (sel.Active || (gs.ActiveRow >= 0 && gs.ActiveCol >= 0)));
        }
        sel.SortSignature = ctx.gridSortSig;
        ctx.rectCellClickedThisFrame = true;
    } else if (sel.Dragging && hovering && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        ExtendCellDrag(ctx, rowIdx, colIdx);
    }
    DrawCellSelectionMarks(ctx, rowIdx, colIdx, isIdCol, issueId, hitMin, hitMax);
}

namespace {

// Whether ImGui's keyboard focus is on an item of the window being drawn (not of a popup over it).
bool NavInCurrentWindow() {
    const ImGuiWindow* nav = GImGui->NavWindow;
    return nav != nullptr && nav->RootWindow == GImGui->CurrentWindow->RootWindow;
}

// ImGui presses the focused item on Enter or Space whatever modifier is held. With one held the chord is the grid's
// (Ctrl+Space, Shift+Space) or a text field's (Ctrl+Enter), so it must not press a control of the new-issue row too.
// Tab and a focus request put the caret in a field through the same ids, often with the modifier still held (Shift+Tab,
// Ctrl+N): those stay.
void DropModifiedActivation() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImGuiActivateFlags focusMove = ImGuiActivateFlags_FromTabbing | ImGuiActivateFlags_FromFocusApi;
    if (g.NavActivateId == 0 || (g.NavActivateFlags & focusMove) != 0) {
        return;
    }
    if ((g.IO.KeyCtrl || g.IO.KeyShift || g.IO.KeyAlt) && NavInCurrentWindow()) {
        g.NavActivateId = 0;
        g.NavActivateDownId = 0;
        g.NavActivatePressedId = 0;
    }
}

// Decides whether Enter, Space and Delete are the new-issue row's this frame. `onRowControl`: the focused item is one
// of the row's.
void NoteRowControlFocus(SpreadsheetState& gs, bool onRowControl) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool inWindow = NavInCurrentWindow();
    if (inWindow && !g.IO.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Tab)) {
        gs.RowTabFrame = g.FrameCount;
        gs.LeftRowControlId = 0;
    }
    if (inWindow && g.NavId != 0 && g.NavId != gs.LeftRowControlId) {
        gs.LeftRowControlId = 0;
    }
    if (!onRowControl) {
        return;
    }
    gs.RowControlFocused = true;
    if (!g.NavCursorVisible && g.FrameCount - gs.RowTabFrame > 2) {
        gs.LeftRowControlId = g.NavId; // an arrow key or a click went to the cells
    }
    if (g.NavCursorVisible && gs.LeftRowControlId == 0) {
        gs.ActivateKeysElsewhere = true;
        gs.DeleteKeyElsewhere = true;
    }
}

} // namespace

void SmatchetUI::drawActiveProjectGridNewIssue(ActiveProjectDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    const std::vector<CachedTicket>& tickets = ctx.tickets;
    const std::vector<TicketGridColumn>& columns = ctx.columns;

    // The new-issue draft is session-level state (one draft) — focused pane only.
    if (smatchet::ui::NewIssueDraftAllowed(d.cfg.ReadOnlyMode) && ctx.pane.focused) {
        SMATCHET_UI_PERF_SCOPE("activeProject:grid.newIssue");
        const CachedTicket* lastVisibleTicket = nullptr;
        if (!tickets.empty()) {
            size_t lastIndex = tickets.size() - 1;
            if (!ctx.pane.filteredIndices.empty()) {
                lastIndex = ctx.pane.filteredIndices.back();
            }
            if (lastIndex < tickets.size()) {
                lastVisibleTicket = &tickets[lastIndex];
            }
        }
        DropModifiedActivation();
        // The item with the keyboard is marked alive as it is drawn: alive only since this call, it is one of the
        // row's.
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        const bool aliveBefore = g.NavIdIsAlive;
        RenderNewIssueDraftRow(app, d, columns, d.cfg, lastVisibleTicket);
        NoteRowControlFocus(ctx.pane.gridState, !aliveBefore && g.NavIdIsAlive);
    }
}

void SmatchetUI::drawActiveProjectGridRectSelKeys(ActiveProjectDrawCtx& ctx) {
    GridPane& pane = ctx.pane;
    const std::vector<CachedTicket>& tickets = ctx.tickets;
    const std::vector<TicketGridColumn>& columns = ctx.columns;
    const TrackerFieldCatalogIndex& catalogIndex = ctx.catalogIndex;
    const bool rectCellClickedThisFrame = ctx.rectCellClickedThisFrame;
    const bool ticketGridLeftClickInsideTableHit = ctx.ticketGridLeftClickInsideTableHit;
    const std::uint64_t gridSortSig = ctx.gridSortSig;

    if (!columns.empty()) {
        SMATCHET_UI_PERF_SCOPE("activeProject:grid.rectSel.keys");
        auto& sel = pane.gridState.RectSel;
        if (sel.Dragging && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            sel.Dragging = false;
            sel.DragRowMode = false;
            sel.DragBaseRows.clear();
        }
        const ImGuiIO& io = ImGui::GetIO();
        const bool effShift = ImGuiEffectiveKeyShift();
        const bool effCtrl = ImGuiEffectiveKeyCtrl();
        // Strict hover: omit ImGuiHoveredFlags_AllowWhenBlockedByActiveItem so a
        // click into a text input in another docked panel (e.g. the AI Assistant
        // side panel input) doesn't satisfy this branch and clear the grid
        // selection. The clear contract is "user clicked on empty space inside
        // the Active Project window" — clicking another window is not that. NoPopupHierarchy: a cell menu opened from
        // this window is not "empty space" either (its mouse-down must not clear the selection the menu item reads).
        const bool windowHovered =
            ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_NoPopupHierarchy);
        // Click outside any currently-selected cell (without Shift/Ctrl) clears
        // the entire selection. Ctrl preserves selection for toggling; Shift
        // preserves it for range extension. Skip when text input elsewhere is
        // claiming the click — typing into the AI assistant / palette / filter
        // bar must not nuke the grid selection.
        if ((sel.HasAnySelection() || !pane.gridState.ActiveIssueId.empty()) && !effShift && !effCtrl &&
            windowHovered && !io.WantTextInput && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            !rectCellClickedThisFrame && !ticketGridLeftClickInsideTableHit) {
            sel.ClearAll();
            pane.gridState.ClearActiveCell();
        }
        const bool windowFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        // Ctrl+A selects every row. Outside the HasAnySelection() guard below
        // (select-all needs no prior selection) and gated on !effShift so
        // Ctrl+Shift+A (Toggle Assistant) doesn't trigger it. !io.WantTextInput
        // keeps a text field's own select-all intact.
        if (windowFocused && !io.WantTextInput && effCtrl && !effShift && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
            GridSelectAllRows(pane, tickets);
        }
        if (windowFocused && sel.HasAnySelection()) {
            if (!io.WantTextInput && effCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) {
                CopyGridRectAsTsv(tickets, pane.filteredIndices, columns, catalogIndex, sel);
            }
            if (!io.WantTextInput && EscapeIsTheGrids(pane)) {
                sel.ClearAll();
            }
        }
        // Shift+Space: promote the row containing the active cell to a whole-
        // row selection (in addition to whatever is already selected).
        if (windowFocused && !io.WantTextInput && effShift && !effCtrl && GridTakesSpace()) {
            PromoteActiveRowToSelection(pane, sel, tickets, gridSortSig);
        }
    }
    drawActiveProjectGridCursorKeys(
        ctx); // the cell cursor (arrows, Home / End, Page keys) runs after the gestures above
}
