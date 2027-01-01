#include "TicketFieldEditor_WorklogRecents.h"

#include "RecentSelections.h"
#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h"
#include "StringUtil.h"
#include "Ui/WorklogRecentsPure.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <string>
#include <vector>

namespace {

constexpr std::size_t kChipTextBytes = 40;

// `rowId` names the row for ImGui's ids. The buttons carry no label of their own: the text is the user's, and a "##" in
// it would be read as an id.
bool DrawRecentRow(const char* rowId, const std::string& scope, std::string& outPicked) {
    const std::vector<std::string> values = smatchet::recents::SharedGet(scope);
    if (values.empty()) {
        return false;
    }
    bool picked = false;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float rightEdge = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    ImGui::PushID(rowId);
    ImGui::TextDisabled("%s", SmatchetLocalization::T("worklog.recent", "Recent:"));
    for (std::size_t i = 0; i < values.size(); ++i) {
        const std::string text = smatchet::worklog::RecentChipText(values[i], kChipTextBytes);
        const ImVec2 textSize = ImGui::CalcTextSize(text.c_str(), nullptr, false);
        const ImVec2 size(textSize.x + style.FramePadding.x * 2.0f, ImGui::GetTextLineHeight() + 2.0f);
        if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + size.x <= rightEdge) {
            ImGui::SameLine();
        }
        ImGui::PushID(static_cast<int>(i));
        // Not a Tab stop: Tab goes on to the next field, as it does without the chips. The arrow keys reach them.
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
        if (ImGui::Button("##chip", size)) {
            outPicked = values[i];
            picked = true;
        }
        ImGui::PopItemFlag();
        ImGui::PopID();
        const ImVec2 min = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(min.x + style.FramePadding.x, min.y + 1.0f),
                                            ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
        if (text != values[i] && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(SmatchetLocalizedImGui::TooltipWrapWidth(ImGui::GetFontSize() * 30.0f));
            ImGui::TextUnformatted(values[i].c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
    ImGui::PopID();
    return picked;
}

} // namespace

namespace TicketFieldEditorWorklog {

void RememberWorklogValues(const std::string& backendKey, const std::string& timeSpent,
                           const std::string& description) {
    using smatchet::recents::MakeScopeKey;
    smatchet::recents::RecordAndPersist(MakeScopeKey(backendKey, smatchet::recents::kWorklogTimeFieldId),
                                        TrimCopyIsspace(timeSpent));
    smatchet::recents::RecordAndPersist(MakeScopeKey(backendKey, smatchet::recents::kWorklogDescriptionFieldId),
                                        TrimCopyIsspace(description));
}

bool DrawRecentTimes(const std::string& backendKey, std::string& outPicked) {
    return DrawRecentRow("worklog_recent_times",
                         smatchet::recents::MakeScopeKey(backendKey, smatchet::recents::kWorklogTimeFieldId),
                         outPicked);
}

bool DrawRecentDescriptions(const std::string& backendKey, std::string& outPicked) {
    return DrawRecentRow("worklog_recent_descriptions",
                         smatchet::recents::MakeScopeKey(backendKey, smatchet::recents::kWorklogDescriptionFieldId),
                         outPicked);
}

} // namespace TicketFieldEditorWorklog
