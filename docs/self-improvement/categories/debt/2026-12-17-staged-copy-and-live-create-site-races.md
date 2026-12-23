- 2026-12-17 · attachments-s5-review · [debt] · P3 — Staged-copy deletion is not atomic with a new row, and the Lua create result hides queued files

Details:
Found by the opus code-review of attachments S5 (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`); S5 shipped without them. (The third item, a live create following a switch of the active Jira site, was fixed by #2734.)

- **Delete vs a new row.** `smatchet::sync::RemoveStagedCopiesNoLongerNamed` (`Source/Core/src/Sync/PendingActionQueueService.cpp`) and `AppStagingTicketBackend::RemoveIfUnreferenced` (`Source/Core/src/AppController_Attachments.cpp`) read every queue row, then delete the copies no row names. A row inserted between the read and the delete (a draft opened from a queued row whose live create fails on the network and is queued again while the original row replays) loses its file, and its upload later reports it as not available. A fix would hold a staging-store lock across the check and the delete, and take the same lock when a row naming a staged id is written.
- **Lua result.** A live create now queues the files it could not upload, and `AttachmentFailureSummary` says how many wait in the queue, but the Lua `attachment_failures` list (`AppController_LuaBindings_Tickets.cpp`) still lists them as plain failures, so a script may attach one again and the issue gets it twice. Expose `AttachmentsQueued` there.

Concrete next action:
For the race, add a mutex on `AttachmentStagingStore` that both deleters and the queue writers that name staged ids take, with a test that inserts a row from the fake between the reference read and the delete.

Status: open
Last-reviewed: 2026-12-22
