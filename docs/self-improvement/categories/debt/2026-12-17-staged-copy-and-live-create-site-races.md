- 2026-12-17 · attachments-s5-review · [debt] · P3 — The Lua create result hides queued files, and a lease starts one thread late

Details:
Found by the opus code-review of attachments S5 (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`); S5 shipped without it. (Two more items are fixed: a live create following a switch of the active Jira site, by #2734, and the deletion of a staged copy a failed live create still needed, by `StagedCopyLeases`.)

- **Lua result.** A live create now queues the files it could not upload, and `AttachmentFailureSummary` says how many wait in the queue, but the Lua `attachment_failures` list (`AppController_LuaBindings_Tickets.cpp`) still lists them as plain failures, so a script may attach one again and the issue gets it twice. Expose `AttachmentsQueued` there.
- **Lease starts on the worker.** `RunLiveCreate` leases a draft's files once its worker runs. A replay of another row that shares them and deletes them between the click (`AppController::LaunchIssueCreate_`) and that moment still leaves the create without the file; the create then reports it as not available. The window is one thread start. Closing it means taking the lease in `AppController_IssueCreateOffline.cpp`, which the `parity-s1-issue-create` plan-lock holds.

Concrete next action:
Merge #2873, which reports `attachments_queued` in the Lua result, take the lease in `LaunchIssueCreate_` once its file is unlocked, then archive this entry.

Status: open
Last-reviewed: 2026-12-24 (the staged-copy race is fixed; #2873 fixes the Lua result; the late lease waits for the plan-lock)
