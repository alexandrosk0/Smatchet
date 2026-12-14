# 02 · Open dragged or pasted Jira links as a view — Plan

Implements `2-design.md` (components C1–C10) for `1-specification.md`. Written to the shape of the
plan template (`docs/plans/active/_plan-template.md`); sections that do not apply say why. Paths
are relative to `Source/Core/` unless they start with another top-level directory.

> **Scope change (2026-12-11, user decision, after sign-off).** The Windows OLE drop target and the
> standalone host wiring (slices S6 and S7, items 8, 9, 22–25 and 35, the Windows unit test, the
> `Windows drag` QA scenario and acceptance A10) are **not built in this item**: another session
> holds plan lock `att-w3-s6b-drop-target` on those files for the attachments plan's S6b. They
> move to a follow-up that widens S6b's target once it has merged (`Spawned.md`). The rows are
> kept below, marked *(follow-up)*, so the follow-up starts from them.

## Context

A Jira link that arrives from outside (a chat message, an e-mail, a browser tab) cannot be opened
in Smatchet today: a paste with no cell selected does nothing, a dragged link is refused by
Windows and produces "File not opened" on Linux. After this lands, dropping or pasting Jira links
opens them as a saved view in a new pane, and a link to another Atlassian Cloud site can add that
site with one consented click.

## Approach

Three pure units carry every decision made on untrusted input (`jira_links`, `droptext`,
`linkgesture` predicates; bare keys, C10, extend the first and add one Core-root worker unit), so they are unit-tested, fuzzed and built in the TSan subset on Linux.
A UI-thread state machine drives the existing machinery (extra Jira sites, `PaneAddRequest`,
`switchActiveJiraSite`, the per-pane sync) from latched session state. One new Win32 TU registers
the OLE drop target the attachments plan specified as contract 20, widened to accept text.

## Interface contracts

Signatures are in the design; this is the list of shared surfaces that change.

1. **New** `smatchet::jira_links` (`include/Tracker/JiraLinkGesturePure.h`) — design C1.
2. **New** `smatchet::droptext` (`include/DroppedTextPure.h`) — design C2.
3. **New** host seam `smatchet::ui::PostLinkTextDrop`, `OsDropAcceptable`,
   `LinkTextDropAcceptable` (`include/Ui/SmatchetLinkGesture.h`) — design C3.
4. **`Views`** gains `AddOrFindInBucket` and `FindInBucket` (`include/Views.h`) — design C5. No
   `ViewDefinition` or views-file shape change.
5. **`smatchet::sync::SyncSessionStats`** gains `TrackerErrorKind ErrorKind` (additive, default
   `None`). Hop by hop: `TrackerIssueFetchSummary::Error.Kind` →
   `TicketSyncService` active-session `FetchErrorKind` (same mutex as `FetchErrorTransient`) →
   the recorded stats → `AppController::GetPaneLastSyncSessionStats` (returns the struct by value;
   no signature change) → `linkgesture::ResolveFirstFetch`.
6. **`sync.stats` command output** gains the string key `errorKind` (additive MCP/CLI wire change;
   `docs/guides/mcp.md` and `docs/guides/cli.md` updated where they list the fields).
7. **`smatchet::FileDropTargetSink`** and `InstallFileDropTarget` / `RemoveFileDropTarget` /
   `FileDropTargetActive` (`include/Win32FileDropTarget.h`): the attachments plan's contract 20,
   widened by `Text`, `Blocked`, `TextBlocked` — design C8. That plan is edited in this PR.
8. **`UiDrawSession`** gains `linkGesture`, `lastPaneAddCreatedId`, `preferencesRevealJiraHost`
   (in memory only).
9. **Persisted configuration**: an added site is an ordinary `JiraBackends` extra with empty
   e-mail and token. No format change.
10. *(S9)* `jira_links` gains `ParsedLinks::{BareKeys, BareKeysOnly, BareKeyCapHit}`,
    `JiraLink::FromBareKey`, `GesturePlan::BareKeysDropped`, `SiteProjects`, `BareKeyResolution`,
    `ResolveBareKeys`, `ChooseSiteAuthority`, `KnownSiteVerdict`, `ProjectOfKey`; `PlanGesture` keeps its signature.
11. *(S9)* New Core-root unit `known_projects` (`include/KnownJiraProjects.h`): `KnownProjectsJob`,
    `KnownProjectsRequest`, `ReadKnownProjects`. It reads the lookup cache and the ticket ids and may
    write the saved project list (through `projects::LoadProjectList`, as the picker does).
12. *(S9)* `AppController::SyncCacheShared()` (read-only accessor); `UiDrawSession` is unchanged
    (the job lives on `linkgesture::Session`).

No `ITracker*` role interface, Lua binding or new command is added.

## Files to modify

### Tracker (strict zone)
1. `include/Tracker/JiraLinkGesturePure.h` — **new**, C1.
2. `src/Tracker/JiraLinkGesturePure.cpp` — **new**, C1 (about 320 lines; tokeniser, authority
   grammar, classify, plan, JQL and name builders, each its own function under the 120-line and
   30-branch caps).

### Sync and Commands (strict zones)
3. `include/Sync/SyncSessionStats.h` — `ErrorKind`.
4. `include/Sync/TicketSyncService.h`, `src/Sync/TicketSyncService.cpp` — carry, reset and copy
   the kind beside `FetchErrorTransient` (about ten one-line edits; the TU is already over 1,200
   lines, no logic is added to it).
5. `src/Commands/Builtin/BuiltinCommands_Sync.cpp` — `errorKind` in `sync.stats`.

### Views
6. `include/Views.h`, `src/Views.cpp` — `AddOrFindInBucket`, `FindInBucket` (C5).

### Core root
7. `include/DroppedTextPure.h`, `src/DroppedTextPure.cpp` — **new**, C2.
8. *(follow-up)* `include/Win32FileDropTarget.h`, `src/Win32FileDropTarget.cpp` — widened per C8.
9. *(follow-up; S6b's item 41)* `src/Win32PickFiles.cpp` — `needUninit = SUCCEEDED(coinit)`.
10. `src/SmatchetLocalization.cpp` — the `link_gesture.*` rows (English and French).

### Ui
11. `include/Ui/SmatchetLinkGesture.h`, `src/Ui/SmatchetLinkGestureDrop.cpp` — **new**, C3.
12. `include/Ui/LinkGestureSession.h` — **new**, C4 (plain data and pure predicates).
13. `src/Ui/SmatchetLinkGestureUi.cpp` — **new**, C4 and C9 (state machine steps, the two
    dialogs, the paste hook, toast composition; no `AppController.h`).
14. `src/Ui/SmatchetViewsDashboardUi_LinkView.cpp` — **new**, `SmatchetUI::addOrReuseLinkView`.
15. `include/Ui/SmatchetUI.h` — seven private members (design C4; the seventh is S9's `startLinkGestureProjectLookup`).
16. `include/Ui/SmatchetUiSession.h` — the three session fields.
17. `src/Ui/SmatchetUI.cpp` — `DrawScope` at the top of `Draw`; `applyPendingLinkGesture` after
    `applyPendingViewDelete`; `noteLinkGesturePasteChord` and `drawLinkGestureDialogs` at the end
    of the desktop path; `SetLinkTextDropAcceptable(false)` on the mobile path.
18. `src/Ui/SmatchetGridPaneWindows.cpp` — the pane-add wrapper records
    `d.lastPaneAddCreatedId`; `serviceLinkGestureWatches`; `linkGestureSiteSwitchSafe`; and, for S9,
    `startLinkGestureProjectLookup`.
19. `src/Ui/SmatchetFileDrop.cpp` — `PostFileDrop` runs `SplitDroppedEntries` first.
20. `src/Ui/SmatchetPreferencesUi_Shell.cpp`, `src/Ui/SmatchetPreferencesUi_detail.h` —
    `OpenPreferencesAtJiraSite`, `ConsumePreferencesRevealRow`, `PreferencesNoteJiraSiteAdded`.
21. `src/Ui/SmatchetPreferencesUi.cpp` — two reveal call sites, and the reset clears the request.

### Standalone host *(follow-up)*
22. `Source/Standalone/StandaloneBoot_detail.h`, `Source/Standalone/StandaloneBoot_detail.cpp` —
    `InstallFileDrop` / `RemoveFileDrop`; `MarkdownFileDropCallback` returns early while the
    target is active.
23. `Source/Standalone/StandaloneTouchBridge.cpp` — call the two helpers from the bridge
    install and uninstall.
24. `Source/Standalone/StandaloneAppBootstrap.cpp` — `TeardownPartialBoot` uninstalls the bridges
    before the window is destroyed.
25. `Source/Standalone/main.cpp` — the same on the `InitAppAndPlugins` failure path (one line).

### Tests and test support
26. `tests/Core/JiraLinkGesturePure.test.cpp`, `tests/Core/DroppedTextPure.test.cpp`,
    `tests/Core/LinkGestureSession.test.cpp`, `tests/Core/ViewsAddOrFindInBucket.test.cpp`,
    — **new**. *(follow-up)* `tests/Core/Win32FileDropTarget.test.cpp`: the text cases.
27. `tests/Core/TicketSyncService.test.cpp` — an `Auth` fetch yields `ErrorKind == Auth`.
28. `tests/CMakeLists.txt` — each new test with the production `.cpp` it needs in `SmatchetTests`;
    the three pure ones also in `SmatchetTsanTests`; `shell32` beside `ole32` for the test
    executable if the Windows link asks for it.
29. `tests/fuzz/fuzz_jira_link_gesture.cpp`, `tests/fuzz/fuzz_dropped_text.cpp`,
    `tests/fuzz/CMakeLists.txt`, seed corpora under `tests/fuzz/corpus/` — **new**.
30. `tests/support/RequestedDomainLog.h` — **new**; `tests/support/FakeTrackerClient.h` records
    the domain of each call into it.
31. `tests/support/JiraFakeTrackerFixture.cpp` — a `fetchErrorKind` fixture key, and a hold on
    `mutations.updateIssueFields` (on the model of the comment-post hold in
    `tests/support/FakeTrackerClient.h`) so a test can keep a field edit in flight;
    `tests/fixtures/jira_backend/link-gesture-basic.json`,
    `tests/fixtures/jira_backend/link-gesture-auth-reject.json` — **new**.
32. `tests/ui/jira_link_gesture.test.cpp` — **new**; `tests/ui/CMakeLists.txt`,
    `tests/ui/ui_tests_registry.cpp`.
33. `scripts/dev/test-ui-jira-link-gesture.sh` — **new** driver (the deterministic-backend driver
    with this group's filter and fixtures, plus the sentinel scan of the session log);
    `.github/workflows/build-and-test.yml` — the driver joins the bucket-E loop.
34. `scripts/dev/perf-scenario-map.json` — the new TUs map to `idle`.

### Bare keys *(S9, added 2026-12-12; design C10)*
39. `include/Tracker/JiraLinkGesturePure.h`, `src/Tracker/JiraLinkGesturePure.cpp` — `BareKeys`,
    `BareKeysOnly`, `BareKeyCapHit`, `JiraLink::FromBareKey`, `GesturePlan::BareKeysDropped`, the
    bare-key scan, `SiteProjects`, `BareKeyResolution`, `ResolveBareKeys`, the exported
    `ChooseSiteAuthority` and `KnownSiteVerdict` (both extracted from `PlanGesture` /
    `DecideKnownSite`), `ProjectOfKey`. Each function stays under the caps; the scan is its own function.
40. `include/KnownJiraProjects.h`, `src/KnownJiraProjects.cpp` — **new**, Core root, in the model of
    `ProjectListLookup`: `KnownProjectsJob`, `KnownProjectsRequest`, `ReadKnownProjects` (saved list,
    cached ticket ids, one live list on the active site). No `AppController.h`.
41. `include/AppController.h`, `src/AppController_CatalogAndFieldEdit.cpp` — one accessor,
    `SyncCacheShared()`, beside `LookupCacheShared()` (a forward declaration of `ISyncCache`). No new
    `AppController.h` includer: the `app-controller-fan-in` gate stays at the merge-base set.
42. `include/Ui/LinkGestureSession.h`, `src/Ui/SmatchetLinkGestureUi.cpp` — `Stage::AwaitProjects`,
    the job on the session, `projectsTimedOut`, the 5 s wait, the 0.3 s cue, the messages;
    `src/Ui/SmatchetGridPaneWindows.cpp` — `startLinkGestureProjectLookup` (item 18);
    `include/Ui/SmatchetUI.h` — its declaration (item 15). `SmatchetLinkGestureUi.cpp` gets no
    `AppController.h` include.
43. `src/SmatchetLocalization.cpp` — the new rows (EN/FR): unknown project, could-not-check, looking up,
    and the result-toast clause.
44. Tests: `tests/Core/JiraLinkGesturePure.test.cpp` (scan, resolver and re-plan tables),
    `tests/Core/LinkGestureSession.test.cpp` (the stage, the cue, the deadline),
    `tests/Core/KnownJiraProjects.test.cpp` — **new** (the reader's rules on fakes: both sources, the live list's
    gates, the single-flight latch, failures) and `tests/Core/KnownJiraProjectsLocalCache.posix.test.cpp` —
    **new** (the same reader over a real `LocalCacheManager`: the keys line up, offline, another account), `tests/fuzz/fuzz_jira_link_gesture.cpp` (bare-key
    invariants), `tests/ui/jira_link_gesture.test.cpp` (bucket-E cases below), a project-list entry in
    the fixtures under `tests/fixtures/jira_backend/`; `tests/CMakeLists.txt` for the new tests.

### Docs
35. *(follow-up)* `docs/plans/active/input-ux-w3-attachments-drop-paste.md` — contract 20 and items 38, 40, 41
    marked implemented by this item with the three deviations; item 39 retired; the S6b handoff
    reduced to what is left (design C8).
36. `docs/guides/keyboard-shortcuts.md` — Ctrl+V / Shift+Insert with no selection opens Jira
    links; the consent dialog's keys.
37. `docs/CONTEXT.md` — the terms *link gesture* and *additional Jira site*, if the
    `grill-with-docs` pass confirms them.
38. `Source/Core/src/Tracker/README.md` and the Ui orientation, where the subsystem-docs gate asks
    for a touch.
45. *(S9)* `docs/CONTEXT.md` (*Link gesture* now also covers bare keys; the new term *Known project*),
    `docs/guides/keyboard-shortcuts.md` (a clipboard holding a known project's key opens it), and
    `QA.md` regenerated from § QA at the end of S9.

## Existing utilities reused

- `TrackerParseExplain::ParseIssueReference`, `LooksLikeProjectIssueKey`
  (`include/Tracker/TrackerFieldValueParseExplain.h`) — the path and query readers.
- `tracker_jql::QuoteLiteral` (`include/Tracker/JqlEscape.h`).
- `jira_backends::AddExtra`, `FindByHost` (`include/Config/JiraBackendInstancesPure.h`) —
  `AddExtra` gets its first production caller.
- `PaneAddRequest` and its consumer (`include/GridPane.h:38`,
  `src/Ui/SmatchetGridPaneWindows.cpp:134`); `SmatchetUI::switchActiveJiraSite`.
- `clipboard::ParseDropFilesBlock`, `clipboard::Utf16ToUtf8Strict`
  (`include/ClipboardImagePure.h`).
- `SmatchetDialogScope.h` (`BeginDialog`, `ConfirmFooter`, `ConsentFooter`),
  `SmatchetToastManager::Push`, `SmatchetLocalization::T` / `Format`.
- The `RenderPre` context-hook pattern of `SmatchetToastManager::HandleUndoShortcut`
  (`src/Ui/SmatchetToast.cpp:146`); the `QueryRejectWatch` guard
  (`include/Ui/GridSearchBoxPure.h:240`).
- `ui::PostFileDrop` / `PostFileDragOver` / `PostFileDragLeave` (`include/Ui/SmatchetFileDrop.h`).

## Extraction sizing

N/A — nothing is extracted or split; all logic goes to new TUs.

## UX Pillar callouts

- **Pillar 1:** with no gesture pending the cost is two reads at the top of `Draw` and, at its
  end, two modifier-key reads plus one flag write. No per-cell or per-row code is touched.
- **Pillar 2:** no new blocking call on the UI thread. The only save is the existing blocking
  `ConfigManager::Save` inside `switchActiveJiraSite`. *(S9)* The bare-key lookup is one worker task
  (cache reads and, for a keys-only text online, one project-list call to the active site); the UI
  thread starts it and polls an atomic, with a 5 s bound and a 0.3 s cue. The OLE target calls into the drag source (`QueryGetData` at
  `DragEnter`, one `GetData` at the drop), on the UI thread as the protocol requires, each marked
  with its `est-latency`; the OS drag cursor is the cue. The new pane shows the grid's normal
  loading cue.
- **Pillar 3:** every input is bounded before it is parsed; the parser and the two decoders are
  fuzzed; the OLE data object is treated as hostile (design § Trust boundary checklist).
- **Pillar 4:** both dialogs are keyboard-complete through the dialog scope (Esc, Enter, Tab).
- **Pillar 6:** the view and pane exist offline and show cached rows; no loading-only state is
  added; adding a site offline is a configuration write only. *(S9)* Offline, a bare key is decided
  from the saved project list and the cached ticket ids; a failed or missing answer is "could not be
  checked", never cached as "unknown", and a live list that fails keeps the saved one.

## Perf-review-system gates

1. **PR-fast CI** — fires: `idle` (the per-frame gates) and `priority-grid-scroll` (the pane
   windows TU). The map gains the new TUs (item 34).
2. **Pillar 2 static scanner** — no new sync I/O reachable from `ImGui::*`. The OLE calls are
   reached from the message pump and are annotated.
3. **Dispatcher drain** — not touched.
4. **Visible-cue harness** — no new stall path over 100 ms.
5. **Marker inventory** — no new `SMATCHET_UI_PERF_SCOPE` marker.

Pre-push: the perf guide's gate-check against `idle`, on a machine that can run it (not this
authoring tier; the PR-fast lane is the check of record).

## Risks / non-goals

Design § Risks and residuals, plus:

- **Gates this diff meets:** `app-controller-fan-in` (the gesture TU must not include
  `AppController.h`; the two helpers that need it live in `SmatchetGridPaneWindows.cpp`),
  `tu-line-ceiling` (advisory on the five touched over-size TUs), `duplication` (the lock and
  medium guards in the Win32 TU are written once there, not copied from the clipboard TU's bodies),
  `no-ui-include-in-domain` (the Tracker unit includes nothing from `Ui/`), `include-cycle`,
  `function-too-long` / `function-too-branchy`, the test-delta gate (Windows-only code is covered
  on Windows CI only).
- **Save format:** none changes. **MCP wire:** one additive key. **Localization:** new keys only.
- **Non-goals:** the spec's Out of scope list.

## Implementation handoff

One branch, `claude/jira-link-drop-paste-view`, one PR: S1–S5 and S8 (paste, the X11 drop, the
seam). S6–S7 are the follow-up's, with item 35, the Windows part of item 28 and the
`Windows drag` QA scenario.

- **S1 — parser.** Owner: Tracker. Write set: items 1, 2, the parser test, its fuzz target, and
  their entries in items 28 and 29. Decisions: own authority grammar; `ParseIssueReference` for the key only; own
  list-form `BuildKeyInJql`. Order: first.
- **S2 — error kind and test seams.** Owner: Sync (the Commands line rides with it because the
  field and its wire exposure land together). Write set: items 3–5, 27, 30, 31. Inventory:
  `TicketSyncService.cpp` at the `FetchErrorTransient` set, resets, copy and stats record.
  Order: independent of S1; before S5.
- **S3 — views insert.** Owner: Ui (the views store follows the Ui leaf's latch rule). Write set:
  item 6, its test, and its entry in item 28. Decisions: never activates; reuse by exact query; the active-bucket path is
  top-of-Draw only. Order: before S5.
- **S4 — drop helpers.** Owner: Core root, under the Ui leaf's rules. Write set: item 7, its test
  and fuzz target, and their entries in items 28 and 29. Order: before S5 and S6.
- **S5 — UI pipeline.** Owner: Ui. Write set: items 10–21, 32–34, the session test and its entry
  in item 28. Decisions:
  design C3–C6 and C9 as written; the dialog only writes `consent`; every configuration, view and
  pane mutation runs at the top of `Draw`; no blocking call added. Order: after S1–S4.
- **S6 — Windows drop target** *(follow-up, not this PR)*. Owner: Core root, under the Ui leaf's rules. Write set: items 8,
  9, the Windows test, `tests/CMakeLists.txt`. Decisions: design C8. Order: after S4 and S5's seam
  header. `security-review` before the PR is marked ready.
- **S7 — standalone host** *(follow-up, not this PR)*. Owner: Standalone (light zone, no leaf). Write set: items 22–25.
  Order: after S6.
- **S9 — bare keys** *(added 2026-12-12, same branch and PR)*. Owner: Tracker (scan, resolver) and Ui
  (stage), with one new `AppController` TU. Write set: items 39–44. Decisions: design C10 as written;
  a key becomes a link on a configured row's authority; the lookup is a worker job polled by an
  atomic; the live project list is asked only for the active site, online, from a Jira focused
  pane. Order: after S5. `code-review` and `security-review` on the delta; the amended spec,
  design and plan go through the panel's pre gate before any code.
- **S8 — docs.** Items 35–38; `Spawned.md`; `QA.md` generated from § QA at implementation end.

Every slice ends with the gates this tier can run (`test-lint-rules.sh --diff origin/develop`,
the doc suite, the posix core check, the TSan subset, the fuzz targets) and a `code-review` pass
before its commit; the whole diff gets `security-review`. This plan's § Implementation log,
§ Deviations and § Verification (actual) are filled as slices land.

## Verification

Bucket letters per the `test-authoring` skill.

| Acceptance | Automated | Manual (§ QA) |
|---|---|---|
| A1 | E `Paste_TwoFirstSiteLinks_CreatesViewAndFocusedPane`, `Paste_FromNonGridWindow_OpensView`; A parser tables | Paste |
| A2 | E `Paste_WithActiveCell_DoesCellPaste_NoView`, `Paste_InTextField_InsertsText_NoView`, `Paste_InCodeViewer_KeepsViewerPaste_NoView`, `ShiftInsert_SameGating`; A `GridHasNoSelection` | Paste |
| A3 | E `Paste_NoJiraLink_NoChange` (text with no key either), `BareKeys_UnknownProjectInSentence_NoViewNoToast`, `Drop_TextWithoutLink_Silent`, `Drop_MdFile_OpensPlanDocs`, `Drop_FileOverTestZone_ZoneClaims` (the test registers a zone through `FileDropZone`; no production zone exists until the attachments plan's S7a/S7b); A `SplitDroppedEntries` table (non-URL paths pass through unchanged, in order) | — |
| A4 | E `UnknownCloudHost_Consent_NoCallBeforeAdd_ThenAddSiteSavesExtra` (the `RequestedDomainLog` recorder: empty for the host before, present after; configuration unchanged before) | Second site |
| A5 | A host table (user-info, suffix, bare `atlassian.net`, IPv4, IPv6 literal, port, punycode, trailing dot, `%`, backslash, upper case, 253+ bytes, embedded control bytes, `http`); A plan table incl. first site not Cloud and two sites differing only by port (`AmbiguousSite`); fuzz invariants; E `UnknownNonCloudHosts_NoAddSite_NoConfigWrite` | — |
| A6 | A site-choice table; E `TwoSites_ActiveWins_OthersReported` | — |
| A7 | A cap tables (64 KiB cut drops the cut token, 201 URLs, 8193-byte token, key count at 511 bytes, key 65 + 11); fuzz `fuzz_jira_link_gesture` (asserts: Cloud hosts match the exact shape, every key matches the key shape, query ≤ 511 bytes, counts ≤ caps) and `fuzz_dropped_text`; E `OverCaps_CutAndReported` | — |
| A8 | A `BuildKeyInJql` sorted; A `AddOrFindInBucket` reuse; E `SameKeysOtherOrder_ReusesView` | Paste |
| A9 | A `ResolveFirstFetch` table; A sync-service `Auth` kind; E `AuthRejectOnFirstFetch_ShowsDialog` + the driver's sentinel scan of the session log | Second site |
| A10 *(follow-up)* | In this item: E `TextDropThroughSeam_OpensView`; A `DecodeUtf16TextBlock` and `ChooseDropEffect` tables. Follow-up: A (Windows) the drop target through a fake `IDataObject`: file drop forwarded with one leave; zero `GetData` while hovering; URL format preferred over text; files win over text; move-only gives none; blocked predicates give none; failed `GetData`; wrong `tymed`; oversize block truncated; call from another thread; elevated declines; double install; remove restores `WS_EX_ACCEPTFILES`; install after remove | — |
| A11 | Perf PR-fast `idle` | — |
| A12 | E `OpenPreferences_FromUnknownHost_NoPrefill`, `KnownSelfHostedInheritingRow_SwitchRefused`; A plan table | — |
| A13 | E `KnownSiteSwitch_WithPendingGridEdits_WaitsThenGivesUp` (the fixture holds `updateIssueFields`; the test asserts no switch before the hold is released, and the give-up after 2.0 s of clock time) | — |
| A14 | A scan table; A resolver table; A worker over fakes (`KnownJiraProjects.test.cpp`) and over a real cache (`KnownJiraProjectsLocalCache.posix.test.cpp`: ticket ids and a saved list, offline); E `BareKey_KnownFromCache_OpensView`, `BareKey_Offline_KnownFromSavedList_OpensView`, `TextDropThroughSeam_BareKey_OpensView` | Bare keys |
| A15 | A scan boundary table (`UTF-8`, `SHA-256`, `COVID-19` in a sentence, `ABC-123-456`, `browse/BLOOP-109`); E `BareKeys_UnknownProjectInSentence_NoViewNoToast`, `BareKeyOnly_UnknownProject_WarnsOnce` | Bare keys |
| A16 | E `BareKey_NeverCallsOrWritesUnknownHost` (the `RequestedDomainLog` recorder and a configuration compare); A plan table: a bare-key row whose row was removed before Commit is dropped, never `OfferAddSite` | — |
| A17 | A resolver table (chosen site knows / does not know; unknown chosen host; two sites); E `ResultToast_NamesCountHostAndLeftOuts` extended with one left-out bare key | Bare keys |
| A18 | A resolver and plan table (known only on a non-active site; inheriting row; a later row with its own account preferred over an unusable earlier one); E `BareKey_KnownOnlyOnOtherSite_SwitchesLikeALink` | Bare keys |
| A19 | fuzz `fuzz_jira_link_gesture` (bare keys ≤ 200, every key matches the key shape, none touches a cut) ; A cap and cut tables | — |
| A20 | A session test with a gated job and the clock (the stage ends at the deadline, late `Done` ignored, the cue after 0.3 s only with `LiveAsked`, the could-not-check wording after a timeout and offline); review of the UI path for no I/O | — |

Further bucket-E cases: `FirstAnswerFewerKeys_ToastsFoundNofM`, `FirstAnswerNone_ToastPointsAtPreferences`,
`QueryRejectedOnFirstFetch_Toasts`, `OpenPreferences_KnownHost_RevealsRow`,
`ConsentDialog_CopyHost_PutsAuthorityOnClipboard`, `PreferencesOnlyDialog_EnterEsc_Cancel`,
`ResultToast_NamesCountHostAndLeftOuts`, `ConsentDialog_EnterEsc_Cancel_EarlyClickIgnored`,
`ConsentDialog_ClosedFromOutside_IsCancel`, `DropWhileDialogOpen_Refused`,
`AddSite_WithPreferencesOpen_RowSurvivesSave`, `MobileMode_DiscardsGesture`,
`X11UrlDrop_OpensView_UrlEndingMd_NotOpenedAsFile` (through `PostFileDrop`).

- **Build gate:** the dual-target build (`SmatchetStandalone`, `SmatchetCore_DX12`) and the test
  rig on Windows CI; the posix core check, TSan subset and fuzz smoke on Ubuntu CI.
- **Authoring tier:** lint and doc gates, the posix core check, the TSan subset and the fuzz
  targets run before each push. The doctest rig, bucket E and all Windows code are validated by
  CI, which is the check of record for them.
- **Doc validation:** `scripts/dev/test-docs.sh` green; `work_item_lint.py --all`.
- **Plan stress-test:** `grill-with-docs` against `docs/CONTEXT.md` and `docs/adr/` at the start
  of S8, recorded in § Verification (actual).
- **Manual residue:** a real OS drag cannot be synthesised by the UI test engine; the residue is
  § QA, and the follow-up (an in-process `DoDragDrop` source for the Windows UI lane) is captured
  in `Spawned.md`.

### Probes

Claims the design could not verify where it was written, and who settles each.

| # | Claim | Settled by |
|---|---|---|
| 1 | A pane's first sync on a site that rejects the key ends with stats of kind `Auth` (not swallowed by the connectivity probe) | S2 doctest; S5 bucket E on Windows CI |
| 2 | A queued pane-bound Jira edit would be sent to the new site after a switch | Code read in S5 (the Jira edit dispatch); bucket E A13 |
| 3 | *(follow-up)* `OleInitialize` and `RegisterDragDrop` succeed inside the test process and on a hidden window | Windows CI |
| 4 | *(follow-up)* `shell32` / `advapi32` resolve for the test executable and the DX12 library | Windows CI |
| 5 | The new bucket-E driver runs and its sentinel scan passes in the CI loop | Windows CI |
| 6 | *(follow-up)* `WM_DROPFILES` stops under a registered target; file drops behave as before | the follow-up's QA |
| 7 | *(follow-up)* Browser link drags offer `UniformResourceLocatorW` / Unicode text, no `CF_HDROP`, and a copy or link effect | the follow-up's QA |
| 8 | *(follow-up)* OLE delivers no drag callback to the window while the file picker is open | the follow-up's QA |
| 9 | GLFW on X11 delivers a browser link drag as an `https://…` path | QA Linux drag |
| 10 | The `RenderPre` hook fires under the Unreal host | QA Unreal |
| 11 | *(follow-up)* No assertion when the process exits early with the target registered | the follow-up's QA |
| 12 | What a Cloud site answers to the first site's key when the account has no access there (401/403, or an empty result) | QA Second site; both outcomes have a message |
| 13 | *(S9)* `projects::LoadProjectList` on the focused backend is safe from a worker (the project picker does exactly this: `SmatchetProjectPicker.cpp` `StartAllProjectsFetch`) | Code read at the start of S9 |
| 14 | *(S9)* `ISyncCache::GetAllTicketIds` over a large cache is bounded work on a worker (one `SELECT id … WHERE backend_key`) and `ILookupCache::TryGetLookup` is safe while the cache is being recreated (both return empty or throw, never crash; the reader catches) | Code read, and the reader's test with a closed cache |
| — | *Settled 2026-12-11:* Jira Cloud returns the existing issues, with no error, for a `key in (…)` query that also names a missing key | read-only probe of a Cloud site |

## QA

Only what a test cannot do: real clipboards, a real Jira site's answers, real OS drags, and reading
the messages. Everything else in the specification is covered by the automated cases above.

### Paste

- Copy an issue link from the browser's address bar, focus a Jira grid pane with no cell selected and press Ctrl+V: a `Links: …` view opens in a new pane, and the toast names one issue and your site's host.
- Copy a rendered chat or e-mail message that contains two issue links and other text, and paste it the same way: both issues open, and the toast reads naturally in the app's language (check French once).
- Paste text that holds a link on your site and a link on another Jira site: the view opens for your site and the toast says one link on the other host was not opened.
- With the Views window focused (not a grid), paste an issue link: the view opens in a new pane.
- Go offline, paste a link to an issue you opened earlier: the pane opens and shows the cached row with its freshness cue.

### Bare keys

- Online, copy `BLOOP-109`, where `BLOOP` is a project on your **active** site that you have never opened in Smatchet, and press Ctrl+V with no cell selected: a short "looking up" toast may show, then a `Links: BLOOP-109` view opens in a new pane and the toast names the key and your site.
- Paste a sentence that mentions `UTF-8` and `SHA-256`, online: nothing happens, no message and no "looking up" toast.
- Paste `NOPE-1` alone (a project no site of yours has): one warning toast says no Jira site you use is known to have `NOPE`.
- Paste `BLOOP-109` after going offline (the project opened earlier): the pane opens and shows the cached row with its freshness cue.

### Second site

- Paste a link to an Atlassian Cloud site Smatchet is not set up for, where your account has access, and choose **Add site**: the site appears under Preferences > Tracker as an additional site with empty e-mail and token, the toast says the site was added and is now active, and the view shows the issue.
- With two sites set up, make the first active and paste a link to the second: the active site switches, the other Jira panes follow, and the toast says so.
- With two sites set up, make the first active and paste a bare key of a project you have already opened on the **second** site (through its project picker or a view), where the second site has its own e-mail and token, or both are Atlassian Cloud: the active site switches and the toast says so.
- Paste a link to an Atlassian Cloud site where your account has no access and choose **Add site**: either the dialog says the key was not accepted and **Open Preferences** brings that site's row into view, or the toast says none of the issues were found and points at that site's e-mail and API token.

### Linux drag

- On an X11 session, drag an issue link from Firefox onto the standalone window: the view opens.
- Drag a link to any non-Jira page onto the window: nothing happens and no "File not opened" message appears.

### Unreal

- In the Unreal plugin, focus a Jira grid pane with no cell selected and press Ctrl+V with issue links on the clipboard: the view opens in a new pane.

## Open questions

None. The proposals P1–P10 were decided at the pre-implementation sign-off (2026-12-11): all as
written except P5, which the user changed to paste from any window.

## Out of scope (flagged, not designed)

The specification's Out of scope list. Captured for later in `Spawned.md` when implementation
starts: a view that remembers its Jira site; pruning or capping `Links:` views; reading `.url`
shortcut files; the pre-Unicode `DROPFILES` form; an in-process drag source for the Windows UI
lane; a lint that fails when the Preferences add-site buffer is written outside the Preferences
TUs; hoisting one strict authority parser shared with the field-icon origin check.

Deferral residue-sweep: before close, grep `**/CONTEXT*.md`, `docs/adr/`, the agent layer's
prompts and `docs/self-improvement/categories/` for references to anything deferred here.

## Implementation log

- S9 · bare issue keys (spec B6, design C10): the scan, `ResolveBareKeys`, `ChooseSiteAuthority` and `KnownSiteVerdict` in `jira_links`; the Core-root worker unit `known_projects` (`KnownJiraProjects.{h,cpp}`); `AppController::SyncCacheShared`; `Stage::AwaitProjects` and its pure helpers in `LinkGestureSession.h`; the stage, the warnings and the result-toast clauses in `SmatchetLinkGestureUi.cpp`; `startLinkGestureProjectLookup` in `SmatchetGridPaneWindows.cpp`; the EN/FR rows; eight bucket-E cases; `QA.md` regenerated; `docs/CONTEXT.md` and the shortcuts guide. Added 2026-12-12 at the user's request after the first QA pass, behind the pre-implementation review round 2 (`4-resolution-2-claude-fable.md`).

- S1–S4 · parser and planner (`jira_links`), drop helpers (`droptext`), `Views::AddOrFindInBucket`, the fetch error kind in the pane's stats, the test seams (`RequestedDomainLog`, `fetchErrorKind`, the `updateIssueFields` hold), two fuzz targets.
- S5 · the text slot and seam (`Ui/SmatchetLinkGesture.h`), the session data and its pure predicates (`Ui/LinkGestureSession.h`), the drop split in `PostFileDrop`, the stage machine with its two dialogs and the paste hook (`SmatchetLinkGestureUi.cpp`), the link view (`SmatchetViewsDashboardUi_LinkView.cpp`), the site-switch guard and the first-fetch watches (`SmatchetGridPaneWindows.cpp`), the Preferences helpers, the `link_gesture.*` strings (English and French), the session doctest, the bucket-E group `JiraLinkGesture` with its driver and CI loop entry, the perf map rule and the keyboard guide.
- S8 · `QA.md` generated from § QA; the terms *link gesture* and *additional Jira site* in `docs/CONTEXT.md`.

## Deviations from plan

- **Windows drop target, host wiring, attachments-plan edit (S6, S7, item 35): not built here** — plan lock `att-w3-s6b-drop-target`; user decision; `Spawned.md`.
- **No plan lock held for this item** — pushing `refs/locks/*` is refused (HTTP 403) from this session and from the coordinator's.
- **`SiteRow::IsCloud` removed** — the unit decides Cloud from the authority itself, so a caller cannot unlock an action by mis-setting a flag (security review).
- **P2 extended** — a configured Cloud row that inherits is switched to only when the first site is Cloud too (security review; spec P2 updated).
- **Jira-route check is positional, not a substring** — the key must directly follow `browse` / `issues`, or sit in a service-desk path or the `selectedIssue` parameter (code review).
- **A dropped entry holding a control byte is skipped whatever it is**, not only when it is a link (security review; design checklist item 12 already said so).
- **`sync::KindOfFetchError` added** — the stats could otherwise carry an error text with kind `None` (code review, Medium).
- **`errorKind` reads `ok` when there is no error** — `ToString(TrackerErrorKind::None)` is `"ok"`; `docs/guides/cli.md` says so.
- **`ViewsAddOrFindInBucket.test.cpp` is in `SmatchetTests` only** — its closure is not in the Linux subset; it runs on Windows CI.
- **Consent is bound to the host, not a flag** — the session keeps the authority the user picked **Add site** for; an offer for any other host asks again (defence in depth: the planner's offer is always the first link's host).
- **A failed gesture that already added a site says so** — the warning toast carries the "added as an additional Jira site" line, because the site stays configured.
- **`FirstFetchWatch::CountRecheck`** — a short first answer is counted once more on the next poll (0.25 s) before the "found N of M" toast, so the pane has taken the answer's rows.
- **A watch takes its baseline at its first poll**, not when it is made: pane ids are recycled, so a new pane can inherit an old context's last session. The session stats are recorded on the UI thread at the end of a session, after that first poll.
- **The site and auth dialogs wait while another modal is open** — opening over it would close it.
- **Three fixture runs in the bucket-E driver** — a fixture is read at boot, so the driver runs the group once per fixture (`link-gesture-basic`, `-auth-reject`, and the new `-hold`) and each case skips under the others.
- **`tests/support/JiraFakeTrackerFixture.cpp` is compiled into `SmatchetCore_DX12`** when the test engine is — the UI test calls its non-inline hold release.
- **`scripts/dev/lib/ui-test-driver.sh` lists `tests/support/RequestedDomainLog.h`** — S2 added the header to `FakeTrackerClient.h` without it, which failed `ui_test_driver_lib.bats` on CI.
- **The site-switch guard covers more than grid edits** — it also waits while an issue create is being sent or a bulk write waits for its confirm, and it runs again immediately before the switch, so an edit queued or sent later in the same frame drops the request (security review). A comment, transition or upload in flight has no session flag yet: `Spawned.md`, Bugs.
- **"Open on the active site" checks the live domain** — the links must name the site the requests go to; the two differ while an edited first-site domain is not saved (security review).
- **The mobile layout closes a gesture dialog left open by the desktop layout** — an undrawn modal stays on ImGui's stack and keeps shortcuts muted (code review).
- **The dialogs draw before the paste note** — the drop flag then sees a modal opened in the same frame (code review).
- **The pending-writes toast reads "Changes are still being sent to the tracker"**, not "Grid edits", since the guard is wider.
- **The driver's sentinel scan** also looks for the base64 of "e-mail:token", scans every `*.log` of the throwaway profile, runs at debug log level, and requires a line of the gesture in each session log (security review).
- **A link-opened pane is seeded with the gesture's keys** — new `AppController::SeedNewPaneOwnedTicketIds`, called where the pane is created. A pane with no recorded id set takes the whole site's cache as its cold-start seed, so before its first answer, and for as long as the tracker is offline, a `Links:` pane would have shown every cached issue of the site instead of the rows specification B3.3 promises. The recorded set is replaced by the first sync's own result. Unit test in `AppControllerPaneOwnedPersist.posix.test.cpp` (run here through `SmatchetCommandsTests`).
- **Two offline bucket-E cases added** — `Offline_PasteOpensViewAndPane_NoFirstFetchReport` (the pane shows the cached row of the pasted key and no other) and `Offline_AddSite_WritesConfigOnly_NoFirstFetchReport` (code review, Pillar 6). The freshness cue itself stays a § QA step (Paste 5).
- **A dropped pane request ends with the pending-writes message** — a request the pre-switch re-check dropped twice no longer ends with the generic "could not be opened" toast (code review).
- **A URL that touches the cut of a truncated text is not counted as "not a Jira link"** — it is dropped as before and the truncation line reports the loss (post-implementation review).
- **A drop cut at the 64 KiB cap keeps its last whole link** — `SplitDroppedEntries` cuts on an entry boundary and now ends a cut text with a newline (one byte of the cap is kept for it), so the parser does not drop the last entry as a cut URL (post-implementation review).
- **A pane's cache seed survives the focus-switch sync of the same site** (`AppController_PaneContexts.cpp`, the kick's discard branch). A pane that takes the focus the frame it is created is synced by the focus switch in the frame its sync kick was launched; that sync installs the pane's first backend, which moves the backend generation the kick captured, and the kick was dropped together with its seed. Online the fetch fills the pane; offline it stayed empty until the next kick, 30 s later. The seed is now published when the installed cache key is the seed's, the roster is empty and no session of the pane has finished cleanly (a clean answer, an empty one included, is newer than the cache). Found by the first bucket-E run (`Offline_PasteOpensViewAndPane_NoFirstFetchReport`); reproduced and pinned by a unit test in `AppControllerPaneOwnedPersist.posix.test.cpp`.
- **A link-opened pane on a recycled pane id resets the context the closed pane left** (`AppController::SeedNewPaneOwnedTicketIds` → `resetLeftoverPaneContext_`). Pane ids are recycled and a closed pane's context lives on for the 30 s hidden grace, so the new pane started with the closed pane's rows and its sync latch: before its first answer, and offline for good, a `Links:` pane showed the previous pane's issues. The roster is emptied, the closed pane's session cancelled and the sync kick re-armed under a new epoch. Found by the second bucket-E run of the offline case; two unit tests in `AppControllerPaneOwnedPersist.posix.test.cpp` (one fails without the reset). Other new panes ("+", `pane.add`) keep the old behaviour: `Spawned.md`, Bugs.
- **A dropped kick's seed is kept unless a session finished cleanly after the kick was launched** — the kick captures the pane's last finished session (`PaneKickCapture`), so a clean sync of the closed pane on a recycled id does not cost the new pane its seed.
- **`link-gesture-hold.json` scripts a field catalog.** With none, the fake's catalog fetch fails, the tracker shows an Error banner and the edit pump holds every edit as read-only, so the held edit never went in flight (first bucket-E run). The case now fails on that cause by name, and a unit test pins the fixture's hold.
- **The two "a dropped non-Jira URL says nothing" cases check the toasts the specification names** (a link-gesture message, the file drop's "not opened" messages), not the size of the whole toast history: a sync status toast of a pane the case had just closed landed in the same frames (first bucket-E run).
- **Bucket-E cases not written yet:** `Paste_InCodeViewer_KeepsViewerPaste_NoView`, `Drop_FileOverTestZone_ZoneClaims`, `QueryRejectedOnFirstFetch_Toasts` (needs a fourth fixture run; the outcome is covered by the `ResolveFirstFetch` doctest), `OpenPreferences_KnownHost_RevealsRow`, `AddSite_WithPreferencesOpen_RowSurvivesSave`. Captured in `Spawned.md`.
- **Plan-lock overlaps** — beside the shared test registration files, this item edits `tests/support/FakeTrackerClient.h` and `JiraFakeTrackerFixture.{h,cpp}` (lock `att-w3-s1-tracker-upload`) and `SmatchetLocalization.cpp`, `SmatchetPreferencesUi_detail.h`, `docs/guides/keyboard-shortcuts.md`, `scripts/dev/perf-scenario-map.json` (lock `input-ux-w3-tpl-s3-templates`). All are additions; the PR body carries the dispositions.

- **S9 · the reader is a Core-root unit, not an `AppController` method** — design C10.3 first named `AppController::StartKnownJiraProjects`; review round 2 (opus §4) showed a new `AppController.h` includer fails the fan-in gate, so the reader (`known_projects::Read`) takes its handles in a `Request` and the UI member that builds it sits in `SmatchetGridPaneWindows.cpp`. `AppController` gains only `SyncCacheShared()`.
- **S9 · the answer holds only the asked-for projects** — design C10.3 said "at most 512 distinct projects kept"; the reader keeps only the projects the text asked about (at most 200), which bounds the answer by the input and needs no second cap.
- **S9 · the live project list is guarded three ways** (security review of S9): only for the active row, and only when the live `Domain`'s authority and the focused pane's cache key both name that row and `ConfigManager::Load()` still does on the worker; a process-wide single-flight latch so repeated pastes cannot stack requests; and `JiraClient::ListProjectsTyped` now keys its in-memory list by site and account. The last is a defect that predates this item (a list fetched for site A answered for site B after an active-site switch, and the project picker saved it under B's key); it is fixed here because a bare key now decides where it opens. Test in `JiraClientHttp.test.cpp`, which fails without the fix.
- **S9 · a failed live list is always an unchecked answer** (round 3): the saved copy `LoadProjectList` falls back to is the one the reader had already read, so it cannot answer what the live ask was for.
- **S9 · a URL's word is closed to bare keys; a cut-final `.` leaves a key's end unknown; no Jira site means no lookup; the key cap is reported** (code review of S9; spec B6.1, B6.2, B6.5). A re-plan at Commit that drops every bare-key row ends with the "not opened" warning.
- **S9 · two tests fewer than planned** (post-implementation review round 3): A20 named a session test that drives `StepProjects` / `FinishProjects` through a timeout, a late `Done` and the cue. Those are `SmatchetUI` file-static steps over `UiDrawSession` and need a UI session, so the unit tests pin their pure parts (`StepProjectWait`, `ProjectCueDue`, `ChooseBareKeyWarning`) and the stage's behaviour rests on the bucket-E cases and review; no case drives a timeout or the live list in bucket E (the fixture answers at once). Recorded in `Spawned.md`.
- **Review comments of 2026-12-11 (CodeRabbit, `2-design.md`) triaged on 2026-12-14:** *decoded spaces in X11 URL entries* — valid; `SplitDroppedEntries` now re-encodes the bytes that end a token (`UrlTokenBreakPure.h`), tests and fuzz invariant added; *keep pending first-fetch watches* — not applied, the bound is deliberate (design C4 stage 5); *guard edits until the site switch* — already closed in code by `dropUnsafeLinkGestureSwitch` (design text was stale, now corrected); *do not reuse a view that hides parents* — valid; reuse now needs the same `HideParents`, test added.
- **S9 · accepted residual:** a bare key can switch to an additional site added earlier when only that site is known to have the project (design § Risks); a consent step for that switch is in `Spawned.md`.

## Verification (actual)

- S1–S4, authoring tier (Linux): `cmake --build --preset ninja-test-linux` clean; `SmatchetTsanTests` 2,105 cases pass, including `JiraLinkGesturePure` (28 cases), `DroppedTextPure` (12) and the `TicketSyncService` kind cases; `fuzz_jira_link_gesture` and `fuzz_dropped_text` built with ASan + UBSan and run clean (2.3 M and 1.9 M inputs, then about 0.6 M each after the review fixes); `pre-ship.sh` lint stages pass; `code-review` and `security-review` on the diff: no Critical or High, one Medium and the Lows fixed.
- S5, authoring tier (Linux): `posix-core-check` and `ninja-test-linux` clean; `SmatchetTsanTests` 2,115 cases pass, including `LinkGestureSession` (10 cases); `tests/ui/jira_link_gesture.test.cpp` passes `-fsyntax-only` against the pinned test-engine headers; `pre-ship.sh` lint stages, `test-docs.sh` and `work_item_lint.py --all` pass.
- Doc stress-test (S8): the item's terms were checked against `docs/CONTEXT.md` and `docs/adr/`. *Jira backend instance* and *Active Jira domain* already cover the model; *link gesture* and *additional Jira site* (the user-facing name of a non-first instance) were added. No decision record conflicts and none is owed: the consent rule is a product rule of this item, recorded in the specification.
- S5, the code-editor check the design promised (§ Risks, paste from any window): made by reading the code. `TextEditor::HandleKeyboardInputs` (`Source/Core/ThirdParty/ImGuiColorTextEdit/TextEditor.cpp:612-613`) sets `io.WantTextInput` whenever its window has the focus, read-only included, and the paste hook reads the flag at RenderPre, after every window has drawn; so a viewer that owns the keyboard keeps its own Ctrl+V. No deviation. The bucket-E case that would pin it is one of the five not written.
- S5, full-core harness (Linux): `posix-core-check` configured with tests, `SmatchetCommandsTests` 198 cases pass, including the 22 pane-owned cases with the new seed case.
- S5 reviews: `code-review` found no Critical or High, one Medium (no offline case; two added) and three Lows (fixed); `security-review` found no Critical or High, one Medium (the guard; widened, the rest captured as a bug) and five Lows (four fixed, one is the signed-off P2 behaviour, captured as an idea).
- Windows CI on `b2d0ee2`: the MSVC builds compile; the doctest rig ran 5,209 cases with one failure, the Preferences path guard (`PreferencesPathHints.test.cpp`): eight French `link_gesture.*` strings named the page "Tracker" where the French page is "Suivi". Fixed, and the guard re-run here against the full core archive (3 cases pass, 101 paths). `ViewsAddOrFindInBucket.test.cpp` passed there.
- CI's bats self-tests on `e3794b3`: the new driver failed against the stub executable, which wrote no session log. The stub now writes one, and a bats case pins the scan's fail-closed paths (both suites run here, 54 cases pass).
- Windows CI on `0b8e5db`: the Windows builds, the doctest rig, coverage, perf and the other bucket-E lanes pass. The first run of `JiraLinkGesture` passed 27 of 30 cases; the three failures and their fixes are in § Deviations (one product defect, one fixture defect, one over-broad assertion). Checked here: the seed unit test fails without the product fix and passes with it; `SmatchetCommandsTests` 199 cases pass; the fixture test file passes standalone against the core archive (26 cases).
- Windows CI on `6b60039`: `JiraLinkGesture` 29 of 30. The held-edit and the two drop cases pass; the offline case still failed on its cached-row assertion. Cause: the recycled pane id (§ Deviations). Checked here: `SmatchetCommandsTests` 201 cases pass, with five pane-seed cases.
- Windows CI on `b2d1a3e` (settled): every check passes except the two that wait on maintainer labels (the plan-lock gate and the CodeRabbit status) and the aggregate that mirrors them. `JiraLinkGesture` passes 30 of 30 on each of its three fixture runs, first attempt, and the driver's sentinel scan finds no credential in any session log. The Windows builds (x64, ARM64 cross, light), the doctest rig, coverage, both sanitizer lanes, perf PR-fast, the bats self-tests and the other bucket-C/E lanes pass.
- Post-implementation review: round 1 raised three findings (fixed, `5-resolution-1-claude-fable.md`); round 2, after the CI fixes, raised none (`5-resolution-2-claude-fable.md`).
- Not run by the author's environment: the bucket-E rig and the Windows / DX12 builds (CI is the check of record for them, above). Not automated at all: § QA.
- Not run here: `ViewsAddOrFindInBucket.test.cpp` under the real rig (hand-built and run by its author: 34 cases with the existing Views suites), the Windows build, bucket E.
- S9, authoring tier (Linux): `ninja-test-linux` 2,149 cases pass (the scan, resolver, re-plan, session-helper and reader tables); `posix-core-check` compiles every Core TU and `SmatchetCommandsTests` runs the three real-cache cases of `KnownJiraProjectsLocalCache.posix.test.cpp`; `JiraClientHttp.test.cpp` built standalone against the core archive: 7 cases pass, and the new site-and-account cache subcase fails with the key check removed; `fuzz_jira_link_gesture` with the bare-key invariants and the commit-time re-plan against another table: about 1.4 M, 1.0 M and 0.5 M inputs clean; `tests/ui/jira_link_gesture.test.cpp` (38 cases) passes `-fsyntax-only`; `pre-ship.sh` lint stages, `test-docs.sh` and `work_item_lint.py --all` pass.
- S9 reviews: pre-implementation round 2 (11 + 10 findings, all resolved, `4-resolution-2-claude-fable.md`); `code-review` found no Critical, High or Medium and five Lows, then one more Low, then none; `security-review` found no Critical or High, two Mediums (the live list could be credited to the wrong site; `JiraClient`'s in-memory list answered for the wrong site) and Lows, all fixed or recorded as the accepted residual; post-implementation panel round 3 (`5-resolution-3-claude-fable.md`).
- S9, not run by the author's environment: bucket E (the eight new cases) and the Windows builds, which CI covers.
