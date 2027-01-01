// Text that must fit a phone's width: plain-text tooltips and long checkbox labels. SmatchetLocalizedImGui.h routes
// SetTooltip, SetItemTooltip and Checkbox here. The desktop layout gets ImGui's own behaviour.
#include "SmatchetLocalizedImGui.h"
#include "SmatchetUiSession.h"
#include "imgui.h"
#include "imgui_internal.h"

namespace SmatchetLocalizedImGui {

float TooltipWrapWidth(float desktopWidth) {
    if (g_ui.effectiveUiMode != EffectiveUiMode::Mobile) {
        return desktopWidth;
    }
    const float room = ::ImGui::GetMainViewport()->WorkSize.x - ::ImGui::GetStyle().WindowPadding.x * 4.0f;
    return ImMin(room, desktopWidth);
}

bool FittedCheckbox(const char* label, bool* v) {
    const ImGuiStyle& style = ::ImGui::GetStyle();
    const float textRoom = ::ImGui::GetContentRegionAvail().x - ::ImGui::GetFrameHeight() - style.ItemInnerSpacing.x;
    if (g_ui.effectiveUiMode != EffectiveUiMode::Mobile || ::ImGui::CalcTextSize(label, nullptr, true).x <= textRoom) {
        return ::ImGui::Checkbox(label, v);
    }
    ::ImGui::BeginGroup();
    ::ImGui::PushID(label);
    bool changed = ::ImGui::Checkbox("##box", v);
    ::ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    // Room stays for the help marker that usually follows.
    const float marker = ::ImGui::CalcTextSize("(?)").x + style.ItemSpacing.x;
    ::ImGui::PushTextWrapPos(::ImGui::GetCursorPosX() + textRoom - marker);
    ::ImGui::TextUnformatted(label, ::ImGui::FindRenderedTextEnd(label));
    ::ImGui::PopTextWrapPos();
    const ImRect words(::ImGui::GetItemRectMin(), ::ImGui::GetItemRectMax());
    const ImGuiID wordsId = ::ImGui::GetID("##words");
    ::ImGui::KeepAliveID(wordsId);
    bool hovered = false;
    bool held = false;
    if (::ImGui::ButtonBehavior(words, wordsId, &hovered, &held)) { // the words switch it too, as in ImGui's checkbox
        *v = !*v;
        changed = true;
    }
    ::ImGui::PopID();
    ::ImGui::EndGroup();
    return changed;
}

void SetWrappedTooltipV(const char* fmt, va_list args) {
    if (g_ui.effectiveUiMode != EffectiveUiMode::Mobile) {
        ::ImGui::SetTooltipV(fmt, args);
        return;
    }
    // What SetTooltipV does, with a wrap position: a tooltip wider than a phone cannot be moved to where it fits.
    if (!::ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None)) {
        return;
    }
    ::ImGui::PushTextWrapPos(TooltipWrapWidth(::ImGui::GetFontSize() * 22.0f));
    ::ImGui::TextV(fmt, args);
    ::ImGui::PopTextWrapPos();
    ::ImGui::EndTooltip();
}

} // namespace SmatchetLocalizedImGui
