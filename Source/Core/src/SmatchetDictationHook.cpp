#include "SmatchetLocalizedImGui.h"

#include "imgui_internal.h" // ImGuiInputTextState::ReloadUserBufAndMoveToEnd

// Out-of-line definition of the dictation focus-hook, moved off the hot,
// ~45-includer SmatchetLocalizedImGui.h header (debt 2026-05-18). The three routed
// InputText wrappers in that header call this once per draw; keeping the body here
// means the ImGui item-state queries (IsItemActive / IsItemFocused / GetItemID) and
// the router splice compile in one TU instead of every TU that includes the header.
// Behaviour is byte-for-byte identical to the prior inline body.

namespace SmatchetLocalizedImGui {

void HookDictationOnLastItem(char* buf, std::size_t buf_size) {
    const bool active = ::ImGui::IsItemActive() || ::ImGui::IsItemFocused();
    if (active) {
        // Capture the just-drawn widget's ImGui id so the router can pick the
        // correct entry from multiple registered surfaces when
        // `InsertIntoFocusedInputText(text, ImGui::GetActiveID())` runs.
        // ImGuiID is `unsigned int`; the router takes it through a plain
        // `unsigned int` parameter to keep imgui.h out of the router header.
        const ImGuiID itemId = ::ImGui::GetItemID();
        g_dictationRouter.RegisterInputTextWithItemId(buf, buf_size, nullptr, static_cast<unsigned int>(itemId));
    } else {
        g_dictationRouter.UnregisterInputText(buf);
    }
}

bool TakeDictatedText(ImGuiID itemId, std::string& value) {
    if (::ImGui::GetActiveID() != itemId) {
        return false; // no longer being edited: the hook after the draw drops whatever still waits
    }
    const std::string text = g_dictationRouter.TakeStringTargetText(itemId);
    if (text.empty()) {
        return false;
    }
    value += text;
    // An active field keeps its own copy of the text and would write that back over the new value.
    if (ImGuiInputTextState* state = ::ImGui::GetInputTextState(itemId)) {
        state->ReloadUserBufAndMoveToEnd();
    }
    return true;
}

void HookStringDictationOnLastItem(ImGuiID itemId) {
    if (::ImGui::IsItemActive()) {
        g_dictationRouter.RegisterStringTarget(itemId);
    } else {
        g_dictationRouter.UnregisterStringTarget(itemId);
    }
}

void ApplyPendingDictationReload() {
    const unsigned int pendingReloadId = g_dictationRouter.ConsumePendingReloadItemId();
    if (pendingReloadId == 0u) {
        return;
    }
    // Null when that widget has no text state (never active, or another field took the caret since): nothing
    // then holds a stale copy to write back. MoveToEnd puts the caret after the dictated text, where the
    // router spliced it.
    if (ImGuiInputTextState* state = ::ImGui::GetInputTextState(static_cast<ImGuiID>(pendingReloadId))) {
        state->ReloadUserBufAndMoveToEnd();
    }
}

} // namespace SmatchetLocalizedImGui
