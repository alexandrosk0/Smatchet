#include "Ui/SmatchetAiComposerUi.h"

#if defined(SMATCHET_WITH_AI)

#include "Ui/SmatchetAiAssistantUi_detail.h"

#include "AiModelCatalog.h"
#include "DictationInsertionRouter.h"
#include "DraftStore.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "StringUtil.h"
#include "TunableLimits.h"
#include "Ui/AiComposerPure.h"
#include "Ui/AiComposerSizePure.h"
#include "Ui/AiPromptRecallPure.h"
#include "Ui/AiSlashCommandPure.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h" // the text state of the active box
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <cstring>
#include <vector>

namespace smatchet {
namespace ai {

namespace {

constexpr int kSlashRowsVisible = 6;
constexpr std::size_t kQueuedPreviewBytes = 80;
/// What the panel always needs besides the box and a taller conversation, in rows: its checkboxes and buttons, a
/// conversation of the smallest size and some room to spare. The box takes none of it, or the buttons would leave a
/// short panel.
constexpr float kPanelFixedRows = 8.0f;

enum class Note { None, QueueFull, ClearBusy };

/// Exactly one Assistant panel exists, so its box state is file-static like the text buffer in the panel's TU.
struct ComposerState {
    char* Buf = nullptr;
    std::size_t Cap = 0;
    ImGuiID ItemId = 0;
    int CaretToEndUntilFrame = -1;
    std::size_t UsedBytes = 0;
    float ExtraHeight = 0.0f; // how much taller than its smallest size the text makes the box

    std::string Queued;
    bool QueueHeld = false;       // could not be sent and did not fit back into the box
    bool QueueNeedsFocus = false; // nobody pressed Enter for it: it is not sent while another program is in front
    bool QueueFollowsBox = false; // it is the end of a restored draft that did not fit, so it belongs after the box
    Note Shown = Note::None;
    std::string NoteText; // what the box held when the note appeared

    AiAutoSendCountdown AutoSend;
    bool ClipStopped = false; // the reply was stopped while a clip was being transcribed: that text is not sent

    AiPromptRecall Recall;
    int PrevCaret = 0; // the caret as of the last draw: the arrow has moved it by the time the callback runs
    int Arrow = 0;     // this frame's Up (-1) or Down (1)

    AiSlashList Slash;
    std::string SlashText; // the text `Slash` was built from
    int SlashSelected = 0;
    bool SlashScroll = false;
    bool SlashDismissed = false;
    bool SlashTab = false;
    int SlashClicked = -1;
    bool ClearRequested = false;
};
ComposerState s_box;
AiComposerFocusForTest s_focusForTest = AiComposerFocusForTest::Real;

bool InFront(bool appFocused) {
    return s_focusForTest == AiComposerFocusForTest::Real ? appFocused
                                                          : s_focusForTest == AiComposerFocusForTest::Focused;
}

double Now() { return ::ImGui::GetTime(); }

/// The waiting message and what is in the box, in the order they were written.
std::string QueuedWithTyped(const std::string& typed) {
    return s_box.QueueFollowsBox ? typed + s_box.Queued : AiJoinQueuedAndTyped(s_box.Queued, typed);
}

void ClearQueued() {
    s_box.Queued.clear();
    s_box.QueueHeld = false;
    s_box.QueueNeedsFocus = false;
    s_box.QueueFollowsBox = false;
}

bool BoxIsActive() { return s_box.ItemId != 0 && ::ImGui::GetActiveID() == s_box.ItemId; }

void ShowNote(const UiDrawSession& d, Note note) {
    s_box.Shown = note;
    s_box.NoteText = d.assistantInputBuf;
}

AiSlashList SlashListFor(const UiDrawSession& d) {
    return BuildAiSlashList(d.assistantInputBuf, KnownModels(AiResolveProvider(d.cfg.AiProviderKind)));
}

void RebuildSlashList(const UiDrawSession& d) {
    const std::string& text = d.assistantInputBuf;
    if (text.empty() || text[0] != '/') {
        s_box.SlashDismissed = false;
        s_box.Slash = AiSlashList();
        s_box.SlashText.clear();
        return;
    }
    if (s_box.SlashDismissed) {
        s_box.Slash = AiSlashList();
        return;
    }
    if (text != s_box.SlashText) {
        s_box.SlashSelected = 0;
        s_box.SlashScroll = true;
        s_box.SlashText = text;
    }
    s_box.Slash = SlashListFor(d);
    s_box.SlashSelected = (std::max)(0, (std::min)(s_box.SlashSelected, static_cast<int>(s_box.Slash.Rows.size()) - 1));
}

float SlashListHeight() {
    if (!s_box.Slash.IsCommand) {
        return 0.0f;
    }
    const int rows = (std::min)(kSlashRowsVisible, (std::max)(1, static_cast<int>(s_box.Slash.Rows.size())));
    return ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(rows) + ImGui::GetStyle().WindowPadding.y * 2.0f;
}

bool ShowsSize() { return AiComposerShowsCounter(s_box.UsedBytes, s_box.Cap); }

/// What the panel draws only at times: the pinned messages above the conversation and the error below it.
float StripsHeight(const UiDrawSession& d) {
    const float gap = ImGui::GetStyle().ItemSpacing.y;
    const auto pinned = std::count_if(d.assistantHistory.begin(), d.assistantHistory.end(),
                                      [](const AiMessage& m) { return m.Pinned; });
    const int pinRows = AiPinStripVisibleRows(static_cast<long>(pinned), limits::Get().AiPinnedRowsVisibleMax);
    float height = AiPinStripReservedHeight(pinRows, ImGui::GetFrameHeightWithSpacing(), gap);
    if (!d.assistantLastError.empty()) {
        height +=
            ImGui::CalcTextSize(d.assistantLastError.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y + gap;
    }
    return height;
}

/// Works out how far the text makes the box grow, when the panel needs `othersHeight` beside its fixed rows.
void MeasureBox(float othersHeight) {
    const float line = ImGui::GetTextLineHeight();
    const float room =
        ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * kPanelFixedRows - othersHeight;
    const float height = AiComposerHeight(AiComposerLineCount(s_box.Buf, s_box.UsedBytes), line,
                                          ImGui::GetStyle().FramePadding.y * 2.0f, room);
    s_box.ExtraHeight = height - line * static_cast<float>(kAiComposerMinLines);
}

void DrawSizeRow() {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", SmatchetLocalization::Format("ai.composer.size", "%.1f of %d KB used",
                                                           static_cast<double>(s_box.UsedBytes) / 1024.0,
                                                           static_cast<int>(s_box.Cap / 1024)));
}

const char* NoteLabel(const UiDrawSession& d, Note note) {
    if (note == Note::QueueFull) {
        return SmatchetLocalization::T("ai.queue.full", "Only one message can wait. Cancel it, or wait for the reply.");
    }
    const char* const refusal = AiComposerClearRefusal(d);
    return refusal != nullptr ? refusal : "";
}

/// The first line of the waiting message, shortened.
std::string QueuedPreview() {
    const std::size_t eol = s_box.Queued.find('\n');
    const std::string line = s_box.Queued.substr(0, eol);
    const bool more = eol != std::string::npos && line.size() <= kQueuedPreviewBytes;
    return TruncateUtf8WithEllipsis(line, kQueuedPreviewBytes) + (more ? "..." : "");
}

/// Drops the message that does not fit into the box. Undo on the toast puts it back beside the box, or into it when it
/// fits by now.
void DiscardHeld(UiDrawSession& d) {
    const std::string text = s_box.Queued;
    const bool followsBox = s_box.QueueFollowsBox;
    const std::string box = d.assistantInputBuf;
    ClearQueued();
    AiComposerStoreDraft(d);
    UiDrawSession* const dp = &d;
    SmatchetToastManager::Instance().PushUndoable(
        SmatchetLocalization::T("ai.queue.discarded", "Message discarded"),
        SmatchetLocalization::T("assistant.chat_cleared_body", "Undo brings it back."), 8000,
        [dp, text, followsBox, box]() {
            // With a message that waits by now: both come back, so neither is lost and nothing is sent unasked.
            s_box.QueueFollowsBox = followsBox && s_box.Queued.empty() && dp->assistantInputBuf == box;
            s_box.Queued = AiJoinQueuedAndTyped(text, s_box.Queued);
            AiComposerGiveBackQueued(*dp);
            AiComposerStoreDraft(*dp);
        },
        nullptr);
}

void DrawQueuedRow(UiDrawSession& d) {
    const bool held = s_box.QueueHeld;
    const bool cancel = ImGui::Button(SmatchetLocalization::Label("common.cancel", "Cancel", "AiQueueCancel"));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        ImGui::SetTooltip("%s", held ? SmatchetLocalization::T("ai.queue.discard_tip", "Discard this message")
                                     : SmatchetLocalization::T("ai.queue.cancel_tip", "Put the text back in the box"));
    }
    ImGui::SameLine();
    const std::string preview = QueuedPreview();
    ImGui::TextUnformatted(
        held ? SmatchetLocalization::Format("ai.queue.not_sent", "Not sent, the box is full: %s", preview.c_str())
             : SmatchetLocalization::Format("ai.queue.waiting", "Queued: %s", preview.c_str()));
    if (cancel && held) {
        DiscardHeld(d);
    } else if (cancel) {
        AiComposerGiveBackQueued(d);
    }
}

void DrawAutoSendRow() {
    const bool cancel = ImGui::Button(SmatchetLocalization::Label("common.cancel", "Cancel", "AiAutoSendCancel"));
    ImGui::SameLine();
    ImGui::TextUnformatted(SmatchetLocalization::T("ai.auto_send.waiting", "Sending\xE2\x80\xA6 Esc to cancel"));
    if (cancel) {
        s_box.AutoSend.Cancel();
    }
}

std::string SlashRowText(const AiSlashRow& row) {
    if (row.Kind == AiSlashKind::Clear) {
        return std::string("/clear   ") + SmatchetLocalization::T("ai.slash.clear", "Clear the conversation");
    }
    if (row.Kind == AiSlashKind::Model) {
        return std::string("/model   ") + SmatchetLocalization::T("ai.slash.model", "Pick the model for this chat");
    }
    return row.ModelId.empty() ? std::string(SmatchetLocalization::T("ai.slash.default_model", "Default model"))
                               : row.ModelName;
}

void DrawSlashList() {
    const float height = SlashListHeight() - ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("##AiSlashList", ImVec2(0.0f, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoNav)) {
        if (s_box.Slash.Rows.empty()) {
            ImGui::TextDisabled("%s", SmatchetLocalization::T("ai.slash.no_model", "No model matches"));
        }
        for (std::size_t i = 0; i < s_box.Slash.Rows.size(); ++i) {
            const int index = static_cast<int>(i);
            const bool selected = index == s_box.SlashSelected;
            const std::string label = SlashRowText(s_box.Slash.Rows[i]) + "##AiSlash" + std::to_string(index);
            if (ImGui::SelectableRaw(label.c_str(), selected)) {
                s_box.SlashClicked = index;
            }
            if (selected && s_box.SlashScroll) {
                ImGui::SetScrollHereY();
                s_box.SlashScroll = false;
            }
        }
    }
    ImGui::EndChild();
}

/// Up / Down inside the box, after ImGui has moved the caret for them.
void HandleArrow(const UiDrawSession& d, ImGuiInputTextCallbackData* data) {
    const int caretBefore = (std::min)(s_box.PrevCaret, data->BufTextLen);
    if (!s_box.Slash.Rows.empty()) {
        s_box.SlashSelected =
            StepAiSlashSelection(s_box.SlashSelected, static_cast<int>(s_box.Slash.Rows.size()), s_box.Arrow > 0);
        s_box.SlashScroll = true;
        data->CursorPos = data->SelectionStart = data->SelectionEnd = caretBefore; // the list took the key
        return;
    }
    const bool older = s_box.Arrow < 0;
    const bool atEdge = older ? AiCaretOnFirstLine(data->Buf, caretBefore)
                              : AiCaretOnLastLine(data->Buf, data->BufTextLen, caretBefore);
    const std::string text(data->Buf, static_cast<std::size_t>(data->BufTextLen));
    if (!atEdge || !s_box.Recall.Owns(text)) {
        return;
    }
    std::string recalled;
    if (s_box.Recall.Step(AiPromptsNewestFirst(d.assistantHistory, s_box.Cap - 1), text, older, recalled)) {
        data->DeleteChars(0, data->BufTextLen);
        data->InsertChars(0, recalled.c_str());
        data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
    }
}

struct InputCallbackContext {
    const UiDrawSession* Session;
    ImGuiInputTextCallback OnCharFilter;
};

int ComposerInputCallback(ImGuiInputTextCallbackData* data) {
    const InputCallbackContext& context = *static_cast<const InputCallbackContext*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) {
        return context.OnCharFilter(data);
    }
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion) {
        s_box.SlashTab = true;
        return 0;
    }
    if (data->EventFlag != ImGuiInputTextFlags_CallbackAlways) {
        return 0;
    }
    if (s_box.CaretToEndUntilFrame >= ImGui::GetFrameCount()) {
        data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
        s_box.CaretToEndUntilFrame = -1;
    }
    if (s_box.Arrow != 0) {
        HandleArrow(*context.Session, data);
        s_box.Arrow = 0;
    }
    s_box.PrevCaret = data->CursorPos;
    return 0;
}

} // namespace

void AiComposerBind(char* buf, std::size_t cap) {
    s_box.Buf = buf;
    s_box.Cap = cap;
    // A clip's text, its auto-send and the end of its transcription arrive together, between two frames.
    s_box.ClipStopped = s_box.ClipStopped && g_dictationRouter.IsTranscribing();
}

void AiComposerStoreDraft(const UiDrawSession& d) {
    smatchet::drafts::Put(kAssistantDraftSurface, std::string(), QueuedWithTyped(d.assistantInputBuf));
}

void AiComposerSetText(UiDrawSession& d, const std::string& text) {
    const std::size_t bytes = AiWholeCharBytes(text, s_box.Cap - 1);
    std::memcpy(s_box.Buf, text.data(), bytes);
    std::memset(s_box.Buf + bytes, 0, s_box.Cap - bytes);
    d.assistantInputBuf.assign(s_box.Buf, bytes);
    AiComposerStoreDraft(d);
    if (s_box.ItemId == 0) {
        return;
    }
    if (BoxIsActive()) {
        if (ImGuiInputTextState* state = ::ImGui::GetInputTextState(s_box.ItemId)) {
            state->ReloadUserBufAndMoveToEnd();
        }
    }
    ImGuiContext& g = *::ImGui::GetCurrentContext();
    if (g.InputTextDeactivatedState.ID == s_box.ItemId) {
        g.InputTextDeactivatedState.ID = 0; // the text the box held when it lost the caret is stale now
    }
    s_box.CaretToEndUntilFrame = ImGui::GetFrameCount() + 3;
}

void AiComposerRestoreDraft(UiDrawSession& d, const std::string& text) {
    const std::size_t bytes = AiWholeCharBytes(text, s_box.Cap - 1);
    d.assistantInputBuf = text.substr(0, bytes);
    if (bytes < text.size()) {
        s_box.Queued = text.substr(bytes);
        s_box.QueueHeld = true;
        s_box.QueueFollowsBox = true;
    }
}

float AiComposerBeginFrame(UiDrawSession& d) {
    if (s_box.QueueHeld && d.assistantInputBuf.empty()) {
        AiComposerGiveBackQueued(d); // there is room now
    }
    const bool noteOver = s_box.Shown == Note::QueueFull ? s_box.Queued.empty() : AiComposerClearRefusal(d) == nullptr;
    if (noteOver || s_box.NoteText != d.assistantInputBuf) {
        s_box.Shown = Note::None;
    }
    RebuildSlashList(d);
    s_box.UsedBytes = std::strlen(s_box.Buf);
    const int rows = (s_box.Queued.empty() ? 0 : 1) + (s_box.AutoSend.Active() ? 1 : 0) +
                     (s_box.Shown == Note::None ? 0 : 1) + (ShowsSize() ? 1 : 0);
    const float rowsHeight = ImGui::GetFrameHeightWithSpacing() * static_cast<float>(rows) + SlashListHeight();
    MeasureBox(rowsHeight + StripsHeight(d));
    return rowsHeight + s_box.ExtraHeight;
}

void AiComposerDrawRows(UiDrawSession& d) {
    if (!s_box.Queued.empty()) {
        DrawQueuedRow(d);
    }
    if (s_box.AutoSend.Active()) {
        DrawAutoSendRow();
    }
    if (s_box.Shown != Note::None) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(NoteLabel(d, s_box.Shown));
    }
    if (s_box.Slash.IsCommand) {
        DrawSlashList();
    }
    if (ShowsSize()) {
        DrawSizeRow();
    }
}

bool AiComposerInput(UiDrawSession& d, float minHeight, ImGuiInputTextFlags flags,
                     ImGuiInputTextCallback onCharFilter) {
    s_box.Arrow = 0;
    if (BoxIsActive() && ImGui::GetIO().KeyMods == ImGuiMod_None) {
        const bool up = ImGui::IsKeyPressed(ImGuiKey_UpArrow);
        const bool down = ImGui::IsKeyPressed(ImGuiKey_DownArrow);
        s_box.Arrow = up == down ? 0 : (up ? -1 : 1);
    }
    s_box.SlashTab = false;
    flags |= ImGuiInputTextFlags_CallbackAlways;
    if (!s_box.Slash.Rows.empty()) {
        flags |= ImGuiInputTextFlags_CallbackCompletion; // Tab picks from the list instead of leaving the box
    }
    InputCallbackContext context{&d, onCharFilter};
    const char* hint = SmatchetLocalization::T("ai.composer.hint", "Ask about your tickets. Type / for commands.");
    const bool entered = ImGui::InputTextMultilineWithHint("##AiAssistantInput", hint, s_box.Buf, s_box.Cap,
                                                           ImVec2(-1.0f, minHeight + s_box.ExtraHeight), flags,
                                                           &ComposerInputCallback, &context);
    s_box.ItemId = ImGui::GetItemID();
    return entered;
}

bool AiComposerRunSlashCommand(UiDrawSession& d, bool enterPressed) {
    const int clicked = s_box.SlashClicked;
    s_box.SlashClicked = -1;
    if (clicked < 0 && !s_box.SlashTab && !enterPressed) {
        return false;
    }
    const bool listWasClosed = s_box.SlashDismissed; // by Esc; Enter still runs the command
    s_box.SlashDismissed = false;
    RebuildSlashList(d); // the key can land on the frame that typed the last letter
    if (!s_box.Slash.IsCommand) {
        return false;
    }
    if (listWasClosed && s_box.Slash.Rows.size() > 1) {
        return true; // several rows match and the user cannot see which one is next: show the list again first
    }
    const int index = clicked >= 0 ? clicked : s_box.SlashSelected;
    if (index >= static_cast<int>(s_box.Slash.Rows.size())) {
        return true; // no such model: the text stays, and is not sent as a message
    }
    const AiSlashRow row = s_box.Slash.Rows[static_cast<std::size_t>(index)];
    if (row.Kind == AiSlashKind::Model) {
        AiComposerSetText(d, "/model ");
        return true;
    }
    if (row.Kind == AiSlashKind::Clear && AiComposerClearRefusal(d) != nullptr) {
        AiComposerNoteClearBusy(d); // same rule as the header's Clear button
        return true;
    }
    if (row.Kind == AiSlashKind::Clear) {
        s_box.ClearRequested = true;
    } else {
        d.assistantPerTurnModel = row.ModelId;
    }
    AiComposerSetText(d, std::string());
    return true;
}

bool AiComposerTakeClearRequest() {
    const bool requested = s_box.ClearRequested;
    s_box.ClearRequested = false;
    return requested;
}

bool AiComposerTakeEsc() {
    const bool listOpen = s_box.Slash.IsCommand && BoxIsActive();
    if ((!s_box.AutoSend.Active() && !listOpen) || !ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        return false;
    }
    if (s_box.AutoSend.Active()) {
        s_box.AutoSend.Cancel();
    } else {
        s_box.SlashDismissed = true;
        s_box.Slash = AiSlashList();
    }
    return true;
}

const char* AiComposerClearRefusal(const UiDrawSession& d) {
    if (d.assistantInFlight) {
        return SmatchetLocalization::T("ai.slash.clear_busy",
                                       "A reply is coming in. Stop it (Esc) or wait for it before clearing.");
    }
    if (!d.assistantHistoryHydrated) {
        return SmatchetLocalization::T("ai.slash.clear_loading", "The saved conversation is still loading.");
    }
    return nullptr;
}

void AiComposerNoteClearBusy(const UiDrawSession& d) { ShowNote(d, Note::ClearBusy); }

bool AiComposerHasQueued() { return !s_box.Queued.empty(); }

void AiComposerQueueBox(UiDrawSession& d, bool onItsOwn) {
    s_box.Queued = d.assistantInputBuf;
    s_box.QueueHeld = false;
    s_box.QueueNeedsFocus = onItsOwn;
    AiComposerSetText(d, std::string());
}

void AiComposerNoteQueueFull() {
    s_box.Shown = Note::QueueFull;
    s_box.NoteText = s_box.Buf;
}

void AiComposerGiveBackQueued(UiDrawSession& d) {
    if (s_box.Queued.empty()) {
        return;
    }
    // The buffer first: text dictated in this frame is there before it is in the copy.
    const std::string typed = s_box.Buf[0] != '\0' ? std::string(s_box.Buf) : d.assistantInputBuf;
    const std::string merged = QueuedWithTyped(typed);
    if (merged.size() >= s_box.Cap && typed.empty()) {
        // Longer than the whole box: as much as fits goes in, the rest keeps waiting beside it.
        ClearQueued();
        AiComposerRestoreDraft(d, merged);
        AiComposerSetText(d, d.assistantInputBuf);
        return;
    }
    if (merged.size() >= s_box.Cap) {
        s_box.QueueHeld = true; // never cut: it stays visible until the box has room
        return;
    }
    ClearQueued();
    AiComposerSetText(d, merged);
}

void AiComposerAdvanceQueue(UiDrawSession& d, bool canSend, bool appFocused,
                            const std::function<bool(const std::string&)>& send) {
    if (s_box.Queued.empty() || s_box.QueueHeld) {
        return;
    }
    const bool complete = !d.assistantHistory.empty() &&
                          AiLastReplyComplete(d.assistantHistory.back().Role, d.assistantHistory.back().Content);
    const AiQueueStep step = DecideAiQueueStep(d.assistantInFlight, complete, canSend);
    if (step == AiQueueStep::Wait) {
        return;
    }
    if (step == AiQueueStep::Send && s_box.QueueNeedsFocus && !InFront(appFocused)) {
        return; // sent once the user is back
    }
    if (step == AiQueueStep::Send && send(s_box.Queued)) {
        ClearQueued();
        AiComposerStoreDraft(d);
        return;
    }
    AiComposerGiveBackQueued(d);
}

void AiComposerStartAutoSend(const UiDrawSession& d) {
    if (!SlashListFor(d).IsCommand) { // a command never goes out as a message; Enter runs it
        s_box.AutoSend.Start(Now(), ImGui::GetFrameCount(), d.assistantInputBuf);
    }
}

void AiComposerStopAutoSend() {
    s_box.AutoSend.Cancel();
    s_box.ClipStopped = g_dictationRouter.IsTranscribing();
}

bool AiComposerTakesAutoSend() { return !s_box.ClipStopped; }

bool AiComposerAutoSendDue(const UiDrawSession& d, bool appFocused) {
    if (!s_box.AutoSend.Active()) {
        return false;
    }
    const bool dictating = g_dictationRouter.IsRecording() || g_dictationRouter.IsTranscribing();
    // Behind a dialog or a menu, or in another program, neither Esc nor the row's Cancel reaches the wait.
    const bool covered = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const bool stalled = ImGui::GetIO().DeltaTime > 0.5f; // a frame that long showed nothing
    if (dictating || covered || stalled || !InFront(appFocused)) {
        s_box.AutoSend.Hold(Now());
    }
    return s_box.AutoSend.Step(Now(), ImGui::GetFrameCount(), d.assistantInputBuf) == AiAutoSendStep::SendNow;
}

void AiComposerPanelClosed(UiDrawSession& d) {
    s_box.AutoSend.Cancel();
    s_box.Shown = Note::None;
    AiComposerGiveBackQueued(d);
}

void AiComposerSetFocusForTest(AiComposerFocusForTest focus) { s_focusForTest = focus; }

AiComposerTestState AiComposerStateForTest() {
    AiComposerTestState state;
    state.Queued = s_box.Queued;
    state.QueueHeld = s_box.QueueHeld;
    state.AutoSendWaiting = s_box.AutoSend.Active();
    state.ClearBusyShown = s_box.Shown == Note::ClearBusy;
    state.SlashRows = static_cast<int>(s_box.Slash.Rows.size());
    state.SlashSelected = s_box.SlashSelected;
    state.SizeShown = ShowsSize();
    return state;
}

} // namespace ai
} // namespace smatchet

#endif // SMATCHET_WITH_AI
