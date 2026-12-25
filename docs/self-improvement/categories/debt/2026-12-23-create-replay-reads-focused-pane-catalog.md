- 2026-12-23 · issue-2871-review · [debt] · P3 — A create replay takes the field catalog and required fields from the pane focused at that moment, not from the pane it replays for

Details:
Found by the review of the #2871 fix; it predates it. `OfflineQueueService::TickOfflineCreates` (`Source/Core/src/Sync/OfflineQueueService.cpp`) now takes the client, its cache key and the generation in one latch, but then reads `IOfflineQueueDeps::AvailableFields()` separately, and its worker calls `GetRequiredFieldSet()` once per row. The queue's adapter follows the focused pane, so after a focus change or a tracker switch a draft for one site can be checked against another site's required fields and built with its field shapes. The create still goes to the right client; it can be refused locally, or sent with a wrongly shaped field.

Concrete next action:
Take the catalog and the required-field source from the same pane as the latch (for example through `LatchedReplayBackend`), with a test that moves focus between the latch and the worker.

Status: open
Last-reviewed: 2026-12-23
