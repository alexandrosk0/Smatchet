- 2026-12-23 · batch/app merge · [debt] · P3 — Dictation still appends in the long-text editor and in std::string fields

Details:
Plain fixed-buffer text fields, the long-text editor and the command palette search take dictated text at the caret or over
the selection. One kind does not:

- `std::string` fields (`SmatchetInput::Text` / `Multiline`: comment-template editor, Annotate settings rows) take the
  waiting text in `TakeDictatedText` (`SmatchetDictationHook.cpp`), which appends it.

Concrete next action:
Splice at the `ImGuiInputTextState` caret / selection there. PR #3352 does.

Status: open
Last-reviewed: 2026-12-25 (the long-text editor is done)
