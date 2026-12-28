- 2026-12-25 · orchestrator · [debt] · P3 — the attachment chip strip does not scroll to a chip that was just added
  Details: `DrawChipStrip` (`Source/Core/src/Ui/SmatchetAttachmentChips.cpp`) draws the chips in one row in a child window
  with a horizontal scrollbar. A new chip goes to the right end, so with one or more files already attached a pasted or
  dropped file can land outside the visible part, "(preparing...)" text and remove button included. The strip then looks
  unchanged. No file is lost, and the scrollbar reaches the chip. Seen while fixing
  `AttachmentDraftRow/Paste_ShiftInsertRepeatAndWhileSending`, whose `ScrollChipsToLast` helper works around it.
  Concrete next action: a human decides whether this is a product Issue. If it is: scroll the strip to its end on the
  frame a chip is added, and drop the first `ScrollChipsToLast` call in that case as the test.
  Status: open
  Last-reviewed: 2026-12-25
