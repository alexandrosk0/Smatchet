#include "SmatchetLocalizedImGui.h"

#include "imgui_internal.h" // ImGuiInputTextState, the last item's id, MarkItemEdited

#include <cstring>

// The ImGui side of dictation: which field has the keyboard, and putting dictated text into it. Out of line so that
// SmatchetLocalizedImGui.h, which very many files include, stays free of imgui_internal.h.

namespace SmatchetLocalizedImGui {

namespace {

// The field whose registered buffer the router wrote into since its last draw. ImGui does not see such a change as an
// edit, so the field's next draw reports it. UI thread.
ImGuiID g_splicedItemId = 0;

// Whether the item drawn last is `itemId`. It is not when the window skipped its items: the queries about the last
// item then still describe the one before it.
bool LastItemIs(ImGuiID itemId) { return ::ImGui::GetCurrentContext()->LastItemData.ID == itemId; }

// Puts ImGui's own text of the active field into `buf`. A caller that fills its buffer from a stored value on every
// draw has not stored a text that does not read yet, and the dictated words must not replace what the user typed.
void KeepTypedText(ImGuiID itemId, char* buf, std::size_t bufSize) {
    ImGuiInputTextState* const state = ::ImGui::GetInputTextState(itemId); // GetText is not const
    if (state == nullptr || state->WantReloadUserBuf || bufSize == 0 || ::ImGui::GetActiveID() != itemId ||
        static_cast<std::size_t>(state->TextLen) >= bufSize || state->TextA.Size <= state->TextLen) {
        return;
    }
    std::memcpy(buf, state->GetText(), static_cast<std::size_t>(state->TextLen));
    buf[state->TextLen] = '\0';
}

// Reports the item drawn last as left after an edit: a field that takes text without the caret is never active, and
// some callers store the value only then.
void ReportCommit(ImGuiID itemId) {
    ImGuiDeactivatedItemData& left = ::ImGui::GetCurrentContext()->DeactivatedItemData;
    const int frame = ::ImGui::GetFrameCount();
    if (left.ID != 0 && left.ID != itemId && left.ElapseFrame >= frame) {
        return; // another field was left in this frame, and its own report must not be lost
    }
    left.ID = itemId;
    left.ElapseFrame = frame;
    left.HasBeenEditedBefore = true;
    left.IsAlive = true;
}

} // namespace

void ReloadFieldText(ImGuiID itemId) {
    // ImGui holds its own copy of the text while the field is active and for one more draw after it lost the caret.
    if (ImGuiInputTextState* const state = ::ImGui::GetInputTextState(itemId)) {
        state->ReloadUserBufAndMoveToEnd();
    }
    ImGuiContext& g = *::ImGui::GetCurrentContext();
    if (g.ActiveId != itemId && g.InputTextDeactivatedState.ID == itemId) {
        g.InputTextDeactivatedState.ClearFreeMemory();
    }
}

DictatedField::DictatedField(const char* shownLabel, char* buf, std::size_t bufSize, ImGuiInputTextFlags flags)
    : buf_(buf), bufSize_(bufSize), id_(::ImGui::GetID(shownLabel)), flags_(flags) {
    if ((flags_ & ImGuiInputTextFlags_ReadOnly) != 0) {
        return;
    }
    if (g_splicedItemId == id_) {
        g_splicedItemId = 0;
        dictated_ = true;
    }
    const std::string text = g_dictationRouter.TakeItemTargetText(id_);
    if (text.empty()) {
        return;
    }
    KeepTypedText(id_, buf_, bufSize_);
    if (DictationInsertionRouter::SpliceText(buf_, bufSize_, nullptr, text) != 0) {
        ReloadFieldText(id_);
        dictated_ = true;
    }
}

bool DictatedField::EndDraw(bool edited) {
    const bool drawn = LastItemIs(id_);
    if (dictated_ && drawn) {
        ImGuiContext& g = *::ImGui::GetCurrentContext();
        if (g.ActiveId == id_ || g.ActiveId == 0) {
            ::ImGui::MarkItemEdited(id_); // IsItemEdited and IsItemDeactivatedAfterEdit, like a typed change
        } else {
            g.LastItemData.StatusFlags |= ImGuiItemStatusFlags_Edited; // another item took the keyboard meanwhile
        }
        if (g.ActiveId != id_) {
            ReportCommit(id_);
        }
    }
    const bool active = drawn && ::ImGui::IsItemActive();
    const bool focused =
        (active || (drawn && ::ImGui::IsItemFocused())) && (flags_ & ImGuiInputTextFlags_ReadOnly) == 0;
    const int frame = ::ImGui::GetFrameCount();
    if (g_dictationRouter.OwnsBuffer(buf_)) {
        // Registered by its owner, who sends or saves the text right after the insertion: the router keeps writing into
        // it. While the field has the keyboard, its id says which of the registered buffers is meant.
        if (focused) {
            g_dictationRouter.RegisterInputTextWithItemId(buf_, bufSize_, nullptr, id_, frame);
        } else {
            g_dictationRouter.UnregisterInputText(buf_);
        }
    } else if (focused) {
        g_dictationRouter.RegisterItemTarget(id_, frame, !active);
    } else {
        g_dictationRouter.UnregisterItemTarget(id_);
    }
    return edited || (dictated_ && (flags_ & ImGuiInputTextFlags_EnterReturnsTrue) == 0);
}

bool TakeDictatedText(ImGuiID itemId, std::string& value) {
    if (::ImGui::GetActiveID() != itemId) {
        return false; // no longer being edited: the hook after the draw drops whatever still waits
    }
    const std::string text = g_dictationRouter.TakeItemTargetText(itemId);
    if (text.empty()) {
        return false;
    }
    value += text;
    ReloadFieldText(itemId);
    return true;
}

void HookStringDictationOnLastItem(ImGuiID itemId) {
    if (LastItemIs(itemId) && ::ImGui::IsItemActive()) {
        g_dictationRouter.RegisterItemTarget(itemId, ::ImGui::GetFrameCount());
    } else {
        g_dictationRouter.UnregisterItemTarget(itemId);
    }
}

void ApplyPendingDictationReload() {
    // A field drawn in the last frame registered itself in it. Any other one is gone, or in a window that is hidden
    // now.
    g_dictationRouter.DropTargetsNotDrawnSince(::ImGui::GetFrameCount() - 1);
    const ImGuiID itemId = g_dictationRouter.ConsumePendingReloadItemId();
    if (itemId == 0u) {
        return;
    }
    // MoveToEnd puts the caret after the dictated text, where the router spliced it.
    ReloadFieldText(itemId);
    g_splicedItemId = itemId;
}

} // namespace SmatchetLocalizedImGui
