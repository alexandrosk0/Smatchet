- 2026-12-23 · batch/app merge · [debt] · P3 — Dictation still appends in the long-text editor

Details:
Text fields take dictated text at the caret or over the selection, `std::string` fields included. One kind does not:
the long-text editor registers its buffer without a caret (`TicketFieldEditor_Modal.cpp`), so dictation there goes to
the end of the text.

Concrete next action:
Insert at the editor's caret or selection.

Status: open
Last-reviewed: 2026-12-26
