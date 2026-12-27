// The duration input: a text field with a list of suggestions under it (Ui/DurationFieldInput.h).
//
// The list never takes the keyboard. It is a plain window drawn next to the field, not a popup: the caret stays in the
// field while the list filters, the field's own code reads the arrow keys and Enter for it, and a press on a row gives
// the caret straight back. Which rows it shows is decided in Ui/DurationSuggestionsPure.h.

#include "Ui/DurationFieldInput.h"

#include "SmatchetLocalizedImGui.h"
#include "TicketFieldEditorDurationPopupPure.h"
#include "TicketFieldEditor_detail.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Ui/DurationSuggestionsPure.h"
#include "Ui/SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

namespace dl = smatchet::durationlist;

// What one field remembers between frames, kept in the window's state storage under the field's own id.
struct FieldState {
    bool Open = false;         ///< the list is up (it may still have no row to show)
    bool OpenedByEdit = false; ///< the grid opened it with the cell: Esc is still the cell's
    bool FocusPending = false; ///< the caret is on its way back to the field
    bool CaretToEnd = false;   ///< ... and goes to the end of the text
    bool ArrowHeld = false;    ///< the list button is held down
    bool WasActive = false;    ///< the field had the caret last frame
    int Highlight = -1;        ///< row under the arrow keys, -1 for none
    bool OpenedTyped = false;  ///< the edit about to start already holds typed text (PrimeDurationFieldTypedText)
    bool Shown = false;        ///< the list was drawn on the last frame
    ImGuiID TextAtOpen = 0;    ///< hash of the text the list opened on: it filters once the text differs
    int LastFrame = -1;        ///< last frame the field was drawn
};

struct StateSlots {
    ImGuiStorage* Storage;
    ImGuiID Flags;
    ImGuiID Highlight;
    ImGuiID TextAtOpen;
    ImGuiID LastFrame;
};

StateSlots SlotsOf(ImGuiID inputId) {
    StateSlots s = {ImGui::GetStateStorage(), ImHashStr("##flags", 0, inputId), ImHashStr("##highlight", 0, inputId),
                    ImHashStr("##text_at_open", 0, inputId), ImHashStr("##last_frame", 0, inputId)};
    return s;
}

FieldState LoadState(ImGuiID inputId) {
    const StateSlots s = SlotsOf(inputId);
    const int flags = s.Storage->GetInt(s.Flags, 0);
    FieldState st;
    st.Open = (flags & 1) != 0;
    st.OpenedByEdit = (flags & 2) != 0;
    st.FocusPending = (flags & 4) != 0;
    st.CaretToEnd = (flags & 8) != 0;
    st.ArrowHeld = (flags & 16) != 0;
    st.WasActive = (flags & 32) != 0;
    st.OpenedTyped = (flags & 64) != 0;
    st.Shown = (flags & 128) != 0;
    st.Highlight = s.Storage->GetInt(s.Highlight, -1);
    st.TextAtOpen = static_cast<ImGuiID>(s.Storage->GetInt(s.TextAtOpen, 0));
    st.LastFrame = s.Storage->GetInt(s.LastFrame, -1);
    return st;
}

void SaveState(ImGuiID inputId, const FieldState& st) {
    const StateSlots s = SlotsOf(inputId);
    const int flags = (st.Open ? 1 : 0) | (st.OpenedByEdit ? 2 : 0) | (st.FocusPending ? 4 : 0) |
                      (st.CaretToEnd ? 8 : 0) | (st.ArrowHeld ? 16 : 0) | (st.WasActive ? 32 : 0) |
                      (st.OpenedTyped ? 64 : 0) | (st.Shown ? 128 : 0);
    s.Storage->SetInt(s.Flags, flags);
    s.Storage->SetInt(s.Highlight, st.Highlight);
    s.Storage->SetInt(s.TextAtOpen, static_cast<int>(st.TextAtOpen));
    s.Storage->SetInt(s.LastFrame, st.LastFrame);
}

ImGuiID InputIdOf(const char* label) {
    ImGui::PushID(label);
    const ImGuiID id = ImGui::GetID("##duration_input");
    ImGui::PopID();
    return id;
}

void OpenList(FieldState& st, const char* text, int highlight) {
    st.Open = true;
    st.OpenedByEdit = false;
    st.Highlight = highlight;
    st.TextAtOpen = ImHashStr(text);
}

// The frame an edit starts: the list opens with it and the caret goes to the box. Text typed before the box was drawn
// already narrows the list.
void StartEdit(FieldState& st, const char* text, int frame) {
    const bool typed = st.OpenedTyped;
    st = FieldState();
    st.LastFrame = frame;
    OpenList(st, text, -1);
    st.OpenedByEdit = !typed;
    if (typed) {
        st.TextAtOpen = 0;
    }
    st.FocusPending = true;
}

void CloseList(FieldState& st) {
    st.Open = false;
    st.OpenedByEdit = false;
    st.Highlight = -1;
}

void AskForCaret(FieldState& st) {
    st.FocusPending = true;
    st.CaretToEnd = true;
}

std::vector<std::string> RowsFor(const FieldState& st, const char* text) {
    if (!st.Open) {
        return std::vector<std::string>();
    }
    const TrackerParseExplain::DurationParse parsed =
        TrackerParseExplain::ParseDurationInput(text, TypedDurationBareUnit());
    const bool filter = !parsed.Empty && ImHashStr(text) != st.TextAtOpen;
    return dl::VisibleRows(g_ui.cfg.DurationSuggestions, text, parsed.Ok ? parsed.Canonical : std::string(), filter);
}

// The list's own key owner: a key it takes is hidden from the field and from the dialog around it.
ImGuiID ListKeyOwner(ImGuiID inputId) { return ImHashStr("##duration_list_keys", 0, inputId); }

// The keys the list answers to while the caret is in the field. Read before the field draws, so a key taken here does
// not also reach it. Returns the text of the row Enter picked, empty for none.
std::string ReadListKeys(ImGuiID inputId, const char* text, FieldState& st, bool& highlightMoved) {
    if (ImGui::GetActiveID() != inputId || !st.WasActive) {
        return std::string();
    }
    const ImGuiID owner = ListKeyOwner(inputId);
    if (st.Open && ImGui::IsKeyPressed(ImGuiKey_Escape, 0, owner)) {
        CloseList(st);
        return std::string();
    }
    const bool plain = ImGui::GetIO().KeyMods == ImGuiMod_None;
    const std::vector<std::string> rows = RowsFor(st, text);
    const int count = static_cast<int>(rows.size());
    st.Highlight = (std::min)(st.Highlight, count - 1);
    const bool down = plain && ImGui::IsKeyPressed(ImGuiKey_DownArrow, ImGuiInputFlags_Repeat, inputId);
    const bool up = plain && ImGui::IsKeyPressed(ImGuiKey_UpArrow, ImGuiInputFlags_Repeat, inputId);
    if (down && count == 0) {
        OpenList(st, text, 0);
        highlightMoved = true;
        return std::string();
    }
    if (down || up) {
        st.Highlight = dl::MoveHighlight(st.Highlight, count, down ? 1 : -1);
        st.OpenedByEdit = false; // the user is in the list now: Esc leaves it first
        highlightMoved = true;
        return std::string();
    }
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    if (!plain || !enter || st.Highlight < 0) {
        return std::string();
    }
    ImGui::SetKeyOwner(ImGuiKey_Enter, owner, ImGuiInputFlags_LockThisFrame);
    ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, owner, ImGuiInputFlags_LockThisFrame);
    const std::string picked = rows[static_cast<std::size_t>(st.Highlight)];
    CloseList(st);
    return picked;
}

// Claims the keys for the next frame, while the field has the caret. The arrows would otherwise move ImGui's keyboard
// cursor off the field; Esc closes an open list before the dialog around it sees the key, for as long as it is held.
void ClaimKeys(ImGuiID inputId, const FieldState& st, bool listShown) {
    ImGui::SetKeyOwner(ImGuiKey_DownArrow, inputId);
    if (!listShown) {
        return;
    }
    ImGui::SetKeyOwner(ImGuiKey_UpArrow, inputId);
    if (!st.OpenedByEdit) {
        ImGui::SetKeyOwner(ImGuiKey_Escape, ListKeyOwner(inputId), ImGuiInputFlags_LockUntilRelease);
    }
}

struct InputCallbackData {
    FieldState* State;
    const std::string* Picked;
    ImGuiInputTextCallback Next;
    void* NextUserData;
};

int DurationInputCallback(ImGuiInputTextCallbackData* data) {
    auto* d = static_cast<InputCallbackData*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways) {
        if (!d->Picked->empty()) {
            // Through the callback, so the field's own copy of the text changes with it and the caret never leaves.
            data->DeleteChars(0, data->BufTextLen);
            data->InsertChars(0, d->Picked->c_str());
        }
        if (d->State->CaretToEnd || !d->Picked->empty()) {
            data->SetSelection(data->BufTextLen, data->BufTextLen);
            d->State->CaretToEnd = false;
        }
    }
    if (d->Next == nullptr) {
        return 0;
    }
    data->UserData = d->NextUserData;
    const int result = d->Next(data);
    data->UserData = d;
    return result;
}

// Text typed while no field has the caret (the list was just clicked, a popup just opened) would be lost: a field drops
// the characters queued before it is active. They go to the end of the text, and the caret follows them.
bool TakeCharactersWithoutCaret(char* buf, std::size_t bufSize, FieldState& st) {
    ImGuiIO& io = ImGui::GetIO();
    const bool printable = std::any_of(io.InputQueueCharacters.begin(), io.InputQueueCharacters.end(), [](ImWchar c) {
        return TicketFieldEditorDurationPopupPure::IsPrintableTypedChar(static_cast<unsigned int>(c));
    });
    if (!TicketFieldEditorDurationPopupPure::ShouldPullFocusForTypedChar(ImGui::GetActiveID() != 0, printable)) {
        return false;
    }
    AskForCaret(st);
    if (!TicketFieldEditorDurationPopupPure::SpliceTypedCharsIntoBuf(io.InputQueueCharacters.Data,
                                                                     io.InputQueueCharacters.Size, buf, bufSize)) {
        return false;
    }
    io.InputQueueCharacters.resize(0); // taken: nothing else may insert them a second time
    return true;
}

// Below the field, above it when there is no room, and inside the work area either way.
ImVec2 ListPos(const ImRect& field, const ImVec2& size) {
    const ImGuiViewport* viewport = ImGui::GetWindowViewport();
    const ImVec2 workMax(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y);
    ImVec2 pos(field.Min.x, field.Max.y);
    if (pos.y + size.y > workMax.y && field.Min.y - size.y >= viewport->WorkPos.y) {
        pos.y = field.Min.y - size.y;
    }
    pos.x = (std::max)(viewport->WorkPos.x, (std::min)(pos.x, workMax.x - size.x));
    return pos;
}

struct ListResult {
    bool Pressed = false; ///< a mouse press landed on the list, on a row or beside one
    int Picked = -1;
};

constexpr int kMaxRowsShown = 10;

ListResult DrawList(ImGuiID inputId, const ImRect& field, const std::vector<std::string>& rows, int highlight,
                    bool scrollToHighlight) {
    ListResult result;
    const ImGuiStyle& style = ImGui::GetStyle();
    const int shown = (std::min)(static_cast<int>(rows.size()), kMaxRowsShown);
    const ImVec2 size((std::max)(field.GetWidth(), ImGui::GetFontSize() * 6.0f),
                      static_cast<float>(shown) * ImGui::GetTextLineHeightWithSpacing() - style.ItemSpacing.y +
                          style.WindowPadding.y * 2.0f);
    char name[48];
    std::snprintf(name, sizeof(name), "##duration_suggestions_%08X", inputId);
    ImGui::SetNextWindowPos(ListPos(field, size), ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    if (ImGui::Begin(name, nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            ImGui::Selectable(rows[static_cast<std::size_t>(i)].c_str(), i == highlight);
            if (i == highlight && scrollToHighlight) {
                ImGui::SetScrollHereY();
            }
            // On the press: it takes the caret out of the field, and the list goes with the pick.
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                result.Picked = i;
            }
        }
        result.Pressed = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                         ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    }
    ImGui::End();
    return result;
}

// A press on a row: the field lost the caret to it this frame, and ImGui would write the field's own copy of the text
// back over the picked one on its next draw.
void PutPickedText(ImGuiID inputId, const std::string& picked, char* buf, std::size_t bufSize) {
    std::snprintf(buf, bufSize, "%s", picked.c_str());
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.InputTextDeactivatedState.ID == inputId) {
        g.InputTextDeactivatedState.ClearFreeMemory();
    }
}

// The caret's way back to the field. Asked for with the mouse button up (ImGui drops the request while a press is being
// handled) and not on the frame the field is about to take it, whose typed characters a second request would drop.
void ServiceFocusRequest(ImGuiID inputId, const FieldState& st) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (st.FocusPending && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && g.ActiveId != inputId &&
        g.NavActivateId != inputId) {
        ImGui::SetKeyboardFocusHere();
    }
}

// The list button, right of the field. True while it is held or was just pressed.
bool DrawListButton(const char* text, FieldState& st) {
    const bool clicked = SmatchetLocalizedImGui::Button("▼", ImVec2(24.0f, 0.0f));
    const bool held = ImGui::IsItemActive();
    if (clicked) {
        if (st.Open) {
            CloseList(st);
        } else {
            OpenList(st, text, -1);
        }
    }
    if (clicked || (st.ArrowHeld && !held)) {
        AskForCaret(st); // also when the press was released off the button
    }
    st.ArrowHeld = held;
    return clicked || held;
}

// Opens the list when an empty field gets the caret from the user (not when the caret is only coming back to it).
void NoteActivation(const char* text, bool active, bool returning, FieldState& st) {
    if (active && !st.WasActive && !returning && !st.Open && text[0] == '\0') {
        OpenList(st, text, -1);
    }
    st.WasActive = active;
    if (active) {
        st.FocusPending = false;
    }
}

} // namespace

bool DrawDurationFieldWithSuggestions(const char* label, char* buf, size_t bufSize, ImGuiInputTextFlags flags,
                                      ImGuiInputTextCallback callback, void* callbackUserData, bool* outManuallyEdited,
                                      bool forceOpenPopup, bool* outExplicitSubmit, bool typeToEditFocus) {
    const ImGuiID inputId = InputIdOf(label);
    const int frame = ImGui::GetFrameCount();
    FieldState st = LoadState(inputId);
    if (st.LastFrame < frame - 1) {
        st = FieldState(); // not drawn last frame: whatever an earlier edit left behind is over
    }
    st.LastFrame = frame;
    if (forceOpenPopup) {
        StartEdit(st, buf, frame);
    }

    // Typing is not reported as an edit, only text the user did not type through the field: see outManuallyEdited.
    bool scrollToHighlight = false;
    const std::string picked = ReadListKeys(inputId, buf, st, scrollToHighlight);
    bool edited = !picked.empty();
    if (typeToEditFocus && TakeCharactersWithoutCaret(buf, bufSize, st)) {
        edited = true;
    }
    const std::string textBefore = buf;
    const bool returning = st.FocusPending || forceOpenPopup;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 0.0f));
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 26.0f);
    ServiceFocusRequest(inputId, st);
    ImGui::PushID(label);
    InputCallbackData callbackData = {&st, &picked, callback, callbackUserData};
    const bool submitted = SmatchetLocalizedImGui::InputText("##duration_input", buf, bufSize,
                                                             flags | ImGuiInputTextFlags_EnterReturnsTrue |
                                                                 ImGuiInputTextFlags_CallbackAlways,
                                                             DurationInputCallback, &callbackData);
    const bool active = ImGui::IsItemActive();
    // IsItemDeactivated (not ...AfterEdit): losing the caret ends the edit even when nothing was typed, so a click on
    // another cell always closes this one's editor. The caller's dirty check keeps an unchanged value from being saved.
    const bool deactivated = ImGui::IsItemDeactivated();
    const bool pressedField = ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const ImRect fieldRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (textBefore != buf) {
        st.Highlight = -1;
        st.OpenedByEdit = false; // there is typed text now: Esc closes the list before it drops that
    }
    NoteActivation(buf, active, returning, st);
    ImGui::SameLine();
    const bool onButton = DrawListButton(buf, st);
    ImGui::PopID();
    ImGui::PopStyleVar();

    ListResult list;
    const std::vector<std::string> rows = RowsFor(st, buf);
    st.Shown = !rows.empty() && !submitted;
    if (st.Shown) {
        list = DrawList(inputId, fieldRect, rows, st.Highlight, scrollToHighlight);
    }
    if (list.Picked >= 0) {
        PutPickedText(inputId, rows[static_cast<std::size_t>(list.Picked)], buf, bufSize);
        CloseList(st);
        edited = true;
    }
    if (list.Pressed) {
        AskForCaret(st);
    }
    if (active) {
        ClaimKeys(inputId, st, !rows.empty());
    }

    // The edit ends when the caret leaves for good. A press on the list or its button only borrows it; while it is on
    // its way back, a press anywhere else gives up on it.
    const bool ours = onButton || list.Pressed || pressedField;
    const bool pressedElsewhere = st.FocusPending && !forceOpenPopup && !ours && ImGui::IsMouseClicked(0);
    const bool ended = !submitted && (pressedElsewhere || (deactivated && !ours && !st.FocusPending));
    if (submitted || ended) {
        CloseList(st);
        st.FocusPending = false;
    }
    SaveState(inputId, st);

    if (outManuallyEdited != nullptr && (submitted || edited)) {
        *outManuallyEdited = true;
    }
    // Enter is reported apart from the combined return, so a caller can tell it from a lost focus (mobile commit
    // policy).
    if (outExplicitSubmit != nullptr) {
        *outExplicitSubmit = submitted;
    }
    return submitted || ended;
}

void RequestDurationFieldRefocus(const char* label) {
    const ImGuiID inputId = InputIdOf(label);
    FieldState st = LoadState(inputId);
    AskForCaret(st);
    SaveState(inputId, st);
}

void PrimeDurationFieldTypedText(const char* label) {
    const ImGuiID inputId = InputIdOf(label);
    FieldState st;
    st.OpenedTyped = true;
    st.LastFrame = ImGui::GetFrameCount() - 1;
    SaveState(inputId, st);
}

bool DurationSuggestionsShown(const char* label) { return LoadState(InputIdOf(label)).Shown; }

void PrimeDurationFieldQuietFocus(const char* label) {
    const ImGuiID inputId = InputIdOf(label);
    FieldState st = LoadState(inputId);
    const int frame = ImGui::GetFrameCount();
    if (st.LastFrame < frame - 1) {
        st = FieldState();
        st.LastFrame = frame - 1;
    }
    st.WasActive = true;
    SaveState(inputId, st);
}
