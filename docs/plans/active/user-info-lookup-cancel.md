# Plan — a User Info lookup ends when its caller gives up

> **Slug**: `user-info-lookup-cancel`
>
> **Status**: `active`

## Context

Issue #3418. The User Info window checks its cancel token and then calls the tracker. A close between the two was lost, and the read ran to its page limit. The group and member reads of Jira and Linear could not be cancelled at all. On GitHub, closing the window also ended the group read of the annotate window's profile popup, because both share one client.

After this lands, every User Info lookup ends through the caller that started it, and through no other window.

## Approach

The caller's own cancel signal goes down with each read, the way `ITrackerIssueReader` already does it. `ClearUserActivity` stays and ends only a running activity read. The clients count its calls instead of keeping a flag that the next read resets.

Leaving the contract unchanged does not work:

- `ClearUserActivity` before the read has begun has nothing to act on, and the client cannot tell which window a read belongs to. A run counter alone, as GitHub had it, keeps that gap.
- A flag in `TrackerActivityProgress` covers the activity read only, and changes the same header.
- One client per lookup loses the client's caches, and `ClearUserActivity` would have to become permanent and end group reads too.
- A thread-local cancel scope read by the HTTP layer would work, but it puts a hidden channel under every tracker request, writes included, and an aborted write has an unknown result.

## Interface contracts

`ITrackerActivity` (`Source/Core/include/ITrackerActivity.h`) — one trailing optional parameter on each read. No new method, nothing in the wire, config, cache, Lua, command or MCP formats.

- New alias at global scope: `using ActivityCancelled = std::function<bool()>;`. It is the same type as `ITrackerIssueReader::CancelCallback`, under another name so that the two are not mistaken for one member.
- `FetchUserActivity(cfg, accountId, dayFrom, dayTo, projectScope, progress, const ActivityCancelled& cancelled = nullptr)`
- `FetchGroupMembers(cfg, groupName, const ActivityCancelled& cancelled = nullptr)`
- `FetchUserGroupNames(cfg, accountId, const ActivityCancelled& cancelled = nullptr)`

Semantics:

- `cancelled` may be empty. It runs on the calling thread, inside the call, and is never kept after it. It must be cheap, must not throw, and must stay true once it has been true.
- A read that the signal ends returns an error of kind `Cancelled`, never a part of the answer. A read whose answer was already complete may still return it.
- `ClearUserActivity` ends every `FetchUserActivity` running on that client, and no group or member read. User Info is the only caller of activity reads.
- A backend must pass the signal to every request it makes. Only a read that makes no request may ignore it.

Hops: `SmatchetUserInfoUi` worker (holds its `CancelToken` by value) → `AppController::FetchPaneUserActivity` / `FetchPaneUserGroupNames` / `FetchPaneGroupMembers` (new trailing `const std::function<bool()>& cancelled = nullptr`) → `ITrackerActivity` → the client. For activity reads, `ActivityCancelCounter::Probe` joins the caller's signal with `ClearUserActivity`; group and member reads pass the signal on alone. From there it goes to the `TrackerGet…` helpers, and on Linear to `PostLinearQuery`, `PostLinearObjectQuery` and `FetchActivityViaGraphQl`, which all take a cancel callback. Plane's `ScanIssueActivities` widens from `const std::atomic<bool>&` to the callback.

Implementers, all changed: `JiraClient`, `PlaneClient`, `LinearClient`, `GitHubClient`, and in the tests `FakeTrackerClient` and the doubles in `UserInfoWindow`, `AppControllerPaneRoster` and `AppControllerUserActivityCancel`. Fixture backends have no activity role.

Intended change for the annotate popup: it calls without a signal, through `AppController::FetchUserGroupNames`. On GitHub its group read no longer ends when User Info closes or the pane's client is retired; it runs to its own end, as on the other trackers.

## Files to modify

1. `Source/Core/include/ITrackerActivity.h`, `Source/Core/include/Tracker/ActivityCancelCounter.h` — the contract and the shared counter.
2. The four clients' headers and activity sources.
3. `Source/Core/{include,src}/AppController*` — the three pane lookups pass the signal on; a cancelled lookup is neither logged as a failure nor counted as a live answer.
4. `Source/Core/src/Ui/SmatchetUserInfoUi*.cpp` — passes the token; draws the activity list through a clipper.
5. `AppController::BuildPaneIssueBrowseUrl` (new) — "Open in browser" opens the issue on the site of the window's own pane.

## Existing utilities reused

- `TrackerGetJson` and the Linear and paged-read helpers — already poll a cancel callback before and during a request.
- `CancelToken` — the window has one per opening or target; all its workers copy it.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted.

## UX Pillar callouts

- Performance: only the activity rows in view are drawn.
- UI never freezes: no work moves to the UI thread; closing the window or the app no longer waits for a full scan.
- Never crash: every direct call of the callback checks that it is not empty.
- Accessibility: no change.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

No perf scenario covers User Info. The clipper lowers the work per frame; Perf PR-fast runs on the PR as usual.

## Risks / non-goals

- An override with the old signature does not compile. One that takes the parameter and ignores it does; `ActivityLookupCancel.test.cpp` catches that only for the trackers in its `EveryTracker()`.

## Implementation handoff

One PR. Tests: `tests/Core/ActivityLookupCancel.test.cpp`, `tests/Core/AppControllerUserActivityCancel.posix.test.cpp`, `tests/Core/UserInfoWindow.posix.test.cpp`.

## Verification

- **Test-first**: the cancel of a running read was pinned by `GitHubClientHttp` and `AppControllerUserActivityCancel`, the reload after a close by `UserInfoWindow.posix`; the new behaviour has its own cases.
- **A (unit)**: `ActivityLookupCancel`, `UserActivityPayload`, `GitHubClientHttp`; `UserInfoWindow.posix` and `AppControllerUserActivityCancel.posix` over the real AppController; the same under TSan.
- **B (CLI probe)**, **C (screenshot)**, **D (perf scenario)**: N/A — no command, golden image or scenario covers the window.
- **E (UI engine)**: the `UserInfoWindow` group.

## Open questions

- The contract entry above has an `architect` pass but no approval on record yet. The owner approves it, or the coordinating session logs the `pause` grant, before the PR merges.

## Out of scope (flagged, not designed)

- GitHub's feed takes links and texts as they come: `docs/self-improvement/categories/debt/2026-12-27-user-info-window-leftovers.md`.

- The annotate popup's group read has no cancel of its own, so leaving the app waits for the request that is running.

## Implementation log

Filled when the PR merges.

## Deviations from plan

None so far.

## Verification (actual)

Filled when the PR merges.

## Archive (post-ship — DO IN THIS PR, never a follow-up)

The PR that fills the three sections above also moves this file to `docs/plans/shipped/`.
