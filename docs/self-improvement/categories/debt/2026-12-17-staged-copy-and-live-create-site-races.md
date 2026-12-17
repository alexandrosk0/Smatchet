- 2026-12-17 · attachments-s5-review · [debt] · P3 — Staged-copy deletion is not atomic with a new row, and a live create is not pinned to its Jira site

Details:
Found by the opus code-review of attachments S5 (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`); both need near-simultaneous events, so S5 shipped without them.

- **Delete vs a new row.** `smatchet::sync::RemoveStagedCopiesNoLongerNamed` (`Source/Core/src/Sync/PendingActionQueueService.cpp`) and `AppStagingTicketBackend::RemoveIfUnreferenced` (`Source/Core/src/AppController_Attachments.cpp`) read every queue row, then delete the copies no row names. A row inserted between the read and the delete (a draft opened from a queued row whose live create fails on the network and is queued again while the original row replays) loses its file, and its upload later reports it as not available. A fix would hold a staging-store lock across the check and the delete, and take the same lock when a row naming a staged id is written.
- **Live create site.** `JiraClient::CreateIssue` reads the configuration for every request, so a live create whose Jira site is switched before its create request goes out is created on the new site. S5 refuses such a create when it carries files (otherwise its held files would be queued for the old site, where the same key names another issue) and holds the files when the switch lands after the create; a create without files is still not pinned.
- **Lua result.** A live create now queues the files it could not upload, and `AttachmentFailureSummary` says how many wait in the queue, but the Lua `attachment_failures` list (`AppController_LuaBindings_Tickets.cpp`) still lists them as plain failures, so a script may attach one again and the issue gets it twice. Expose `AttachmentsQueued` there.

Concrete next action:
For the race, add a mutex on `AttachmentStagingStore` that both deleters and the queue writers that name staged ids take, with a test that inserts a row from the fake between the reference read and the delete. For the site, pass the latched site to the create request (or refuse the create when `IsOffActiveJiraSite` holds just before it is sent), with a test that switches the site in the fake before `CreateIssue`.

Status: open
Last-reviewed: 2026-12-17
