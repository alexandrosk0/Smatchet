#include "SmatchetGridReadOnlyCue.h"

#include "SmatchetActiveProjectGridUi_Internal.h"
#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h"
#include "SmatchetUiSession.h"
#include "TicketGridModel.h"
#include "Ui/GridReadOnlyPure.h"
#include "Ui/SmatchetFieldViewerKindPure.h"
#include "Ui/SmatchetSubmitKeys.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <string>

namespace {

using smatchet::grid::ReadOnlyReason;

#if defined(SMATCHET_BUILD_UI_TESTS)
std::string s_reasonDrawn;
int s_reasonDrawnFrame = -1;
#endif

bool OpensViewer(const TicketGridColumn& column) {
    return column.FieldId == "comments" || SmatchetFieldViewer::HasFieldViewer(column.FieldId);
}

const char* ReasonText(ReadOnlyReason reason) {
    if (reason == ReadOnlyReason::Preference) {
        return SmatchetLocalization::T("grid.readonly.preference",
                                       "Read-only: Read-Only Mode is on. Turn it off in the File menu or Preferences.");
    }
    if (reason == ReadOnlyReason::TrackerError) {
        return SmatchetLocalization::T("grid.readonly.tracker_error",
                                       "Read-only until the tracker error shown above the grid is resolved.");
    }
    if (reason == ReadOnlyReason::NoFieldInfo) {
        return SmatchetLocalization::T("grid.readonly.no_field_info",
                                       "Read-only: this field's details are not loaded from the tracker.");
    }
    if (reason == ReadOnlyReason::Field) {
        return SmatchetLocalization::T("grid.readonly.field",
                                       "Read-only: the tracker does not allow edits to this field.");
    }
    if (reason == ReadOnlyReason::NoGridEditor) {
        return SmatchetLocalization::T("grid.readonly.no_editor", "This field cannot be edited in the grid.");
    }
    if (reason == ReadOnlyReason::Issue) {
        return SmatchetLocalization::T("grid.readonly.issue",
                                       "Read-only: the tracker does not let you change this field on this issue.");
    }
    return "";
}

} // namespace

void DrawReadOnlyCellCue(const ActiveProjectDrawCtx& ctx, const TicketGridColumn& column, bool allowed) {
    // Not during a press: a drag over the cells is selecting them, which a read-only cell allows.
    if (allowed || !ImGui::IsItemHovered() || ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        return;
    }
    const ReadOnlyReason reason = smatchet::grid::CellReadOnlyReason(column, OpensViewer(column), ctx.readOnlyMode,
                                                                     ctx.d.cfg.ReadOnlyMode, /*allowed=*/false);
    if (reason == ReadOnlyReason::None) {
        return;
    }
    ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        return;
    }
    // Added to the tooltip the cell opened this frame (its full text), if any.
    if (ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(SmatchetLocalizedImGui::TooltipWrapWidth(ImGui::GetFontSize() * 28.0f));
        ImGui::TextUnformatted(ReasonText(reason));
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
#if defined(SMATCHET_BUILD_UI_TESTS)
        s_reasonDrawn = ReasonText(reason);
        s_reasonDrawnFrame = ImGui::GetFrameCount();
#endif
    }
}

void DrawGridHeaderTooltip(const TicketGridColumn& column) {
    const char* sortTip = smatchet::ui::ForKeyboard(
        SmatchetLocalization::T("grid.header.sort_tip", "Click to sort. Shift+click adds a sort key."),
        SmatchetLocalization::T("grid.header.sort_tip_no_keys", "Tap to sort."));
    if (!smatchet::grid::ColumnHeaderLocked(column, OpensViewer(column))) {
        ImGui::SetItemTooltip("%s", sortTip);
        return;
    }
    ImGui::SetItemTooltip("%s\n%s", ReasonText(smatchet::grid::ColumnReadOnlyReason(column, false)), sortTip);
}

void DrawGridHeaderLock(const TicketGridColumn& column, float headerMinX, float headerMinY, float headerMaxX,
                        float headerMaxY) {
    if (!smatchet::grid::ColumnHeaderLocked(column, OpensViewer(column))) {
        return;
    }
    const float font = ImGui::GetFontSize();
    const ImGuiStyle& style = ImGui::GetStyle();
    const float bodyW = font * 0.55f;
    const float bodyH = font * 0.42f;
    // Room for ImGui's sort arrow, which it draws at the right edge of the header.
    const float arrowW = font * 0.65f + style.FramePadding.x;
    const float right = headerMaxX - arrowW - style.FramePadding.x;
    const float left = (std::max)(headerMinX, right - bodyW);
    const float bottom = (headerMinY + headerMaxY) * 0.5f + font * 0.36f;
    const ImRect lock(ImVec2(left, bottom - font * 0.78f), ImVec2(left + bodyW, bottom));
    // An id, so tests can find it; it takes no input, and clicks reach the header under it.
    if (!ImGui::ItemAdd(lock, ImGui::GetID("##readonly_lock"), nullptr, ImGuiItemFlags_NoNav)) {
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Over a label that reaches this far, the header's own colour first, so the two do not mix.
    dl->AddRectFilled(ImVec2(lock.Min.x - 2.0f, headerMinY), ImVec2(lock.Max.x + 2.0f, headerMaxY),
                      ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    dl->AddRectFilled(ImVec2(lock.Min.x, bottom - bodyH), lock.Max, col, font * 0.08f);
    const float radius = bodyW * 0.32f;
    dl->PathArcTo(ImVec2((lock.Min.x + lock.Max.x) * 0.5f, bottom - bodyH), radius, IM_PI, IM_PI * 2.0f);
    dl->PathStroke(col, 0, (std::max)(1.0f, font * 0.09f));
}

#if defined(SMATCHET_BUILD_UI_TESTS)
std::string ReadOnlyReasonDrawnForTest() {
    const bool recent = s_reasonDrawnFrame >= 0 && ImGui::GetFrameCount() - s_reasonDrawnFrame <= 1;
    return recent ? s_reasonDrawn : std::string();
}
#endif
