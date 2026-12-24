#pragma once

#include "DictationInsertionRouter.h"
#include "SmatchetLocalization.h"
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

inline bool MenuItem(const char* label, const char* shortcut = nullptr, bool selected = false, bool enabled = true) {
    return ::ImGui::MenuItem(SmatchetLocalization::LabelFromSource(label), shortcut, selected, enabled);
}

inline bool MenuItem(const char* label, const char* shortcut, bool* p_selected, bool enabled = true) {
    return ::ImGui::MenuItem(SmatchetLocalization::LabelFromSource(label), shortcut, p_selected, enabled);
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

inline bool Checkbox(const char* label, bool* v) {
    return ::ImGui::Checkbox(SmatchetLocalization::LabelFromSource(label), v);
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

// Dictation into a text field over a caller-owned buffer. Construct it right before the field is drawn, with the label
// as ImGui gets it (already localized), and pass the field's result through EndDraw right after:
//
//     DictatedField dictation(...the label, buffer and flags...)
//     return dictation.EndDraw(...the InputText call with the same arguments...)
//
// The router learns only the item id. Dictated text waits there until the field is drawn again and is put into `buf`
// here, so it can only reach a buffer that is alive: `buf` may be a local of the calling function, and text for a field
// that is not drawn any more is dropped. The text goes to the end of the content. EndDraw reports the insertion as an
// edit, except for a field with ImGuiInputTextFlags_EnterReturnsTrue, where true means "submit". A read-only field
// takes no text. UI thread, inside a frame; `buf` must stay valid until EndDraw. The router's stub TU keeps call sites
// free of SMATCHET_WITH_WHISPER ifdefs.
class DictatedField {
  public:
    DictatedField(const char* shownLabel, char* buf, std::size_t bufSize, ImGuiInputTextFlags flags);
    DictatedField(const DictatedField&) = delete;
    DictatedField& operator=(const DictatedField&) = delete;

    bool EndDraw(bool edited);

  private:
    char* buf_;
    std::size_t bufSize_;
    ImGuiID id_;
    ImGuiInputTextFlags flags_;
    bool dictated_ = false;
};

// Has ImGui read the buffer of text field `itemId` again after its owner changed it. ImGui keeps its own copy of the
// text while the field is active and would write that back. Nothing happens for a field that is not active. UI thread.
void ReloadFieldText(ImGuiID itemId);

// DictatedField for a field over a std::string, in two halves around its draw. Before: appends the dictated text
// waiting for the active field `itemId` to `value` and has ImGui reload the field; returns true when it changed
// `value`. After: keeps the last item registered while it has the caret and drops it once it has not.
bool TakeDictatedText(ImGuiID itemId, std::string& value);
void HookStringDictationOnLastItem(ImGuiID itemId);

// The one drain of the dictation router's pending reload (#2458). A splice into the active field writes its
// buffer, but ImGui edits its own copy of an active field's text and would write that back on the next
// keystroke; this asks the widget the router names to re-read its buffer. SmatchetUI calls it at the top of
// its draw (before the overlays) and again after the in-frame dispatcher drain (where dictation post-backs
// splice), before the panels draw, so every routed field is covered whichever panels are open. It also drops the fields
// that were not drawn in the last frame, so text never waits for a field whose popup, row or window is gone. UI thread,
// inside a frame. Defined in SmatchetDictationHook.cpp.
void ApplyPendingDictationReload();

inline bool InputText(const char* label, char* buf, size_t buf_size, ImGuiInputTextFlags flags = 0,
                      ImGuiInputTextCallback callback = nullptr, void* user_data = nullptr) {
    const char* const shown = SmatchetLocalization::LabelFromSource(label);
    DictatedField dictation(shown, buf, buf_size, flags);
    return dictation.EndDraw(::ImGui::InputText(shown, buf, buf_size, flags, callback, user_data));
}

inline bool InputTextMultiline(const char* label, char* buf, size_t buf_size, const ImVec2& size = ImVec2(0, 0),
                               ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback callback = nullptr,
                               void* user_data = nullptr) {
    const char* const shown = SmatchetLocalization::LabelFromSource(label);
    DictatedField dictation(shown, buf, buf_size, flags);
    return dictation.EndDraw(::ImGui::InputTextMultiline(shown, buf, buf_size, size, flags, callback, user_data));
}

inline bool InputTextWithHint(const char* label, const char* hint, char* buf, size_t buf_size,
                              ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback callback = nullptr,
                              void* user_data = nullptr) {
    const char* const shown = SmatchetLocalization::LabelFromSource(label);
    DictatedField dictation(shown, buf, buf_size, flags);
    return dictation.EndDraw(::ImGui::InputTextWithHint(shown, SmatchetLocalization::TranslateSource(hint), buf,
                                                        buf_size, flags, callback, user_data));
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

inline void Text(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

inline void TextColored(const ImVec4& col, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextColoredV(col, SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

inline void TextDisabled(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextDisabledV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

inline void TextWrapped(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::TextWrappedV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

inline void BulletText(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::BulletTextV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

inline void SetTooltip(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::SetTooltipV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

inline void SetItemTooltip(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ::ImGui::SetItemTooltipV(SmatchetLocalization::TranslateSourceAsFormat(fmt), args);
    va_end(args);
}

} // namespace SmatchetLocalizedImGui
