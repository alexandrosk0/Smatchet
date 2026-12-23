- 2026-12-22 · issue-2734-review · [debt] · P3 — An off-UI-thread write target can pair one client with another site's key, and a rebuilt client has no shutdown cancel token

Details:
Found by the reviews of the #2734 fix; both predate it.

- **Latch race.** `LatchTargetFrom` (`Source/Core/src/AppController_IssueCreateOffline.cpp`) loads the context's backend, then its cache key, and `TicketSyncService::SwapBackendIfTrackerChanged` sets the backend, then the key. A command latching on an MCP thread while the UI thread swaps sites can get the old client with the new key, or the new client with the old key. The live write goes to the client's own site, but a write that then falls back to the offline queue is filed under the other site and replays there.
- **Cancel token.** `AppController::InitBackends` gives the startup client the shutdown cancel token; `GridContextDepsAdapter::SetBackend` does not, so after any tracker or site switch a field write blocked in the HTTP retry window is not aborted at quit.

Concrete next action:
Publish the backend and its key as one value (one `shared_ptr` to a pair, or both under one lock) and latch that, with a test that swaps between the two reads. Call `SetMutationCancelToken` in `GridContextDepsAdapter::SetBackend`, with a test that switches the backend and checks that the new client got the token.

Status: open
Last-reviewed: 2026-12-22
