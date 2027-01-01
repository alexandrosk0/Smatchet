#ifndef SMATCHET_UI_SMATCHET_SECRET_INPUT_H
#define SMATCHET_UI_SMATCHET_SECRET_INPUT_H

// Shared masked-credential input (P2-L11): a password InputText with a per-field
// Show/Hide reveal toggle, a character count, and a leading/trailing-whitespace
// warning. The count + whitespace cue exist because an invisible trailing space in
// a pasted token once 401'd every Jira request (issue #979) — with a masked field
// there was nothing to see. Used by every credential field in Preferences
// (Tracker / Integrations / Assistant / Whisper).
//
// Deliberately ::ImGui (not the localization alias): included above the TU's
// `#define ImGui SmatchetLocalizedImGui` line, and secret fields carry no
// translatable content. Reveal state lives in the window's ImGui state storage,
// keyed off the widget id, so each field toggles independently.

#include "SecureClear.h"
#include "imgui.h"

#include <cstddef>
#include <string>

/// True on the frame the single-line text input submitted just before this call was committed
/// with a bare Enter (main or keypad). Enter with a modifier held (Ctrl, Shift, Alt, Super) also
/// deactivates a single-line input, so those are excluded: a form that submits on Enter must not
/// also fire on a chord the surrounding window may bind. Call it immediately after the InputText,
/// before any other item.
inline bool SmatchetTextInputCommittedWithEnter() {
    if (!ImGui::IsItemDeactivated()) {
        return false;
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl || io.KeyShift || io.KeyAlt || io.KeySuper) {
        return false;
    }
    return ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
}

/// ImGui's resize callback for a secret: ImGui writes the whole text after it returns, so nothing has to be kept.
inline int SmatchetSecretInputResize(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto& value = *static_cast<std::string*>(data->UserData);
        const std::size_t length = data->BufTextLen > 0 ? static_cast<std::size_t>(data->BufTextLen) : 0u;
        if (length > value.capacity()) {
            smatchet::SecureClear(value); // the block is given back below
        }
        value.resize(length);
        data->Buf = const_cast<char*>(value.c_str());
    }
    return 0;
}

/// Draws `label` as a masked text input + "Show" toggle + length/whitespace hints.
/// Returns true when the text was edited this frame (same contract as InputText).
/// `outEditing` (optional) receives whether the inner InputText still holds keyboard focus, i.e.
/// whether `value` currently holds a half-typed PREFIX. It has to be reported from in here: the
/// widget is compound and ends on the Show/Hide SmallButton or the char-count TextDisabled, so a
/// caller's own ImGui::IsItemActive() would read one of those, not the input (#2110). Callers that
/// act on the text immediately — rather than behind a Save button — must gate on it.
/// `outEnterPressed` (optional) receives SmatchetTextInputCommittedWithEnter() for the inner
/// input, reported from in here for the same reason.
/// The text has no length limit: a stored token is never cut. Memory it moves out of is overwritten first. ImGui keeps
/// its own copy of the text of the field that was edited last.
inline bool SmatchetSecretInputText(const char* label, std::string& value, bool* outEditing = nullptr,
                                    bool* outEnterPressed = nullptr) {
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID shownId = ImGui::GetID(label) + 1u; // offset: distinct from the input's own id
    const bool shown = storage->GetBool(shownId, false);
    const bool edited = ImGui::InputText(label, const_cast<char*>(value.c_str()), value.capacity() + 1u,
                                         ImGuiInputTextFlags_CallbackResize |
                                             (shown ? ImGuiInputTextFlags_None : ImGuiInputTextFlags_Password),
                                         &SmatchetSecretInputResize, &value);
    if (outEditing != nullptr) {
        *outEditing = ImGui::IsItemActive(); // must be sampled here, before the SameLine chain below
    }
    if (outEnterPressed != nullptr) {
        *outEnterPressed = SmatchetTextInputCommittedWithEnter(); // same: the inner input, not the trailing items
    }
    ImGui::SameLine();
    ImGui::PushID(label);
    if (ImGui::SmallButton(shown ? "Hide" : "Show")) {
        storage->SetBool(shownId, !shown);
    }
    ImGui::PopID();
    const std::size_t len = value.size();
    if (len > 0u) {
        const bool edgeWhitespace =
            value.front() == ' ' || value.front() == '\t' || value.back() == ' ' || value.back() == '\t';
        ImGui::SameLine();
        if (edgeWhitespace) {
            ImGui::TextDisabled("(%d chars, has leading/trailing whitespace)", static_cast<int>(len));
        } else {
            ImGui::TextDisabled("(%d chars)", static_cast<int>(len));
        }
    }
    return edited;
}

#endif // SMATCHET_UI_SMATCHET_SECRET_INPUT_H
