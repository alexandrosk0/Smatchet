- 2026-12-23 · code-review (PR #2813) · [debt] · P3 — Three UI posts that alone release a busy state can still be dropped on a queue overflow

Details:
`MainThreadDispatcher` drops the oldest ordinary post once 4096 are waiting, and never drops a completion for them.
PR #2813 moved the posts that release a button's in-flight flag to `PostCompletionToMainThread`. These three still
use `PostToMainThread`:

- `Source/Core/src/AppController_PaneContexts.cpp`, the `applyPaneSyncKickOnMainThread_` post: a drop leaves
  `initialSyncKicked` set, so the pane's first sync and its cached rows wait until something else re-arms it.
- `Source/Core/src/TicketFieldEditor_Modal.cpp`, the long-text seed post: the editor stays on "Loading description..."
  with Save blocked until it is reopened.
- `Source/Plugins/Whisper/WhisperPlugin.cpp`, the transcription hand-off and its mock path: the text is lost and
  "Transcribing..." stays until a later dictation or shutdown.

Two related gaps, both found by reading and not reproduced: a turn that `AiAssistantController` finds cancelled
before the worker picks it up posts nothing back, so that path never releases the send button; and
`AiPrefsTestConnection.cpp` posts its result the droppable way, though `TriggerProbe` has no caller today.

Concrete next action:
Move the three posts to `PostCompletionToMainThread`, each with a test that overflows the queue before the drain, as
`tests/Core/AiAssistantStreamHandoff.test.cpp` does. Post the cancelled result for a turn dropped before pickup. An
advisory lint for `PostToMainThread` lambdas that clear an in-flight, loading or transcribing flag would find the next one.

Status: open
Last-reviewed: 2026-12-23
