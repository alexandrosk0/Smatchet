- 2026-12-23 · batch/app merge · [debt] · P3 — Dictation still appends in the long-text editor and in std::string fields

Details:
Plain fixed-buffer text fields take dictated text at the caret or over the selection. Two kinds do not:

- The long-text editor registers its buffer without a caret (`TicketFieldEditor_Modal.cpp`), so dictation there goes
  to the end of the text.
- `std::string` fields (`SmatchetInput::Text` / `Multiline`: comment-template editor, Annotate settings rows) take the
  waiting text in `TakeDictatedText` (`SmatchetDictationHook.cpp`), which appends it.

Concrete next action:
Splice at the `ImGuiInputTextState` caret / selection in both places.

Status: open
Last-reviewed: 2026-12-23
