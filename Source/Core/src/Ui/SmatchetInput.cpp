// The shared text field: see Ui/SmatchetInput.h for the contract and Ui/SmatchetInputPure.h for the
// rules it applies. Plain ::ImGui throughout (no localization alias); labels and hints are
// translated once here.

#include "Ui/SmatchetInput.h"

#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h" // the dictation hooks
#include "Ui/DialogKeysPure.h"
#include "Ui/SmatchetInputPure.h"
#include "Ui/SmatchetSecretInput.h" // SmatchetTextInputCommittedWithEnter
#include "Ui/SmatchetToast.h"
#include "Ui/TextCapPure.h"

#include "imgui.h"
#include "imgui_internal.h" // ClearActiveID, InputTextEx, ImHashStr, ImGuiLastItemData, MovingWindow

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <string>

namespace SmatchetInput {

namespace {

namespace ti = smatchet::textinput;
namespace dk = smatchet::dialogkeys;

// Hands ImGui the std::string's storage, grown to the new length. ImGui sends a resize event every
// time it writes text back, so size() always matches what the field shows.
int StdStringResizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        data->Buf = ti::GrowStringForEdit(*str, data->BufTextLen);
    }
    return 0;
}

// ImGui takes an int buffer size; a string can in principle hold more.
int StringBufSize(const std::string& str) {
    const std::size_t want = str.capacity() + 1u;
    return want > static_cast<std::size_t>(INT_MAX) ? INT_MAX : static_cast<int>(want);
}

char* StringBuf(std::string& str) { return const_cast<char*>(str.c_str()); }

// Slots this widget keeps in the window's state storage, derived from the field's own id so two
// fields never share one (the SmatchetSecretInputText reveal-state pattern).
ImGuiID StateKey(ImGuiID itemId, const char* slot) { return ImHashStr(slot, 0, itemId); }

// focusOnAppear: call right before the field's InputText, with the id that InputText will get. On
// the first frame the field is drawn, ask for the caret; the request waits out a held Enter (the
// one that opened the field would repeat into it) and a drag, and is dropped when another window has
// the keyboard. The decision is ResolveCaretRequest in DialogKeysPure.h, the same one the conflict
// resolver uses.
void TakeFocusOnAppear(ImGuiID itemId, bool wanted) {
    if (!wanted) {
        return;
    }
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID drawnKey = StateKey(itemId, "##smatchet.input.drawn");
    const ImGuiID pendingKey = StateKey(itemId, "##smatchet.input.focus_pending");
    const int frame = ImGui::GetFrameCount();
    const int lastDrawn = storage->GetInt(drawnKey, -1);
    storage->SetInt(drawnKey, frame);
    const bool pending = storage->GetBool(pendingKey, false) || ti::FieldAppearedThisFrame(lastDrawn, frame);
    if (!pending) {
        return;
    }
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const dk::CaretRequest request = dk::ResolveCaretRequest(
        ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter),
        g.MovingWindow != nullptr || ImGui::IsDragDropActive(),
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy));
    storage->SetBool(pendingKey, request == dk::CaretRequest::Wait);
    if (request == dk::CaretRequest::Take) {
        ImGui::SetKeyboardFocusHere();
    }
}

ImGuiInputTextFlags SingleLineFlags(const TextOptions& opts) {
    ImGuiInputTextFlags flags = opts.flags;
    if (opts.selectAllOnFocus) {
        flags |= ImGuiInputTextFlags_AutoSelectAll;
    }
    return flags;
}

const char* TranslatedHint(const char* hint) {
    return hint != nullptr ? SmatchetLocalization::TranslateSource(hint) : nullptr;
}

// Reads how the edit of the field just drawn ended. Must run before any other item is drawn.
// `heldKeyboardWhenDrawn`: the field was the active item when this frame drew it. ImGui reverts the
// text only for an Esc it sees on an active field. When a surrounding scope (a dialog's DialogReadKeys)
// took the Esc first and cleared the active id, nothing reverted and the text stands, so that end is a
// commit, not a revert: the field reports what the text is, not which key was pressed.
ti::SingleLineEnd ReadSingleLineEnd(bool heldKeyboardWhenDrawn) {
    return ti::ResolveSingleLineEnd(ImGui::IsItemDeactivated(),
                                    heldKeyboardWhenDrawn && ImGui::IsKeyPressed(ImGuiKey_Escape, false),
                                    SmatchetTextInputCommittedWithEnter());
}

void ApplyEnd(TextResult& r, const ti::SingleLineEnd& end) {
    r.committed = end.committed;
    r.enterCommitted = end.enterCommitted;
    r.reverted = end.reverted;
}

// After a bare-Enter commit, hand the caret straight back to the field just drawn (the last item).
void RefocusIfAsked(const TextResult& r, const TextOptions& opts) {
    if (opts.refocusAfterEnter && r.enterCommitted) {
        ImGui::SetKeyboardFocusHere(-1);
    }
}

// Fixed buffers are small (a few KiB); the clamp only keeps the int cast defined.
const std::size_t kMaxShownBytes = static_cast<std::size_t>(INT_MAX);

std::size_t BoundedLength(const char* buf, std::size_t bufSize) {
    std::size_t n = 0;
    while (n < bufSize && buf[n] != '\0') {
        ++n;
    }
    return n;
}

// One frame of a growing field: the string it grows, the length it may keep (CharsToKeep), and the caller's own
// callback.
struct GrowingEdit {
    std::string* Value;
    std::size_t CharsBefore;
    bool Cut;
    ImGuiInputTextCallback Next;
    void* NextUserData;
};

// The limit is applied in CallbackAlways, not in the resize event: ImGui keeps its own copy of the text while the field
// is active, and only an edit made through the callback data changes that copy too.
int GrowingCallback(ImGuiInputTextCallbackData* data) {
    auto* edit = static_cast<GrowingEdit*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        data->Buf = ti::GrowStringForEdit(*edit->Value, data->BufTextLen);
        return 0;
    }
    if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways) {
        const ti::TextCut cut =
            ti::OverflowCut(data->Buf, static_cast<std::size_t>(data->BufTextLen),
                            static_cast<std::size_t>(data->CursorPos), edit->CharsBefore, ti::kMaxFieldChars);
        if (cut.Count != 0) {
            data->DeleteChars(static_cast<int>(cut.Pos), static_cast<int>(cut.Count));
            edit->Cut = true;
        }
    }
    if (edit->Next == nullptr) {
        return 0;
    }
    data->UserData = edit->NextUserData;
    const int result = edit->Next(data);
    data->UserData = edit;
    return result;
}

void AnnounceCut() {
    const char* title = SmatchetLocalization::T("input.text_limit_title", "Text limit reached");
    char message[256];
    std::snprintf(message, sizeof(message),
                  SmatchetLocalization::T("input.text_limit_message",
                                          "This field takes up to %d characters. The rest was left out."),
                  static_cast<int>(ti::kMaxFieldChars));
    if (!SmatchetToastManager::Instance().HasLive(title, message)) {
        SmatchetToastManager::Instance().Push(title, message, ToastType::Warning);
    }
}

// How many characters the field may keep although they are past the cap: what it held when the caret entered, so
// deleting from a long value and undoing that gives it back whole. 0 for a value within the cap.
std::size_t CharsToKeep(ImGuiID id, const std::string& value) {
    const std::size_t now = ti::CountCodePointsPast(value.c_str(), value.size(), ti::kMaxFieldChars);
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID key = ImHashStr("##chars_at_start", 0, id);
    if (ImGui::GetActiveID() == id) {
        return (std::max)(now, static_cast<std::size_t>(storage->GetInt(key, 0)));
    }
    storage->SetInt(key, static_cast<int>((std::min)(now, kMaxShownBytes)));
    return now;
}

// The frame every growing field shares; `draw` calls the ImGui widget with the buffer, its size, the flags, the
// callback and its user data.
template <typename DrawFn>
bool DrawGrowingField(const char* shownLabel, std::string& value, ImGuiInputTextFlags flags,
                      ImGuiInputTextCallback next, void* nextUserData, DrawFn draw) {
    const ImGuiID id = ImGui::GetID(shownLabel);
    // Before the dictated text goes in, so that counts as growth too.
    GrowingEdit edit = {&value, CharsToKeep(id, value), false, next, nextUserData};
    const bool dictated = SmatchetLocalizedImGui::TakeDictatedText(id, value);
    const bool result = draw(StringBuf(value), static_cast<std::size_t>(StringBufSize(value)),
                             flags | ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_CallbackAlways, &edit);
    SmatchetLocalizedImGui::HookStringDictationOnLastItem(id);
    if (edit.Cut) {
        AnnounceCut();
    }
    // With EnterReturnsTrue the result means "submitted", which dictation never is.
    return result || (dictated && (flags & ImGuiInputTextFlags_EnterReturnsTrue) == 0);
}

// Was this frame's Esc meant for the search box? It counts when the box held the caret this frame or the last one.
bool EscAimedAtSearch(ImGuiID searchId) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    return searchId != 0 && (g.ActiveId == searchId || g.ActiveIdPreviousFrame == searchId) &&
           ImGui::IsKeyPressed(ImGuiKey_Escape, false);
}

} // namespace

bool GrowingText(const char* label, std::string& value, ImGuiInputTextFlags flags, ImGuiInputTextCallback callback,
                 void* callbackUserData, const char* hint) {
    const char* shownLabel = SmatchetLocalization::LabelFromSource(label);
    return DrawGrowingField(shownLabel, value, flags, callback, callbackUserData,
                            [&](char* buf, std::size_t bufSize, ImGuiInputTextFlags allFlags, GrowingEdit* edit) {
                                return ImGui::InputTextWithHint(shownLabel, TranslatedHint(hint), buf, bufSize,
                                                                allFlags, GrowingCallback, edit);
                            });
}

bool GrowingTextWithHint(const char* label, const char* shownHint, std::string& value, ImGuiInputTextFlags flags) {
    const char* shownLabel = SmatchetLocalization::LabelFromSource(label);
    return DrawGrowingField(shownLabel, value, flags, nullptr, nullptr,
                            [&](char* buf, std::size_t bufSize, ImGuiInputTextFlags allFlags, GrowingEdit* edit) {
                                return ImGui::InputTextWithHint(shownLabel, shownHint, buf, bufSize, allFlags,
                                                                GrowingCallback, edit);
                            });
}

bool GrowingMultiline(const char* label, std::string& value, const ImVec2& size, ImGuiInputTextFlags flags) {
    const char* shownLabel = SmatchetLocalization::LabelFromSource(label);
    return DrawGrowingField(shownLabel, value, flags, nullptr, nullptr,
                            [&](char* buf, std::size_t bufSize, ImGuiInputTextFlags allFlags, GrowingEdit* edit) {
                                return ImGui::InputTextMultiline(shownLabel, buf, bufSize, size, allFlags,
                                                                 GrowingCallback, edit);
                            });
}

bool InputTextStdString(const char* label, std::string& str, ImGuiInputTextFlags flags) {
    return ImGui::InputText(label, StringBuf(str), static_cast<std::size_t>(StringBufSize(str)),
                            flags | ImGuiInputTextFlags_CallbackResize, StdStringResizeCallback, &str);
}

bool InputTextMultilineStdString(const char* label, std::string& str, const ImVec2& size, ImGuiInputTextFlags flags) {
    return ImGui::InputTextMultiline(label, StringBuf(str), static_cast<std::size_t>(StringBufSize(str)), size,
                                     flags | ImGuiInputTextFlags_CallbackResize, StdStringResizeCallback, &str);
}

TextResult Text(const char* label, std::string& value, const TextOptions& opts) {
    IM_ASSERT(opts.callback == nullptr && "TextOptions::callback is for TextBuf");
    const char* shownLabel = SmatchetLocalization::LabelFromSource(label);
    TakeFocusOnAppear(ImGui::GetID(shownLabel), opts.focusOnAppear);

    const ImGuiID id = ImGui::GetID(shownLabel);

    TextResult r;
    const bool heldKeyboard = ImGui::GetActiveID() == id;
    const bool dictated = SmatchetLocalizedImGui::TakeDictatedText(id, value);
    r.edited = ImGui::InputTextWithHint(
        shownLabel, TranslatedHint(opts.hint), StringBuf(value), static_cast<std::size_t>(StringBufSize(value)),
        SingleLineFlags(opts) | ImGuiInputTextFlags_CallbackResize, StdStringResizeCallback, &value);
    r.edited = r.edited || dictated;
    r.active = ImGui::IsItemActive();
    SmatchetLocalizedImGui::HookStringDictationOnLastItem(id);
    ApplyEnd(r, ReadSingleLineEnd(heldKeyboard));
    if (r.committed && opts.trimOnCommit && ti::TrimEdgeWhitespace(value)) {
        r.edited = true;
    }
    RefocusIfAsked(r, opts);
    return r;
}

TextResult TextBuf(const char* label, char* buf, std::size_t bufSize, const TextOptions& opts) {
    TextResult r;
    if (buf == nullptr || bufSize == 0u) {
        return r;
    }
    const char* shownLabel = SmatchetLocalization::LabelFromSource(label);
    TakeFocusOnAppear(ImGui::GetID(shownLabel), opts.focusOnAppear);

    const bool heldKeyboard = ImGui::GetActiveID() == ImGui::GetID(shownLabel);
    r.edited = ImGui::InputTextWithHint(shownLabel, TranslatedHint(opts.hint), buf, bufSize, SingleLineFlags(opts),
                                        opts.callback, opts.callbackUserData);
    r.active = ImGui::IsItemActive();
    r.edited = SmatchetLocalizedImGui::RoutedInputResult(r.edited, opts.flags, buf, bufSize);
    ApplyEnd(r, ReadSingleLineEnd(heldKeyboard));
    if (r.committed && opts.trimOnCommit && ti::TrimEdgeWhitespace(buf, bufSize)) {
        r.edited = true;
    }
    RefocusIfAsked(r, opts);

    const std::size_t used = BoundedLength(buf, bufSize);
    if (ti::ShowCapacityCounter(used, bufSize)) {
        // Drawn after the field, but the field stays the last item: a caller's SetItemTooltip or
        // IsItemHovered right after this call still means the field, with or without the count.
        ImGuiContext& g = *ImGui::GetCurrentContext();
        const ImGuiLastItemData field = g.LastItemData;
        ImGui::SameLine();
        // A byte count is language-neutral, so it needs no localization row.
        ImGui::TextDisabled("%d / %d", static_cast<int>((std::min)(used, kMaxShownBytes)),
                            static_cast<int>((std::min)(bufSize - 1u, kMaxShownBytes)));
        g.LastItemData = field;
    }
    return r;
}

MultilineResult Multiline(const char* label, std::string& value, const ImVec2& size, const MultilineOptions& opts) {
    const char* shownLabel = SmatchetLocalization::LabelFromSource(label);
    const ImGuiID id = ImGui::GetID(shownLabel);

    MultilineResult r;
    // Before the Esc below clears the active id: text dictated on that very frame is kept too.
    const bool dictated = SmatchetLocalizedImGui::TakeDictatedText(id, value);
    // ImGui would revert the whole edit on this Esc; take the field off the keyboard first instead.
    if (ti::MultilineEscLeavesField(ImGui::GetActiveID() == id, ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        ImGui::ClearActiveID();
        ImGuiInputTextDeactivatedState& kept = ImGui::GetCurrentContext()->InputTextDeactivatedState;
        if (dictated && kept.ID == id) {
            kept.ClearFreeMemory(); // ImGui's own copy, from before the dictation, would be written back over it
        }
        r.leftField = true;
    }
    TakeFocusOnAppear(id, opts.focusOnAppear);

    r.edited = ImGui::InputTextEx(shownLabel, TranslatedHint(opts.hint), StringBuf(value), StringBufSize(value), size,
                                  opts.flags | ImGuiInputTextFlags_Multiline | ImGuiInputTextFlags_CallbackResize,
                                  StdStringResizeCallback, &value);
    r.edited = r.edited || dictated;
    r.active = ImGui::IsItemActive();
    SmatchetLocalizedImGui::HookStringDictationOnLastItem(id);
    const ImGuiIO& io = ImGui::GetIO();
    r.submitted = ti::MultilineSubmitted(ImGui::IsItemDeactivated(),
                                         ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                             ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false),
                                         io.KeyCtrl, io.KeyShift, io.KeyAlt, io.KeySuper, opts.submitOnCtrlEnter);
    return r;
}

// The edit is held in a working copy in the window's state storage, so `value` (often a live config
// field read back every frame) keeps its old number until the edit ends.
bool BoundedInt(const char* label, int& value, int lo, int hi, int step, const char* tooltip) {
    const char* shownLabel = SmatchetLocalization::LabelFromSource(label);
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID key = StateKey(ImGui::GetID(shownLabel), "##smatchet.input.boundedint");
    int* working = storage->GetIntRef(key, value);
    const bool stepped = ImGui::InputInt(shownLabel, working, step, step * 10);
    const bool editing = ImGui::IsItemActive();
    const bool ended = ImGui::IsItemDeactivatedAfterEdit() || (stepped && !editing);
    if (tooltip != nullptr) {
        ImGui::SetItemTooltip("%s", SmatchetLocalization::TranslateSource(tooltip));
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(%d-%d)", lo, hi);
    if (editing) {
        return false;
    }
    if (ended) {
        *working = (std::max)(lo, (std::min)(hi, *working));
        const bool changed = *working != value;
        value = *working;
        return changed;
    }
    *working = value; // idle: show the value as it stands
    return false;
}

bool ClearSearchOnEscape(ImGuiID searchId, char* buf) {
    if (!EscAimedAtSearch(searchId)) {
        return false;
    }
    ClearSearch(searchId, buf);
    return true;
}

bool ClearSearchOnEscape(ImGuiID searchId, std::string& query) {
    if (!EscAimedAtSearch(searchId)) {
        return false;
    }
    ClearSearch(searchId, query);
    return true;
}

void ClearSearch(ImGuiID searchId, char* buf) {
    buf[0] = '\0';
    DropFieldEdit(searchId);
}

void ClearSearch(ImGuiID searchId, std::string& query) {
    query.clear();
    DropFieldEdit(searchId);
}

void DropFieldEdit(ImGuiID id) {
    if (id == 0) {
        return;
    }
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.ActiveId == id) {
        ImGui::ClearActiveID();
    }
    if (g.InputTextDeactivatedState.ID == id) {
        g.InputTextDeactivatedState.ClearFreeMemory();
    }
}

} // namespace SmatchetInput
