# Plan — Linear writes and rows belong to their account
<!-- plan-date: 2026-12-27 -->

> **Slug**: `linear-account-identity` (matches this file's basename without `.md`).
>
> **Status**: `shipped` — the product owner chose "Remember them" on 2026-12-26. Covers #3421. Stress-tested before the first commit.
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

A queued Linear write is marked with a hash of the API key (#2922), so replacing the key strands every queued write. The cache key names host and team only, so two workspaces with the same team key share rows, and an edit of an old row can reach the new workspace (#3421). After this lands:
- The same workspace and user sends automatically, also with a replaced key.
- Another user or workspace waits.
- An unknown account asks the user.
- A row is never edited as a row of another workspace.

## Approach

**Identity.** `viewer { id name } organization { id name urlKey }` is asked once per new key, on a worker, before that key's first sync. The answer is stored in the settings as hashes plus the workspace name and URL name. A known key needs no request, so it is known offline.

**Cache key.** The workspace becomes the `#` part, as the account does for Jira. `DescribeCacheBackendKey` already strips it.

| State of the current key | Cache key |
|---|---|
| Identified | `Linear@<host>/<team>#<ws12>` (no team: `Linear@<host>#<ws12>`) |
| Set, not identified | `Linear@<host>/<team>#k<key hash>`, the same 12 hex as an old mark, so the list translates it once that key is known |
| Set, not identified, and the key this settings file had when upgraded | `Linear@<host>/<team>` (today's key), so an offline first start still shows its rows |
| Empty | the workspace of the identified entry used last for this host, so a cleared or undecryptable key still shows its rows; without one, today's key (also keeps the fixture backends unchanged) |

**The one rule: a key without a workspace part is unproven.** Rows move to a workspace key only with proof. Queued writes under an unproven key never send by themselves.

**Mark.** `a1:<ws12>:<user12>` when identified, else today's 12-hex key hash, else `none`. An old 12-hex mark is translated through the list.

**Decision.** One pure function decides every write, live and queued. First match wins:

| # | Situation | Result |
|---|---|---|
| 1 | Host or team differs | `OtherSite` |
| 2 | No API key | `NoApiKey` (replay waits; a live write still reaches the client, which reports the missing key as today) |
| 3 | Row key is `#k<current key>` and the mark is that key's hash: only this key wrote it | `None`: send |
| 4 | Current key not identified, Linear not reached yet | `NotIdentifiedYet` |
| 5 | Row key names another workspace | `OtherWorkspace` |
| 6 | The mark names a known account of another workspace or user, and the row key does not contradict it | `OtherWorkspace` / `OtherUser` |
| 7 | Row key has no workspace, or `#k` of a key the list does not know; or Linear answered but did not name the account | `UnknownAccount` |
| 8 | Mark empty, `none`, untranslatable, or its workspace contradicts the row key | `UnknownAccount` |
| 9 | Same workspace, other user | `OtherUser` |
| 10 | Otherwise | `None`: send |

"Send with the current key" exists only for `UnknownAccount`. It is a compare-and-set on the row that gives it the current key and mark. The normal replay then sends it, with all its checks, including the conflict check against the tracker's value.

**Alternatives rejected.**
- *Identity in SQLite:* the key would not be known before the cache opens, and Recreate would lose it.
- *A process-wide lookup inside the key functions:* a key could change in the middle of a sync. A config copy cannot.
- *Workspace alone in the cache key:* the first design, because a new user of the workspace starts without cached rows otherwise. The product owner decided for separate rows on 2026-12-28 (ADR 0028, point 2), so the key names the user too.
- *Moving or deleting all old rows:* moving keeps #3421's mixture; deleting breaks offline-first.

### Where the idea breaks, and the answer

- **Old rows with unknown workspace.** On the first session with an identified key, tickets whose `url` names that workspace move. A queued edit or comment moves only if its issue has such a ticket under the old key. The rest stay under the old key: tickets are not shown again and age out after the existing 90 days; queue rows are never deleted and show the button.
- **Between "key saved" and "key identified".** The pane shows no rows (ADR 0028) and keeps its old client, which refuses the new key, so nothing can be sent to the wrong place. Edits are queued under the row's own workspace key.
  - It turns out to be the same workspace and user: they are sent.
  - Another workspace: they are held and the grid is cleared.
- **Offline restart with an unidentified new key.** The grid is empty with an explanation. The old rows stay in the cache.
- **Sync in flight.** The session keeps its config copy, client and key. The new request supersedes it, as today for a Jira site change. A catalog result is dropped by the existing key comparison.
- **Two processes.** Unknown members survive a whole save, because the base is read from disk. Two simultaneous first identifications can lose one entry; it is asked again when online. Each process judges shared queue rows by its own config, so a row held in one can be sent by the other. That is correct.
- **User leaves and rejoins.** Ids are compared. Same id: sent. New id: `OtherUser`, held. I do not know which one Linear does.
- **Empty key.** Linear has no "withheld" flag (only Jira and Plane do); a failed decrypt gives an empty key. Today's key shape is used, and replay waits.
- **Team id versus team key.** Switching between them still changes the key, as today: rows are refetched and queued writes wait for the old setting. Unchanged.
- **Downgrade.** The old version sees no `#ws` keys, so it refetches rows and holds the queue rows. An `a1:` mark never equals its 12-hex mark. If it runs with a new key, that key is simply unidentified after the upgrade back.

### Changes from the stress-test

The review of this plan (0 Critical, 3 High, 5 Medium, 5 Low) changed these points. Where they differ from the text elsewhere, they win.

- **Identification has three results.** `Identified`; `Unreachable` (no answer); `Refused` (Linear answered, but did not name the account).
  - `Unreachable`: the swap changes neither the pane's key nor its stamp, the fetch is skipped, and the session ends through the normal failed-session hook, so its retry opens.
  - `Refused`: the pane swaps to `#k<new key>` as it would for another workspace, so Linear stays usable. Rows read and written with exactly that key are sent (decision row 3); others get the button.
  - The connectivity probe already asks with the live key. Its account goes to `RememberLinearAccount` too, and starts a resync. That is the retry for a focused pane.
- **Reachability is decided by `viewer.id` alone.** A missing or failing `organization` makes the account unknown, never the tracker unreachable.
- **Only queue rows move, not cached tickets or lookups.** The swap rule keeps the visible rows, and the new key has no sync history, so its first sync is a full one. The old tickets stay as the proof and age out. The proof compares the whole workspace part of the address, with the closing slash.
- **The move runs at the start of every sync with an identified key**, because an edit that waited in memory can be queued under the old key later. It also moves archived rows, so "Retry failed" does not bring one back under the old key.
- **Writes queued before the upgrade without a conflict base ask, comments included.** The cached ticket proves where the issue is now, not where it was when the user wrote.
- **"Queue offline" in the New Issue form** (`SmatchetNewIssueDraftUi.cpp:492`) must pass the account of the failed create on, as Quick Create does.
- **The change monitor** (`Sync/MonitorProbeConfigPure.h:34`) copies the API key into its config and must copy the account list too, or it stops after a key rotation.
- **"Same site, now identified" is not a site change.** One helper, used by `ResetOnCacheSiteChange` (`SmatchetUI.cpp:577`), undo (`GridUndoPure.h:329`) and `ticket.revert_bulk` (`BuiltinCommands_TicketMutations.cpp:811`); otherwise every upgrade clears the field list and the undo history.
- **The upgrade entry names the key stored in the file**, not one from `SMATCHET_TRACKER_TOKEN`. A stored key that cannot be read gives an empty first list: the same save drops that key, so waiting would let a later key pass for it.
- **Without a team** today's key is the bare `Linear`, which names no site; `SiteAuth` refuses it once the key is identified.
- **Later PR:** a payload preview for a value without a readable form. Until then such a row shows the reason and Discard, no Send button.

## What the UI shows

| State | Grid | Offline queue | Button |
|---|---|---|---|
| Identified, matching | normal | `Queued` | none |
| New key, asking Linear | old rows, notice "Checking which Linear workspace this API key belongs to." | `Waiting` | disabled, with the reason |
| New key, offline | old rows, same notice plus "Your changes wait until Linear answers." After a restart: empty grid with that text | `Waiting` | disabled, with the reason |
| Other user | normal | `Held`: "Written by another Linear user." | none (Discard) |
| Other workspace | not shown | `Held`: "Written for the Linear workspace <name>." | none (Discard) |
| Unknown account | normal | `Held`: "Smatchet does not know which Linear account this was written with." | **Send with the current key...** |

Confirmation text (EN and FR; every string goes through `SmatchetLocalization`):

| Key | English | French |
|---|---|---|
| `offline.account.send` | Send with the current key... | Envoyer avec la clé actuelle... |
| `offline.account.title` | Send this change? | Envoyer cette modification ? |
| `offline.account.body` | It will be sent to the Linear workspace "%s". Check that the issue belongs to it. | Elle sera envoyée à l'espace de travail Linear « %s ». Vérifiez que le ticket en fait partie. |
| `offline.account.issue` / `.value` | Issue / New value | Ticket / Nouvelle valeur |
| `offline.account.confirm` | Send | Envoyer |
| `offline.account.changed` | The Linear key or account changed. Nothing was sent. | La clé ou le compte Linear a changé. Rien n'a été envoyé. |
| `offline.account.gone` | This change was modified or removed meanwhile. Nothing was sent. | Cette modification a été changée ou supprimée entre-temps. Rien n'a été envoyé. |

- The window shows one row at a time. Cancel has the initial focus.
- A create shows its summary and team instead of an issue key.
- If the value has no readable form, the payload preview is shown and labelled as such.

## Interface contracts

**Settings** (new `Config/LinearAccount.h`, included by `ConfigManager.h`; no other include)
```cpp
struct LinearAccount { std::string KeyHash, Host, WorkspaceHash, UserHash, WorkspaceName, WorkspaceUrlName; };
// TrackerConfig: std::vector<LinearAccount> LinearAccounts;
```
- JSON member `linear_accounts`, an array of at most 32 entries. The oldest is dropped first, never the current one.
- `WorkspaceHash` and `UserHash` are the first 12 hex of SHA-256 over a prefix plus the id. Raw ids are stored nowhere.
- `KeyHash` is the same digest as today's mark, so old marks translate.
- **Member absent means "written by an older version".** `LoadImpl` then adds an entry with no workspace for the effective key, after `ApplyOverridesAndClamps`: the upgrade row in the table above. `ImageToJsonLocked` writes the member only when the file lacks it, and writes `[]` too. Otherwise a later key would be mistaken for the upgrade key.
- New: `ConfigManager::RememberLinearAccount(const LinearAccount&)` (worker; `UpdateConfigJson` merge plus an in-process copy that `LoadImpl` overlays, so a failed write costs only a repeat after restart).
- New: `ConfigManager::AdoptLinearAccounts(TrackerConfig& live)` (UI thread, no file access, true when it changed).

**`Config/CacheBackendKeyPure.h`**
- `LinearKey` as in the table above.
- `std::string UnprovenLinearCacheKey(const TrackerConfig&)`: the key without account. Target for `LegacyCacheKeyRekeys`, and for `FocusedCacheKey` when the tracker is Linear.
- `enum class QueuedHold` with `QueuedHold ClassifyQueuedWrite(cfg, key, mark)`. `QueuedWriteHoldReason` keeps its signature and becomes its text.
- `bool HoldsLiveWrite(cfg, key, mark)` and `bool SameQueuedAccount(cfg, markA, markB)`.
- `QueuedAccountMark(cfg, key)` keeps its signature.
- Removed: `QueuedCreateAccountMark`, `QueuedCreateHoldReason`, `LinearCreateNamesTeamId`. A create is judged like any write.
- `ConfiguredCacheBackendKeys` lists the unproven Linear key only while it is in use, so its leftovers age out.

**`ITrackerConnectivity.h`** (backend-neutral)
- `TrackerReachabilityProbeResult` gains `TrackerAccountIdentity Account { WorkspaceId, WorkspaceName, WorkspaceUrlName, UserId }`. It is empty for the other trackers.
- `LinearClient::ProbeReachability` stops putting the viewer's name in `Diagnostic`. `ConnectivityMonitorService.cpp:95` logs that text, which breaks the no-names rule today.

**`ITicketSyncDeps`** (both with defaults, so existing fakes compile)
- `virtual TrackerConfig IdentifyTrackerAccount(TrackerConfig cfg)`: worker; default returns `cfg`.
- `virtual void AdoptProvenCacheRows(const TrackerConfig&)`: worker; default does nothing.

**`ISyncCache`**
- `virtual bool ReassignPendingRow(SyncQueue, std::int64_t id, const PendingRowAccount& from, const PendingRowAccount& to) = 0;` with `PendingRowAccount { BackendKey, Account, Payload }`. `Account` is used for field edits, `Payload` for creates and actions, whose mark sits in the JSON.
- It is a compare-and-set, false when anything differs or the row is `sending`. It resets attempts and last error. It keeps state and conflict.

**`LocalCacheManager`** (concrete only)
- `AdoptProvenLinearRows(from, to, urlPrefix)`: one transaction over the queue tables, with the tickets as proof, idempotent, no `cache_meta` flag.
- From `#k<current key>`, all queue rows move without proof: only that key wrote them.
- **No schema change.**

**`IAppOfflineQueue`**
- `virtual void SendQueuedRowWithCurrentAccount(const QueuedAccountSwitch&, std::function<void(QueuedAccountSwitchResult)>) = 0;`

No Lua, MCP or command entry: the action requires a person's confirmation.

**Plumbing, hop by hop**
- *Identify:* `TicketSyncService::SyncWithBackendNow_(cfg*, views*, mode)` → `SyncWithBackendLoadingViews_` (existing worker hop that keeps request order and pending count) → `deps_.IdentifyTrackerAccount` → `GridContextDepsAdapter` → new `TrackerAccountService::Identify(cfg, ITrackerBackendFactory&)` → `ProbeReachability(cfg)` → `RememberLinearAccount`.
  - **Channel missing:** `SyncWithBackendNow_` needs a fourth parameter, "already asked", or it loops.
  - One mutex in the service, with a second look at the list after locking, keeps N panes to one request.
- *To the live config:* `AppController` has no access to `g_ui.cfg`, so `SmatchetUI.cpp` calls `AdoptLinearAccounts(g_ui.cfg)` directly after `MainThreadDispatcher::Drain`. On true it calls the pane resync below.
- *Mark:* `LatchTargetFrom` → `PendingActionTarget::QueuedAccount` → `PendingFieldEditRecord::QueuedAccount` / `WithQueuedAccount` / `IssueDraft::QueuedAccount`. All channels exist.
- *Client:* `LinearClient(const TrackerConfig&)` → `siteKey_` → `SiteAuth` → `ConfigNamesCacheKeySite`. The workspace arrives through the key with no signature change. This is the last check, on the same config object that supplies the API key. Its error text becomes "team or workspace".

**Chokepoints**
- *Live edits:* `FieldEditPipelineService::AccountChanged` covers single, bulk and retry.
- *Actions:* `PendingActionQueueService.cpp:287` and `HoldReason`.
- *Creates:* the worker in `AppController_IssueCreateOffline.cpp`, before `RunLiveCreate`. There is no account check there today. A held create goes to `QueueCreateOffline`.
- *Bulk revert:* `BuiltinCommands_TicketMutations.cpp:816` compares strings; use `SameQueuedAccount`.

## Files to modify

*Config*
1. `Source/Core/include/Config/LinearAccount.h` (new)
2. `Source/Core/include/Config/ConfigManager.h`
3. `Source/Core/src/Config/ConfigManager_Load.cpp`, `ConfigManager_Save.cpp`
4. `Source/Core/{include,src}/Config/CacheBackendKeyPure.{h,cpp}`. The new functions stay in this file: a new `.cpp` would need entries in `tests/CMakeLists.txt` (two lists), `tests/Lua/CMakeLists.txt:52` and `tests/fuzz/CMakeLists.txt:257`.

*Tracker*
5. `Source/Core/include/ITrackerConnectivity.h`
6. `Source/Core/src/Tracker/LinearClient.cpp`, `LinearFixtureBackend.cpp`, `FieldCatalogCache.cpp` (`:694`, `:708`)

*Persistence*
7. `Source/Core/include/Persistence/ISyncCache.h`, `LocalCacheManager.h`
8. `Source/Core/src/Persistence/LocalCacheManager_CacheIdentity.cpp`, `LocalCacheManager_PendingQueues.cpp`
9. `tests/support/FakeSyncCache.h`

*Sync and host*
10. `Source/Core/{include,src}/Sync/TrackerAccountService.{h,cpp}` (new)
11. `TicketSyncService.{h,cpp}`: `SwapBackendIfTrackerChanged` is about 105 lines, so extract the "what to build" decision and the roster step first.
12. `OfflineQueueService.cpp`, `PendingActionQueueService.cpp`, `FieldEditPipelineService.cpp`, `FieldEditBulkCommit.cpp`, `GridContextDepsAdapter.cpp`
13. `AppController_PaneContexts.cpp`: `ResyncPanesOffActiveJiraSite` becomes `ResyncPanesOffActiveSite` and also covers Linear (callers: Preferences, `SmatchetViewsDashboardUi.cpp:1113`)
14. `AppController_LocalCacheDb.cpp`, `AppController_Init.cpp`, `AppController_IssueCreateOffline.cpp`

*Ui*
15. `SmatchetPreferencesUi.cpp`: a changed Linear key saves at once, as a Jira site change does. Otherwise workers use the old key until the delayed save.
16. `SmatchetUI.cpp`, `SmatchetGridPaneWindows.cpp` (notice)
17. `SmatchetOfflineQueueUi.cpp`, `SmatchetOfflineQueueUi_Actions.cpp`: state cell and menu item only
18. `Ui/SmatchetOfflineQueueUi_Account.cpp` and `Ui/OfflineQueueAccountPure.h` (new; the queue UI file already has 2014 lines)
19. `SmatchetLocalization.cpp`

*Swap rule.* On a Linear to Linear swap with the same host and team, keep only rows whose `url` names the new workspace, instead of clearing. That is empty for another workspace and complete for an upgrade, so there is no blank flash. If the new key is unidentified and the pane already has a Linear client for the same host and team, do not swap yet.

## Existing utilities reused

`SyncWithBackendLoadingViews_` · `ConfigManager::UpdateConfigJson` · `ConfigManager::ChangeCount` (held passes rerun after identification) · `GridLiveContext::InstallBackend` · `hashing::Sha256Hex` · `TrackerFieldPayloadPure::TryDescribeQueuedFieldValueReadable` (new value) · `sync::IsStillQueued` · `FakeTrackerClient`'s injectable `reachabilityResult_`.

## Extraction sizing

N/A — no over-cap file is split; the new UI gets its own file.

## UX Pillar callouts

- **1 Performance:** row states are computed when the snapshot or settings change, not per frame. One hash per Linear key lookup, as Jira already does.
- **2 No freeze:** identification, adoption and reassignment run on workers. The immediate save in Preferences follows the existing Jira precedent.
- **3 Never crash:** the new JSON member is read in its own `loadGroup`, and wrong types are skipped.
- **4 Accessibility:** the confirmation is keyboard-operable with Cancel first.
- **6 Offline-first:** no cached row or queued write is deleted. A failed identification changes nothing.

## Perf-review-system gates

1. PR-fast: `cell-edit-burst` (persistence and grid edit paths).
2. Static scanner: one new network call, annotated `PILLAR2_WORKER_ONLY`.
3. Dispatcher drain: not changed; one call is added after it.
4. Visible cue: the notice in the pane.
5. Markers: none added, but line numbers in `SmatchetUI.cpp` move, so check `docs/perf/MARKER_INVENTORY.md`.

## Risks / non-goals

- **Identification never succeeds although sync works.** Every Linear write would wait, with a disabled button. I consider this unlikely, because reading issues needs the same read right, but I have not verified it. Check with a restricted key in the live smoke test before release.
- **Unverified Linear facts:** the fields `organization { id name urlKey }`, and that issue URLs start with exactly that `urlKey`. Pin both in `tests/live/linear_live_smoke.cpp`. If the URL differs, nothing moves and old rows are refetched: safe, only slower.
- **Remaining gap.** `UpdateIssueFields` takes no config, so the client loads it again microseconds after the check. The workspace is still guarded, because `SiteAuth` uses one config for check and send. Only a change of *user within the same workspace* in that instant would get through. Comments have no gap. Accepted.
- **Held longer than today:** old rows without a mark, or whose issue is no longer in the cache, now ask even with a team id. This follows decision 4.
- **First start after the upgrade:** `users`, `labels` and pane id lists are not moved, since their workspace is unknown. They are refetched.
- **Lua and MCP callers** may now get "queued" for about a second after a key change.
- **A renamed workspace** shows its old name in the confirmation until its key is identified again.
- **Dual target:** `SmatchetCore_DX12` compiles all core files. No feature flags are involved.
- **Non-goals:** sending several held rows with one confirmation; a comment that waits for files (no button; the Linear client supports no attachments today); accounts for Plane and GitHub.

## Implementation handoff: ordered commits

Each commit is green on its own. Identification lands before enforcement, or everything would be held.

| # | Commit | Owner | Write set | Decisions already made |
|---|---|---|---|---|
| 1 | `test: pin today's Linear marks, keys and swap` | Tests | tests only | No product code. Covers the key shapes, hold on another key, and #3421's kept rows |
| 2 | `feat(config): remember identified Linear accounts` | Config | 1-3 | List never written from an image; absent differs from `[]` |
| 3 | `feat(tracker): the reachability check names the account` | Tracker | 5-6 without `FieldCatalogCache.cpp` | Neutral struct; no name in `Diagnostic` |
| 4 | `feat(sync): identify a new Linear key before its first sync` | Sync | 10, 11 (hop only), 12 (adapter), 16 (adopt call) | Failure changes nothing and is retried by the next sync |
| 5 | `feat(persistence): move proven rows, reassign one row` | Persistence | 7-9 | Additive; queue rows before tickets; contract suite runs on both caches |
| 6 | `fix(sync): Linear rows belong to their workspace` (Fixes #3421) | Sync | 4 (key part), 6 (catalog), 11, 13-15 | Swap rule above. Spans Config, Sync and host because key, swap and re-key targets must change together |
| 7 | `feat(sync): judge every Linear write by workspace and user` | Sync | 4 (hold part), 12, 14 (create), `BuiltinCommands_TicketMutations.cpp` | One decision function; team-id exceptions removed |
| 8 | `feat(ui): send a held change with the current key` | Ui | 16 (notice), 17-19, `IAppOfflineQueue.h` | Account compared each frame and again on the worker |
| 9 | `docs` | Docs | leaf `AGENTS.md` of Sync, Persistence, Tracker; `Tracker/CONTEXT.md`; `docs/guides/bulk-edit.md:70`; new ADR-0028 | "The Linear check knows host and team, not the account" becomes false |

Inline inventory, places that read or compare marks:
- `FieldEditPipelineService.cpp:469,597,607-614,675,751`
- `FieldEditBulkCommit.cpp:35,154,272`
- `SmatchetGridFieldEditPipeline.cpp:697`
- `AppController_IssueCreateOffline.cpp:184,218,401`
- `OfflineQueueService.cpp:561,775,1498,1956`
- `PendingActionQueueService.cpp:104-113,287,351,437`
- `BuiltinCommands_TicketMutations.cpp:619,816`

The implementer fills § Implementation log, § Deviations and § Verification (actual), as `process-rules.md` requires.

## Verification

Test-first: commit 1, plus the failing test of each behaviour before its change.

| Behaviour | Test | Bucket |
|---|---|---|
| Key rotated, same workspace and user: queued edit, comment and create are sent | `OfflineQueueServiceRuntime`, `PendingActionQueueService` | A |
| Other user, other workspace: held, no attempt spent, no call | same | A |
| All rows of the decision table; old marks translated; `none` and empty never match | `CacheBackendKeyPure` | A |
| The change monitor keeps working after a rotation; an empty key shows the last rows; undo and revert survive the first identification | `MonitorProbeConfigPure`, `CacheBackendKeyPure`, `GridUndoPure` | A |
| No id, key, name or email in key, mark or log | `CacheBackendKeyPure`, `LinearClient` probe test | A |
| Settings: absent versus `[]`, whole save of a stale image keeps the list, failed write, wrong types, cap | `ConfigManager` | A |
| Known key makes no request; N panes make one; a failure keeps rows and client | new `TrackerAccountService`, `TicketSyncService` | A |
| #3421: another workspace clears all panes; rotation keeps rows; edit in between is held | `AppControllerJiraSiteSwitch.posix` | A |
| Key changes during the conflict check or during identification: nothing sent | `OfflineQueueServiceRuntime` | A |
| Upgrade with mixed rows: only proven ones move; second run does nothing; queue rows never lost | `LocalCacheManager` migration test | A |
| `ReassignPendingRow`: compare fails, `sending` refused, conflict kept | `SyncCacheContract`, both caches | A |
| Downgrade: `a1:` mark and `#ws` key are held by a copy of the old comparison | `CacheBackendKeyPure` | A |
| Catalog of one workspace is not offered in another | `FieldCatalogCache` | A |
| Button only for an unknown account; dialog shows issue, value, workspace; Cancel sends nothing; Send sends once | new `tests/ui/offline_queue_account.test.cpp` | E |
| Key changed while the dialog is open, and between click and worker: message shown, zero calls | same | E |
| Row discarded or changed while the dialog is open: zero calls | same | E |
| Dialog in French; button disabled with its reason while unidentified | same | E |
| `BulkFieldEdit/Account_*` adapted: its test keys need list entries | `tests/ui/bulk_field_edit.test.cpp` | E |
| Real field names and URL form | `tests/live/linear_live_smoke.cpp` | live, needs credentials |

- **New UI test file:** add it to `tests/ui/CMakeLists.txt`.
- **Build gate:** `SmatchetStandalone` and `SmatchetCore_DX12`, plus the sanitizer lane.
- **Docs:** `scripts/dev/test-docs.sh`.
- **Plan stress-test:** done by a separate-context reviewer, see § Changes from the stress-test.
- **Manual residue:** none, except that the live check needs credentials.

## Open questions

None left open. Decided on the recommended side in autonomous mode; the product owner can still change them:

1. **Old queued writes with the hash of a key that can be identified, whose issue is proven to be in that workspace:** sent automatically. Everything unproven asks.
2. **New key saved while offline:** the grid is empty with the notice until Linear says whose key it is, and edits wait (changed with decision 3).
3. **Another user of the same workspace on this computer:** sees none of the first user's cached rows. The first design shared them; the product owner decided "Keep them separate" on 2026-12-28.

## Out of scope (flagged, not designed)

- Sending several held rows with one confirmation: follow-up if users ask.
- Passing the checked config into `UpdateIssueFields`: follow-up, since it changes a shared interface for all trackers. No write goes to another account without it, because the Linear client refuses every key but its own.
- Treating team id and team key as the same site: existing behaviour, no action.

## Implementation log

- Rows 2 and 3 of the handoff, one commit: the settings list and the account in the reachability answer.
- Row 4: `TrackerAccountService`, asked by the first sync with a new key and by the connection check. A sync goes ahead whatever comes of the question; the results `Unreachable` and `Refused` get their effect in row 6. A check of a Linear key now has the short time limits and the single attempt the other trackers' checks have, and a new pane keeps its cached rows when it gets its first client after the question. So a Linear that answers slower than 5 s, or one lost connection, now counts as offline until the next check, as with the other trackers.
- Open: no test covers the `AdoptLinearAccounts` call in `SmatchetUI.cpp`. Without it, each sync takes one more worker hop and then finds the account in the settings.

- Row 5: `ReassignPendingRow` on both caches; `LocalCacheManager::MoveQueuedRows` and `AdoptProvenFieldEdits`. Nothing calls them yet (rows 6 to 8).
- Row 6 (Fixes #3421): the cache key of a Linear pane names its workspace, `#k<key hash>` while it is not known. The client, the field catalog, the pane resync, undo, bulk revert, the change monitor and the cache retention follow that key. A pane keeps the rows of the same workspace across the change of key, and keeps everything while Linear cannot be reached. Each sync moves the queued writes that are proven to belong to the workspace.
- Row 7: `ClassifyQueuedWrite` decides every queued write, and `HoldsLiveWrite` a write whose settings changed while it waited. New: a live create is checked right before it is sent. The team-id exceptions and `QueuedCreateAccountMark` / `QueuedCreateHoldReason` are gone. The three "waits in the offline queue" texts no longer promise that only the old key helps.
- Row 8: `HeldRowSend` offers and applies "Send with the current key" on one queued row; `SmatchetOfflineQueueUi_Account.cpp` draws the button, the row menu item, the confirmation and the reasons, and the notice above the grid.
- After the first CI run of the pull request: the table "Other queued changes" has a height of its own; before, a small pane left it 4 pixels, so queued comments and their "Send..." could not be seen. The UI cases scroll to what a 1024-pixel desktop cuts off. The thread sanitizer target links `LinearMutationPure.cpp` and also runs `TrackerAccountService.test.cpp` and `HeldRowSend.test.cpp`.
- Each user keeps their own rows (product owner, 2026-12-28: "Keep them separate"): the cache key names the user too, so issues, field lists, people, recent items, suggestions and drafts follow. "Issues That Left Views" hides and keeps the rows of other Linear users (`LeftViewHistoryService::ShowRowsFor`). `AddProvenLinearRows` and `AdoptProvenFieldEdits` ask for this user, not only the workspace. The cache schema did not change, and no released version wrote the key with the workspace alone. ADR 0028 points 2, 3 and 5 say the rest.
- `AppController::ShowLinearRowsOf` applies that to every reader of a pane's rows at once (grids, export, the assistant, scripts, commands), because a pane drops its rows only when its next sync starts. `ForgetRowsOfOtherLinearUsers` empties the copies the panes hold, drawn or not.
- After a change of site or account, of any tracker, the pane reads the rows saved for the new one (`ITicketSyncDeps::OnRosterClearedByBackendSwap`), so they are there offline. A sync that runs or ends during that read wins.

## Deviations from plan

- Rows 2 and 3 are one commit: they were built and reviewed together.
- The marks and hold rules of row 1 already had tests at `eb104a9ec` (#3430): `QueuedAccountMark` and `QueuedWriteHoldReason` in `CacheBackendKeyPure`, the create and the field edit that wait for their API key in `OfflineQueueServiceRuntime`, and the comment of another account in `PendingActionQueueService`. The missing ones (kept rows, undo, change monitor across a key change) land with the commits that change that behaviour, before the product change.
- The accounts identified since the start stay in memory for the whole run, tied to their settings file: loads and the live settings take them from there.

- Row 5: the planned `AdoptProvenLinearRows` is two functions, so that "move without proof" can never be reached with an empty address by mistake. Only field edits can be proven; comments, other actions and creates of an older version ask, as decided in the stress-test. `ReassignPendingRow` compares and writes the payload of a field edit too, so a row that was changed while the confirmation is open is not sent.

- Row 6: while the account of a new key is unknown because Linear cannot be reached, the sync still starts and the client refuses to send for the unknown key. The planned "skip the fetch" would have needed a second way to end a session. The hook is `AdoptProvenQueuedWrites(cfg)`, run by the worker of each sync, and `IdentifyTrackerAccount` changes `cfg` in place and returns whether the question is settled.
- Row 6 changed: a pane no longer keeps its rows and client while Linear cannot say whose key it is. It moves to the key's own, empty cache key, since the rows could be another user's. An edit that an older version queued without a note of its writer no longer moves by itself. The user confirms it, as `ClassifyQueuedWrite` (`Source/Core/src/Config/CacheBackendKeyPure.cpp:377`) asks for every unknown writer (#3421).
- Row 6: tests that switched between two unknown API keys under one cache key now use two known users of one workspace, whose keys differ as well since each user keeps their own rows.
- Row 6: cached rows are not moved, but until the first sync of a workspace that became known has saved its own, the grid also reads the rows of the older key whose address names the workspace (`AddProvenLinearRows`). Without it, a failed first sync would leave an empty grid after a refresh or an offline restart.
- Row 6: a client without a team also checks that the API key is the one it was made with, because its cache key `Linear` names no site.
- Row 6: each sync with a known key puts its account last in the saved list when another one is there, so that a cleared key shows the rows of the account used last.
- Row 6, known limits: offline, a pane that never synced can also show older rows whose issue was closed or deleted since; and a pane list recorded under the older key is not used for the new one, so after an upgrade whose first sync failed an offline restart shows each pane the rows of its whole team.
- Row 7: a live create that must be held comes back as a failure that can be queued, so the callers queue it as they do when the tracker is not reachable. Attachments left over from a create still take the account of the settings: the Linear client uploads none.
- Row 7: when Linear accepts a key and does not name its account, `ConfigManager::ForgetUnnamedLinearKey` drops the entry that an older version's settings gave the key. The pane then gets the key's own cache key and its new writes are sent, as those of a new key are. Without this every write of such a pane waited forever.
- Row 7: a write whose account is known still waits until its pane has moved to the workspace, because the pane's client refuses the settings until then and each refusal costs an attempt. The move starts a replay pass at once.
- Row 7, known limits: writes made offline by an older version, or on the first start before the key is identified, wait for row 8's button when nothing proves their workspace. While Linear does not name the account they stay held, and can only be discarded.
- Row 7, known limits: while Linear does not name the account, the pane's grid is emptied when it moves to the key's own cache key, and stays empty if that first fetch fails. The replay pass started by a move can be missed when another pass is running at that moment; the next regular one sends the writes.
- Row 8: the confirmation of a draft lists every field it writes, not only the title and team (files are left out: the Linear client sends none). The queue of new issues also holds updates of existing ones (bulk import), which are shown with their issue key.
- Row 8: the button is offered for an action that was certainly not sent (`pending`) only, and not for an edit in conflict. A held row of another workspace does not name that workspace. No notice is shown while Linear refuses the key: the connection banner says so.
- Merge with #3433: a create now records that it is being sent, so `ReassignPendingRow` refuses a claimed create as it does an action being sent, and the queue panel offers nothing for one. The claim is checked again with the account right after it is taken, as for the other trackers.
- Row 6, after the merge with #3433: a retried cache open reads the settings on its worker, and there also decides which Linear key the rows without a site get.
- After the security review: a row without a proven workspace whose mark names a known other account is held as that account's, with no button; before, it was offered as unknown. A field edit whose payload holds more than its own value is not offered. Further lines of a value are indented in the confirmation of a draft.
- Row 8, known limits: the confirmation does not say when an edit has no stored old value, so that the send overwrites what Linear has now; and it names the workspace, not the user. A create that an older version was sending when it was cut off stays listed as held.
- Merge with #3443: develop now also reads the saved rows after a change of site or tracker (`seedRosterAfterBackendSwap_`). One read is left. It uses that hook and also adds to a pane that kept rows, lets the rows of a running sync win, and starts again when a sync ended meanwhile, also one that emptied the pane. A draft opened from a queued create (#3256) replaces its row by whose account the two marks name (`SameQueuedAccount`), not by their text: a row queued before its API key's user was known would have stayed, and filed the issue twice.
- Merge with #3443, after the security review: develop's list of group members per pane was kept by group name only (#2990), so a second Linear user would have seen the first one's teams. It is kept by cache key too now, for every tracker. Loading a group again in the same session is still open in #2990.
- After the merge with #3484, both reviews: a comment thread that arrived after a change of Linear user could be saved on the new user's row of the same issue. `UpdateCachedCommentsFromThread` now takes the cache key the thread was read for, and drops the thread when the pane shows another user's rows. An account that became known meanwhile is the same user and keeps it.
- After the same review: a new pane whose first sync brought no rows showed "Loading issues" for good, for every tracker, because its first client no longer raised the row revision. It does again. The UI lanes run before each push are now all lanes of the build workflow, not a selection.
- An offline `ticket.create` queues with the account it was made under, not with the one the settings name when the insert runs.
- Merge with #3487: a take-over of an older version's changes and a repair stamped rows without a key with the pane's own key, which names a user nobody proved. They use `CacheKeyForUnstampedRows` now, as the start and a retry do.
- Merge with #3486: develop keeps the group members for one site at a time and refuses a lookup when the settings and the pane name different keys, so the list by cache key from #3443's review is gone. Members are asked again after a change of user and back. An open User Info window follows its user when the account becomes known (`SmatchetUserInfoUi::followSite`); else it would have said that the person is from another site.
- Merge with #3502, known limit: an edit saved in the two minutes before the account becomes known loses the protection against a lagging search, since the new client clears the refresh gate. The old value can show until the next sync that has it; the edit itself is saved.
- Merge with #3502, known limit: a pane that changes user publishes the new cache key just before it clears its refresh gate. A re-read by another pane that lands exactly in between can put a value the first user saved in the last two minutes into the second user's saved row of the same issue. Linear has accepted that value, a queued one is never used, and nothing is sent. Fix direction: clear the gate in the same step as the key.
- Known limit: the user renews the API key, Linear accepts it without naming its account, and the draft of a create queued with the old key is filed then. The queued create stays, as one of an account not known to be the same.
- Follow-up: a pasted parent link is refused by its host only (`cache_keys::LinkIsOnAnotherSite`), so a link of another Linear workspace is cut to its issue key and means this workspace's issue. The workspace is known now, so its name in the link could be compared too.

## Verification (actual)

Run in the Linux container (clang 18, Ninja) on the last change of this branch:

- `SmatchetTests`: 6741 of 6742 cases. The one failure is the UTF-16 case of `SubprocessCapturePure`, which also fails without this change on Linux. `SmatchetCommandsTests`: 466 of 466. `SmatchetLuaTests`: 99 of 99.
- Every UI lane of the build workflow under `xvfb-run`, at the first attempt. Among them: bulk field edit 61, grid spreadsheet 58, offline first 58 and 1, offline conflict and queue account 51 (13 of them queue account), attachment comments 37, draft row 39, end to end 12.
- ThreadSanitizer (2926 cases) and AddressSanitizer (the full unit and command suites): no report.
- Contract snapshots regenerated, also `--only app`: nothing changed.
- Lint gates, the narrowing check of the strict zones and `test-docs.sh`: clean.
- Reviews by separate contexts: a code review of every commit and of the merge, and a security review of the whole diff. Their findings are fixed, listed under § Deviations, or left open as Low: the hold text for another user does not say that an unproven row still asks, further lines of a field edit are not indented, and no test pins the queue name in the audit entry, the text for a team known by its id only, the account ids of the fixture backend, or the first of the two hold checks of a create.

Not run: a live Linear workspace (it needs an API key), Windows, MSVC and DX12 (CI only).

## Archive (post-ship — DO IN THIS PR, never a follow-up)

- [x] Move this file to `docs/plans/shipped/` and refresh `docs/plans/INDEX.md` with `archive-plan.sh`.
