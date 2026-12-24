- 2026-12-17 · attachments-s5-review · [debt] · P3 — A draft's staged-file lease starts one thread late

Details:
Found by the opus code-review of attachments S5 (`docs/plans/shipped/input-ux-w3-attachments-drop-paste.md`); S5 shipped without it. (Three more items are fixed: a live create following a switch of the active Jira site, by #2734; the deletion of a staged copy a failed live create still needed, by `StagedCopyLeases`; and the Lua create result hiding queued files, which now reports `attachments_queued`.)

- **Lease starts on the worker.** `RunLiveCreate` leases a draft's files once its worker runs. A replay of another row that shares them and deletes them between the click (`AppController::LaunchIssueCreate_`) and that moment still leaves the create without the file; the create then reports it as not available. The window is one thread start. Closing it means taking the lease in `AppController_IssueCreateOffline.cpp`, which the `parity-s1-issue-create` plan-lock holds.

Concrete next action:
Take the lease in `LaunchIssueCreate_` once its file is unlocked, then archive this entry.

Status: open
Last-reviewed: 2026-12-24 (the staged-copy race and the Lua result are fixed; the late lease waits for the plan-lock)
