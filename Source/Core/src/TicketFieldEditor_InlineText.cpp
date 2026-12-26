// The grid's inline editor for a plain text or duration cell: what opens in the cell, how a key or a click away ends
// it, and what is queued for saving. TicketFieldEditor.cpp decides when a cell is in this state and calls
// RenderTextInlineEdit; text of any length edits whole (SmatchetInput::GrowingText).

#include "TicketFieldEditor_detail.h"

#include "CachedTicketTypes.h"
#include "DictationInsertionRouter.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "SpreadsheetState.h"
#include "TicketFieldEditor.h"
#include "TicketFieldEditorCommitPolicyPure.h"
#include "TicketFieldEditorDurationPopupPure.h"
#include "TouchCellEditGesture.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "TrackerFieldValueUtils.h"
#include "Ui/SmatchetGridUiSupport.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetUiSession.h" // PendingFieldEdit

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <cfloat>
#include <string>
#include <vector>

namespace {

using TicketFieldEditorCommitPolicyPure::InlineEditLoadedTruncated;
using TicketFieldEditorCommitPolicyPure::ShouldCommitInlineFieldEdit;
using TicketFieldEditorCommitPolicyPure::ShouldEndInlineEdit;
using TrackerFieldValueUtils::IsTimeDurationField;

constexpr const char* kDurationLabel = "##textedit_duration";

struct EditCbUser {
    SpreadsheetState* state;
};

/** Collapse ImGui's initial select-all when a grid text cell opens. `EventActivated` can arrive the frame after
 *  `EditJustStarted` is cleared; use `PendingGridInputTextDeselect` until we see activation or full-range selection. */
static int InputTextCallback_ClearSelectOnEditOpen(ImGuiInputTextCallbackData* data) {
    auto* u = static_cast<EditCbUser*>(data->UserData);
    if (!u || !u->state) {
        return 0;
    }
    SpreadsheetState* st = u->state;
    if (data->EventFlag != ImGuiInputTextFlags_CallbackAlways) {
        return 0;
    }
    if (st->PendingGridInputTextSelectAll) {
        // Enter opened the editor: the value is selected, so typing replaces it. Only once ImGui reports the field
        // activated (before that its own activation would reset the selection).
        if (data->EventActivated) {
            data->SelectAll();
            st->PendingGridInputTextSelectAll = false;
        }
        return 0;
    }
    if (!st->PendingGridInputTextDeselect) {
        return 0;
    }
    const bool fullRange = data->BufTextLen > 0 && data->SelectionStart == 0 && data->SelectionEnd == data->BufTextLen;
    if (!data->EventActivated && !fullRange) {
        return 0;
    }
    const int end = data->BufTextLen;
    data->SetSelection(end, end);
    st->PendingGridInputTextDeselect = false;
    return 0;
}

// Where the active cell goes after an inline editor ended on a key: Enter down, Shift+Enter up, Tab right, Shift+Tab
// left. Ctrl+Enter is the apply-to-selection chord, so it moves nothing.
GridEditExit EditExitForKey(bool tabPressed) {
    const bool shift = ImGuiEffectiveKeyShift();
    if (tabPressed) {
        return shift ? GridEditExit::Left : GridEditExit::Right;
    }
    if (ImGuiEffectiveKeyCtrl()) {
        return GridEditExit::None;
    }
    return shift ? GridEditExit::Up : GridEditExit::Down;
}

// Tab in the active single-line editor ends the edit like Enter does (the cell moves right, Shift+Tab left). The
// editor claims Tab while it is the active item, so ImGui's own nav does not tab focus out of the cell first. Call it
// right after the editor's item.
bool InlineEditTabPressed(bool editJustStarted) {
    const bool pressed = !editJustStarted && ImGui::IsItemActive() && !ImGui::GetIO().KeyCtrl &&
                         ImGui::IsKeyPressed(ImGuiKey_Tab, false);
    ImGui::SetItemKeyOwner(ImGuiKey_Tab);
    return pressed;
}

// The last save of this cell was rejected: the editor opens on the value the user typed, with the tracker's message
// under it, so the value is fixed rather than retyped (#31). A typed character that opened the editor (type-to-edit)
// is the user's newer input and is kept. A rejected duration too long for its fixed buffer is not seeded cut short
// (committing it would drop the end of the text, #2600): the editor keeps the live value and still shows the message.
void SeedFromRejectedValue(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                           bool editJustStarted) {
    if (!editJustStarted || state.CellRejectedValue == nullptr || state.EditInitialValue != state.EditText) {
        return;
    }
    const std::string& rejected = *state.CellRejectedValue;
    if (IsTimeDurationField(field.Id) &&
        !TicketFieldEditorCommitPolicyPure::SeedRejectedValueIfFits(rejected.data(), rejected.size(), state.EditBuffer,
                                                                    sizeof(state.EditBuffer))) {
        LOG_DEBUG("Rejected value for field %s (%zu bytes) exceeds the inline editor buffer; keeping the live value",
                  field.Id.c_str(), rejected.size());
    } else {
        state.EditText = rejected;
        state.EditRejectedSeed = rejected;
    }
    state.EditRejectedMessage = state.CellRejectedMessage != nullptr ? *state.CellRejectedMessage : std::string();
    state.EditRejectedIssueId = ticket.id;
    state.EditRejectedFieldId = field.Id;
}

// How the inline editor's frame ended, as the key and focus handling above read it.
struct InlineEditEnd {
    bool ExplicitSubmit = false;
    bool Deactivated = false;
    bool ValueChanged = false;
    bool Escape = false;
    bool LoadedTruncated = false;
    bool ApplyToSelection = false; ///< Ctrl+Enter
    bool JustStarted = false;
    GridEditExit ExitAfter = GridEditExit::None;
};

// Commits, cancels or ends the edit. Ctrl+Enter writes nothing here: it leaves the value as a bulk command, which the
// grid runs for the selected rows (the edited one included), so an unchanged value is applied to them too.
void ConcludeInlineEdit(const std::string& issueId, const TrackerField& field, SpreadsheetState& state,
                        std::vector<PendingFieldEdit>& pendingEdits, const std::string& liveValue,
                        const InlineEditEnd& end) {
    if (end.Escape) {
        state.ClearEditing(); // cancel — never PUT
    } else if (end.ApplyToSelection && !end.LoadedTruncated) {
        state.BulkCommand = GridBulkCommand::ApplyValue;
        state.BulkIssueId = issueId;
        state.BulkFieldId = field.Id;
        state.BulkValue = state.EditText;
        state.ClearEditing();
    } else if (!end.LoadedTruncated && ShouldCommitInlineFieldEdit(end.ExplicitSubmit, end.Deactivated,
                                                                   SmatchetTouchEdit::TouchBuild(), end.ValueChanged)) {
        // The base is what the edit opened on, so an offline replay asks about a value that arrived under the open
        // editor (also when it is the user's own earlier save). An undo puts that newer value back.
        QueueEdit(issueId, field, {state.EditText}, pendingEdits, state.EditInitialValue);
        if (liveValue != state.EditInitialValue) {
            pendingEdits.back().ReplacedValue = liveValue;
            pendingEdits.back().HasReplacedValue = true;
        }
        state.ClearEditing();
        state.PendingEditExit = end.ExitAfter;
    } else if (ShouldEndInlineEdit(end.Escape, end.ExplicitSubmit, end.Deactivated)) {
        state.ClearEditing(); // ended without a PUT (unchanged value, a too-long value, or mobile focus-loss)
        state.PendingEditExit = end.ExitAfter;
    } else if (end.JustStarted) {
        state.EditJustStarted = false;
    }
}

// A text field discards the queued characters on the frame it activates, so those typed before then would be lost: the
// frame the cell opens, and the next one when a focus request lands. They go into the text instead. Over an
// Enter-opened value, which is about to be selected whole, they replace it as they would a selection.
void TakeCharactersBeforeActivation(SpreadsheetState& state, bool isDuration) {
    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::GetActiveID() != 0 || io.KeyCtrl != io.KeyAlt) {
        return;
    }
    const auto printable = [](ImWchar c) {
        return TicketFieldEditorDurationPopupPure::IsPrintableTypedChar(static_cast<unsigned int>(c));
    };
    if (std::none_of(io.InputQueueCharacters.begin(), io.InputQueueCharacters.end(), printable)) {
        return;
    }
    if (state.PendingGridInputTextSelectAll) {
        state.EditText.clear();
        state.EditBuffer[0] = '\0';
        state.PendingGridInputTextSelectAll = false;
    }
    if (isDuration) {
        TicketFieldEditorDurationPopupPure::SpliceTypedCharsIntoBuf(
            io.InputQueueCharacters.Data, io.InputQueueCharacters.Size, state.EditBuffer, sizeof(state.EditBuffer));
    } else {
        TicketFieldEditorDurationPopupPure::AppendTypedChars(io.InputQueueCharacters.Data, io.InputQueueCharacters.Size,
                                                             state.EditText);
    }
    state.PendingGridInputTextDeselect = true; // the caret goes to the end, after what was typed
    io.InputQueueCharacters.resize(0);         // taken: nothing else may insert them a second time
}

// An Esc still held from closing something else is not a cancel. ImGui's field reads the key's repeats and would drop
// its text on one, so the field does not get to see the key until it is pressed anew.
void HideHeldEscape() {
    if (ImGui::IsKeyDown(ImGuiKey_Escape) && !ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##held_escape"), ImGuiInputFlags_LockThisFrame);
    }
}

// One frame of the cell's input: how its edit ended, if it did, and the box the explanations are placed under.
struct CellInput {
    bool Submitted = false; ///< Enter, or Tab in a text cell
    bool Deactivated = false;
    bool TabPressed = false;
    bool ListShown = false; ///< the duration suggestions are up, right under the field
    ImVec2 RectMin = ImVec2(0.0f, 0.0f);
    ImVec2 RectMax = ImVec2(0.0f, 0.0f);
};

CellInput DrawDurationInput(SpreadsheetState& state, bool editJustStarted) {
    CellInput in;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (editJustStarted) {
        ImGui::SetKeyboardFocusHere();
    }
    // The widget ends in a "▼" button, so its last item is not the field: the box is measured from here.
    in.RectMin = ImGui::GetCursorScreenPos();
    in.RectMax = ImVec2(in.RectMin.x + ImGui::GetContentRegionAvail().x, in.RectMin.y + ImGui::GetFrameHeight());
    TakeCharactersBeforeActivation(state, /*isDuration=*/true);
    EditCbUser cbUser{&state};
    // The list opens with the cell, except over a rejected value: the tracker's message is shown there.
    const bool openList = editJustStarted && state.EditRejectedMessage.empty();
    if (openList && state.EditInitialValue != state.EditBuffer) {
        PrimeDurationFieldTypedText(kDurationLabel); // a typed character opened the cell
    }
    const bool committedOrDeactivated = DrawDurationFieldWithSuggestions(
        kDurationLabel, state.EditBuffer, sizeof(state.EditBuffer), ImGuiInputTextFlags_CallbackAlways,
        InputTextCallback_ClearSelectOnEditOpen, static_cast<void*>(&cbUser), nullptr, openList, &in.Submitted);
    // The widget folds Enter and its own focus-loss into one return and reports the Enter separately.
    in.Deactivated = committedOrDeactivated && !in.Submitted;
    in.ListShown = DurationSuggestionsShown(kDurationLabel);
    state.EditText = state.EditBuffer; // everything after this reads the one text
    return in;
}

CellInput DrawTextInput(SpreadsheetState& state, bool editJustStarted) {
    CellInput in;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (editJustStarted) {
        ImGui::SetKeyboardFocusHere();
    }
    TakeCharactersBeforeActivation(state, /*isDuration=*/false);
    EditCbUser cbUser{&state};
    in.Submitted = SmatchetInput::GrowingText("##textedit", state.EditText, ImGuiInputTextFlags_EnterReturnsTrue,
                                              InputTextCallback_ClearSelectOnEditOpen, static_cast<void*>(&cbUser));
    in.RectMin = ImGui::GetItemRectMin();
    in.RectMax = ImGui::GetItemRectMax();
    // IsItemDeactivated (not ...AfterEdit): a focus-loss ENDS the edit session even when the value was not modified, so
    // clicking another cell after merely refocusing closes the editor. The dirty check still keeps an unchanged value
    // from being sent.
    in.Deactivated = !editJustStarted && ImGui::IsItemDeactivated();
    in.TabPressed = InlineEditTabPressed(editJustStarted);
    in.Submitted = in.Submitted || in.TabPressed;
    if (in.TabPressed) {
        // The edit ends while the field is still the active item, so no later draw would take it off the router.
        g_dictationRouter.UnregisterStringTarget(ImGui::GetItemID());
    }
    return in;
}

// The tracker's reason for the rejected value, under the field. It is painted over every window, so it waits while the
// suggestions are there.
void DrawRejectedMessage(const SpreadsheetState& state, const CellInput& in) {
    if (!state.EditRejectedMessage.empty() && !in.ListShown) {
        smatchet::ui::DrawInlineTextErrorBelowRect(state.EditRejectedMessage, in.RectMin, in.RectMax);
    }
}

// Whether the text differs from the value the edit opened with. Compared with EditInitialValue, not the live field: a
// background refresh can change the stored value mid-edit, and an untouched edit must not read as changed then. A
// reseeded rejected value differs from that baseline without a keystroke: a click away does not send it again, Enter
// and Tab do.
bool TextChanged(const SpreadsheetState& state, bool submitted) {
    const bool untouchedRejected =
        !submitted && !state.EditRejectedSeed.empty() && state.EditRejectedSeed == state.EditText;
    return !untouchedRejected && state.EditInitialValue != state.EditText;
}

// A typed duration is read the tolerant way ("1.5h", "90 m", "1:30"); one that does not read is explained under the
// field while the user types and is never committed (#38). An untouched value is left alone: a tracker figure this
// reader cannot parse is not the user's typo. Returns true when this frame's end was dealt with here (the text did not
// read); a duration that reads takes the spelling the tracker and the sort understand: "90 m" becomes "1h 30m".
bool ResolveTypedDuration(const TrackerField& field, SpreadsheetState& state, const CellInput& in, bool escapePressed) {
    if (state.EditInitialValue == state.EditText) {
        return false;
    }
    const TrackerParseExplain::DurationParse typed =
        TrackerParseExplain::ParseDurationInput(state.EditText, TrackerParseExplain::BareNumberUnit::Minutes);
    const bool unreadable = !typed.Ok && !typed.Empty;
    if (unreadable && !in.ListShown) {
        smatchet::ui::DrawInlineParseErrorBelowRect(typed.Message, in.RectMin, in.RectMax);
    }
    if (escapePressed || !(in.Submitted || in.Deactivated) || !TextChanged(state, in.Submitted)) {
        return false;
    }
    if (!unreadable) {
        if (typed.Ok) {
            state.EditText = typed.Canonical;
        }
        return false;
    }
    if (in.Submitted) {
        // Enter on text that does not read: stay in the field with the explanation under it.
        RequestDurationFieldRefocus(kDurationLabel);
        return true;
    }
    // Focus left the cell: the caret cannot be kept, so say why nothing was saved.
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("field_editor.duration_not_saved", "Time not saved"),
                                          (field.Name.empty() ? field.Id : field.Name) + ": " +
                                              TrackerParseExplain::DescribeParseMessage(typed.Message),
                                          ToastType::Warning);
    state.ClearEditing();
    return true;
}

} // namespace

void RenderTextInlineEdit(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                          std::vector<PendingFieldEdit>& pendingEdits) {
    const bool editJustStarted = state.EditJustStarted;
    const bool isDuration = IsTimeDurationField(field.Id);
    SeedFromRejectedValue(ticket, field, state, editJustStarted);
    HideHeldEscape();
    const CellInput in = isDuration ? DrawDurationInput(state, editJustStarted) : DrawTextInput(state, editJustStarted);
    // Text edits whole. A duration still edits in EditBuffer: a value cut to fit it when the edit opened is never
    // committed, since that would overwrite the field and lose its end.
    const bool loadedTruncated =
        isDuration && InlineEditLoadedTruncated(state.EditInitialValue.size(), sizeof(state.EditBuffer));
    if (loadedTruncated && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("field_editor.inline_too_long",
                                                        "Value too long to edit inline — the change will not be "
                                                        "saved (it would truncate the field). Edit it elsewhere."));
    }
    InlineEditEnd end;
    end.Escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (!end.Escape) {
        DrawRejectedMessage(state, in);
    }
    // The start of a stored value too long for the buffer is not something the user typed, so it is not explained.
    const bool untouchedCut =
        loadedTruncated && state.EditInitialValue.compare(0, sizeof(state.EditBuffer) - 1, state.EditText) == 0;
    if (isDuration && !untouchedCut && ResolveTypedDuration(field, state, in, end.Escape)) {
        return;
    }
    end.ExplicitSubmit = in.Submitted;
    end.Deactivated = in.Deactivated;
    end.ValueChanged = TextChanged(state, in.Submitted);
    end.LoadedTruncated = loadedTruncated;
    end.ApplyToSelection = in.Submitted && !in.TabPressed && ImGuiEffectiveKeyCtrl();
    end.JustStarted = editJustStarted;
    end.ExitAfter = in.Submitted ? EditExitForKey(in.TabPressed) : GridEditExit::None;
    ConcludeInlineEdit(ticket.id, field, state, pendingEdits, ticket.GetFieldValue(field.Id), end);
}

#if defined(SMATCHET_BUILD_UI_TESTS)
void SmatchetTest_RenderTextInlineEdit(const CachedTicket& ticket, const TrackerField& field, SpreadsheetState& state,
                                       std::vector<PendingFieldEdit>& pendingEdits) {
    RenderTextInlineEdit(ticket, field, state, pendingEdits);
}
#endif // SMATCHET_BUILD_UI_TESTS
