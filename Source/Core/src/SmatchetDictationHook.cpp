#include "SmatchetLocalizedImGui.h"

#include "Ui/SmatchetInputPure.h"

#include "imgui_internal.h" // ImGuiInputTextState: the caret, and the reload

// Out-of-line definition of the dictation focus-hook, moved off the hot,
// ~45-includer SmatchetLocalizedImGui.h header (debt 2026-05-18). The four routed
// InputText wrappers in that header call this once per draw; keeping the body here
// means the ImGui item-state queries (IsItemActive / IsItemFocused / GetItemID) and
// the router splice compile in one TU instead of every TU that includes the header.

namespace SmatchetLocalizedImGui {

namespace {

// The field whose text the last drain reloaded, and the frame it did. UI thread only.
ImGuiID s_reloadedItem = 0;
int s_reloadedFrame = -1;

// True once, on the first draw after dictated text was put in the last item. That is the drain's own frame for a panel
// and the next one for the palette, Quick Create and the bug report, which draw before the drain. A field that is not
// drawn in either has nothing to report: it reads the buffer afresh when it comes back.
bool TakeReloadOfLastItem(ImGuiID itemId) {
    if (itemId == 0 || itemId != s_reloadedItem || ::ImGui::GetFrameCount() - s_reloadedFrame > 1) {
        return false;
    }
    if (::ImGui::IsItemActive()) {
        ::ImGui::MarkItemEdited(itemId);
    } else {
        // The caret left before this draw, or the field only had the keyboard cursor: nothing else will end the edit,
        // so IsItemDeactivatedAfterEdit() has to say it ended. Only now, after the draw: a field marked before it gets
        // ImGui's older copy of the text written back over the dictated one.
        ImGuiDeactivatedItemData& ended = GImGui->DeactivatedItemData;
        if (ended.ID != 0 && ended.ID != itemId && ended.ElapseFrame >= ::ImGui::GetFrameCount()) {
            s_reloadedFrame = ::ImGui::GetFrameCount(); // another field's edit ends in this frame: report in the next
            return false;
        }
        ended.ID = itemId;
        ended.ElapseFrame = ::ImGui::GetFrameCount();
        ended.HasBeenEditedBefore = true;
        GImGui->LastItemData.StatusFlags |= ImGuiItemStatusFlags_Edited;
    }
    s_reloadedItem = 0;
    return true;
}

} // namespace

bool HookDictationOnLastItem(char* buf, std::size_t buf_size, bool takesText) {
    const bool active = takesText && (::ImGui::IsItemActive() || ::ImGui::IsItemFocused());
    if (active) {
        // Capture the just-drawn widget's ImGui id so the router can pick the
        // correct entry from multiple registered surfaces when
        // `InsertIntoFocusedInputText(text, <id of the active text field>)` runs.
        // ImGuiID is `unsigned int`; the router takes it through a plain
        // `unsigned int` parameter to keep imgui.h out of the router header.
        const ImGuiID itemId = ::ImGui::GetItemID();
        g_dictationRouter.RegisterInputTextWithItemId(buf, buf_size, nullptr, static_cast<unsigned int>(itemId),
                                                      ::ImGui::GetFrameCount());
        // Only an active field has a caret the user can see; a focused one gets the text at its end.
        const ImGuiInputTextState* state = ::ImGui::IsItemActive() ? ::ImGui::GetInputTextState(itemId) : nullptr;
        if (state == nullptr) {
            g_dictationRouter.SetInputTextSelection(buf, -1, -1);
        } else if (state->HasSelection()) {
            g_dictationRouter.SetInputTextSelection(buf, state->GetSelectionStart(), state->GetSelectionEnd());
        } else {
            g_dictationRouter.SetInputTextSelection(buf, state->GetCursorPos(), state->GetCursorPos());
        }
    } else {
        g_dictationRouter.UnregisterInputText(buf);
    }
    return TakeReloadOfLastItem(::ImGui::GetItemID());
}

bool TakeDictatedEditOfLastItem() { return TakeReloadOfLastItem(::ImGui::GetItemID()); }

bool InputTextMultilineWithHint(const char* label, const char* hint, char* buf, size_t buf_size, const ImVec2& size,
                                ImGuiInputTextFlags flags, ImGuiInputTextCallback callback, void* user_data) {
    // ImGui's public InputTextMultiline takes no hint; the function under it does.
    const bool result =
        ::ImGui::InputTextEx(SmatchetLocalization::LabelFromSource(label), hint, buf, static_cast<int>(buf_size), size,
                             flags | ImGuiInputTextFlags_Multiline, callback, user_data);
    return RoutedInputResult(result, flags, buf, buf_size);
}

bool TakeDictatedText(ImGuiID itemId, std::string& value) {
    if (::ImGui::GetActiveID() != itemId) {
        return false; // no longer being edited: the hook after the draw drops whatever still waits
    }
    const std::string text = g_dictationRouter.TakeStringTargetText(itemId);
    if (text.empty()) {
        return false;
    }
    ImGuiInputTextState* state = ::ImGui::GetInputTextState(itemId);
    if (state == nullptr) {
        value += text;
        return true;
    }
    // Before the field's draw, its state still holds the caret the user saw on the last one.
    const bool selected = state->HasSelection();
    const int from = selected ? state->GetSelectionStart() : state->GetCursorPos();
    const int to = selected ? state->GetSelectionEnd() : from;
    const std::size_t caret = smatchet::textinput::InsertOverSelection(value, from, to, text);
    // An active field keeps its own copy of the text and would write that back over the new value.
    state->ReloadUserBufAndKeepSelection();
    state->ReloadSelectionStart = state->ReloadSelectionEnd = static_cast<int>(caret);
    return true;
}

void HookStringDictationOnLastItem(ImGuiID itemId) {
    if (::ImGui::IsItemActive()) {
        g_dictationRouter.RegisterStringTarget(itemId);
    } else {
        g_dictationRouter.UnregisterStringTarget(itemId);
    }
}

void InsertDictatedText(const std::string& text) {
    if (::ImGui::GetCurrentContext() == nullptr) {
        g_dictationRouter.InsertIntoFocusedInputText(text);
        return;
    }
    // A field on screen was drawn in this frame, or in the last one when its window comes later in this frame.
    g_dictationRouter.DropFieldsNotDrawnSince(::ImGui::GetFrameCount() - 1);
    // Only a text field has a caret: a held button or a dragged window is active too, and says nothing about the text.
    // The box that takes it may then be out of sight, so the text is not sent on its own.
    const ImGuiID active = ::ImGui::GetActiveID();
    const bool textField = ::ImGui::GetInputTextState(active) != nullptr;
    g_dictationRouter.InsertIntoFocusedInputText(text, textField ? active : 0u, active == 0 || textField);
}

void ApplyPendingDictationReload() {
    const unsigned int pendingReloadId = g_dictationRouter.ConsumePendingReloadItemId();
    if (pendingReloadId == 0u) {
        return;
    }
    s_reloadedItem = static_cast<ImGuiID>(pendingReloadId);
    s_reloadedFrame = ::ImGui::GetFrameCount();
    // Null when that widget has no text state (never active, or another field took the caret since): nothing
    // then holds a stale copy to write back. The caret goes just after the dictated text; ImGui clamps it.
    if (ImGuiInputTextState* state = ::ImGui::GetInputTextState(static_cast<ImGuiID>(pendingReloadId))) {
        state->ReloadUserBufAndKeepSelection();
        state->ReloadSelectionStart = state->ReloadSelectionEnd = g_dictationRouter.ConsumedReloadCaret();
    }
}

} // namespace SmatchetLocalizedImGui
