# 04 · Open GitHub, Linear and Plane links in a new view — Plan

Implements `2-design.md` (C1 to C8) for `1-specification.md`. Paths are relative to `Source/Core/` unless they start with another top-level directory.

## Context

The link gesture opens Jira links only. The other three clients can read a list of keys, but no saved view can name one. After this lands, a link in the tracker's own place opens in a `Links: …` view on any tracker.

## Approach

Teach the clients to serve a view that is a list of keys at a named place, then add the link reader, then connect the gesture. Characterization tests land before each product change.

## PRs

| PR | Slices | Why separate |
|---|---|---|
| **1. Views that name several issues** | S0a, S1 to S4 | Holds all risk to cached rows and to the pane's rows. No visible change alone |
| **2. Links from the other trackers** | S0b, S5 to S8 | All handling of untrusted text |
| **3. Archived Linear issues** | S9 | New request shape, waits for #3408 |

PR 1 and PR 2 change no request that the snapshots of #3408 record: none of its queries has a `place`. Whichever merges second runs the snapshot tests. S9 waits for #3408.

## Interface contracts

- `TrackerIssueFetchSummary` gains `bool NamesItsIssues = false` and `bool NamedAnswerComplete = false` (`include/ITrackerIssueReader.h`). Written by three clients through `PublishNamedIssues`, read by `TicketSyncService`, which takes the keys from `ReadNamedView`. Jira never sets them. `SyncSessionStats` keeps its fields.
- `ReadNamedView`, `PlaceId` and the workspace check of a Linear `url`: pure functions, used by the clients, the gesture, the editor note and the facet chips.
- The translators and their results do not change.
- `FetchIssuesForKeysViaRestApi` gains a last parameter, `std::vector<std::string>* outMoved = nullptr`. Null keeps today's error on a redirect.
- Plane's read of a project's keys gains `std::vector<std::string>* outRefused = nullptr`. Null keeps today's result, the error when all are refused included.
- Private `ReadNamedIssues(cfg, view, shouldCancel)` on the three clients, returning `Result<NamedIssueRead, TrackerError>`.
- `SmatchetUI::addOrReuseLinkView` takes `const linkgesture::OpenedView&`. One caller.
- New units as in design C5. **No** change to any virtual, command, config key, MCP schema, Lua binding or stored format.

**Chokepoints:** for the hierarchy walk it is `RunFullFetch`, not the two walk functions. For stale marks it is `PublishWorkerResult`; for the pane's rows, a step beside `ConvergeActiveTicketsToSessionKeepSet`. For Linear's monitor reads it is `FetchWholeViewViaGraphQl`, used by both `FetchIssuesChangedSince` and `FetchIssueKeysForView`. For GitHub it is `FetchWholeView`.

## Changed behaviour, its tests, and what lands first

| Old behaviour | Existing test | Characterization to add |
|---|---|---|
| A `key in (…)` list without a place is dropped (GitHub, Linear) or ignored (Plane) | `GitHubQueryFromJql.test.cpp:456-490`, `LinearQueryFromJql.test.cpp:137-155`, `PlaneIssueMappingPure.test.cpp:463` | **S0a, permanent:** result and warning for a list alone, beside another clause, with OR, two lists, `not in`, empty, unclosed, one bad key, a key of another repository. These stay green through every slice |
| `place = "…"` is an unknown word | none | **S0a:** the translators drop it with a warning (stays); a view with it reads the whole list (S2 to S4 change that); `summary ~ "place = x"` is an ordinary query (stays) |
| One GitHub 301 fails a read by key | none found | **S0a:** 200 and 301 together give an error. Stays true for `FetchIssuesForKeys` |
| GitHub's single read takes the repository from the answer | none found | **S0a:** pinned for `FetchIssuesForKeys`, where it stays |
| A refused Plane project is only logged; all refused is an error | `PlaneRefresh.test.cpp:652` | **S0a:** the all-refused and single-key cases |
| Parents and sub-issues follow every full fetch | `TicketSyncService.test.cpp` | **S0a:** both walks run when the new fields are absent |
| A complete sync drops rows from the pane and marks stale ones; an incomplete or empty one does neither | `TicketSyncService.test.cpp` | **S0a:** any of the four that is not pinned |
| `BuildQueryBrowseUrl` opens a search for a list | none for a list | **S0a:** pins today's search page. Stays for a list without a place |
| A chip on a query with a list | `QueryFacetClausesPure.test.cpp` | **S0a:** the chip stays open for a list without a place |
| Plane, Linear and GitHub-server addresses that read as Jira links | none found | **S0b:** `JiraLinkGesturePure.test.cpp`, with `/browse/`, a title word on a Jira route and `?selectedIssue=` |
| Other GitHub and Linear addresses count as "not Jira" | host and route cases of the same file | **S0b:** one case per address form |
| Link view and pane are fixed to Jira | `ViewsAddOrFindInBucket`, `LinkGestureSession`, bucket E `JiraLinkGesture` | none: these stay unedited and green, which is the proof |

Characterization commits change test files only and are green on unmodified code. The PR body names every case that a later slice edits.

## Slices

Each slice builds and passes tests alone, so each one that adds a source or a test also edits `tests/CMakeLists.txt`, and S5 and S6 `tests/fuzz/CMakeLists.txt`. PR 1 order: S0a, S1, then S2 to S4 in any order. PR 2 order: S0b, S5, S6, S7, S8.

### PR 1

**S0a — characterization.** Owner Tracker and Sync tests. The rows above.

**S1 — named views, the sync and the pane's rows.** Owner Sync, with the shared Tracker units. *Security review.*
- Files: `include/ITrackerIssueReader.h`, new `include/Tracker/NamedIssueView.h` and `src/Tracker/NamedIssueView.cpp` (`ReadNamedView`, `PublishNamedIssues`), new `TrackerWebAddressPure.{h,cpp}` with `PlaceId`, `GitHubWebHost`, `NormalizePlaneWebBase` and `LinearWorkspaceSlug` (the two existing functions move here), `src/Sync/TicketSyncService.cpp`, `ReadPaneRosterFromCache_` (`src/AppController_CatalogAndFieldEdit.cpp`), the asked view (`include/GridLiveContext.h`, `include/AppController.h`, `src/AppController_PaneContexts.cpp`, `src/AppController_Init.cpp`, `KeepSyncAppliedRows`, `PublishKickSeedIfRosterEmpty`), `GitHubBrowseUrls.cpp` and `PlaneFieldCatalog.cpp` (moved functions), the comment on `Completed` in `include/Sync/SyncSessionStats.h`, `include/Sync/ChangeMonitorRosterProbe.h` (log level), the view switch (`SmatchetGridUiSupport.cpp`), `src/Sync/AGENTS.md`, `src/Tracker/AGENTS.md`.
- Two commits: first the clients' shared units and the sync, then the asked view and the pane's rows. Each builds alone.
- Threading: the asked view is written on the UI thread and copied under its mutex, which is never held together with `activeTicketsMutex_`. A TSan case covers a refresh on a worker during a view switch.
- `AppController_CatalogAndFieldEdit.cpp` is also changed by #3443: start S1 after it has merged.
- S1 to S4 call the existing `jira_links::ParseHttpsAuthority`; S5 moves it later. S1 adds no text to `SmatchetLocalization.cpp`; notes and chips are in S7.
- Tests: new `NamedIssueView.test.cpp` (every malformed form of design C1, three trackers, `place` in quotes, an unclosed quote), `TrackerWebAddressPure.test.cpp`, `TicketSyncService.test.cpp`, `AppControllerPaneRoster.posix.test.cpp`.
- Sync cases, each after a switch from an ordinary view, with an unrelated cached row and a following monitor cycle that reports nothing: complete; one unanswered; no row, twice, over 60 s apart; failed; worker exception; refused; malformed. The unrelated row survives all of them.
- Offline case: ordinary, named, ordinary view in one pane with every read failing, then a restart, then a complete sync of a second pane. All rows of the ordinary view are still there; the named view showed exactly its cached issues.
- Restart case: a named view is open offline, restart offline: exactly its cached issues, none of the earlier view, and on Linear none of another workspace.
- Switch case: an ordinary sync is running, the user opens a named view, its read fails: no row of the ordinary view. The same with a malformed query.
- An issue answered as missing stays away after a local refresh.
- The start read is delayed until after the first sync request: the named rows stay.

**S2 — Linear.** Owner Tracker. *Security review.*
- Files: `LinearIssueSearch.cpp` (guard in `FetchIssuesViaGraphQl` and `FetchWholeViewViaGraphQl`), `LinearClient.{h,cpp}`.
- Tests: `LinearIssueSearchHttp`, `LinearRefresh`; rows cached from another workspace at a start, a refresh and a newer cached copy, online and offline.
- Invariants: place, team included, checked before any request; every row has a `url` in the workspace; `KeyClauses` and `KeepWantedRows` reused.

**S3 — GitHub.** Owner Tracker. *Security review.*
- Files: `GitHubIssueSearch.{h,cpp}`, `GitHubClient.{h,cpp}`, `GitHubBrowseUrls.cpp`, new `GitHubNamedIssues.cpp` (`GitHubClient.cpp` has 1,531 lines and `GitHubIssueSearch.cpp` 1,129).
- Tests: `GitHubIssueSearchHttp`, `GitHubClientHttp`, `GitHubRefresh`.
- Invariants: the place is built from the address the request will use, after the check of `WriteAuth`; a row's id equals an asked key; a redirect is unanswered, never gone; the joint read compares ids without case; board values are added as in `FetchIssuesForKeysCancellable`.

**S4 — Plane.** Owner Tracker. *Security review.*
- Files: `PlaneClient.h`, `PlaneIssueSearch.cpp` (branch and out-parameter; it has 1,143 lines), new `PlaneNamedIssues.cpp`, `PlaneFieldCatalog.cpp`.
- Tests: `PlaneIssueSearchHttp`, `PlaneRefresh`, `PlaneProjectScope` (the pill keeps `key` and `place`), `PlaneQuerySuggestEnginePure`.
- Invariants: `place` with port and path prefix compared before any request; a 403 project gives unanswered keys, also when it is the only one; the first project that can be read becomes the view's project (`ResolveFetchProject`, `ofView`), so catalog, state names and edits work.

### PR 2

**S0b — characterization.** Owner Tracker tests.

**S5 — shared grammar.** Owner Tracker. *Security review.*
- Files: new `HttpsAuthorityPure.{h,cpp}`, `JiraLinkGesturePure.cpp`, `tests/CMakeLists.txt` (two source lists, near lines 183 and 844), `tests/fuzz/CMakeLists.txt`.
- Pure move. Every existing Jira unit, fuzz and UI test passes unedited.

**S6 — reader and planner.** Owner Tracker. *Security review.*
- Files: new `TrackerLinkGesturePure.{h,cpp}` and `TrackerLinkPlaces.cpp`.
- Tests: new `tests/Core/TrackerLinkGesturePure.test.cpp` and `TrackerLinkPlaces.test.cpp`; new `tests/fuzz/fuzz_tracker_links.cpp` with a corpus.
- Fuzz properties: caps; key shape; no byte of a rejected link in any output; keys and query within the limit; the order of links does not change the query; with no place, `ParseLinkText` sees the original bytes; the Jira result equals that of the text with each claimed link replaced by an ordinary web link; every query the planner writes is `Named` for `ReadNamedView`.

**S7 — gesture, view and pane.** Owner Ui. *Security review.*
- Files: `include/Ui/LinkGestureSession.h`, `include/Ui/SmatchetUI.h`, `SmatchetLinkGestureUi.cpp`, new `SmatchetLinkGestureTrackers.cpp`, `SmatchetViewsDashboardUi_LinkView.cpp`, `SmatchetGridPaneWindows.cpp`, `SmatchetLocalization.cpp`, and for the notes and locked chips `QueryFacetClausesPure`, `SmatchetGridFacetChipsUi.cpp`, `GridSearchBoxPure.h`, `SmatchetViewsDashboardUi_actions.cpp`.
- Symbols fixed to Jira today: `kJiraBackend` (`SmatchetLinkGestureUi.cpp:427` and `StepAwaitPane`), `kJiraBucket`, `"Jira"` in `SeedLinkGesturePane`, `LinkToastTitle`, `ToastTitle`, `ReportAnswer`, the `AuthRejected` branch.
- Invariants: places read again at Commit and at AwaitPane, where a mismatch closes the pane; a failed tracker plan never opens a Jira dialog; the refused-place text is the error's own; the Jira path keeps its stages, dialogs and texts; no new `AppController.h` include; no blocking call.
- Tests: `LinkGestureSession.test.cpp` (complete but short, incomplete, refused), `ViewsAddOrFindInBucket.test.cpp`, `QueryFacetClausesPure.test.cpp`.

**S8 — UI tests, docs, QA.** Owner Ui.
- Files: `src/Tracker/TrackerFixtureBackendBase.cpp` and the GitHub, Linear and Plane fixture backends (honour a named view, record requests), `tests/support/ScriptedTrackerBackendFactory.h` (one fixture per tracker in one run; a tracker without one gets an empty fake, never a real client), new `tests/ui/tracker_link_gesture.test.cpp`, new `scripts/dev/test-ui-tracker-link-gesture.sh` (sentinel scan as in the Jira driver), fixtures, `scripts/dev/perf-scenario-map.json`, `docs/guides/keyboard-shortcuts.md`, `docs/CONTEXT.md`, `QA.md`.

### PR 3

**S9 — archived Linear issues.** Owner Tracker. *Security review.*
- `includeArchived: true` on the read by key only, regenerated snapshots, one HTTP test. Waits for #3408.

### Re-check against develop `6ce3f636b` (2026-12-29)

#3443 and #3408 are merged. What that changes for S1, by reading the source:

| Point | Now | Consequence |
|---|---|---|
| Removal of cached rows | No sync deletes them; one that no view returned for 30 days goes (`ticket_last_seen`) | "The cache is never touched" holds more simply. The second-pane case also ages the rows |
| `ReadPaneRosterFromCache_` | Takes the shown ids of a pane with no recorded set, and may start from what other panes of the site hold | The named rule replaces both sources for a named pane: neither the other panes' ids nor the shown ids widen it |
| Seed paths | Three: the start read, the sync kick, and the saved rows after a site switch | All three take the asked view; the third is new in S1's list |
| `LocalRefreshGate::OverlayNewerSavedRows` | Puts rows edited or saved during a read back, and appends those that are absent | For a named pane it only replaces or appends rows that pass the rule. Test: an edit in the ordinary view, then a switch to a named one |
| `AddPaneOwnedTicketId`, `admitId` | Admit a row just saved | A row the view does not name is not admitted |

Still open, to be read again when merged:

- **#3502** keeps a saved edit when the tracker's search answers with an older row. The step for a named view must take the rows after that correction, never the raw answer.
- **#3441** puts the workspace into Linear's cache key and stores the workspace's part of the web address for each API key. Once it is in, the Linear place comes from that stored value and rows of another workspace have another cache key. The row filter by `url` then matters only for keys whose workspace is not known yet. S2 (Linear) therefore starts after #3441. S1, S3 and S4 do not depend on it: `LinearWorkspaceSlug` moves from S1 to S2.
- **Contract snapshots:** regenerate them in every PR that changes a recorded request (`tests/contracts/requests-*.snap`).

### Locks

No plan lock is held on origin at the time of writing. Check with `locks-show.sh` before S1 and S7.

### After implementation

The agent that ships a slice fills `## Implementation log`, `## Deviations from plan` and `## Verification (actual)` in this file.

## Existing utilities reused

- `FetchIssuesForKeysViaGraphQl`, `FetchIssuesTogether`, `FetchIssuesForKeysViaRestApi`, `PlaneClient::FetchIssuesForKeysCancellable`: the reads.
- `StreamedPageEmitter`, `CollectStreamedTickets`: emission and the unstreamed form.
- `ParseGitHubIssueKey`, `ParseLinearIssueKey`, `PlaneProjectIdentifierOfKey`, `ParseInList`, `EndsUrlToken`.
- `Views::AddOrFindInBucket`, `PaneAddRequest`, `SeedNewPaneOwnedTicketIds`, `ResolveFirstFetch`, `SyncSessionStats`.

## Extraction sizing

S5 moves about 90 lines out of `JiraLinkGesturePure.cpp` (707). S1 moves two small functions. New stage code goes to a new file, so `SmatchetLinkGestureUi.cpp` (880) stays under 1,200.

## UX Pillar callouts

- **Performance:** one scan per paste or drop, bounded at 64 KiB. Nothing runs per frame.
- **UI never freezes:** no request or file read on the UI thread. Every read runs on the sync or monitor worker.
- **Never crash:** bounded input, fuzzed, JSON through `json_safe`.
- **Accessibility:** no new dialog; new keys are none.
- **Offline-first:** cached rows first, no cached row is ever deleted for a named view, error kinds kept.

## Perf-review-system gates

1. **PR-fast:** `idle`, the scenario already mapped to the link gesture. Add the new pure files to that map entry.
2. **Pillar 2 scanner:** no new sync I/O reachable from drawing.
3. **Dispatcher drain:** not touched.
4. **Visible cue:** no new stall.
5. **Markers:** none added.

Request cost: a named view of 20 pull requests costs about 21 requests per monitor poll. `FetchIssueKeysForView` adds none.

## Risks / non-goals

Design § Risks. Non-goals are the specification's list, plus: routing `key = …` through the read by key, remembering the site of a Jira view (DEF-03), and focusing an already open pane (IDEA-08).

## Verification

Buckets: **A** doctest, **E** ImGui Test Engine, **F** fuzz, **Q** manual.

| Criterion | Bucket and test |
|---|---|
| A1 address forms | A `TrackerLinkGesturePure`: table of form × query, fragment, slash. E: one link per tracker |
| A2 refused addresses | A: same file. E: request log empty |
| A3 outside place | A: planner counts. E: message text, no request, no pane |
| A4 several trackers | A: `ChooseTracker` table. E: GitHub pane focused, then Jira pane focused |
| A5 Jira unchanged | A and E: existing files unedited. F: existing target unedited |
| A6 exactly those issues | A: three HTTP suites and `TicketSyncService` (no walk). E: other fixture issues absent |
| A7 order | A: query equality. E: second paste reuses the view |
| A8 offline | A: transient failure gives no count, nothing pruned. E: seeded rows and cue |
| A9 settings change | A: client refuses before sending, for each part of each place, through all three read paths. E: settings edited between paste and Commit |
| A10 workspace not known | A: `PlaceGap`, message. E: the team-key case |
| A11 fuzz and log | F: new target. E: sentinel scan of the driver |
| A12 live | Q |
| A13 reopened view, cache kept | A: S1 sync cases and the place cases of S2 to S4. E: settings changed, view reopened, request log empty |

More bucket A cases: 301 beside 200, then a monitor cycle; all keys 404; 20 and 21 keys; a GitHub answer that names another repository; a Linear row with an empty, odd or look-alike `url`; the repository spelled in another case, then a monitor cycle; an old GitHub client with an empty live address; the `key` array plus the project pill; Linear rows cached from another workspace, online and offline. Address table: login part, `http`, `:443`, other port, trailing dot, `%2f`, `..`, `//`, backslash, non-ASCII, look-alike host, `www.`, `/plane` against `/planes`, leading zero, 11 digits, extra segment.

- **Test-first:** the table above; the PR body carries the `test-first:` line.
- **Build gate:** `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`, plus the Linux test build.
- **Lint:** `bash agent-layer/agents/scripts/project/test-lint-rules.sh --diff origin/develop`.
- **Docs:** `scripts/dev/test-docs.sh`.
- **Reviews:** `code-review` per commit, `security-review` on S1 to S7 and S9.
- **Stress-test:** `grill-with-docs` before sign-off.

### Probes, answered from the code

1. #3408 records no query with a list or a place (checked at its head `16fc93554`).
2. Rows of the previous view do remain today; S1 adds the step that drops them.
3. A list counts as "more conditions" in the chips; S7 locks the chips for a named view.
4. No fixture run serves several trackers; S8 adds that.

## QA (live accounts only)

- **1.** Paste one real link per tracker => its issue opens in a `Links: …` pane.
- **2.** Paste a GitHub pull request and a closed issue together => both show.
- **3.** Paste a link to a GitHub issue that was moved to another repository, with one that was not => the second opens, and the message says one could not be read.
- **4.** Paste a Linear link copied from the browser, with its title => it opens.
- **5.** Paste a Linear issue that has moved to another team, by its old link => note what comes back.
- **6.** Paste an archived Linear issue => not returned before S9, shown after it.
- **7.** Paste two Plane links of different projects on a self-hosted server => both open, and a status edit works on the first one's project. On the other it is refused (`Spawned.md`).

## Open questions

- None. The user signed off on 2026-12-29.

## Out of scope (flagged, not designed)

- The specification's list.
- `api.<name>.ghe.com` web addresses: `GitHubWebHost` does not map them, so links there never match.

## Implementation log

PR 1, branch `claude/parity-s12-named-views`:

- **S0a** `fcded3f96`: tests only, on the read paths this item changes.
- **S1** `2365fbb6a`: the place of a view, the query of a view that names its issues, the rule for a pane's saved rows.
- **S3 and S4** `e1f9f70f9`: GitHub and Plane read such a view by key.
- `85c903916`: merge of develop with the Linear accounts of #3441.
- **S2** `0995b9170`: Linear.
- The last commit follows a renamed Linear workspace, gives a sync without a config the query of such a view, and refuses a Linear key with an underscore.

PR 2, branch `claude/parity-s12-open-links`:

- **S0b** `ad4025984`: tests only, on the Jira link reader.
- **S5** `c3e3e2166`: the reader of a web address moves to `HttpsAuthorityPure`. No behaviour changes.
- **S6 to S8**, the next commit: the reader of GitHub, Linear and Plane links with its places and a fuzz target; the gesture that opens them; no filter on a view of fixed issues; UI tests and docs.

PR 3, branch `claude/parity-s12-linear-archived`:

- Tests only: which Linear reads leave archived issues out.
- **S9**, the next commit: the read by key asks for archived issues, and leaves out those in the trash.

## Deviations from plan

- **S1 is one commit, not two:** the review of the first half changed files of both.
- **S1, summary:** `TrackerIssueFetchSummary` gets one field, `UnansweredKeys`, instead of `NamesItsIssues` and `NamedAnswerComplete`. The sync reads the query itself, so a client cannot forget to report what the view is.
- **S1, refusal:** the sync also refuses a changed query itself, before it calls the client.
- **S1, recognition:** the GitHub check uses the query translator's own tokens (`JqlHasConditionOn`), so the two cannot disagree about where a condition starts. A changed Plane query is found by comparing it with the text the app writes.
- **S1, small header:** `NamedView` lives in `include/NamedView.h`, below the tracker layer, because sync headers hold one.
- **S1, two calls more on `ITicketSyncDeps`:** `OnViewAsked` and `OnNamedIssuesAnswered`, both empty by default. Every sync request passes one point in `TicketSyncService`, so the asked view is set there and not at each view switch. `SmatchetGridUiSupport.cpp`, `AppController_Init.cpp` and `KeepSyncAppliedRows` need no change.
- **S1, the asked view:** it is a value, `Sync/PaneRowRule.h`. Its mutex is a leaf, taken inside `activeTicketsMutex_` where a roster is written: a rule read before that lock could let one read of the old view through. It also knows the cache key of its place, since a queued sync leaves the pane on the old site's key and rows for a while.
- **S1, two servers on one host:** the cache key leaves out a server's port and path, and a place keeps them. A saved row of one server can therefore show in a named view of the other until it answers, as in every view today. Changing the cache key needs a move of the stored rows and is not part of this item.
- **S3 and S4 are one commit:** both need the same helpers for the monitor's two questions (`RowsForMonitor`, `FixedListError`).
- **S3, the read that is not streamed:** `GitHubClient::FetchIssues` sends a named view through its own stream. The body that does so moved out of `StreamedIssueReader` into `FetchThroughStream`, so Plane and GitHub share it.
- **S4, the view's project:** it is chosen after the read, as the project of the first issue that came back. The field list still asks for the project in the query, the first key's. When the account may not read that one, the list shows its usual warning.
- **S2, the workspace:** it is the one Linear named for the API key (#3441), never the address typed in Preferences, so `LinearWorkspaceSlug` is not needed. While the workspace is not known the view is not read, and the error can pass, so the sync tries again. The check of each row's `url` is left out: a known API key belongs to one workspace, and saved rows are kept under a key that names it.
- **S2, one reader for GitHub's and Linear's query:** `JqlHasConditionOn` decides for both whether a query has a `place`. Linear's own translator splits at " and " and would miss a damaged condition.
- **S2, the query that counts:** Linear prefers the text the view was saved with. For a view that names its issues, the query of the settings counts, as on the other trackers.
- **`JqlHasConditionOn` is on the safe side:** an old hand-written view that has both a `key in (…)` list and an unquoted value `place`, or a text such as `"place: foo"`, is refused as changed.

- **After S2, a renamed Linear workspace:** the connection check now saves the new address, since a view's place is made of it. Before, the first answer for an API key was kept for good. Only the address follows: an answer that names another workspace or user for a known key is ignored. A view of links made before the rename is then refused, also offline, and its links must be opened again. Rows and field edits of an app version from before #3441 that were not taken over yet stay where they are, since only their old address proves whose they are.
- **After S2, a sync without a config** (`sync.incremental`, `sync.full`): the settings file can still hold the query of the view shown before. When the active view names its issues, its own query counts. An ordinary view behaves as before.

- **S6, `BuildPlaces` is in `Sync/`:** it needs `ConfiguredPlace` and the sign-in check there, and `Tracker/` may not include `Sync/`.
- **S6, spans instead of a `Claimed` text:** each link carries where it is, and `WithoutTrackerLinks` writes an ordinary address of the same length over it. The Jira reader then sees every other byte at its old place.
- **S6, links that are counted but not opened:** besides a number followed by a non-ASCII byte, also one followed by `...`, a Linear title with an escape or a dot segment, and a Plane link with more after the key. Each is one of the tracker's own links, so dropping it without a word would break B1.
- **S6, addresses still left to the Jira reader:** forms the strict grammar refuses, and `?selectedIssue=KEY` on a tracker's server. They act as before this item: at most the dialog about an unknown Jira site, which adds and asks nothing by itself.
- **S7, which view opens** is one value for all trackers, `OpenedView`; Jira fills it from its own plan.
- **S7, a changed list:** the search box and the views editor say, before Enter, that such a view would show nothing. It is a warning; the clients refuse the query.
- **S7, the message about the first answer** says which issues were not returned only when each was answered and one came. For no issue at all, an unanswered issue and a refused view the sync already has its own message, and a second one would repeat or contradict it.
- **A13 says "reads no issue", not "sends nothing":** a pane asks the configured server for its field lists whatever its view is. For a refused Plane view that request names the project of the view. It goes to the server and account in the settings, as before this item. Skipping it is in `Spawned.md`.
- **S8, the list of fixed keys:** `Config/FixedShortcuts.h` and its French text say "issue links" too, as the guide does; a test holds the two together.
- **S8, no new driver and no fixture per tracker:** the new cases run in `test-ui-jira-link-gesture.sh`, so CI starts no more apps and the credential scan covers them. `NamedViewFakeClient` stands for the three trackers in every run on a Jira fixture. The fixture backends of `src/Tracker/` are not changed: the scripted-server tests of PR 1 cover the real clients.

- **S8, `QA.md`** was written only after the review of the finished work. Its steps are also in the backlog entry named under § Verification (actual), which stays after the close.
- **S8, three planned UI cases are missing:** the empty request log for refused addresses (A2), a paste with a GitHub pane focused (A4), and a view reopened after its place changed (A13). Unit and scripted-server tests cover the rules. A4 and A13 are in `Spawned.md`.

- **S9, the trash:** `includeArchived` also brings back issues that were deleted less than 30 days ago. The read asks for `trashed` and drops them, or a view would show a deleted issue as an open one.
- **S9, all reads by key:** they share one function, so a re-read after an edit, the details of an issue that left a view, and the parents loaded beside an ordinary view get archived issues too. Lists and sub-issues still leave them out. The parent of a listed issue therefore shows even when it is archived, and an offline edit of an issue archived meanwhile is compared and sent, where it was retried and then put to the user.

## Verification (actual)

PR 1:

- **Unit and scripted-server tests** cover A6 to A9 and A13 for the three trackers: see `NamedIssueView`, `NamedIssueSync`, `PaneRowRule`, `TrackerWebAddressPure`, `GitHubNamedIssues`, `PlaneRefresh` and `LinearRefresh` in `tests/Core/`, and the pane cases in the two `AppControllerPane…posix` files. Results are in the PR.
- **Broken on purpose:** each guard of the three clients was removed once, and a test failed. One exception: the cancel check in `AdoptProjectOfNamedView` covers a race no test reaches.
- **Reviews:** `code-review` and `security-review` of every slice; no finding above Low is open.
- **Not checked:** nothing ran against a live tracker (A12). The criteria about pasted links (A1 to A5, A10, A11) belong to PR 2.

PR 2:

- **A1 to A5, A9 to A11:** `TrackerLinkGesturePure`, `TrackerLinkPlaces` and `LinkGestureTrackers` in `tests/Core/`, `fuzz_tracker_links`, and `tests/ui/tracker_link_gesture.test.cpp`. The Jira cases pass unedited. Results are in the PR.
- **Not checked:** A12, one real link per tracker. Tracked in `docs/self-improvement/categories/test/2026-12-30-tracker-links-live-qa-not-run.md`.

PR 3:

- **B4.1 for archived issues:** the "Linear archived issues" cases in `tests/Core/LinearRefresh.test.cpp`, against a server that follows Linear's schema: archived issues only on request, trashed ones among them. `requests-linear.snap` has the new request. Results are in the PR.
- **Not checked:** a real archived issue (QA step 6). Tracked in `docs/self-improvement/categories/test/2026-12-30-tracker-links-live-qa-not-run.md`.
