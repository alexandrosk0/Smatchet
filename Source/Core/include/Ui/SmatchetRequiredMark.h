#ifndef SMATCHET_UI_SMATCHET_REQUIRED_MARK_H
#define SMATCHET_UI_SMATCHET_REQUIRED_MARK_H

// The red "*" of a required field, with its tooltip: the create form, the long-text editor and the grid cell editors.

#include "SmatchetLocalization.h"
#include "imgui.h"

namespace smatchet {
namespace ui {

inline void DrawRequiredMark() {
    ::ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
    ::ImGui::TextUnformatted("*");
    ::ImGui::PopStyleColor();
    if (::ImGui::IsItemHovered()) {
        ::ImGui::SetTooltip("%s", SmatchetLocalization::T("field.required_tooltip", "Required field"));
    }
}

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_UI_SMATCHET_REQUIRED_MARK_H
