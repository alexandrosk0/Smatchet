#pragma once

#include "CompilerAttributes.h"
#include "DictationInsertionRouter.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiModeIds.h"
#include "imgui.h"

#include <cstdarg>
#include <cstddef>

namespace SmatchetLocalizedImGui {

using namespace ::ImGui;

// Floating popouts (Watchers / Votes / Attachment Preview) bypass this wrapper and
// call ::ImGui::Begin directly with NoDocking.
constexpr ImGuiWindowFlags kSmatchetPanelFlags = ImGuiWindowFlags_NoCollapse;

inline bool Begin(const char* name, bool* p_open = nullptr, ImGuiWindowFlags flags = 0) {
    return ::ImGui::Begin(SmatchetLocalization::WindowTitleFromSource(name), p_open, flags | kSmatchetPanelFlags);
}

inline bool BeginPopupModal(const char* name, bool* p_open = nullptr, ImGuiWindowFlags flags = 0) {
    return ::ImGui::BeginPopupModal(SmatchetLocalization::WindowTitleFromSource(name), p_open, flags);
}

// OpenPopup/BeginPopup run the same WindowTitleFromSource transform as BeginPopupModal so the
// popup ID stays paired with its translated Begin* counterpart in every language. Without this,
// a raw OpenPopup hashes the English literal while the wrapped BeginPopupModal hashes the
// translated title the moment the string gains a catalog entry — the popup silently never opens
// in that locale. ID-only names ("##x") and untranslated titles pass through unchanged.
inline void OpenPopup(const char* str_id, ImGuiPopupFlags popup_flags = 0) {
    ::ImGui::OpenPopup(SmatchetLocalization::WindowTitleFromSource(str_id), popup_flags);
}

// Forwarder: the const char* overload above would otherwise hide ImGui's ImGuiID overload
// from qualified lookup in aliased TUs.
inline void OpenPopup(ImGuiID id, ImGuiPopupFlags popup_flags = 0) { ::ImGui::OpenPopup(id, popup_flags); }

inline bool BeginPopup(const char* str_id, ImGuiWindowFlags flags = 0) {
    return ::ImGui::BeginPopup(SmatchetLocalization::WindowTitleFromSource(str_id), flags);
}

inline void SetWindowFocus(const char* name) {
    ::ImGui::SetWindowFocus(SmatchetLocalization::WindowTitleFromSource(name));
}

inline void SetWindowFocus() { ::ImGui::SetWindowFocus(); }

inline bool BeginMenu(const char* label, bool enabled = true) {
    return ::ImGui::BeginMenu(SmatchetLocalization::LabelFromSource(label), enabled);
}

// A menu prints no shortcut on a device without a keyboard.
inline bool MenuItem(const char* label, const char* shortcut = nullptr, bool selected = false, bool enabled = true) {
    return ::ImGui::MenuItem(SmatchetLocalization::LabelFromSource(label),
                             SmatchetHostHasKeyboard() ? shortcut : nullptr, selected, enabled);
}

inline bool MenuItem(const char* label, const char* shortcut, bool* p_selected, bool enabled = true) {
    return ::ImGui::MenuItem(SmatchetLocalization::LabelFromSource(label),
                             SmatchetHostHasKeyboard() ? shortcut : nullptr, p_selected, enabled);
}

inline bool BeginTabItem(const char* label, bool* p_open = nullptr, ImGuiTabItemFlags flags = 0) {
    return ::ImGui::BeginTabItem(SmatchetLocalization::LabelFromSource(label), p_open, flags);
}

inline bool Button(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    return ::ImGui::Button(SmatchetLocalization::LabelFromSource(label), size);
}

inline bool SmallButton(const char* label) {
    return ::ImGui::SmallButton(SmatchetLocalization::LabelFromSource(label));
}

// ImGui::Checkbox, except in the phone layout when the label is wider than the row: there it wraps.
// Defined in Ui/SmatchetPhoneText.cpp.
bool FittedCheckbox(const char* label, bool* v);

inline bool Checkbox(const char* label, bool* v) {
    return FittedCheckbox(SmatchetLocalization::LabelFromSource(label), v);
}

inline bool RadioButton(const char* label, bool active) {
    return ::ImGui::RadioButton(SmatchetLocalization::LabelFromSource(label), active);
}

inline bool RadioButton(const char* label, int* v, int v_button) {
    return ::ImGui::RadioButton(SmatchetLocalization::LabelFromSource(label), v, v_button);
}

inline bool BeginCombo(const char* label, const char* preview_value, ImGuiComboFlags flags = 0) {
    return ::ImGui::BeginCombo(SmatchetLocalization::LabelFromSource(label), preview_value, flags);
}

inline bool Combo(const char* label, int* current_item, const char* const items[], int items_count,
                  int popup_max_height_in_items = -1) {
    return ::ImGui::Combo(SmatchetLocalization::LabelFromSource(label), current_item, items, items_count,
                          popup_max_height_in_items);
}

inline bool Combo(const char* label, int* current_item, const char* items_separated_by_zeros,
                  int popup_max_height_in_items = -1) {
    return ::ImGui::Combo(SmatchetLocalization::LabelFromSource(label), current_item, items_separated_by_zeros,
                          popup_max_height_in_items);
}

inline bool Combo(const char* label, int* current_item, const char* (*getter)(void* user_data, int idx),
                  void* user_data, int items_count, int popup_max_height_in_items = -1) {
    return ::ImGui::Combo(SmatchetLocalization::LabelFromSource(label), current_item, getter, user_data, items_count,
                          popup_max_height_in_items);
}

// Dictation hook (Phase D): every routed InputText / InputTextMultiline /
// InputTextMultilineWithHint / InputTextWithHint call registers its buffer with the dictation router for
// the lifetime of the widget's focus. Registration is idempotent (re-asserting
// each frame is cheap) and the router's stub TU exports the same symbol as a
// no-op shell, so call sites need no SMATCHET_WITH_WHISPER ifdefs. The hook
// also hands over the active field's caret or selection, so dictated text lands there; a field that is
// focused but not being edited gets it at the end.
// Defined out-of-line in SmatchetDictationHook.cpp (debt 2026-05-18) so this hot,
// ~45-includer header carries only the declaration — the body's ImGui item-state
// queries (IsItemActive / IsItemFocused / GetItemID) stay out of every TU that
// merely draws a localized widget.
//
// ImGui re-reads dictated text without reporting an edit, so the hook reports it: it returns true, and marks the
// item edited, on the draw that shows text dictated into the field.
//
// The router keeps `buf` until the field loses the focus or longer, so `buf` must outlive the frame. A field that
// takes no text (`takesText` false, a read-only one) is never registered.
bool HookDictationOnLastItem(char* buf, std::size_t buf_size, bool takesText = true);

// The reporting half of the hook alone, for a field that stays registered while it does not have the caret.
bool TakeDictatedEditOfLastItem();

// What a routed field returns: ImGui's own result, or true for dictated text. A field that returns true on Enter
// only keeps ImGui's result.
inline bool RoutedInputResult(bool result, ImGuiInputTextFlags flags, char* buf, std::size_t buf_size) {
    const bool dictated = HookDictationOnLastItem(buf, buf_size, (flags & ImGuiInputTextFlags_ReadOnly) == 0);
    return result || (dictated && (flags & ImGuiInputTextFlags_EnterReturnsTrue) == 0);
}

// The same for a field over a std::string, in two halves around its draw. Before: puts the dictated text
// waiting for the active field `itemId` into `value`, at its caret or over its selection, has ImGui reload the
// field, and returns true when it changed `value`. After: keeps the last item registered while it has the caret and
// drops it once it has not.
bool TakeDictatedText(ImGuiID itemId, std::string& value);
void HookStringDictationOnLastItem(ImGuiID itemId);

// Puts dictated text into the field that has the caret. Fields that are no longer on screen are forgotten first, so
// the text goes to the Assistant instead of into a field the user cannot see. UI thread.
void InsertDictatedText(const std::string& text);

// The one drain of the dictation router's pending reload (#2458). A splice into the active field writes its
// buffer, but ImGui edits its own copy of an active field's text and would write that back on the next
// keystroke; this asks the widget the router names to re-read its buffer. SmatchetUI calls it at the top of
// its draw (before the overlays) and again after the in-frame dispatcher drain (where dictation post-backs
// splice), before the panels draw, so every routed field is covered whichever panels are open. UI thread, inside a
// frame. Defined in SmatchetDictationHook.cpp.
void ApplyPendingDictationReload();

inline bool InputText(const char* label, char* buf, size_t buf_size, ImGuiInputTextFlags flags = 0,
                      ImGuiInputTextCallback callback = nullptr, void* user_data = nullptr) {
    const bool result =
        ::ImGui::InputText(SmatchetLocalization::LabelFromSource(label), buf, buf_size, flags, callback, user_data);
    return RoutedInputResult(result, flags, buf, buf_size);
}

inline bool InputTextMultiline(const char* label, char* buf, size_t buf_size, const ImVec2& size = ImVec2(0, 0),
                               ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback callback = nullptr,
                               void* user_data = nullptr) {
    const bool result = ::ImGui::InputTextMultiline(SmatchetLocalization::LabelFromSource(label), buf, buf_size, size,
                                                    flags, callback, user_data);
    return RoutedInputResult(result, flags, buf, buf_size);
}

/// InputTextMultiline with a dim `hint` while the field is empty. `hint` is shown as given (already localized).
bool InputTextMultilineWithHint(const char* label, const char* hint, char* buf, size_t buf_size, const ImVec2& size,
                                ImGuiInputTextFlags flags, ImGuiInputTextCallback callback, void* user_data);

inline bool InputTextWithHint(const char* label, const char* hint, char* buf, size_t buf_size,
                              ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback callback = nullptr,
                              void* user_data = nullptr) {
    const bool result = ::ImGui::InputTextWithHint(SmatchetLocalization::LabelFromSource(label),
                                                   SmatchetLocalization::TranslateSource(hint), buf, buf_size, flags,
                                                   callback, user_data);
    return RoutedInputResult(result, flags, buf, buf_size);
}

inline bool InputInt(const char* label, int* v, int step = 1, int step_fast = 100, ImGuiInputTextFlags flags = 0) {
    return ::ImGui::InputInt(SmatchetLocalization::LabelFromSource(label), v, step, step_fast, flags);
}

inline bool SliderInt(const char* label, int* v, int v_min, int v_max, const char* format = "%d",
                      ImGuiSliderFlags flags = 0) {
    return ::ImGui::SliderInt(SmatchetLocalization::LabelFromSource(label), v, v_min, v_max,
                              SmatchetLocalization::TranslateSourceAsFormat(format), flags);
}

inline bool SliderFloat(const char* label, float* v, float v_min, float v_max, const char* format = "%.3f",
                        ImGuiSliderFlags flags = 0) {
    return ::ImGui::SliderFloat(SmatchetLocalization::LabelFromSource(label), v, v_min, v_max,
                                SmatchetLocalization::TranslateSourceAsFormat(format), flags);
}

inline bool Selectable(const char* label, bool selected = false, ImGuiSelectableFlags flags = 0,
                       const ImVec2& size = ImVec2(0, 0)) {
    return ::ImGui::Selectable(SmatchetLocalization::LabelFromSource(label), selected, flags, size);
}

inline bool Selectable(const char* label, bool* p_selected, ImGuiSelectableFlags flags = 0,
                       const ImVec2& size = ImVec2(0, 0)) {
    return ::ImGui::Selectable(SmatchetLocalization::LabelFromSource(label), p_selected, flags, size);
}

/** Per-frame / data labels (paths, CLs, usernames, etc.): do not run through LabelFromSource/TranslateSource. */
inline bool SelectableRaw(const char* label, bool selected = false, ImGuiSelectableFlags flags = 0,
                          const ImVec2& size = ImVec2(0, 0)) {
    return ::ImGui::Selectable(label, selected, flags, size);
}

inline bool SelectableRaw(const char* label, bool* p_selected, ImGuiSelectableFlags flags = 0,
                          const ImVec2& size = ImVec2(0, 0)) {
    return ::ImGui::Selectable(label, p_selected, flags, size);
}

inline bool CollapsingHeader(const char* label, ImGuiTreeNodeFlags flags = 0) {
    return ::ImGui::CollapsingHeader(SmatchetLocalization::LabelFromSource(label), flags);
}

inline bool CollapsingHeader(const char* label, bool* p_visible, ImGuiTreeNodeFlags flags = 0) {
    return ::ImGui::CollapsingHeader(SmatchetLocalization::LabelFromSource(label), p_visible, flags);
}

inline void SeparatorText(const char* label) {
    // Same ID rules as Button/Checkbox: LabelFromSource keeps ## / ### suffixes and appends a stable
    // English-derived id when the label has no explicit suffix (TranslateSource alone would change IDs
    // when the UI language changes).
    ::ImGui::SeparatorText(SmatchetLocalization::LabelFromSource(label));
}

inline void TextUnformatted(const char* text, const char* text_end = nullptr) {
    if (text_end) {
        ::ImGui::TextUnformatted(text, text_end);
        return;
    }
    ::ImGui::TextUnformatted(SmatchetLocalization::TranslateSource(text));
}

SMATCHET_PRINTF_LIKE(1, 2)
inline void Text(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

SMATCHET_PRINTF_LIKE(2, 3)
inline void TextColored(const ImVec4& col, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextColoredV(col, SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

SMATCHET_PRINTF_LIKE(1, 2)
inline void TextDisabled(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextDisabledV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

SMATCHET_PRINTF_LIKE(1, 2)
inline void TextWrapped(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextWrappedV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

SMATCHET_PRINTF_LIKE(1, 2)
inline void BulletText(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::BulletTextV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

// ImGui::SetTooltipV, except in the phone layout: there the text breaks into lines before the screen edge. Defined in
// Ui/SmatchetPhoneText.cpp.
void SetWrappedTooltipV(const char* fmt, va_list args) IM_FMTLIST(1);
// The wrap width for a tooltip that lays out its own text: `desktopWidth`, or less where a phone has less.
float TooltipWrapWidth(float desktopWidth);

SMATCHET_PRINTF_LIKE(1, 2)
inline void SetTooltip(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    SetWrappedTooltipV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

SMATCHET_PRINTF_LIKE(1, 2)
inline void SetItemTooltip(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    if (::ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        SetWrappedTooltipV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    }
    va_end(args);
}

} // namespace SmatchetLocalizedImGui
