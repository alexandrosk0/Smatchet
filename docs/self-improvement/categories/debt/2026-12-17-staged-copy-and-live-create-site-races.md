- 2026-12-17 · attachments-s5-review · [debt] · P3 — Staged-copy deletion is not atomic with a new row

Details:
Found by the opus code-review of attachments S5 (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`); S5 shipped without them. (Two more items are fixed: a live create following a switch of the active Jira site, by #2734, and the Lua create result hiding the queued files, which now reports `attachments_queued`.)

- **Delete vs a new row.** `smatchet::sync::RemoveStagedCopiesNoLongerNamed` (`Source/Core/src/Sync/PendingActionQueueService.cpp`) and `AppStagingTicketBackend::RemoveIfUnreferenced` (`Source/Core/src/AppController_Attachments.cpp`) read every queue row, then delete the copies no row names. A row inserted between the read and the delete (a draft opened from a queued row whose live create fails on the network and is queued again while the original row replays) loses its file, and its upload later reports it as not available. A fix would hold a staging-store lock across the check and the delete, and take the same lock when a row naming a staged id is written.

Concrete next action:
For the race, add a mutex on `AttachmentStagingStore` that both deleters and the queue writers that name staged ids take, with a test that inserts a row from the fake between the reference read and the delete.

Status: open
Last-reviewed: 2026-12-23 (the race needs `AppController_Attachments.cpp`, under the `att-w3-s7b-comments` plan-lock)
