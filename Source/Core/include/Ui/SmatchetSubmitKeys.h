#pragma once

// Submit keys you can see (INPUT_UX_AUDIT.md § 4.4): one multiline field whose Ctrl+Enter submits,
// and one button that prints its key inside the frame, the way a menu item prints its shortcut.
// A composer draws the field, reads its return value as "submit", and draws its submit button with
// CtrlEnterKeyName(); the key and the label that names it then cannot drift apart.
//
// Layout and placeholder rules: Ui/SubmitKeysPure.h. Labels go through the localized ImGui wrapper,
// and the field keeps the wrapper's dictation hook, so a field moved onto this helper still takes
// dictated text. UI-thread only.

#include "imgui.h"

#include <cstddef>
#include <string>

namespace smatchet {
namespace ui {

/// A multiline text field with the § 3 composer keys: Enter types a new line, Ctrl+Enter (main or
/// keypad) submits, Tab moves to the next control. Returns true on the frame Ctrl+Enter was pressed
/// with the caret in the field (or the gamepad validate); ImGui takes the caret out of the field on
/// that frame. `placeholder` (optional) is drawn dim inside the box while it holds no text.
/// `extraFlags` passes through, except ImGuiInputTextFlags_AllowTabInput and
/// ImGuiInputTextFlags_CtrlEnterForNewLine, which would break those keys and are dropped. A null
/// `buf` or a zero `bufSize` draws nothing and returns false.
/// `dictation` registers the buffer with the dictation router, as every localized InputText does. The
/// router keeps a pointer to the last focused buffer past blur, so pass false for a buffer that is not
/// process-static (one owned by an object that can be destroyed, such as across an Unreal hot reload).
/// `callback` (optional) is given to the field with `callbackUserData`; the field then also carries
/// ImGuiInputTextFlags_CallbackAlways, without which ImGui would never call it.
bool SubmitMultilineInput(const char* label, char* buf, std::size_t bufSize, const ImVec2& size,
                          const char* placeholder, ImGuiInputTextFlags extraFlags = 0, bool dictation = true,
                          ImGuiInputTextCallback callback = nullptr, void* callbackUserData = nullptr);

/// The same composer over a std::string that grows with the text, so nothing typed, pasted or put there by the caller
/// is cut without a word (SmatchetInput::GrowingMultiline has the limit). It always takes dictated text.
bool SubmitMultilineInput(const char* label, std::string& value, const ImVec2& size, const char* placeholder,
                          ImGuiInputTextFlags extraFlags = 0);

/// A button that prints `keyHint` dim at its right edge, inside the frame. The label sits at the
/// left; the button widens to fit both, and `size.x` is a minimum width (0 = fit). The id comes from
/// `label` alone, as for ImGui::Button, so the hint never changes which button a caller or a test
/// finds. A null or empty `keyHint` draws a plain button, and so does a device without a hardware keyboard.
/// Returns true on click.
bool KeyHintButton(const char* label, const char* keyHint, const ImVec2& size = ImVec2(0.0f, 0.0f));

/// The localized name of the composer submit key ("Ctrl+Enter").
const char* CtrlEnterKeyName();

/// The localized names of the two keys that answer a dialog ("Enter", "Esc").
const char* EnterKeyName();
const char* EscKeyName();

/// One of the app's own texts, already localized, as this device shows it: without a hardware keyboard the brackets
/// that name a key ("Paste (Ctrl+V)") are left out. Never for the user's own text.
std::string KeyNamedText(const char* text);

/// `keys` as given, or empty without a hardware keyboard: the callers leave an empty key name out.
std::string ShownKeys(const std::string& keys);

/// KeyNamedText for a text that holds a user's words too (a field's name): only the brackets at its end go.
std::string KeyNamedTail(const std::string& text);

/// The text for a device with a hardware keyboard, or the one for a device without.
const char* ForKeyboard(const char* with, const char* without);

/// A dim line, or the hover, of something that only explains keys: nothing without a hardware keyboard.
void KeyHelpText(const char* text);
bool KeyHelpHovered();

#if defined(SMATCHET_BUILD_UI_TESTS)
/// Bucket-E seams: the key name and the placeholder are draw-list text, not items, so a test asks what
/// the current or the previous frame drew for a widget, by the label the caller passed (the key-hint
/// button's label, the field's label). Empty / false when nothing was drawn for it.
std::string KeyHintDrawnForTest(const char* buttonLabel);
bool PlaceholderDrawnForTest(const char* fieldLabel);
#endif

} // namespace ui
} // namespace smatchet
