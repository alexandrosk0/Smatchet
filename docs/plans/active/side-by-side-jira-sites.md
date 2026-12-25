# Plan — side-by-side grid panes on different Jira sites

> **Slug**: `side-by-side-jira-sites`
>
> **Status**: `active` — approved by the user on 2026-12-24, with the recommended answer to each of the six decisions in § Open questions. Slice 1 is implemented; see § Implementation log.

## Context

Issue [#2445](https://github.com/alexandrosk0/Smatchet/issues/2445). A user with two Jira sites can configure both, but only one is active at a time. Picking the other site moves **every** Jira pane to it (`AppController::ResyncPanesOffActiveJiraSite`, `Source/Core/src/AppController_PaneContexts.cpp:593`). #2444 (`docs/plans/pane-picker-jira-sites.md`) added the site rows to the "+" menu but kept that rule, and #2212 (`docs/plans/multi-jira-backend-domains.md`) left a site per pane for later.

**After this lands**: two or more grid panes, each on its own Jira site, are on screen at once. Each one shows, syncs, edits and queues against its own site, whichever pane has the focus.

Most of the engine is ready. Each pane already owns its client, catalog, tickets and sync service (ADR-0018). The local database already separates sites: its key is `Jira@<host>#<hash of the account email>` (`Source/Core/src/Config/CacheBackendKeyPure.cpp:32`). A Jira client is bound to one site for all writes (`Source/Core/src/Tracker/JiraClient.cpp:62`). What is missing is the pane's own record of its site, and a list of places that still ask "which site is active?" instead of "which site is this pane's?".

Evidence below was read at `develop` = `38e7162`. The line numbers were matched to `a4cdee597` on 2026-12-25; the design did not change.

**Words used here**

| Word | Meaning |
|---|---|
| Jira site | One Jira address, as a normalised host (`NormalizeJiraHost`). The host is unique: `jira_backends::AddExtra` refuses a second entry for it. |
| pane site | The Jira site a grid pane belongs to. New. |
| active site | `TrackerConfig::ActiveJiraDomain`. Today: the one site all Jira panes use. After this plan: the site of the Jira pane that last had the focus. |
| cache key | Site plus account, the database namespace of tickets, lookups and queued writes. |
| latched target | A client, its cache key, its generation and its pane id, read together once (`LatchedBackend`, `PendingActionTarget`). |

## Approach

**A pane gets a `site` field.** `backend_key` stays the tracker kind (`"Jira"`). One pure function turns (config, kind, site) into the config of that pane, and every pane path uses it. If the site is not configured, the function gives no config at all, so the caller cannot build a client or a cache key. It never falls back to another site.

**One function moves a pane to another site.** Today `ResyncPanesOffActiveJiraSite` is also the only code that restarts a live pane and clears its catalog when its site changes. Its per-pane part becomes `RetargetPaneSite`, which runs whenever the site a pane should have differs from the site its client was built for. Until the right client is installed, the pane accepts no writes.

**Writes keep the one existing safety mechanism.** #2923 and #3163 made the client and its cache key one value. This plan adds no second mechanism. It makes the remaining callers take that value from the pane that started the action, instead of from the focused pane.

**The focused pane keeps driving the global config**, as it does today for the tracker kind (`Source/Core/src/Ui/SmatchetGridPaneWindows.cpp:589`). Moving the focus to a pane on another site updates `ActiveJiraDomain`. It no longer moves other panes. This is safe only once Jira reads are bound to the client's site as writes are, so that comes first.

**The feature is switched on by the last product slice (9).** Before it, no code writes a pane site, and an empty site means "follow the active site", which is what happens today. So every earlier slice can ship without changing how one or two sites work, apart from fixing bugs and showing clearer messages.

### The site's identity: a pane field or a longer backend key

| | New pane field `site` (**recommended**) | `backend_key: "Jira:<host>"` |
|---|---|---|
| Current code that compares with `"Jira"` or picks the views bucket | Unchanged | All of it must learn the longer form: views bucket, credentials check, catalog shape, picker, commands |
| Database | No change: `ResolvePaneCacheKey` gets the pane's config | No change if every caller resolves it first. A missed caller uses `"Jira:<host>"` itself as a database key, because `ResolvePaneCacheKey` returns any key with `:` unchanged (`CacheBackendKeyPure.cpp:150-157`) |
| Older version reads the file | Ignores the field and opens the pane on the active site. Its writes go to the site it shows. | Takes it for an unknown tracker: it writes `tracker_type = "Jira:<host>"` to the settings, and its first cache key is `"Jira:<host>"`. Rows cached and writes queued before its first sync land under a key that is not read again. Its first sync then uses the active site. |
| ADR-0018 decision 4 and the comment at `ConfigManager.h:775` | Deviates from "forward-compat to `<type>:<profileId>`"; both are updated in slice 3 | Matches |

The field wins on two rows: far fewer places change, and an older version cannot leave queued writes under a key nobody reads.

### Migration

| Data | What happens |
|---|---|
| `smatchet_panes.json` | One optional field, `"site"`. The file version stays 1. The parser already ignores fields it does not know and the save drops them (`ConfigManager_Panes.cpp:22-38`). |
| Panes saved before this change | An empty site means "follow the active site". While one site is configured the field stays empty, so the file of a single-site user does not change. From slice 9 on, each Jira pane with an empty site is given a site when two or more sites exist: at load, and right **before** a second site is added, with the site that is active then. Sites are added in two places, Preferences and the dropped-link flow (`AddConsentedSite`, `src/Ui/SmatchetLinkGestureUi.cpp:331`); both call the same function, and only if the site was really added. When one save adds and renames, panes are first given a site, then renamed. The list of closed panes is handled the same way. |
| New panes, from slice 9 on | With two or more sites every Jira pane gets a stored site when it is created or reopened: the chosen one, else the site of the pane it was made from, else the active one. No Jira pane keeps an empty site, because it would then change site with the focus. |
| An older version opens a new file | All Jira panes open on the active site. The first save drops the fields. After upgrading again, those panes are given the active site; the user picks the other site again. No ticket or queued write is lost: both live under the cache key, not in this file. |
| `smatchet_views.json` | No change. Saved views stay in the one "Jira" bucket (`ConfigManager_Views.cpp:439`). See decision 2. |
| Local database | No change. Tickets, lookups and queues are already keyed by site and account. |
| Settings | No new field. `ActiveJiraDomain` keeps its name and format. |
| A site is renamed in Preferences | Panes follow it, using the `previousHosts` that `ReplaceExtras` already receives (`JiraBackendInstancesPure.cpp:144`), plus the same mapping for the first site. All renames of one save are applied in one step, so swapping two addresses does not merge their panes. |
| An older version changed the settings but did not save the panes file | A pane whose site is gone opens as "site removed" and sends nothing. The person picks a site or adds it again. |

### Every place that assumes one active site

Paths are under `Source/Core/`. "Read" means wrong data can be shown or saved; "write" means a change can go to an issue the person did not mean. No path was found that sends to the wrong host while it holds a correct latched target. The slice that fixes each row is in the last column.

**Jira client** (`src/Tracker/`)

| Where | Problem | Slice |
|---|---|---|
| `JiraClient.cpp:31` ProbeReachability, `:101` ListProjectsTyped (loads the global config itself), `:185` BuildBrowseUrl | Read: use the site of the config they get, not the client's | 1 |
| `JiraIssueSearch.cpp:469` FetchIssuesStreamed, `:875` FetchViewRoster, `:899` FetchRosterForKeys, `:930` FetchChildRosterOfKeys, `:959` FetchIssueKeysForView, `:1039` ProbeIssueExists | Same | 1 |
| `JiraUserAndMeta.cpp:30` users, `:137` watchers, `:322` votes, `:467` user search, `:490` and `:590` groups | Same | 1 |
| `JiraActivityFeed.cpp:198` activity, `TrackerFieldCatalog.cpp:391` field catalog, `:459` components | Same | 1 |

**Saved under the right site, fetched from the wrong one** (the wrong data survives a restart)

| Where | Problem | Slice |
|---|---|---|
| `src/Persistence/ProjectComponentsCacheService.cpp:197` | Loads the global config and saves the answer under the pane's key | 1 |
| `src/ProjectListLookup.cpp:98` | Same, for the project list | 1 |
| `src/AppController_CatalogAndFieldEdit.cpp:1699` UpdateCachedCommentsFromThread | Finds the ticket by issue key alone in the focused pane, then saves the thread into it | 6 |

**Keys, credentials and holds**

| Where | Problem | Slice |
|---|---|---|
| `src/Config/CacheBackendKeyPure.cpp:81` JiraAccountEmail | Uses the active site's email for any site (#3014) | first |
| `:159` ConfigNamesCacheKeySite | Knows only the active site, so `AppController_TicketPrefetch.cpp:51` and callers refuse the other one | 2 |
| `:216` WaitsForWithheldToken | One withheld token pauses all Jira queues, and only the active token is looked at | 2 |
| `include/Sync/MonitorProbeConfigPure.h:26` | A pane on a site without the focus keeps an old token after it is changed | 2 |
| `src/Config/ConfigManager_Views.cpp:480` BackendCredentialsPresent | Checks only the active site's address and token | 2 |
| `src/Sync/OfflineQueueService.cpp:1606`, `src/Sync/PendingActionQueueService.cpp:94` | Files for a site that is not active are held forever | 2 |

**Panes and sync**

| Where | Problem | Slice |
|---|---|---|
| `src/AppController_PaneContexts.cpp:342` EnsurePaneContextLive | Stamps the active site's key on every Jira pane | 3 |
| `:411` view lookup in EnsurePaneLiveSyncStarted | A view that is not found runs another tracker's query (#3152) | first |
| `:593-661` ResyncPanesOffActiveJiraSite | Moves every Jira pane to the active site | 9 |
| `:750` PaneCacheBackendKey | Falls back to the focused pane's key when the pane has no context | 6 |
| `src/Ui/SmatchetActiveProjectGridUi.cpp:379` | Builds the pane's config from the global one with only the tracker kind changed | 3 |
| `src/Ui/SmatchetActiveProjectGridUi.cpp:407` | A pane with no rows yet shows the **focused** pane's rows | 6 |
| `src/AppController.cpp:719` FetchIssuesForActiveView, `src/Commands/ViewCommands.cpp` view.activate and view.create | Sync the focused pane with the global config | 3 |
| `src/AppController_TicketPrefetch.cpp:223`, `src/AppController_IssueCreateOffline.cpp:223` | Refresh the focused pane after another pane's fetch or create | 6 |

**Connectivity and the offline queue**

| Where | Problem | Slice |
|---|---|---|
| `src/ConnectivityMonitorService.cpp:198`, `include/ConnectivityMonitorService.h` | One state for the whole app, probed on the focused pane only. Site A down makes site B queue its writes, and an answer from B marks A as online. | 4 |
| `src/AppController_PaneContexts.cpp:764`, `src/AppController_IssueCreateOffline.cpp:414`, `src/Ui/SmatchetActiveProjectGridUi.cpp:370` | Use that one state for the change monitor, for each write target, and for read-only of every pane | 4 |
| `src/Sync/OfflineQueueService.cpp:1013,1828`, `src/Sync/PendingActionQueueService.cpp:482` | Replay only the focused pane's site (#3303) | 5 |
| `src/Sync/OfflineQueueService.cpp:1858` | A replayed create is checked against the focused pane's fields | 5 |

**Services that follow the focus** (wired in `src/AppController_Init.cpp:163-242`)

| Where | Problem | Slice |
|---|---|---|
| Edit permissions (EditMetaCacheService), components (ProjectComponentsCacheService), transitions (IssueTransitionsCacheService) | Their storage has the site in its key, but the calls take no pane. A cell in the other pane gets the focused site's answer. | 6 |
| `src/AppController_CatalogAndFieldEdit.cpp:1599-1851` watchers, votes, people, groups | Fixed by slice 1, except `:1648` SearchUsersForBackendTyped, which refuses every site that is not active, so mention search is dead there | 6 |
| `src/AttachmentAppUpdateService.cpp:531-544`, the attachment proxy in `Source/Plugins/Mcp/McpPlugin.cpp:484` | Only the active site's files may be opened. No token is sent elsewhere; the download is refused. | 6 |
| `src/AppController_LeftViewHistory.cpp:67` | History of an issue that left the view says "not connected" on the other site | 6 |
| `src/KnownJiraProjects.cpp`, `src/Ui/SmatchetComposerAssist.cpp:521`, `src/Ui/SmatchetCommentsModalUi.cpp:839` | Projects and mentions are checked for the active site only | 6 |
| `src/Ui/SmatchetAutocompleteUi.cpp` TrackerQueryAcp_TickAccountIdResolve | Query suggestions: search and name lookup are bound to their pane (#3331), but both refuse a site that is not active | 6 |

**Editors, dialogs and focus changes**

| Where | Problem | Slice |
|---|---|---|
| Quick Create (#3177), comments viewer (#3176), new-issue row (#3178), rejected values (#3000), selection (#3160), conflict dialog (#2979) | Write: the target is the pane with the focus when the person presses the button, or the issue key alone | first |
| `src/Tracker/TrackerGridFieldDisplay.cpp:403` watch button | Write: focused pane, not the pane that draws the cell | 6 |
| `src/Ui/AnnotateAnalysisUi_Window.cpp:915,939,972,1014` | Write: focused pane at the click | 6 |
| `src/Ui/SmatchetBulkTicketsUi.cpp:231` import of many issues | Write: rows are sent over many frames, each to the pane with the focus at that moment. A click into the other pane sends the rest of the import there. | 6 |
| `src/Ui/SmatchetOfflineQueueUi.cpp:953,1060` "Open draft" on a queued create | Write: opens another site's draft in the focused pane | 6 |
| `src/Ui/SmatchetActiveProjectGridUi.cpp:528` catalog of a pane, `src/TicketFieldEditor.cpp:382` component picker | Write: a pane without its own catalog shows the focused site's fields and options. `customfield_N` and option ids of two sites overlap, so a pick can write a wrong value. | 6 |
| `src/Ui/SmatchetGridUiSupport.cpp:875` BuildCellKey | "Saving" and error marks, and the rejected text of #3000, are kept by issue and field without the site | first (#3000) |
| `src/SmatchetGridFieldEditPipeline.cpp:732` | Replaces the edit's own online state with the global one just before sending; one edit at a time for all sites, so a slow site holds the other | 4 |
| `src/Ui/SmatchetCommentsModalUi.cpp:304,408` | Reload uses the focused pane; waiting comments are matched by issue key only | 6 |
| `src/Ui/SmatchetActiveProjectGridCells.cpp:117` comment tooltip | Can save one site's comments on the other site's row | 6 |
| `src/Ui/SmatchetActiveProjectGridCells.cpp:338`, `src/Ui/SmatchetGridUiSupport.cpp:204`, `src/Ui/SmatchetGridSearchUi.cpp:58`, `src/Ui/SmatchetViewsDashboardUi.cpp:365` browser links | Open or copy the active site's address | 1, checked in 6 |
| `src/Ui/SmatchetGridUiSupport.cpp:879` SyncWithCurrentView, `src/Ui/SmatchetUI_Catalog.cpp:252,345` first sync and sync after an outage | Sync the focused pane with the global config, which moves it to the active site | 3 |
| `src/Ui/SmatchetUI_Catalog.cpp:110,167,311` catalog fetch | One slot for the focused pane, always with the global config. Until the config follows the focus, a focused pane on another site is refused a fresh catalog. Panes without the focus fetch their own. | 9 |
| `src/Ui/SmatchetGridHeaderUi.cpp:1056` default issue type, `src/Ui/SmatchetProjectPicker.cpp:143` project list | One default for all sites; the list follows the focus while a dialog is open | 6 |
| `src/Ui/SmatchetGridPaneWindows.cpp:91`, `src/Ui/SmatchetGridPaneWindows_detail.cpp:136,183` save, reopen, duplicate a pane | Keep the kind only | 3 |
| `src/AppController_Init.cpp:462-468` first pane at start | Read and write: the permanent context `main` gets the client, key and saved catalog of the active site. If a pane of the other site had the focus at exit, `main` starts with the wrong client until its first sync. | 3 |
| `src/AppController_PaneContexts.cpp:1337` reused pane id | Read and write: a new pane on a recycled id keeps the closed pane's client and catalog until its first sync | 3 |
| `src/AppController_PaneCatalog.cpp:126` LiveCatalogCoversScopeLocked | Write: compares the project key only. With `PROJ` on both sites a moved pane keeps the old site's field and option ids. | 3 |
| `src/Ui/SmatchetLinkGestureUi.cpp:404,536` | Compare the link with the global site after the pane opened; would report a failure once the switch is gone | 9 |
| `src/Ui/SmatchetGridPaneWindows.cpp:281-445` links dropped on the app | Refused or looked up for the active site only. Safe, but it must choose the right pane. | 9 |
| `src/Ui/SmatchetFieldIconRender.cpp:46` priority icons | One site's address for all panes. Wrong pictures only. | 6 |
| `src/Ui/SmatchetUI.cpp:568` ResetOnCacheSiteChange | A focus move to another site clears the catalog and loads it again, and drops waiting edits that carry no pane target | 9 |
| `src/Ui/SmatchetUI_Catalog.cpp:241` first sync, `src/Ui/SmatchetGridPaneWindows.cpp:653` | Compare or overwrite the pane by tracker kind only | 9 |
| `src/Ui/SmatchetGridPaneWindows.cpp:262-272`, `src/Ui/SmatchetViewsDashboardUi.cpp:1125-1190` | The "+" menu and the Views "Domain" box switch the site for all panes | 9 |
| `src/Ui/SmatchetPreferencesUi.cpp:1737-1860` | Saving compares the active site only and moves all panes | 9 |

**Commands, MCP, Lua and the assistant**

| Where | Problem | Slice |
|---|---|---|
| `src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp:93,117,153,203,235,554,726` | Write: every `ticket.*` command goes to the focused pane and takes only an issue key. Fields and target are two separate reads, so a focus change between them can pair one site's field ids with the other site. | 6 (one read), 8 (address) |
| `src/AppController_LuaBindings_Draw.cpp:1304` ticket actions, `src/AppController_LuaBindings_Tickets.cpp:326` create_issue | Write: the script gets an issue key and looks up the focused pane when it runs | 6 |
| `src/AppController_LuaBindings_Draw.cpp:610` drawn-field cache | Read: keyed by issue key and field, without the site | 6 |
| `src/Commands/PaneCommands.cpp:28,195,311` | `pane.list` does not name the site, `pane.new` cannot choose it, `pane.reopen` compares kinds | 8 |
| `src/Commands/Builtin/BuiltinCommands_Offline.cpp`, `McpPlugin.cpp:427,552,963,973` | Queue and ticket lists do not name the site, so equal issue keys look the same | 8 |
| `src/AiContextBuilder.cpp:42,157,190` | The assistant gets tickets of two sites without the site | 8 |

The import, "Open draft", watch and Lua rows can already go wrong today with a Jira pane next to a GitHub pane. They need not wait for this plan.

### Write safety, stated as rules

1. An action latches its target when the person **starts** it (opens the editor, presses the key, drops the file), from the pane that shows it. The target is never read again from the focus.
2. The write is sent through that client and, if it must wait, queued under the cache key of the same target.
3. Before sending, the pane must still have that generation. If it was closed or moved to another site, the text stays in the editor and the message says so.
   A Jira client that has no site refuses every request. Today it would use the site of whatever config it is given (`JiraClient.cpp:71`).
4. An undo or a retry uses the target stored with the edit (`FieldEditPipeline` already does).
5. Replay takes rows by exact cache key and sends them with the client latched for that key. A key with no client stays queued.
6. An issue key alone is never enough to choose a target. Two sites can both have `PROJ-1`.

Paste is no exception: rows copied in one pane and pasted in another write to the pane that receives the paste. Account ids, option ids and sprint ids belong to one site, so a paste between sites uses the shown text and resolves it on the receiving site, as a paste between trackers does.

### Credentials, offline, rate limits, frame time, memory

- **Credentials**: already stored per site (`JiraBackends`); an extra site with an empty email or token uses the first site's (`ApplyActiveLiveFields`, `JiraBackendInstancesPure.cpp:103`). The pane config carries its own site's values. A withheld or refused token pauses only the sites that use it. Two accounts on one site stay unsupported.
- **Offline (Pillar 6)**: the state is kept per cache key. A pane whose site is unreachable shows its cached rows with the freshness cue, queues its writes, and the other pane works as usual. Its queue is sent when its own site answers again.
- **Rate limits**: Jira limits each site separately, so two sites do not use up each other's limit, and `Retry-After` is already obeyed per request (`TrackerHttpClient.cpp:141`). A probe runs once per site, not once per pane, and only for sites with a visible pane, or with waiting changes and a live client. The starts of probes and of the 120 s change checks are spread out. No global limiter is added.
- **Frame time**: the count of visible panes decides the cost, not the count of sites. One copy of the whole settings object per visible pane and frame goes away (`SmatchetActiveProjectGridUi.cpp:379`): the pane config is built only when a sync starts. State lookups per frame are one atomic read per pane.
- **Memory**: each open pane keeps its rows and catalog. Hidden panes beyond `HiddenPaneResidentCap` (4) are already released. A site adds one small state record.

### What the person sees

The mock-ups show layout, not final wording. Site labels appear only when two or more Jira sites are configured.

Choosing the site when a pane is added:

```
[ + | v ]
  +--------------------------------------+
  | New Jira pane · acme.atlassian.net   |
  | New Jira pane · beta.atlassian.net   |
  | New GitHub pane                      |
  +--------------------------------------+
```

Two sites at once. Each title carries the site, so it is also readable in a docked tab:

```
+- My sprint · acme ----------------+  +- Bugs · beta ---------------------+
| Synced 1 min ago                  |  | Synced 2 min ago                  |
| PROJ-1  Fix login       Open      |  | PROJ-1  New invoice     Done      |
| PROJ-2  Slow search     Review    |  | PROJ-7  Tax rounding    Open      |
+-----------------------------------+  +-----------------------------------+
```

The label is the first part of the host (`acme`). It becomes the whole host when two sites would get the same label. The tooltip has the full address and the account email.

One site offline. The message and the queue count belong to that pane:

```
+- My sprint · acme ----------------+  +- Bugs · beta (offline) -----------+
| Synced 1 min ago                  |  | beta.atlassian.net can't be       |
| PROJ-1  Fix login       Open      |  | reached. Showing issues saved     |
|                                   |  | at 09:12. 2 changes wait.  [Retry]|
|                                   |  | PROJ-1  New invoice     Done *    |
+-----------------------------------+  +-----------------------------------+
```

Signed out, that is, the token is missing, withheld or refused:

```
+- Bugs · beta (signed out) ----------------------------+
| beta.atlassian.net did not accept the saved token.    |
| Showing saved issues. 2 changes wait.                 |
| [Open Preferences]                                    |
+-------------------------------------------------------+
```

Removing a site in Preferences while it is in use:

```
Remove beta.atlassian.net?
1 pane shows this site and 2 changes are waiting to be sent to it.
The pane stays open with its saved issues, read-only. The changes
are kept and are sent if you add the site again.
                                   [Cancel] [Remove site]
```

A pane of a removed site:

```
+- Bugs · beta (site removed) --------------------------+
| beta.atlassian.net is no longer in Preferences.       |
| [Add it again]  [Show another site v]  [Close pane]   |
+-------------------------------------------------------+
```

"Show another site" moves only this pane. Waiting changes stay with their site; they are never sent to the new one.

### Other trackers

The same design does **not** need to cover two GitHub, Plane or Linear connections, and this plan does not build for them. The settings hold one connection for each (`ConfigManager.h`), and `docs/plans/tracker-parity.md` lists several repositories, workspaces or teams at once as a non-goal. Slices 3 to 6 work by cache key and latched target, so they already help two panes on different trackers. The pane field is called `site`, not `jira_site`, because renaming a saved field later would cost a migration. Everything else is Jira-only until one of them gets a second connection.

### Work already running

**Must land first.** On 2026-12-25 none of these is on `develop`. "Pushed" means a commit that names the Issue is on that backlog branch; this session read the commit messages, it did not review or test the code.

| Issue | Why this plan needs it | State |
|---|---|---|
| #3014 | The other site's cache key is wrong when its email differs. Everything here depends on that key. | Pushed: `claude/backlog-o-database`, `a80d49f2` |
| #3152 | A pane whose view is missing must not run another query, above all not on another site | Pushed: `claude/backlog-g-panes-sync`, `b51bc359` |
| #3160 | Selection by cache key and issue key. Otherwise a bulk edit can hit the same key on the other site | Pushed: `claude/backlog-f-grid`, `fc2927d7` |
| #3176 | A comment must go to the tracker its window was opened on | Pushed: `claude/backlog-c-create`, `d457bd98` |
| #3177 | Quick Create must stay with the pane it was opened from | Pushed: `claude/backlog-c-create`, `4dc1a81e` |
| #3178 | The new-issue row must stay with its pane | Pushed: `claude/backlog-c-create`, `e8112adc` and `fe029fb4` |
| #3000 | A rejected value must stay with its site | Pushed: `claude/backlog-j-editors`, `d367dab5` |
| #2979 | Conflict resolution by the row's own site | Not found on any pushed branch. `develop` still takes the catalog from the focused pane (`OfflineQueueService.cpp:761`). |

**Should be done in a particular way because of this plan**

- **#3303**: wait for slices 4 and 5, which fix it. If its session goes ahead anyway: replay once per **cache key**, not once per pane, only together with a connection state per site. Two panes can show the same site, and queued field edits and creates have no claim in the database (only `pending_actions` has), so one queue service per pane could send the same row twice. Without the state per site, changes for a site that is down are retried about every 30 s and moved to the failed list after 5 tries (`include/OfflineQueueReplayPolicy.h:18`).
- **#3178**: bind the new-issue row to the pane it was opened from. `fe029fb4` does this. It locks the row "until its own site is active again"; slice 9 must change that to "until its own pane has the focus". Closing it when the focused pane's site differs would close it on every click into the other pane.
- **#2979**: take the client and the catalog from the queued row's own key. If no open pane has it, keep the row and say so.

**Useful, not blocking**: #2990 (group members by site), #3148 (people list by site), #3207 (a pasted link to another site), #3265 (an extra site's address stored whole).

**Not needed any more after slice 9**: the class of bugs from "the other panes must follow the switch" ends, because nothing follows. #2899 is still a P1 for users today and should be fixed now; its cause goes away later. The debt entry about the blocking save on a site switch (`2026-11-16-jira-site-switch-blocking-save`) is closed by slices 1 and 9.

**Independent**: #2928 and #2922 follow the same rule (a queued write belongs to where it was made) for Plane and Linear, which this plan does not touch. #3146 is independent too.

**Other work on the same files**: #3165, #2820, #2840, #3297, #3309, #3331, #2925 and #3027 are merged. #2835 (ask each pane's own tracker about edits, part of slice 6) is still open. `claude/backlog-g-panes-sync` also has `5e54d7ce`, which stops an outage from using up the attempts of a queued write, and `1aa7c614`, which takes a cell's display value from its own tracker. Slices 3 to 9 start after #2835 and the backlog branches are merged or closed.

## Interface contracts

New or changed, all C++14:

- `Source/Core/include/Config/PaneSitePure.h` (new):
  - `enum class PaneSiteStatus { Ok, SiteNotConfigured, SignedOut };`
  - `std::unique_ptr<const TrackerConfig> ResolvePaneConfig(const TrackerConfig& cfg, const std::string& backendKey, const std::string& site, PaneSiteStatus& status);` Copies `cfg`, sets `TrackerType`, and for Jira calls `jira_backends::SelectActive`. Returns null for `SiteNotConfigured`. An emptied config would not be safe: `LiveJiraDomain` falls back from an empty address to the active and then the first site (`CacheBackendKeyPure.cpp:94`). An empty `site` resolves to the active site.
  - `bool StampPaneSites(std::vector<GridPaneDescriptor>& panes, const std::string& host);` (gives `host` to each Jira pane with an empty site; the caller decides when) and `bool RemapPaneSites(std::vector<GridPaneDescriptor>& panes, const std::vector<std::pair<std::string, std::string>>& renamedHosts);` Return true when something changed.
- `GridPaneDescriptor::Site`, JSON `"site"`, written only when not empty (`ConfigManager.h:772`). `GridPane::site`, `ClosedPaneDescriptor::site`, and `PaneAddRequest::targetJiraDomain` now means "the new pane's site" and switches nothing.
- `AppController::RetargetPaneSite(paneId, paneConfig)` (new, UI thread), made from `resyncPaneForActiveJiraSite_` (`AppController_PaneContexts.cpp:613`). It **never installs a client itself**. A running sync worker reads its client and key from the pane again and again (`src/Sync/TicketSyncService.cpp:1393,1419,1462`), so swapping them under it could save one site's issues under the other site's key. The steps:
  1. Mark the pane "moving", under the lock of `InstallBackend`. While it is set, `LatchBackend`, `LatchPendingActionTargetForPane` and the replay list give no client and an empty key for this pane, so no write can start, and undo entries of the old site are dropped (`GridUndoPure.h:282` compares keys only). Three reads load the client directly: the catalog refresh (`AppController_CatalogAndFieldEdit.cpp:806`), `callCollaborationOn_` (`:1572`) and the change check (`AppController_PaneContexts.cpp:800`). The first and the last skip a moving pane, and the catalog takes its key from the same latch as its client.
  2. Move the generation and the kick epoch, supersede catalog fetches, clear rows and catalog. Writes latched before this fail the generation check.
  3. Cancel the sync session, and drop its waiting, blocked and still loading requests for the old site (a new `TicketSyncService` method; `RequestCancel` alone keeps `pendingConfig_`).
  4. Allow the next sync kick at once (clear `syncRetryAfter` too), with the new pane config.

  The client is then installed where it is today: `SwapBackendIfTrackerChanged` (`TicketSyncService.cpp:1124`), once the service is idle. That path already pairs client and key and retires the old client. It clears "moving" under the same lock, also when the pane was moved away and back and already has the right client. The swap needs no network, so an offline or signed-out site must not leave the pane "moving"; slice 3 tests both. Callers of `RetargetPaneSite`: "Show another site", a site rename, a changed email, a reused pane id, and the first pane at start. A changed token keeps the key, so the client stays and slice 2 passes the token on. Slices 3 to 8 keep `ResyncPanesOffActiveJiraSite` as the only trigger for a switch of the active site; it calls `RetargetPaneSite` per pane, so a pane is never restarted twice.
- `LiveCatalogCoversScopeLocked` also compares the cache key the catalog was fetched for.
- `JiraClient` with an empty `siteHost_` answers every request with `RequestNotSent` and keeps today's "missing domain or token" message. Many tests build a client without a config; slice 1 gives those a site.
- `AppController::EnsurePaneContextLive(paneId, backendKey, site)` and `EnsurePaneLiveSyncStarted(paneId, backendKey, site, viewId)`. The second one builds the pane config itself, only when it starts a sync. `SeedNewPaneOwnedTicketIds` takes the pane config the same way.
- `cache_keys::JiraKeyIsConfigured(cfg, cacheKey)`: true when a configured site and account have this key. It replaces `IsOffActiveJiraSite` in the queues' file holds. `ConfigNamesCacheKeySite` and `WaitsForWithheldToken` look up the key's own site.
- `TrackerConfig::ApiTokenWithheld` stays the one flag; only the first site's token can be withheld (`ConfigManager_Secrets.cpp:243`). `WaitsForWithheldToken` becomes: the flag is set and the key's own site has no token after inheriting. An extra site with its own token is not paused.
- `IOfflineQueueDeps::LatchReplayBackends()` returns `std::vector<LatchedReplayBackend>`, unique by cache key, the focused one first, without panes that have no client. `LatchedReplayBackend` also carries the pane id, the catalog snapshot (`shared_ptr<const std::vector<TrackerField>>`) and the refresh target. The queue services keep in-flight state and retry times per key.
  - Threads: replay also starts from an MCP thread (`BuiltinCommands_Offline.cpp:77`). The function copies the context pointers under `gridContextsMutex_`, releases it, then latches each one, as `LiveCacheBackendKeys` does. The per-key state has its own mutex.
  - Frame cost: the ticks run every frame, so they first look at the published queue snapshot and latch nothing when no row is due.
- `IOfflineQueueDeps`: `GetRequiredFieldSet` and `RefreshLocalData` get the cache key, `PushReplayTimers` and `RestartReplayTimers` too. Today they answer for the focused pane or for all (`AppController_IssueCreateOffline.cpp:68`). The refresh runs for every pane with that key and still checks each pane's own generation, latched before the cache read.
- `ITicketSyncDeps` setters for state, warning and next probe, and `RequestDeferredLiveTrackerBackendSuccessNotify`: the adapter of a pane passes its own cache key. Answers of one site can no longer mark another as online.
- Recovery (`SmatchetUI.cpp:670`): when a site answers again, each visible pane with its key refetches its catalog and syncs, one pane per frame.
- `SiteConnectivity` (new, owned by `ConnectivityMonitorService`): one record per cache key with an atomic state; warning text and next probe time stay on the UI thread, as today. `GridLiveContext` holds a `shared_ptr` to the record of its key, replaced whenever the pane's key changes (`InstallBackend` and `SetCacheBackendKey`), under the same lock, and read by `LatchBackend`. Shutdown waits for the probe futures of all records. `StateFor(cacheKey)`, `BannerFor(cacheKey)`; the current no-argument getters answer for the focused key.
- `IConnectivityDeps::LiveProbeTargets()` returns one latched client per key that has a visible pane, or a live client and queued rows.
- Edit permissions, components and transitions: each read and refresh gets an overload that takes a `LatchedBackend`. The overloads without it stay for the focused pane.
- Commands (slice 8): optional `site` on `pane.new` and on every `ticket.*` command; `site` in the results of `pane.list`, `tickets.*`, `offline.list_pending`. Additive for MCP. Lua tables of a ticket get `site`; `tracker.get_type` is unchanged.
- No change to `ITrackerBackend`, its role interfaces, or the SQLite schema.

Plumbing for a new pane's site: menu row (`NewPaneTarget`, `PaneBackendTargetsPure.h`) → `PaneAddRequest::targetJiraDomain` → `GridPane::site` → `EnsurePaneContextLive(…, site)` → `ResolvePaneConfig` → `TrackerCacheBackendKey(out)` → context key → the backend factory's `JiraClient(out)` → `siteHost_`.

## Files to modify

By slice, under `Source/Core/` unless shown otherwise.

1. **Jira reads bound to the site**: `src/Tracker/JiraClient.cpp`, `src/Tracker/JiraIssueSearch.cpp`, `src/Tracker/JiraUserAndMeta.cpp`, `src/Tracker/JiraActivityFeed.cpp`, `src/Tracker/TrackerFieldCatalog.cpp`; tests `tests/Core/JiraClientSiteBinding.test.cpp`.
2. **Keys, credentials and holds per site**: `{include,src}/Config/CacheBackendKeyPure.{h,cpp}`, `{include,src}/Config/JiraBackendInstancesPure.{h,cpp}`, `src/Config/ConfigManager_Secrets.cpp`, `src/Config/ConfigManager_Views.cpp`, `include/Sync/MonitorProbeConfigPure.h`, `src/Sync/OfflineQueueService.cpp`, `src/Sync/PendingActionQueueService.cpp`, `src/AppController_TicketPrefetch.cpp`.
3. **The pane site**: new `{include,src}/Config/PaneSitePure.{h,cpp}`; `include/Config/ConfigManager.h`, `src/Config/ConfigManager_Panes.cpp`, `include/GridPane.h`, `src/Ui/SmatchetGridPaneWindows.cpp` (load and save only), `{include,src}/GridLiveContext.{h,cpp}`, `{include,src}/Sync/TicketSyncService.{h,cpp}`, `src/AppController_PaneContexts.cpp`, `src/AppController_PaneCatalog.cpp`, `src/AppController_Init.cpp`, `include/AppController.h`, `src/Ui/SmatchetActiveProjectGridUi.cpp`, `src/Ui/SmatchetUI.cpp`, `src/Ui/SmatchetGridUiSupport.cpp`, `src/AppController.cpp`, `src/Commands/ViewCommands.cpp`, `docs/adr/0018-multi-grid-pane-contexts.md`.
4. **Connectivity per site**: `{include,src}/ConnectivityMonitorService.{h,cpp}`, `src/AppController_Connectivity.cpp`, `src/GridContextDepsAdapter.cpp`, `src/AppController_PaneContexts.cpp`, `src/AppController_IssueCreateOffline.cpp`, and the readers of the global state (the files that use `GetLastTrackerConnectivityState` or `IsTrackerOffline`, over 30), in two PRs: 4a the service, 4b its readers.
5. **Replay per site**: `include/IOfflineQueueDeps.h`, `src/GridContextDepsAdapter.cpp`, `src/Sync/OfflineQueueService.cpp`, `src/Sync/PendingActionQueueService.cpp` and their headers; `tests/support/FakeOfflineQueueDeps.h`.
6. **The rest of the per-pane calls**: the rows marked 6 above, in four PRs: 6a services (edit permissions, components, transitions, projects, attachments) with their `LatchedBackend` overloads; 6b write targets in the UI; 6c Lua and commands; 6d rows that only read.
7. **Site label, offline and signed-out states**: `src/Ui/SmatchetGridPaneWindows.cpp`, `src/Ui/SmatchetGridHeaderUi.cpp`, `src/Ui/SmatchetLocalization.cpp`.
8. **Commands, MCP, Lua, assistant**: `src/Commands/PaneCommands.cpp`, `src/Commands/Builtin/BuiltinCommands_TicketMutations.cpp`, `src/Commands/Builtin/BuiltinCommands_Offline.cpp`, `src/AppController_LuaBindings_Tickets.cpp`, `src/AppController_LuaStubs.cpp`, `src/AiContextBuilder.cpp`, `Source/Plugins/Mcp/McpPlugin.cpp`.
9. **Switch on**, with the remove dialog and the removed state: `src/Ui/SmatchetGridPaneWindows.cpp`, `src/Ui/SmatchetGridPaneWindows_detail.cpp`, `src/Ui/SmatchetUI.cpp`, `src/Ui/SmatchetViewsDashboardUi.cpp`, `src/Ui/SmatchetPreferencesUi.cpp`, `src/Ui/PaneBackendTargetsPure.cpp`, `src/Ui/SmatchetLinkGestureUi.cpp`, `src/Ui/SmatchetLocalization.cpp`, `src/AppController_PaneContexts.cpp` (delete the resync).

New test files are added to `tests/CMakeLists.txt`. Core sources are found by the recursive glob.

## Existing utilities reused

- `LatchedBackend`, `GridLiveContext::LatchBackend` (`include/GridLiveContext.h:34`): the client with its key, the write-safety mechanism from #2923.
- `AppController::LatchPendingActionTargetForPane` (`src/AppController_IssueCreateOffline.cpp:401`): the target for one pane.
- `jira_backends::SelectActive` (`src/Config/JiraBackendInstancesPure.cpp:116`): puts one site's values into a config copy, or refuses.
- `JiraClient::SiteConfig` (`src/Tracker/JiraClient.cpp:65`): the site binding that writes use and reads will use.
- `cache_keys::JiraSiteCacheKey` and `IsHeldCacheKey` (`src/Config/CacheBackendKeyPure.cpp:121,203`): a site's key, and "this queue row has no configured site".
- `BuildNewPaneTargets` (`src/Ui/PaneBackendTargetsPure.cpp`): the menu rows per site already exist.
- `smatchet::config_save::EnqueueTrackerConfig`: the background save that a focus change to another tracker already uses.
- Tests: `ScriptedTrackerBackendFactory.h`, `RequestedDomainLog.h`, `FakeOfflineQueueDeps.h`, `FakeConnectivityDeps.h` in `tests/support/`.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted. `AppController_PaneContexts.cpp`, `OfflineQueueService.cpp` and `SmatchetGridPaneWindows.cpp` are large; each slice checks the 1,200-line warning and puts new pure code in the new files.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: small gain (one settings copy per pane and frame removed) and one atomic read per pane added. Measured by the scenarios below.
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: gain. The site switch's save on the UI thread goes away; focus changes use the save worker.
- **Pillar 3 (never crash)**: replay and probes run for several clients. Every worker holds a strong handle to its client (ADR-0012), and shutdown waits for all probe futures. ThreadSanitizer runs the new tests.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: the site and its state are shown as text, never by colour alone. Dialogs work from the keyboard.
- **Pillar 5 (DRY)**: one resolver and one latched value; the per-pane overloads share the current bodies.
- **Pillar 6 (offline-first)**: improved: one site's outage no longer changes the other. See "Credentials, offline".

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI** — **fires**: `side-by-side-2-grid` and `concurrent-sync` for slices 3 to 9, `priority-grid-scroll` and `cell-edit-burst` for the grid files. Slice 4 adds a scenario `side-by-side-2-sites` (two panes, two fake sites, one of them offline for half of the run). It joins `scripts/dev/perf-pr-fast-set.json` after its first CI baseline. Budget: no regression over the two-pane baseline, and p99 of a whole frame stays at or under 10.0 ms.
2. **Pillar 2 static scanner** — **fires** for slice 9: a blocking save is removed. No slice adds a file or network call on the UI thread.
3. **Dispatcher drain** — **fires** for slices 4 and 5: more workers post results. All panes still share the 4 ms budget in `TickAllContexts` (`AppController_PaneContexts.cpp:705`).
4. **Visible-cue bucket-E harness** — N/A: no new stall over 100 ms.
5. **Marker inventory** — N/A unless a slice adds a marker; then `docs/perf/MARKER_INVENTORY.md` is regenerated in the same PR.

Memory: slice 4 records the process memory of the new scenario with 1, 2 and 4 panes and puts the numbers in its PR. No memory budget exists today, so this is a report, not a gate.

## Risks / non-goals

- **A place that still follows the focus is missed.** The most serious risk: an edit on the wrong issue. Mitigation: the inventory above; a test with two fake sites that both have `PROJ-1` and record every request with its host, run over every kind of write; in slice 6 the target getter without a pane is renamed to say "focused", so each caller is looked at again.
- **Connectivity (slice 4) touches over 30 files.** Mitigation: the old getters keep working for the focused site; the readers move in a PR of their own.
- **Focus changes become frequent switches.** Clearing the catalog and refetching on each click would be slow and use up the rate limit. Slice 9 resets only when the **same** pane changes site, with a test that 20 focus changes send no request.
- **A view does not fit the other site**: custom field ids and project names differ by site. The tracker's error is shown in the pane; the view is not changed. See decision 2.
- **An older version drops the pane sites** when it saves. Accepted: no data is lost and it does not write to the wrong site.
- **Two panes on one site** share the queue and the state record but have two clients. Replay and probes must be unique by key; tests in slices 4 and 5 cover it.
- **Deleting the resync removes hidden work.** `ResyncPanesOffActiveJiraSite` re-arms the sync, drops catalog fetches and clears catalogs. Slice 3 gives each of these to `RetargetPaneSite`, with a test for each, before slice 9 deletes the old function.
- **Two Smatchet windows on one profile** already overwrite each other's panes file and active site. With a site stored per pane, the active site matters less. A window never moves the other window's panes while it runs. Not made worse, not solved.
- **The active site is saved in the background after a focus change**, so other threads can read the old one for a moment. After slices 1 to 8 no Jira request, key or write target depends on it. New Jira code must take the pane's config; the review of slice 9 checks this with a grep of `ConfigManager::Load()`.
- **Merge conflicts** with the 16 backlog sessions. Mitigation: slices 1 and 2 touch files few of them use; slice 3 starts after the Issues listed as first.
- **Two build targets**: no GLFW or OpenGL in Core headers; each slice builds `SmatchetCore_DX12` too.
- **Non-goals**: two accounts on one Jira site; two GitHub, Plane or Linear connections; moving or copying an issue between sites; one grid with issues of two sites; views per site; sending queued writes of a site that has no open pane.

## Implementation handoff

Each slice is one PR. "Tests first" land in the PR's first commit, before product code.

| Slice | Depends on | Tests first | Visible change |
|---|---|---|---|
| 1 Jira reads stay on the client's site | — | `JiraClientSiteBinding`: each read listed above, called with the other site active, requests the client's host; a site removed from the settings sends nothing; a client without a site sends nothing. Components and project list saved under a site come from that site. | Bug fixes only |
| 2 Keys, credentials and holds per site | #3014 | `CacheBackendKeyPure`: a withheld first token pauses the sites that use it and no other; `MonitorProbeConfig`: a new token reaches a pane without the focus; offline queue: a file for a configured, not active site is sent, for a removed one is held | Bug fixes only |
| 3 The pane site, its resolver and `RetargetPaneSite` | 1, 2, #3152 | New `PaneSitePure`: resolve (empty follows the active site, unknown gives null), stamp, remap with two swapped hosts. `ConfigManagerPanes`: round trip, old file, single-site file unchanged byte for byte. `AppControllerJiraSiteSwitch`: two contexts on two sites sync at once, each on its own host; a pane moved to another site, a changed email, a reused pane id and the first pane at start each get the right client and an empty catalog, and refuse writes until then; a move while a sync worker is between fetch and save, and a move with an old request waiting, leave no row, client or undo entry of the old site (also under ThreadSanitizer); with two sites and empty fields, all panes still follow the switch | None: nothing sets a site yet |
| 4 Connectivity per site (4a service, 4b readers) | 3 | `ConnectivityMonitorService`: A down and B up; B's answer does not mark A online; one probe per site; a hidden site with waiting changes is probed; probe starts are spread; shutdown with two probes in flight; when B recovers, its panes sync without the focus | An outage shows only in its own pane |
| 5 Replay per site (fixes #3303) | 4, #2979 | `OfflineQueueTwoBackendReplay`: two sites, focus on one, both queues are sent, each to its host; two panes on one site send a row once and both refresh; a site that is down uses up no attempts and does not hold the other; a create uses its own site's required fields; replay started from another thread while a pane closes | Offline changes of a pane without the focus are sent |
| 6 Remaining per-pane reads and writes (6a to 6d) | 3, 4, #3000, #3160, #3176, #3177, #3178, PR #2835 | New `TwoSiteWriteTarget`: two fake sites, both with `PROJ-1`; edit, bulk edit, comment, worklog, watch, transition, paste, undo, create, import of many issues, draft opened from the queue, attachment, Lua action, with a focus change between start and send. Each write reaches the starting pane's site and only it | Bug fixes only |
| 7 Labels and states | 3, 4 | Bucket E in `tests/ui/grid_pane_windows.test.cpp`: label with two sites, none with one; offline and signed-out states. Bucket A: the label rule | Outage and sign-in messages per pane |
| 8 Commands, MCP, Lua, assistant | 3, 6 | Command tests: `site` argument, refusal when panes of two sites are open and none is named, `site` in results; MCP schema test; assistant context names the site | New optional arguments |
| 9 Switch on | 5, 6, 7, 8 | `PaneAddRequest`, `PaneBackendTargets`: the new pane gets the site, no other pane moves. Stamping before the second site is added, from Preferences and from a dropped link; a closed pane reopened after that; `pane.new` and "+" without a site: none follows the focus. Bucket E: two panes on two sites, focus back and forth, edit in each; 20 focus changes send no request and lose no waiting edit; restart keeps both sites; rename, remove with the dialog, and re-add a site | **The feature** |
| 10 Soak and close | 9 | The scenario with two sites, a sanitizer run, a live check with two real sites | None |

Order: **1 → 2 → 3 → 4 → 5 → 6 → 7 → 8 → 9 → 10**. Slices 1 and 2 are bug fixes on their own and can start at once after approval (2 after #3014). 6, 7 and 5 can overlap once 4 is in. The import, "Open draft", watch and Lua rows of 6 are bugs today with two trackers, and may be fixed before all others.

Before slice 9, `ticket.*` commands refuse nothing: until then all Jira panes share one site.

Pre-resolved decisions per owner:

- **Tracker** (1): the site choice stays inside the Jira client. No tracker interface changes.
- **Config** (2, 3): no leaf rules file; the plan's contracts apply. An unknown site is never replaced by another.
- **Sync** (4, 5): one queue service and one connectivity service per process stay; they work through a list of keys.
- **Ui** (7, 9): no blocking call on the UI thread; every new text has its translation rows; visual changes need a person's look or a screenshot check.
- **Commands and MCP** (8): only additive arguments and result fields.

Slices 3 and 6 cross subsystems. Slice 3 must stay whole because a pane site that is stored but not used by the context would be wrong data; slice 6 is split into four PRs.

## Verification

- **Test-first (keep this bullet)**: the table above names the tests of each slice. Current behaviour to pin before slice 9 changes it: `AppControllerJiraSiteSwitch.posix.test.cpp` (all panes follow) is rewritten in the same commit that removes the rule.
- **Bucket A (pure-logic doctest, `test-authoring` skill § Unit rig)**: `PaneSitePure`, `CacheBackendKeyPure`, `ConfigManagerPanes`, `PaneBackendTargets`, `ConnectivityMonitorService`, `OfflineQueueTwoBackendReplay`, `TwoSiteWriteTarget`.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: `scripts/dev/test-ui-grid-pane-windows.sh`, with a new case for a pane opened offline on the other site.
- **Bash-driver scenario / screenshot / sanitizer**: `side-by-side-2-sites`; ThreadSanitizer and AddressSanitizer for slices 3 to 6; screenshots of each mock-up state for slices 7 and 9.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target).
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh`.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: done for this file; see Review record.
- **Live-account checks**, tracked in `docs/self-improvement/categories/test/2026-12-25-two-live-jira-sites-not-tested.md`. They cannot be shown with fakes:
  - Two real sites side by side for a working day: sync, edit, comment, attachment, offline and back.
  - Two sites with **different** account emails, and two sites with the same account and one token.
  - What Jira answers for a token that was revoked on one site only.
  - A saved view with custom fields used on both sites.
  - Real request counts against the limits with four panes.
  This needs two test sites. If the user has only one, a free second Jira site is enough. The part that fake sites can show becomes a bucket-E case in slice 9.

## Open questions

None left. **Decided by the user on 2026-12-24: the recommended answer for all six.**

1. **May an older version forget the pane sites?** After going back to an older version, all Jira panes open on one site, and the choice is lost when that version saves. No issue or waiting change is lost. *Decided: yes.*
2. **Saved views: shared by all Jira sites, as today, or one list for each site?** Shared means that a view with a project or custom field of one site shows an error on the other. *Decided: keep them shared now; look again after some use.*
3. **A command, script or assistant tool changes `PROJ-1` while two sites are on screen and does not say which site.** *Decided: refuse and list the sites. The other choice, using the focused pane, can change the wrong issue.*
4. **Removing a site that still has panes or waiting changes.** *Decided: ask first, keep the pane read-only with its saved issues, and keep the changes in case the site is added again.*
5. **The "Domain" box in the Views window: change only the focused pane?** Today it moves all panes. *Decided: yes, only the focused pane.*
6. **Waiting changes of a site that has no open pane.** *Decided: they wait until a pane of that site is opened, as today, and the queue window says so. Sending them in the background is possible later.*

**Settled by the author** — see Review record.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them. Found: ADR-0018 decision 4 and the comment at `ConfigManager.h:775`, both updated in slice 3.

- Views per site: decision 2.
- Two accounts on one Jira site: would need the account in the pane field. No request exists.
- Two connections for GitHub, Plane or Linear: needs settings for a second connection first.
- Copying an issue from one site to the other: a separate feature.
- Background sending for sites without a pane: decision 6.

## Review record

**Architect review** (an independent reviewer, code reading only, 2026-12-24). It checked about 75 citations and found the direction right, with three blockers; a second round on the revised text found one more. All findings were checked against the code and accepted:

| Finding | Settled by |
|---|---|
| An emptied config still resolves to the active or first site | The resolver returns null; a client without a site refuses |
| "Empty site" was undefined for users with two sites, and stamping missed the dropped-link flow | Empty follows the active site; stamping starts in slice 9, in one function, before the site is added |
| Deleting the resync leaves nobody to restart a pane, clear its catalog, or fix the first pane at start | `RetargetPaneSite` in slice 3 |
| Replay per site before connectivity per site would use up the retry limit | Slices 4 and 5 swapped; sites with waiting changes are probed too |
| Required fields, refresh, timers, success notice and recovery had no key | Added to the contracts |
| Threads and frame cost of the replay list were not stated | Added to the contracts |
| The remove dialog would have been untrue before the switch-on | Moved to slice 9 |
| Slices for connectivity and remaining calls were too large | Split into 4a, 4b and 6a to 6d |
| The dropped-link checks were missing | Added to the inventory and slice 9 |
| Second round: moving a pane must not swap the client under a running sync | `RetargetPaneSite` only marks and cancels; the existing swap installs when the sync service is idle |
| Second round: a closed or new pane could keep an empty site and follow the focus | Every Jira pane gets a site at creation or reopening once two sites exist |
| Withheld flag per site had no source; renames could merge panes; claims on waiting edits, catalog fetch and the longer key were too strong | Corrected |

Not checked by the reviewer or by a run: two app windows on one profile, real rate-limit behaviour, frame and memory figures.

**Stress test (`grill-with-docs`)**, answered by the author from the code in autonomous mode:

| Question | Answer |
|---|---|
| Is "site" the same as ADR-0018's "profile"? | No. A profile could be an account; a site is a host, and the host is already unique (`AddExtra`). ADR-0018 decision 4 gets a note in slice 3. |
| Does the database need a migration? | No. The key already has host and account (`CacheBackendKeyPure.cpp:32`). |
| Why does the focus still change the global config? | Views, Preferences and older versions read it. Removing it would be a larger change with no gain for the user. |
| Two panes on one site: one client or two? | Two, as today. Only replay and probes are made unique by key. |
| What if the site of a pane is removed while a write is being sent? | The client no longer finds its site and sends nothing further (`JiraClient.cpp:78`); the change stays queued under its key. |
| What does "retry" in an offline pane do? | It asks for a probe of that site only. |

## Implementation log
- Slice 1, `a25b875b` · tests that pin today's reads, which follow the active site
- Slice 1, then · a test that pins one read being sent without a token
- Slice 1, last · every Jira read, the reachability probe and the browse link stay on the client's own site

## Deviations from plan
- **Slice 1: a client bound to no site still follows the configuration.** The plan has it refuse every request. The change needs `JiraClient.h`, `Tracker/AGENTS.md` and `JiraIssueMutationHttp.test.cpp`, all held by the plan-lock `parity-s1-issue-create`, and about 110 test uses of a client without a site. Do it once that lock is released, together with the comment on `cachedProjectsSite_` in `JiraClient.h` and the one-site rule in `Tracker/AGENTS.md`, which still speak of the active site.
- **Slice 1: the reachability probe reports a removed site as a settings problem**, not as an outage, so the app does not go offline for it.
- **Slice 1: files outside § Files to modify.** Comments that said the Jira client follows the active site are corrected in `AppController.h`, `AppController_CatalogAndFieldEdit.cpp`, `DefaultTrackerBackendFactory.cpp`, `SmatchetGridPaneWindows.cpp` and `SmatchetViewsDashboardUi.cpp`.
- **Slice 1: `FetchIssueFieldChanges` checks for a token**, as every other read does. It used to send the request without one.
- **Slice 1 leaves #2990 open, with one more way to reach it.** `FetchPaneGroupMembers` keeps group members by group name only. Between a site switch and the client swap (which waits for a running sync), a group opened in User Info is now read from the old site, and the pane keeps showing those members after the swap. Fix #2990 before slice 9.
*(populated post-ship — what changed, removed, or deferred relative to the original plan, with one-line rationale per item)*

## Verification (actual)
- Slice 1, Linux build `posix-core-check`: `SmatchetCommandsTests` 280 of 280 cases pass. `SmatchetTests` 5608 of 5609 pass; the failing one, "UTF-8 value round-trips to UTF-16", checks 16-bit `wchar_t` text in a file this slice does not change.
- Slice 1: the lint gate and `scripts/dev/test-docs.sh` pass.
- Slice 1, not run: the MSVC and DX12 builds and the bucket-E tests, which need Windows. CI covers them.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
*The `git mv` is the step that reliably gets dropped (empirically ~62% of post-ship plans drifted stale-in-place). Bind it to the impl-log write: in the SAME PR that populates the three sections above —*
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
   > **Keep the literal `<slug>` placeholder in this committed step — do NOT
   > expand it to this plan's real filename.** Writing the actual basename here
   > manufactures a `docs/plans/shipped/<name>.md` path that points at a file
   > still living in `active/` (the move hasn't happened yet), which
   > `test-plan-ref-integrity.sh` reports as a dangling self-reference. The gate
   > carves out the *placeholder* form on the Archive `git mv` line; the
   > expanded form defeats that carve-out. Run the literal command with your
   > slug substituted at the shell — never bake the expansion into the file.
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*

*No ref-sweep — references use the tier-less form `docs/plans/<slug>.md` (the gates resolve it against any tier; PR #890), so the move can't break them. Write new plan references tier-less.*

*(Delete this `## Archive` block as part of step 2 — once moved to `shipped/`, the file is reference material and the checklist has served its purpose.)*
