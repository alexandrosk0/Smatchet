- 2026-12-25 · code-review · [debt] · P3 — dictating into a field the router does not know puts the text in another field

Details:
`DictationInsertionRouter::InsertIntoFocusedInputText` splices into the first registered buffer when no entry has the
active item's id. A field that draws with plain ImGui (date and time cells, password fields, the About values) is not
registered, so text dictated there can land in the AI Assistant input, also while that panel is hidden. The fallback is
meant for callers that pass no active id (the headless driver, scenarios).

Concrete next action:
When an item is active and no entry has its id, drop the text and say so (a toast), and keep the fallback for an active
id of 0. `tests/Core/DictationInsertionRouter.test.cpp` pins the present fallback.

Status: open
Last-reviewed: 2026-12-25
