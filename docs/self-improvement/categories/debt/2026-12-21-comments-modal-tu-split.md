- 2026-12-21 · attachments-s7b-review · [debt] · P3 — Split the comments window TU under the 1,200-line ceiling

Details:
Attachments S7b (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`) took `Source/Core/src/Ui/SmatchetCommentsModalUi.cpp` from 871 to about 1,230 lines, over the advisory `tu-line-ceiling`; it carries a `SMATCHET_DEVIATION(rule=tu-line-ceiling; …)` marker pointing here. The chip and kept-list helpers (`ChipsDraftText` through `TickCommentChips`, about 150 lines) are one cohesive block that reads and writes the window's file-static state.

One more finding from the same review belongs to that block and can land with the split:
- A whole Resolve ticket that fails (no worker, or the worker throws) posts one refused event with an empty staged id; `PollRestoredChips` then shows every kept file as "no longer available" and the kept list drops them although the copies still exist. Keep files no event names in the kept list and show the event's error instead.

Concrete next action:
Move the block to a companion `Source/Core/src/Ui/SmatchetCommentsModalAttachments.cpp` behind a small internal header that exposes the window state, drop the deviation marker, and fix the empty-id refusal with a case in `tests/ui/attachment_comments.test.cpp`.

Status: open
Last-reviewed: 2026-12-21
