// Submit-key widgets: see Ui/SmatchetSubmitKeys.h for the contract and Ui/SubmitKeysPure.h for the
// layout rules.

#include "Ui/SmatchetSubmitKeys.h"

#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h"
#include "SmatchetUiModeIds.h"
#include "Ui/KeyNamesPure.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SubmitKeysPure.h"

#include <string>
#if defined(SMATCHET_BUILD_UI_TESTS)
#include <unordered_map>
#endif

namespace smatchet {
namespace ui {

namespace {

#if defined(SMATCHET_BUILD_UI_TESTS)
// What was last drawn for an item, and on which frame. Test builds only, so the shipping frame
// path keeps no per-item bookkeeping.
struct DrawnForTest {
    std::string Text;
    int Frame = -1;
};
// Keyed by the caller's label: a test cannot easily rebuild the id of a widget deep in a popup.
std::unordered_map<std::string, DrawnForTest>& KeyHintsDrawn() {
    static std::unordered_map<std::string, DrawnForTest> drawn;
    return drawn;
}
std::unordered_map<std::string, DrawnForTest>& PlaceholdersDrawn() {
    static std::unordered_map<std::string, DrawnForTest> drawn;
    return drawn;
}
// A test reads between frames, so "drawn" means on the current frame or the one before it.
bool DrawnRecently(const DrawnForTest& d) { return d.Frame >= 0 && ::ImGui::GetFrameCount() - d.Frame <= 1; }
#endif

// Dim text inside the last item's frame, clipped to it.
void DrawDimTextInLastItem(const ImVec2& pos, const char* text, float wrapWidth) {
    const ImVec2 min = ::ImGui::GetItemRectMin();
    const ImVec2 max = ::ImGui::GetItemRectMax();
    const ImVec4 clip(min.x, min.y, max.x, max.y);
    ::ImGui::GetWindowDrawList()->AddText(::ImGui::GetFont(), ::ImGui::GetFontSize(), pos,
                                          ::ImGui::GetColorU32(ImGuiCol_TextDisabled), text, nullptr, wrapWidth, &clip);
}

// Dim placeholder in the field just drawn, while `text` is empty.
void DrawPlaceholder(const char* label, const char* text, const char* placeholder) {
    if (placeholder == nullptr || placeholder[0] == '\0' || !submitkeys::ShowsPlaceholder(text)) {
        return;
    }
    const ImGuiStyle& style = ::ImGui::GetStyle();
    const ImVec2 min = ::ImGui::GetItemRectMin();
    const ImVec2 max = ::ImGui::GetItemRectMax();
    const float wrap = max.x - min.x - style.FramePadding.x * 2.0f;
    DrawDimTextInLastItem(ImVec2(min.x + style.FramePadding.x, min.y + style.FramePadding.y), placeholder,
                          wrap > 0.0f ? wrap : 0.0f);
#if defined(SMATCHET_BUILD_UI_TESTS)
    DrawnForTest& d = PlaceholdersDrawn()[label != nullptr ? label : ""];
    d.Text = placeholder;
    d.Frame = ::ImGui::GetFrameCount();
#else
    (void)label;
#endif
}

// Enter types a new line, Ctrl+Enter submits, Tab moves on, whatever else the caller asks for.
ImGuiInputTextFlags ComposerFlags(ImGuiInputTextFlags extraFlags) {
    return (extraFlags & ~(ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CtrlEnterForNewLine)) |
           ImGuiInputTextFlags_EnterReturnsTrue;
}

} // namespace

bool SubmitMultilineInput(const char* label, char* buf, std::size_t bufSize, const ImVec2& size,
                          const char* placeholder, ImGuiInputTextFlags extraFlags, bool dictation,
                          ImGuiInputTextCallback callback, void* callbackUserData) {
    if (buf == nullptr || bufSize == 0) {
        return false;
    }
    const ImGuiInputTextFlags flags =
        ComposerFlags(extraFlags) | (callback != nullptr ? ImGuiInputTextFlags_CallbackAlways : 0);
    // The localized wrapper translates the label and registers the buffer for dictation; without
    // dictation only the label is translated.
    const bool submitted = dictation ? SmatchetLocalizedImGui::InputTextMultiline(label, buf, bufSize, size, flags,
                                                                                  callback, callbackUserData)
                                     : ::ImGui::InputTextMultiline(SmatchetLocalization::LabelFromSource(label), buf,
                                                                   bufSize, size, flags, callback, callbackUserData);
    DrawPlaceholder(label, buf, placeholder);
    return submitted;
}

bool SubmitMultilineInput(const char* label, std::string& value, const ImVec2& size, const char* placeholder,
                          ImGuiInputTextFlags extraFlags) {
    const bool submitted = SmatchetInput::GrowingMultiline(label, value, size, ComposerFlags(extraFlags));
    DrawPlaceholder(label, value.c_str(), placeholder);
    return submitted;
}

bool KeyHintButton(const char* label, const char* keyHint, const ImVec2& size) {
    const char* shown = SmatchetLocalization::LabelFromSource(label);
    if (keyHint == nullptr || keyHint[0] == '\0' || !SmatchetHostHasKeyboard()) {
        return ::ImGui::Button(shown, size);
    }
    const ImGuiStyle& style = ::ImGui::GetStyle();
    const float labelWidth = ::ImGui::CalcTextSize(shown, nullptr, /*hide_text_after_double_hash=*/true).x;
    const float hintWidth = ::ImGui::CalcTextSize(keyHint).x;
    // The gap a menu item leaves between its label and its shortcut, scaled with the font.
    const float gap = ::ImGui::GetFontSize();
    const submitkeys::KeyHintButtonLayout layout =
        submitkeys::ComputeKeyHintButtonLayout(labelWidth, hintWidth, gap, style.FramePadding.x, size.x);
    ::ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, style.ButtonTextAlign.y));
    const bool pressed = ::ImGui::Button(shown, ImVec2(layout.Width, size.y));
    ::ImGui::PopStyleVar();
    const ImVec2 min = ::ImGui::GetItemRectMin();
    const ImVec2 max = ::ImGui::GetItemRectMax();
    const float y = min.y + (max.y - min.y - ::ImGui::GetTextLineHeight()) * 0.5f;
    DrawDimTextInLastItem(ImVec2(min.x + layout.HintX, y), keyHint, 0.0f);
#if defined(SMATCHET_BUILD_UI_TESTS)
    DrawnForTest& d = KeyHintsDrawn()[label != nullptr ? label : ""];
    d.Text = keyHint;
    d.Frame = ::ImGui::GetFrameCount();
#endif
    return pressed;
}

const char* CtrlEnterKeyName() { return SmatchetLocalization::T("keys.ctrl_enter", "Ctrl+Enter"); }

const char* EnterKeyName() { return SmatchetLocalization::T("keys.enter", "Enter"); }

const char* EscKeyName() { return SmatchetLocalization::T("keys.esc", "Esc"); }

std::string KeyNamedText(const char* text) {
    const std::string full(text != nullptr ? text : "");
    return SmatchetHostHasKeyboard() ? full : WithoutKeyNames(full);
}

std::string ShownKeys(const std::string& keys) { return SmatchetHostHasKeyboard() ? keys : std::string(); }

std::string KeyNamedTail(const std::string& text) {
    return SmatchetHostHasKeyboard() ? text : WithoutLastKeyName(text);
}

const char* ForKeyboard(const char* with, const char* without) { return SmatchetHostHasKeyboard() ? with : without; }

void KeyHelpText(const char* text) {
    if (SmatchetHostHasKeyboard()) {
        ::ImGui::TextDisabled("%s", text);
    }
}

bool KeyHelpHovered() { return SmatchetHostHasKeyboard() && ::ImGui::IsItemHovered(); }

#if defined(SMATCHET_BUILD_UI_TESTS)
std::string KeyHintDrawnForTest(const char* buttonLabel) {
    const auto it = KeyHintsDrawn().find(buttonLabel != nullptr ? buttonLabel : "");
    return it != KeyHintsDrawn().end() && DrawnRecently(it->second) ? it->second.Text : std::string();
}

bool PlaceholderDrawnForTest(const char* fieldLabel) {
    const auto it = PlaceholdersDrawn().find(fieldLabel != nullptr ? fieldLabel : "");
    return it != PlaceholdersDrawn().end() && DrawnRecently(it->second);
}
#endif

} // namespace ui
} // namespace smatchet
