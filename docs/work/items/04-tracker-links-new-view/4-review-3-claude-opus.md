# 04 · Open GitHub, Linear and Plane links in a new view — Pre-implementation review (pass 3)

Problems only. Reviewed commit `7bea3f9cb` (`04-tracker-links-new-view`) against `1-specification.md`, `2-design.md`, and `3-plan.md` as a set. No praise, no restatement.

Short pass, limited to the row rules of design C1, the error of `FetchIssueKeysForView`, slice S1, and the round 2 findings. Run without the launcher; the file name is derived from `review-panels.md`. Read from the source only: nothing was built or run. Paths are relative to `Source/Core/` unless they start with another top-level directory.

---

## 1. The cache filter has no way to know the pane's view, and at a restart the wrong rows win

**Severity:** major
**Disposition:** fix (design C1 "Which rows a pane with a named view shows"; plan S1 files and tests)

The design puts the rule inside `ReadPaneRosterFromCache_` and says that it "already serves every start and every local refresh". The function gets the cache, the cache key, the pane id and an admitted id (`include/AppController.h:1890`). It gets neither a query nor the settings that `PlaceId` needs. Neither document says where they come from. The three places that need them differ:

- **App start.** `AppController::Init` calls `RefreshLocalDataAsync()` before the first draw, on purpose before any view is applied (`src/AppController_Init.cpp`, near 597). The default pane then has no session, and `lastSyncedJql` is empty. The read uses the recorded ids, or the whole namespace. The later kick does know the query (`src/AppController_PaneContexts.cpp:461`), but `PublishKickSeedIfRosterEmpty` (266-275) drops its seed when the grid already has rows, and the first sync of the same site does not clear them (`TicketSyncService.cpp:1187`, `lastAppliedCacheKey_` is empty). So after "open a links view offline, close, start offline" the links view shows the *previous ordinary view's* rows, because C1 now keeps those recorded ids. On Linear these can be rows of another workspace, which C4 rules out "at every start".
- **Local refreshes.** Offline replay and saves call `RefreshLocalDataCheckedImpl_` on a worker. `lastSyncedJql`, `resolvedOwnView`, `sessionCfg_` and `LastSessionConfig` are for the UI thread only (`include/GridLiveContext.h:268-290`, `TicketSyncService.cpp:792-800`). Reading them there is a data race.
- **A view switch while a sync runs.** The new session waits for the old one, so the session's query is still the old view's when the read starts. `ResetSyncAppliedIds` also runs only when the new session starts (`TicketSyncService.cpp:1279-1281`), so `KeepSyncAppliedRows` (`src/AppController_CatalogAndFieldEdit.cpp:461`) puts the old view's rows back. If the named read then fails, they stay.

S1 is therefore not implementable from its file list: it needs at least `include/AppController.h`, and `include/GridLiveContext.h` or an equivalent holder. The plan's offline case restarts after the return to the ordinary view, so it would not catch the first point.

**Suggested fix.** One paragraph in C1 and the files in S1:

1. The pane context holds the *asked* query with its place settings, guarded by a mutex. It is written on the UI thread by every path that asks for a sync (the kick, `SyncWithCurrentView`, `SyncPaneWithBackend`) before the read or the sync starts. Both callers latch it on entry and pass it to `ReadPaneRosterFromCache_`; the kick passes its own `cfgCopy`.
2. While no query is known (app start), the read does not publish rows that a named view would exclude. Simplest: when a kick for a named view lands, its seed replaces the grid instead of only filling an empty one, also when the seed is empty.
3. `KeepSyncAppliedRows` is limited to the named keys for a named view, or the session's last step drops all rows outside the named keys on failure as well as on success.
4. Tests: restart offline *while the named view is shown*, with recorded ids of an ordinary view; switch to a named view during a running ordinary sync, then the named read fails.

---

## 2. Minor points

**Severity:** minor (each)
**Disposition:** fix (text only)

- C1's table shows no rows for a malformed query, but the read rule and the re-read on a switch cover only `Named`. A malformed view would get the recorded ids or, with none recorded, the whole namespace. Say `Named` or `Malformed`.
- Rule 2 compares ids without case, but `GetTicketsByIds` selects by exact id (`LocalCacheManager_Tickets.cpp`, near 268). Say how a cached GitHub row in another spelling is found.
- An issue answered as "no such issue" leaves the grid, but its cached row stays, so the next local refresh shows it again until the next sync. Accept it in the text, or keep the keys last answered as gone out of the read.
- S1's list omits the two files the moved functions come from (`GitHubBrowseUrls.cpp`, `PlaneFieldCatalog.cpp`), `include/Sync/SyncSessionStats.h` (its comment defines `Completed` as `FullSyncCompleted`), and `tests/Core/AppControllerPaneRoster.posix.test.cpp`, the home of the pane-roster cases.
- `ComputeMembershipRemovals` logs "keys-fetch skipped" at INFO, so a named view adds that line on every poll although nothing is wrong. Accept it or word the error as intended.
