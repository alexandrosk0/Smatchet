# 04 · Open GitHub, Linear and Plane links in a new view — Plan

Implements `2-design.md` (C1 to C8) for `1-specification.md`. Paths are relative to `Source/Core/` unless they start with another top-level directory.

## Context

The link gesture opens Jira links only. The other three clients can read a list of keys, but no saved view can name one. After this lands, a link in the tracker's own place opens in a `Links: …` view on any tracker.

## Approach

Teach the clients to serve a view that is a list of keys, then add the link reader, then connect the gesture. Characterization tests land before each product change.

## PRs

| PR | Slices | Why separate |
|---|---|---|
| **1. Views that name several issues** | S0a, S1 to S4 | Useful alone (typed queries), and it holds all pruning risk |
| **2. Links from the other trackers** | S0b, S5 to S8 | All handling of untrusted text |
| **3. Archived Linear issues** | S9 | New request shape, waits for #3408 |

PR 1 changes which request a `key in (…)` query causes. Before it merges, check whether the snapshots of #3408 contain such a query; if they do, wait and regenerate them.

## Interface contracts

- `TrackerIssueFetchSummary` gains `bool NamesItsIssues = false` (`include/ITrackerIssueReader.h`). Written by three clients through `PublishNamedIssues`, read by `TicketSyncService::RunFullFetch`. Jira never sets it.
- `JqlToGitHubResult` gains `std::vector<std::string> KeyList`. `JqlToLinearResult` gains `KeyList` and `std::string Workspace`.
- `FetchIssuesForKeysViaRestApi` gains a last parameter, `std::vector<std::string>* outMoved = nullptr`. Null keeps today's error on a redirect.
- Private `ReadNamedIssues(cfg, keys, shouldCancel)` on the three clients, returning `Result<NamedIssueRead, TrackerError>`.
- `SmatchetUI::addOrReuseLinkView` takes `const linkgesture::OpenedView&`. One caller.
- New units as in design C5. **No** change to any virtual, command, config key, MCP schema, Lua binding or stored format.

**Chokepoints:** for the hierarchy walk it is `RunFullFetch`, not the two walk functions. For Linear's monitor reads it is `FetchWholeViewViaGraphQl`, used by both `FetchIssuesChangedSince` and `FetchIssueKeysForView`. For GitHub it is `FetchWholeView`.

## Changed behaviour, its tests, and what lands first

| Old behaviour | Existing test | Characterization to add |
|---|---|---|
| GitHub drops `key in (…)` and reads the repository | `GitHubQueryFromJql.test.cpp:456-490` (one key only) | **S0a:** the list form warns and leaves `KeyFilter` empty |
| Linear drops `key in (…)` | `LinearQueryFromJql.test.cpp:137,155` | **S0a:** the warning, and an empty filter |
| Plane ignores an array `key` | `PlaneIssueMappingPure.test.cpp:463` | **S0a:** a view with an array streams the whole project (`PlaneIssueSearchHttp`) |
| One GitHub 301 fails a read by key | none found | **S0a:** 200 and 301 together give an error. Stays true for `FetchIssuesForKeys` |
| A refused Plane project is only logged | `PlaneRefresh.test.cpp:652` | none |
| Parents and sub-issues follow every full fetch | `TicketSyncService.test.cpp` | **S0a:** both walks run when the new field is absent |
| `BuildQueryBrowseUrl` opens a search for a list | none for a list | **S0a:** pins today's search page |
| A Plane address is read as a Jira link | none found | **S0b:** `JiraLinkGesturePure.test.cpp` |
| GitHub and Linear addresses count as "not Jira" | host and route cases of the same file | **S0b:** one case per address form |
| Link view and pane are fixed to Jira | `ViewsAddOrFindInBucket`, `LinkGestureSession`, bucket E `JiraLinkGesture` | none |

Characterization commits change test files only and are green on unmodified code. S1 to S6 update the cases whose behaviour they change, and the PR body names them.

## Slices

Each slice builds and passes tests alone. PR 1 order: S0a, S1, then S2 to S4 in any order. PR 2 order: S0b, S5, S6, S7, S8.

### PR 1

**S0a — characterization.** Owner Tracker and Sync tests. The rows above.

**S1 — the shared read result and the skipped walk.** Owner Sync, with one Tracker header. These stay together because the field has no use without its reader.
- Files: `include/ITrackerIssueReader.h`, new `include/Tracker/NamedIssueView.h`, `src/Sync/TicketSyncService.cpp`, `src/Sync/AGENTS.md`.
- Tests: `TicketSyncService.test.cpp` (no walk, nothing pruned when incomplete, other rows dropped when complete), new `tests/Core/NamedIssueView.test.cpp`.
- Invariants: `FullSyncCompleted` is true only when every key was answered. A read error keeps its kind.

**S2 — Linear.** Owner Tracker. *Security review.*
- Files: `LinearQueryFromJql.{h,cpp}` (`HandleKey`, a `workspace` clause), `LinearIssueSearch.cpp` (guard in `FetchIssuesViaGraphQl` and `FetchWholeViewViaGraphQl`), `LinearClient.{h,cpp}`, new `TrackerWebAddressPure.{h,cpp}` (`LinearWorkspaceSlug`), `src/Tracker/AGENTS.md`.
- Tests: `LinearQueryFromJql`, `LinearIssueSearchHttp`, `LinearRefresh`, `QueryFacetClausesPure`.
- Invariants: place checked before any request; a row whose `url` names another workspace is an error; `KeyClauses` and `KeepWantedRows` reused.

**S3 — GitHub.** Owner Tracker. *Security review.*
- Files: `GitHubQueryFromJql.{h,cpp}`, `GitHubIssueSearch.{h,cpp}`, `GitHubClient.{h,cpp}`, `GitHubBrowseUrls.cpp` (list handling; `GitHubWebHost` moves out), `TrackerWebAddressPure`.
- Tests: `GitHubQueryFromJql`, `GitHubIssueSearchHttp`, `GitHubClientHttp`, `GitHubRefresh`.
- Invariants: every key in the configured repository, else refused unsent; a redirect is unanswered, never gone; the remembered repository spelling sits under a mutex; board values are added as in `FetchIssuesForKeysCancellable`.
- `GitHubClient.cpp` (1,531 lines) and `GitHubIssueSearch.cpp` (1,129) are at or near the 1,200-line warning, so `ReadNamedIssues` goes to a new `GitHubNamedIssues.cpp`.

**S4 — Plane.** Owner Tracker. *Security review.*
- Files: `PlaneIssueMappingPure.{h,cpp}`, `PlaneClient.h`, `PlaneIssueSearch.cpp` (branch only; it has 1,143 lines), new `PlaneNamedIssues.cpp`, `PlaneFieldCatalog.cpp` (`NormalizePlaneWebBase` moves out).
- Tests: `PlaneIssueMappingPure`, `PlaneIssueSearchHttp`, `PlaneRefresh`, `PlaneProjectScope` (the pill keeps `key` and `place`), `PlaneQuerySuggestEnginePure`.
- Invariants: the first project is resolved as the view's project (`ResolveFetchProject`, `ofView`), so catalog and edits work; a 403 project gives unanswered keys; `place` compared before any request.

### PR 2

**S0b — characterization.** Owner Tracker tests.

**S5 — shared grammar.** Owner Tracker. *Security review.*
- Files: new `HttpsAuthorityPure.{h,cpp}`, `JiraLinkGesturePure.cpp`, `tests/CMakeLists.txt` (two source lists, near lines 183 and 844), `tests/fuzz/CMakeLists.txt`.
- Pure move. Every existing Jira unit, fuzz and UI test passes unedited.

**S6 — reader and planner.** Owner Tracker. *Security review.*
- Files: new `TrackerLinkGesturePure.{h,cpp}` and `TrackerLinkPlaces.cpp`.
- Tests: new `tests/Core/TrackerLinkGesturePure.test.cpp` and `TrackerLinkPlaces.test.cpp`; new `tests/fuzz/fuzz_tracker_links.cpp` with a corpus.
- Fuzz properties: caps; key shape; no byte of a rejected link in any output; keys and query within the limit; order of links does not change the query; with no place, `ParseLinkText` sees the original bytes; masking changes nothing in the Jira result but the count of other links, except for claimed Plane addresses.

**S7 — gesture, view and pane.** Owner Ui. *Security review.*
- Files: `include/Ui/LinkGestureSession.h`, `include/Ui/SmatchetUI.h`, `SmatchetLinkGestureUi.cpp`, new `SmatchetLinkGestureTrackers.cpp`, `SmatchetViewsDashboardUi_LinkView.cpp`, `SmatchetGridPaneWindows.cpp`, `SmatchetLocalization.cpp`.
- Symbols fixed to Jira today: `kJiraBackend` (`SmatchetLinkGestureUi.cpp:427` and `StepAwaitPane`), `kJiraBucket`, `"Jira"` in `SeedLinkGesturePane`, `LinkToastTitle`, `ToastTitle`, `ReportAnswer`, the `AuthRejected` branch.
- Invariants: places read again at Commit and at AwaitPane; the Jira path keeps its stages, dialogs and texts; no new `AppController.h` include; no blocking call.
- Tests: `LinkGestureSession.test.cpp`, `ViewsAddOrFindInBucket.test.cpp`.

**S8 — UI tests, docs, QA.** Owner Ui.
- Files: `src/Tracker/TrackerFixtureBackendBase.cpp` and the GitHub, Linear and Plane fixture backends (honour a key list, record requests), new `tests/ui/tracker_link_gesture.test.cpp`, new `scripts/dev/test-ui-tracker-link-gesture.sh` (sentinel scan as in the Jira driver), fixtures, `scripts/dev/perf-scenario-map.json`, `docs/guides/keyboard-shortcuts.md`, `docs/CONTEXT.md`, `QA.md`.

### PR 3

**S9 — archived Linear issues.** Owner Tracker. *Security review.*
- `includeArchived: true` on the read by key only, regenerated snapshots, one HTTP test. Waits for #3408.

### Locks

`att-w3-s7b-comments` holds `SmatchetLocalization.cpp`, `docs/guides/keyboard-shortcuts.md`, `tests/ui/CMakeLists.txt`, `tests/ui/ui_tests_registry.cpp` and `AppController.h`. S7 and S8 need the first four. PR 1, S5 and S6 do not touch any of them. Check with `locks-show.sh` before S7.

### After implementation

The agent that ships a slice fills `## Implementation log`, `## Deviations from plan` and `## Verification (actual)` in this file.

## Existing utilities reused

- `FetchIssuesForKeysViaGraphQl`, `FetchIssuesTogether`, `FetchIssuesForKeysViaRestApi`, `PlaneClient::FetchIssuesForKeysCancellable`: the reads.
- `StreamedPageEmitter`, `CollectStreamedTickets`: emission and the unstreamed form.
- `ParseGitHubIssueKey`, `ParseLinearIssueKey`, `PlaneProjectIdentifierOfKey`, `ParseInList`, `EndsUrlToken`.
- `Views::AddOrFindInBucket`, `PaneAddRequest`, `SeedNewPaneOwnedTicketIds`, `ResolveFirstFetch`, `SyncSessionStats`.

## Extraction sizing

S5 moves about 90 lines out of `JiraLinkGesturePure.cpp` (707). S3 and S4 move one small function each. New stage code goes to a new file, so `SmatchetLinkGestureUi.cpp` (880) stays under 1,200.

## UX Pillar callouts

- **Performance:** one scan per paste or drop, bounded at 64 KiB. Nothing runs per frame.
- **UI never freezes:** no request or file read on the UI thread. Every read runs on the sync or monitor worker.
- **Never crash:** bounded input, fuzzed, JSON through `json_safe`.
- **Accessibility:** no new dialog; new keys are none.
- **Offline-first:** cached rows first, no pruning on an incomplete read, error kinds kept.

## Perf-review-system gates

1. **PR-fast:** `idle`, the scenario already mapped to the link gesture. Add the new pure files to that map entry.
2. **Pillar 2 scanner:** no new sync I/O reachable from drawing.
3. **Dispatcher drain:** not touched.
4. **Visible cue:** no new stall.
5. **Markers:** none added.

Request cost: a named view of 20 pull requests costs about 21 requests per monitor poll. `FetchIssueKeysForView` adds none.

## Risks / non-goals

Design § Risks and the residual in C4. Non-goals are the specification's list, plus: routing `key = …` through the read by key, remembering the site of a Jira view (DEF-03), and focusing an already open pane (IDEA-08).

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
| A9 settings change | A: client refuses before sending. E: settings edited between paste and Commit |
| A10 no workspace address | A: `PlaceGap`. E: message names the setting. Also the team-key case |
| A11 fuzz and log | F: new target. E: sentinel scan of the driver |
| A12 live | Q |

More bucket A cases: 301 beside 200; all keys 404; 21 keys; a Linear row of another workspace; repository spelled in another case, then a monitor cycle; `key` array plus the project pill.

- **Test-first:** the table above; the PR body carries the `test-first:` line.
- **Build gate:** `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12`, plus the Linux test build.
- **Lint:** `bash agent-layer/agents/scripts/project/test-lint-rules.sh --diff origin/develop`.
- **Docs:** `scripts/dev/test-docs.sh`.
- **Reviews:** `code-review` per commit, `security-review` on S2 to S7 and S9.
- **Stress-test:** `grill-with-docs` before sign-off.

### Probes before the first edit

1. Does #3408 snapshot a `key in` query, or a Linear read by key?
2. When an open pane is switched to a named view that stays incomplete, do rows of the previous view remain until the next monitor cycle? If so, S1 adds a test and limits the roster to the named keys.
3. Do the facet chips show a `key in (…)` clause as one plain chip?
4. Can GitHub, Linear and Jira fixtures be active in one run, as A4 needs?

## QA (live accounts only)

- **1.** Paste one real link per tracker => its issue opens in a `Links: …` pane.
- **2.** Paste a GitHub pull request and a closed issue together => both show.
- **3.** Paste a link to a GitHub issue that was moved to another repository, with one that was not => the second opens, and the message says one could not be read.
- **4.** Paste a Linear link copied from the browser, with its title => it opens.
- **5.** Paste a Linear issue that has moved to another team, by its old link => note what comes back.
- **6.** Paste an archived Linear issue => not returned before S9, shown after it.
- **7.** Paste two Plane links of different projects on a self-hosted server => both open, and a status edit works on each.

## Open questions

- User, at sign-off: bare keys stay Jira only (specification, Q2).
- Probes 1 to 4 above.

## Out of scope (flagged, not designed)

- The specification's list.
- `api.<name>.ghe.com` web addresses: `GitHubWebHost` does not map them, so links there never match.

## Implementation log

*(filled after each slice)*

## Deviations from plan

*(filled after each slice)*

## Verification (actual)

*(filled after each slice)*
