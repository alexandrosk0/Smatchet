- 2026-12-23 · issue-2871-review · [debt] · P3 — Quitting during a field-edit replay spends one attempt on every row left in the pass

Details:
Found by the review of the #2871 and #2895 fixes; it predates them, but they make it reachable after a tracker switch and in builds without Lua. The worker of `OfflineQueueService::TickOfflineFieldEdits` (`Source/Core/src/Sync/OfflineQueueService.cpp`) does not check `IOfflineQueueDeps::IsShuttingDown()` between rows, while the create pass does. At quit the shutdown cancel token makes each remaining write fail as a retryable error, which counts as an attempt. No edit is lost, but a row caught by five such quits moves to the failed list.

Concrete next action:
Do not count an attempt for a write that the shutdown token cancelled, and stop the pass there. Checking `IsShuttingDown()` alone is not enough: `~AppController` raises the token before it sets that flag. Test it with a fake that raises the token during the first row.

Status: open
Last-reviewed: 2026-12-23
