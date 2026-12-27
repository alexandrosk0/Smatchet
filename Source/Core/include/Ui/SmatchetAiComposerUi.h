#pragma once

// The message box of the Assistant panel (SmatchetAiAssistantUi.cpp draws the panel around it and sends the turns):
// the one message that waits for the reply, recall of earlier prompts with Up / Down, the /clear and /model list, and
// the short wait before a dictated message is sent. UI thread only. Decisions: AiComposerPure.h,
// AiPromptRecallPure.h, AiSlashCommandPure.h.

#include <cstddef>
#include <functional>
#include <string>

#include "imgui.h"

struct UiDrawSession;

#if defined(SMATCHET_WITH_AI)

namespace smatchet {
namespace ai {

/// The draft store surface of the message box (DraftStore.h): one draft, no scope.
constexpr const char* kAssistantDraftSurface = "assistant";

/// The panel's fixed text buffer. Call once a frame before anything else here.
void AiComposerBind(char* buf, std::size_t cap);

/// Puts `text` in the box, its copy in `d` and the draft store, also while the caret is in the box (ImGui would write
/// its own copy back otherwise). The caret goes to the end.
void AiComposerSetText(UiDrawSession& d, const std::string& text);

/// Keeps the unsent text, a waiting message included, for the next start.
void AiComposerStoreDraft(const UiDrawSession& d);

/// The unsent text of an earlier run. What does not fit in the box waits as a message that could not be put back.
void AiComposerRestoreDraft(UiDrawSession& d, const std::string& text);

/// Before the panel's layout: works out what is shown above the box and how far the box grows with its text. Returns
/// the height to leave for both, on top of a box of `minHeight` (AiComposerInput).
float AiComposerBeginFrame(UiDrawSession& d);

/// The rows above the box: the waiting message, the dictated message about to be sent, the command list, and how full
/// the box is once it is nearly full.
void AiComposerDrawRows(UiDrawSession& d);

/// The box itself, `minHeight` tall or more. True when Enter was pressed in it. `onCharFilter` gets the
/// CallbackCharFilter events.
bool AiComposerInput(UiDrawSession& d, float minHeight, ImGuiInputTextFlags flags, ImGuiInputTextCallback onCharFilter);

/// After AiComposerInput and once `d.assistantInputBuf` is up to date: runs the command the user picked (`enterPressed`
/// picks the selected one). True when the box held a command, so Enter must not send it.
bool AiComposerRunSlashCommand(UiDrawSession& d, bool enterPressed);

/// True once after /clear: the panel clears the conversation for it.
bool AiComposerTakeClearRequest();

/// Why the conversation cannot be cleared now, or nullptr when it can. A reply that lands during the undo would be
/// stored after the cleared turns and be deleted with them; before the saved history is read there is nothing in memory
/// to undo with.
const char* AiComposerClearRefusal(const UiDrawSession& d);

/// Says above the box why /clear did nothing.
void AiComposerNoteClearBusy(const UiDrawSession& d);

/// Esc cancels the wait before a dictated send, else closes the command list. True when it did either.
bool AiComposerTakeEsc();

bool AiComposerHasQueued();
/// Moves the text of the box to the waiting slot.
/// `onItsOwn`: the auto-send queued it, not a key press.
void AiComposerQueueBox(UiDrawSession& d, bool onItsOwn);
/// Says that the slot is taken; the box keeps its text.
void AiComposerNoteQueueFull();
/// The waiting message goes back into the box and is not sent (Stop, Cancel).
void AiComposerGiveBackQueued(UiDrawSession& d);
/// Each frame, also while the panel's tab is hidden: sends the waiting message when the reply has ended, or gives it
/// back. `send` returns whether the turn was taken.
/// One that the auto-send queued waits until this program is in front (`appFocused`).
void AiComposerAdvanceQueue(UiDrawSession& d, bool canSend, bool appFocused,
                            const std::function<bool(const std::string&)>& send);

/// Starts the wait before the dictated message in the box is sent; a command is left for Enter.
void AiComposerStartAutoSend(const UiDrawSession& d);
/// The user stopped the reply or cleared the conversation: neither the message that waits to be sent nor a clip still
/// being transcribed goes out.
void AiComposerStopAutoSend();
/// Asked when the text of a clip has landed and would be sent: false for the clip a stop has taken out.
bool AiComposerTakesAutoSend();
/// Each frame the box is drawn. True once, when the wait is over and the text was not changed. The wait stands still
/// while the user dictates, a popup is open or another program has the keyboard (`appFocused` false), and starts again
/// after frames in which the box was not drawn.
bool AiComposerAutoSendDue(const UiDrawSession& d, bool appFocused);

/// The panel was closed: nothing is sent, and a waiting message goes back into the box.
void AiComposerPanelClosed(UiDrawSession& d);

struct AiComposerTestState {
    std::string Queued;
    bool QueueHeld = false;
    bool AutoSendWaiting = false;
    bool ClearBusyShown = false;
    int SlashRows = 0;
    int SlashSelected = 0;
    bool SizeShown = false;
};
AiComposerTestState AiComposerStateForTest();

/// The window of a test run may never have the keyboard: what AiComposerAutoSendDue takes for `appFocused` from now on.
enum class AiComposerFocusForTest { Real, Focused, Unfocused };
void AiComposerSetFocusForTest(AiComposerFocusForTest focus);

} // namespace ai
} // namespace smatchet

#endif // SMATCHET_WITH_AI
