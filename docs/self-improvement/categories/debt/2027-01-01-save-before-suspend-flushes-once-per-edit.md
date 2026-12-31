- 2027-01-01 · dat-01-review · [debt] · P3 — The save before suspend flushes to the disk once per edit, so a large bulk edit can take longer than Android waits

Details:
Found by the review of DAT-01 (slice 1-F of `docs/plans/active/first-party-quality-campaign.md`). Every offline-queue write now ends with a flush of the write-ahead log. `WriteSuspendSave` and `KeepUnfinishedEdits` (`Source/Core/src/SmatchetGridFieldEditPipeline.cpp`) write one row, and so one flush, per edit, and the Android host waits 1 s for them. A few edits are no problem, and the edit being sent is written first. With a large bulk edit on slow storage the wait can run out; the worker goes on, but a kill right then leaves fewer rows than before the flush was added. Measured only on a Linux machine: 200 commits took 48 ms with the flush and 1 ms without.

Concrete next action:
Write all rows of one save in one durable transaction, so the save has one flush. Keep the result per edit: a row the queue refuses must not take the others with it. Measure a save of 200 edits on a phone before and after.

Status: open
Last-reviewed: 2027-01-01
