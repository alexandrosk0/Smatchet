- 2026-12-25 · code-review · [debt] · P3 — dictating into a field the router does not know puts the text in another field

Details:
`DictationInsertionRouter::InsertIntoFocusedInputText` splices into the first registered buffer when no entry has the
active item's id. A field that draws with plain ImGui (date and time cells, password fields) is not
registered, so text dictated there can land in the AI Assistant input, also while that panel is hidden. The fallback is
meant for callers that pass no active id (the headless driver, scenarios).

Concrete next action:
When an item is active and no entry has its id, hand the text to the unclaimed-text callback (it puts the text in the
Assistant's message box, and leaves an open dialog alone), and keep the fallback for an active id of 0.
`tests/Core/DictationInsertionRouter.test.cpp` pins the present fallback.

The Assistant open behind another dock tab stays registered too, so it takes such text without the notice that the
callback shows. Cover that case, also with an active id of 0 from the live app.

Same area: the long-text editor keeps its claim on dictated text until it closes, also while its grid tab is not drawn
(`RegisterStringTarget(id, true)` in `TicketFieldEditor_Modal.cpp`). Text dictated then waits unseen, and is lost if the
editor closes without unsaved edits. Drop the claim on frames that do not draw the editor.

Same area: when the caret leaves a field in the one frame between the transcription and the field's next draw, and the
field was edited before, ImGui writes its own older copy of the text back and the dictated text is lost. Marking the item
edited at the reload (a review suggestion on PR #3356) makes that the rule, not the exception. A fix has to give ImGui's
copy the new text as well.

Status: open
Last-reviewed: 2026-12-25
