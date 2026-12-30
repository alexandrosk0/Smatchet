# 04 · Open GitHub, Linear and Plane links in a new view — Pre-implementation review (pass 2)

Problems only. Reviewed commit `b0b6f3f0e` (`04-tracker-links-new-view`) against `1-specification.md`,
`2-design.md`, and `3-plan.md` as a set. No praise, no restatement.

Run without the launcher; the file name is derived from review-panels.md. Read from the source only: nothing was
built or run. Paths are relative to `Source/Core/` unless they start with another top-level directory.

---

## 1. Offline, a named view opened in an existing pane loses that pane's other rows and does not show its own

The first row of the pane table (design C1) drops rows **and owned ids** that are not named, "also on failure or refusal".
A pane has one roster and one recorded id set, whatever view it shows. Nothing reads the cache again on a view switch:
`SyncWithCurrentView` only starts a sync (`src/Ui/SmatchetGridUiSupport.cpp:968-987`), and a failed sync restores no
rows. So, offline, in one pane:

1. The pane shows the repository view, 300 cached rows. The user picks a saved `Links: …` view there. The read fails and
   the step keeps only the named rows that the repository view happened to hold. Named issues that are cached but were not
   in that view do not appear, against A8.
2. The user goes back to the repository view. That read fails too. The pane shows the few rows left, or none, and a restart
   shows the same, because the recorded set was cut as well. Today a failed switch keeps all rows.
3. The cut ids also stop protecting those rows. The next complete sync of another pane on the same tracker deletes them
   from the cache (`CollectTicketIdsRetainedByOtherContexts`, `src/AppController_PaneContexts.cpp:1182-1225`), so the row
   "Cache: never touched" does not hold in effect.

This breaks the offline-first rule that a failed read never hides or loses cached data. The S1 cases check only that an
unrelated row stays in the cache, so they pass.

- **Severity:** blocking
- **Disposition:** fix. When a named view starts in a pane, fill the pane from the cache by the named keys (with Linear's
  workspace filter). Record the owned ids only after an answer; leave the earlier set alone on failure and refusal. When an
  ordinary view starts after a named one, read the pane's rows from the cache by that set again. Filter a restart's seed by
  the named keys, since the set may still be the earlier view's. Test: ordinary → named → ordinary with every read failing,
  then a restart, then a complete sync of a second pane.

## 2. The answer's completeness never reaches the message, and `sync.stats` calls every links view incomplete

C7 switches the wording on `NamedAnswerComplete`. The watch sees only `SyncSessionStats`
(`src/Ui/SmatchetGridPaneWindows.cpp`, `ServiceLinkWatch`), and no document adds the value there; round 1's text used
`Completed`. That flag is `FullSyncCompleted` (`src/Sync/TicketSyncService.cpp:837`) and is now always false for these views.
An implementer who uses it words every missing issue as "could be read", against B4.4 and B4.5. The `sync.stats` command also
reports `completed: false` after each healthy sync (`src/Commands/Builtin/BuiltinCommands_Sync.cpp:377`), while C8 says that
no command changes.

- **Severity:** major
- **Disposition:** fix. Add the field to `include/Sync/SyncSessionStats.h`, to S1's files and to the contracts, and say what
  `completed` means for a named view. Test the watch with an answer that is complete but short, and with one that is not.

## 3. The named keys do not reach the sync in the cases where they matter

C1 says that "the sync knows the named keys whatever happens". The plan passes them in `TrackerIssueFetchSummary`, written
by `PublishNamedIssues` after a read. A refused place, a malformed query and an exception in the worker
(`src/Sync/TicketSyncService.cpp:1379-1403`) do not go through that helper, or have no summary at all. The step then sees
no named view and leaves the previous view's rows, which was round 1's finding 2.

- **Severity:** major
- **Disposition:** fix. Let the service call `ReadNamedView` on the session's tracker and query, and use the summary only for
  the answer. Add the worker exception and the malformed query to S1's cases. Say that a superseded session runs no step: it
  is discarded (`DiscardSupersededSessionIfNeeded`), which is right.

## 4. S1 needs files that its list leaves out and that another slice has locked

S1 adds a note for a malformed view and one for the locked chips. Both are new texts, so they need `SmatchetLocalization.cpp`,
and the chips need `src/Ui/SmatchetGridFacetChipsUi.cpp`. The plan lists neither and says that PR 1 touches no locked file.
"The editor note" has no file, and C1's row for it is wrong about today: the Views editor runs only `ValidateQuery`
(`src/Ui/SmatchetViewsDashboardUi_actions.cpp:80-88`). `IgnoredClauseNote` serves the chips and the grid's search box
(`include/Ui/GridSearchBoxPure.h:75-96`), and neither gives a note for Plane. So a malformed view gets no note in the editor
on any tracker unless a new call is added.

- **Severity:** major
- **Disposition:** fix. Name the files and the function that shows the editor note for all three trackers. Then either list
  the localization lock for PR 1, or move the texts to S7 and keep S1 to the pure functions and the sync.

## 5. The order of S1 and S5 is left open

The plan says that S5 comes first "if `PlaceId` needs the strict grammar", while the order lists still have S5 in PR 2. The
grammar is needed: C4 checks each Linear `url` with it, and the place holds an authority with its port. S5 is still not
needed first, because `jira_links::ParseHttpsAuthority` is already public (`include/Tracker/JiraLinkGesturePure.h:79`).

- **Severity:** minor
- **Disposition:** fix. State that S1 and S2 call the existing function and that S5 later moves it, and drop the condition.
  If S5 moves instead, S0b has to move with it.

## 6. Linear's workspace filter misses rows that are already in the pane

C4 filters cached rows "by the gesture or at a restart". A switch to a named view inside an open pane keeps `ENG-7` when the
previous view had put it there, and `RefreshLocalData` reads the owned ids without the filter
(`src/AppController_CatalogAndFieldEdit.cpp:480-556`). After a failed read, another workspace's issue stays under the link.

- **Severity:** minor
- **Disposition:** fix. Apply the filter in the pane step too, which finding 1's fix makes easy, and in the refresh.

## 7. Statements that round 1's changes left behind

- Design § Shape gives `TrackerIssueFetchSummary` two new fields; the plan has three.
- Design § Shape lists a behaviour change for "two translators"; the path table says they stay as they are. In the plan,
  "S2 to S4 change" how `place` is dropped, although only the clients change and the translator cases stay green.
- C5 and C6 compare the API address again at AwaitPane, but `OpenedView` has only `PlaceId`.
- Plan § Risks points to "the residual in C4", which is gone. § Extraction sizing still has S3 and S4 moving the two
  functions that S1 now moves. "`security-review` on S2 to S7" omits S1. "No pruning on an incomplete read" is now "never".
- Say that recognition ignores quoted text: `summary ~ "place = x"` must stay an ordinary query, or a saved view changes after
  an update. Add it to S0a and to the `NamedIssueView` cases.
- The step replaces `ConvergeActiveTicketsToSessionKeepSet`, which also puts rows in the listed order. State the order of a
  named view's rows.

- **Severity:** minor
- **Disposition:** fix
