#include "Ui/SmatchetConflictPanesUi.h"

#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h"
#include "SmatchetTheme.h"
#include "StringUtil.h"
#include "TextMerge.h"

#include "imgui_internal.h"

#include <algorithm>

namespace smatchet {
namespace ui {

namespace {

struct PaneState {
    TextMerge::SideDiff Diff;
#if defined(SMATCHET_BUILD_UI_TESTS)
    std::string Drawn;
#endif
};

// The texts the marks below were computed from. They change only when another conflict is opened, so the comparison
// runs then and not every frame.
struct PanesCache {
    std::string Mine;
    std::string Theirs;
    std::string Original;
    bool Filled = false;
    PaneState MinePane;
    PaneState TheirsPane;
};

PanesCache& Cache() {
    static PanesCache s_cache;
    return s_cache;
}

void RefreshCache(const std::string& mine, const std::string& theirs, const std::string& original) {
    PanesCache& c = Cache();
    if (c.Filled && c.Mine == mine && c.Theirs == theirs && c.Original == original) {
        return;
    }
    c.Mine = mine;
    c.Theirs = theirs;
    c.Original = original;
    c.Filled = true;
    c.MinePane.Diff = TextMerge::DiffSide(original.empty() ? theirs : original, mine);
    c.TheirsPane.Diff = TextMerge::DiffSide(original.empty() ? mine : original, theirs);
}

// The sign says what happened to a line; its colour only repeats it.
const char* MarkOf(const TextMerge::SideChange& change) {
    if (change.LineCount == 0) {
        return "-";
    }
    return change.OriginalCount == 0 ? "+" : "~";
}

ImU32 MarkColor(const TextMerge::SideChange& change, float alpha) {
    const SmatchetThemeSemanticColors& colors = SmatchetTheme::GetActiveSemanticColors();
    ImVec4 color = change.OriginalCount == 0 ? colors.SuccessText : colors.WarningText;
    if (change.LineCount == 0) {
        color = colors.ErrorText;
    }
    color.w *= alpha;
    return ImGui::GetColorU32(color);
}

// Tints the changed lines over the read-only field drawn just before, and puts each one's sign in the strip on its
// left, following the field's scroll. Hovering a sign shows the text the line replaced.
void DrawMarks(PaneState& pane, const ImRect& strip, ImGuiID fieldId) {
    const ImGuiWindow* const window = ImGui::GetCurrentWindow();
    ImGuiWindow* const field = window->DC.ChildWindows.empty() ? nullptr : window->DC.ChildWindows.back();
    if (field == nullptr || field->ChildId != fieldId) {
#if defined(SMATCHET_BUILD_UI_TESTS)
        pane.Drawn = "clipped";
#endif
        return; // the field was clipped away: nothing to mark
    }
    const float lineHeight = ImGui::GetFontSize();
    const float firstLineY = field->DC.CursorStartPos.y + ImGui::GetStyle().FramePadding.y;
    ImDrawList* const stripList = ImGui::GetWindowDrawList();
    stripList->PushClipRect(strip.Min, strip.Max, true);
    field->DrawList->PushClipRect(field->InnerClipRect.Min, field->InnerClipRect.Max);
    for (const TextMerge::SideChange& change : pane.Diff.Changes) {
        const float top = firstLineY + static_cast<float>(change.FirstLine) * lineHeight;
        const float bottom = top + static_cast<float>(change.LineCount) * lineHeight;
        if (bottom < strip.Min.y - lineHeight || top > strip.Max.y + lineHeight) {
            continue;
        }
        // Lost lines have no line of their own: a rule on the edge where they were.
        const bool lost = change.LineCount == 0;
        if (lost && (top < strip.Min.y || top > strip.Max.y)) {
            continue; // scrolled out: the sign below is kept inside the strip and would show at its edge
        }
        field->DrawList->AddRectFilled(ImVec2(field->InnerRect.Min.x, lost ? top - 1.0f : top),
                                       ImVec2(field->InnerRect.Max.x, lost ? top + 1.0f : bottom),
                                       MarkColor(change, lost ? 0.9f : 0.22f));
        // Only the lines in view: a change can hold a great many.
        const int signs = (std::max)(1, change.LineCount);
        const int firstSign = lost ? 0 : (std::max)(0, static_cast<int>((strip.Min.y - top) / lineHeight) - 1);
        const int endSign =
            lost ? signs : (std::min)(signs, (std::max)(0, static_cast<int>((strip.Max.y - top) / lineHeight) + 2));
        for (int i = firstSign; i < endSign; ++i) {
            const float y =
                lost ? (std::max)(strip.Min.y, top - lineHeight * 0.5f) : top + static_cast<float>(i) * lineHeight;
            if (y + lineHeight >= strip.Min.y && y <= strip.Max.y) {
                stripList->AddText(ImVec2(strip.Min.x, y), MarkColor(change, 1.0f), MarkOf(change));
            }
        }
        const float hoverTop = lost ? top - lineHeight * 0.5f : top;
        const float hoverBottom = lost ? top + lineHeight * 0.5f : bottom;
        if (change.OriginalCount > 0 && ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(ImVec2(strip.Min.x, hoverTop), ImVec2(strip.Max.x, hoverBottom))) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(SmatchetLocalizedImGui::TooltipWrapWidth(ImGui::GetFontSize() * 40.0f));
            ImGui::TextUnformatted(SmatchetLocalization::T("offline.conflict.original_text", "Original text:"));
            ImGui::TextUnformatted(TruncateUtf8WithEllipsis(change.Original, 600).c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
#if defined(SMATCHET_BUILD_UI_TESTS)
        pane.Drawn += (pane.Drawn.empty() ? "" : " ") + std::to_string(change.FirstLine + 1) + MarkOf(change);
#endif
    }
    field->DrawList->PopClipRect();
    stripList->PopClipRect();
}

// One version: its title, "Copy to resolved", and the read-only text with its marks. True when copied.
bool DrawPane(PaneState& pane, const char* title, const char* fieldLabel, const std::string& text, const ImVec2& size) {
    ImGui::PushID(fieldLabel);
    ImGui::BeginGroup();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(title);
    ImGui::SameLine();
    const bool copy = ImGui::SmallButton(SmatchetLocalization::T("offline.conflict.copy_side", "Copy to resolved"));
    SmatchetLocalizedImGui::SetItemTooltip(
        "%s", SmatchetLocalization::T("offline.conflict.copy_side_tip",
                                      "Replaces the text in the box below with this version. "
                                      "Nothing is saved yet."));
    ImGui::PopID();

    const float stripWidth = ImGui::CalcTextSize("+").x + ImGui::GetStyle().ItemInnerSpacing.x;
    const ImVec2 stripMin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(stripWidth, size.y));
    ImGui::SameLine(0.0f, 0.0f);
    // Read-only: the const_cast never writes.
    ImGui::InputTextMultiline(fieldLabel, const_cast<char*>(text.c_str()), text.size() + 1,
                              ImVec2((std::max)(1.0f, size.x - stripWidth), size.y), ImGuiInputTextFlags_ReadOnly);
#if defined(SMATCHET_BUILD_UI_TESTS)
    pane.Drawn = pane.Diff.TooLarge ? "too large" : "";
#endif
    DrawMarks(pane, ImRect(stripMin, ImVec2(stripMin.x + stripWidth, stripMin.y + size.y)), ImGui::GetID(fieldLabel));
    ImGui::EndGroup();
    return copy;
}

const char* Caption(bool haveOriginal, bool tooLarge) {
    if (tooLarge) {
        return SmatchetLocalization::T("offline.conflict.diff_too_large",
                                       "These versions differ too much to mark every changed line.");
    }
    return haveOriginal ? SmatchetLocalization::T("offline.conflict.diff_original",
                                                  "Marked against the text both edits started from: + added, "
                                                  "~ changed, - removed.")
                        : SmatchetLocalization::T("offline.conflict.diff_other",
                                                  "Marked against the other version: + added, ~ changed, - removed.");
}

} // namespace

const std::string* DrawConflictPanes(const std::string& mine, const std::string& theirs, const std::string& original,
                                     const ImVec2& size) {
    RefreshCache(mine, theirs, original);
    PanesCache& c = Cache();
    const std::string* copied = nullptr;
    if (DrawPane(c.MinePane, SmatchetLocalization::T("offline.conflict.mine_title", "Your edit (mine)"), "##CRMine",
                 mine, size)) {
        copied = &mine;
    }
    ImGui::SameLine();
    if (DrawPane(c.TheirsPane, SmatchetLocalization::T("offline.conflict.theirs_title", "Server version (theirs)"),
                 "##CRTheirs", theirs, size)) {
        copied = &theirs;
    }
    ImGui::TextDisabled("%s", Caption(!original.empty(), c.MinePane.Diff.TooLarge || c.TheirsPane.Diff.TooLarge));
    return copied;
}

#if defined(SMATCHET_BUILD_UI_TESTS)
std::string ConflictPaneMarksForTest(bool mine) { return mine ? Cache().MinePane.Drawn : Cache().TheirsPane.Drawn; }
#endif

} // namespace ui
} // namespace smatchet
