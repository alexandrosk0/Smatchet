# 04 · Open GitHub, Linear and Plane links in a new view — Pre-implementation review (pass 1)

Problems only. Reviewed commit `d5add4d70` (`04-tracker-links-new-view`) against `1-specification.md`,
`2-design.md`, and `3-plan.md` as a set. No praise, no restatement.

Run without the launcher; the file name is derived from review-panels.md. Read from the source only: nothing was
built or run. Paths are relative to `Source/Core/` unless they start with another top-level directory.

---

## 1. A list beside other clauses, or beside another list, silently changes what a saved view shows and prunes the rest

Design C1 drops "other clauses beside a list" with a warning and serves only the keys. A named read that answers is
complete, so the sync removes every other row from the pane and marks the site's cached rows that no pane holds as stale
(`src/Sync/TicketSyncService.cpp:909-974`, `1463-1470`). That happens unattended, on the first sync after an update, for
views that exist today:

- `key in (A) OR assignee = currentUser()`: GitHub reads OR as AND with a warning
  (`src/Tracker/GitHubQueryFromJql.cpp:500-504`). The user's own issues leave the view and the cache.
- `key in (A, B) AND status = Open`: the status filter works today and the list does not. Afterwards it is the reverse,
  so closed issues show.
- Not specified at all: two `key in` clauses; `key in (…)` beside `key = …`; an empty or unclosed list; a list with some
  unreadable keys; `key not in (…)`, which GitHub's tokenizer sees as plain words; a list with one key of another
  repository, where today's view shows rows and the new one is refused as a whole; a Linear `workspace` clause alone.

S0a characterizes only the plain list, and no slice tests these.

- **Severity:** blocking
- **Disposition:** fix. Serve a query as a named view only when it is exactly one readable, non-empty `key in` list, plus
  Linear's `workspace` or Plane's `place` and `project_id`. For anything else keep today's behaviour and its warning. State
  each case above in C1 and give each one an S0a case.

## 2. A pane switched to a named view keeps the old rows, and the monitor then reports them as gone

The plan leaves this as probe 2. The code answers it: yes, they stay.

- A view switch on the same site does not clear the roster. `SyncWithCurrentView` only starts a sync
  (`src/Ui/SmatchetGridUiSupport.cpp:968-987`), and `StartStreamingSync` does not touch `ActiveTickets`
  (`src/Sync/TicketSyncService.cpp:1257-1317`). Only `ConvergeActiveTicketsToSessionKeepSet` removes them.
- That step returns early for an incomplete read **and for a complete read with no rows** (`:914`). So one unanswered key,
  a refused place (C4), or a list whose issues are all "no such issue" leaves the previous view's rows in the pane.
- `FetchIssueKeysForView` then answers with only the named keys, without a request, so it succeeds. Each old row counts
  as vanished (`include/Sync/ChangeMonitorRosterProbe.h:173-182`): up to 25 probes per cycle, a false "left the view"
  notification for each, and a cache delete for each 404 (`src/AppController_PaneContexts.cpp:922-1017`).
- The recorded owned ids also stay those of the old view, so a restart shows its rows under the new view's name.

The probe's own remedy (S1 "limits the roster to the named keys") is worded for the incomplete case only. The first row of
the table in C1 ("The pane converges on the rows returned") is false when no row returns; a deleted issue
that was seeded from the cache stays on screen.

- **Severity:** blocking
- **Disposition:** fix. Decide it in C1: when a session has `NamesItsIssues`, drop from the pane and from its owned ids
  every row that is not a named key, whatever the outcome, and delete nothing from the cache for it. When complete,
  also drop named keys that do not exist, zero rows included. Make S1 unconditional, with tests for incomplete, refused
  and all-missing after a view switch, each followed by a monitor cycle that reports nothing.

## 3. A list of more than 20 keys has no defined completeness, so the keys beyond 20 can be pruned

"Read up to 20 keys, with a warning" does not say whether that read is complete, or what `FetchIssueKeysForView` answers.
The design's rule ("`FullSyncCompleted` only when every key was answered") is written over the keys that were read. If the
client truncates first, the read is complete: keys 21 and up leave the pane and become stale in the cache
(`TicketSyncService.cpp:1463-1470`). If the key list is truncated too, the monitor evicts them. The plan lists only
"21 keys" as a case, with no expected result.

- **Severity:** blocking
- **Disposition:** fix. Over the limit: `FullSyncCompleted = false`, and `FetchIssueKeysForView` returns the whole list.
  Pin both with a 21-key test that holds a cached row for key 21, through a sync and a monitor cycle.

## 4. The monitor compares typed keys with row ids exactly, so a differently spelled key evicts its own row

`FetchIssueKeysForView` returns "the query's own keys", and `RemovedKeys` compares exact strings
(`include/Sync/MembershipDiffPure.h`). The design handles one difference, the spelling of a GitHub repository. These also
read correctly and then do not match:

- Linear `eng-7` and `ENG-07`: both find `ENG-7`, because the read folds case and the number (`LinearIssueSearch.cpp`,
  `KeyClauses` and `IssueOfKey`; `ParseLinearIssueKey` accepts leading zeros).
- GitHub `acme/app#012`: `ParseGitHubIssueKey` gives 12 (`GitHubClientHelpers.cpp:32-70`).
- Plane UUIDs: `FetchKeysOfProject` accepts a match on the id or on the `key` field.

The row shows after each sync. The next poll finds it "vanished", its probe says it exists, and it is removed with a "left
the view" notification. Nothing brings it back until the next full sync, because the legacy path never adds rows.

- **Severity:** blocking
- **Disposition:** fix. Turn every key into its row-id form when the list is read, in the three translators, and use that
  form for the read, the limit, duplicates and the monitor. Say whether a UUID is allowed in a Plane list. Add one monitor
  cycle per tracker with an oddly spelled key.

## 5. What `FetchIssuesChangedSince` answers when a key is unanswered is not stated

If it is an error, `RunChangeProbeCycle` skips the cycle and keeps the anchor (`ChangeMonitorRosterProbe.h:211-216`). A
view with one moved issue then never gets a live update, and re-reads everything every 120 s for nothing. The other full
answers refuse a partial result, so an implementer copying them would choose the error. Returning the rows that were
answered is safe here, because this path only merges rows. Also unstated: the path never adds rows, so an issue that
becomes readable later appears only after a refresh.

- **Severity:** major
- **Disposition:** fix. Specify `Ok` with the answered rows, an error only when nothing was answered, and a test with 301
  beside 200 through a monitor cycle.

## 6. Plane cannot tell a refused project from a missing issue, and the plan adds no way to

The design says a missing key is "Ok without the key" and an unanswered one is "a project that answers 403". Both come out
of the same call as Ok without the key (`src/Tracker/PlaneIssueSearch.cpp:759-770`). When every project is refused, or
the only key's project is, the call returns an error (`:739-741`, `:767-769`), so the most common case, one link,
contradicts the table. GitHub gets `outMoved`; Plane gets nothing under "Interface contracts". Reusing the call as it is
would mark refused keys as gone and complete the sync, which prunes them.

Two related gaps. The read by key is not `ofView`, so it neither loads the state names (`:628-636`) nor sets the view's
project; S4 names only `ResolveFetchProject`. And if the first key's project is the refused one, resolving it "as the
view's project" fails the whole view.

- **Severity:** major
- **Disposition:** fix. Add an out-parameter for refused keys to the contract, define the all-refused result, and define
  the setup when the first project cannot be resolved. Tests: first project refused, second readable; single key refused.

## 7. The Linear residual is worse than C4 says

C4 says old rows "can show until the refused read's message appears". A refused read prunes nothing and clears nothing, so
the other workspace's rows stay after the message, and offline without any message. A new pane is also seeded from the cache
by key, so a link to `ENG-7` can open on another workspace's `ENG-7`. That is the wrong issue under the user's link, which
B5.4 is meant to exclude, and edits go to it.

- **Severity:** major
- **Disposition:** fix. Rows store Linear's own `url` (`src/Tracker/LinearIssueMappingPure.cpp:136`), so a seeded row of
  another workspace can be left out before it is shown. If that is too much for this item, correct the text and let the
  user accept it at sign-off.

## 8. Criterion A4 cannot be tested with the fixtures the plan lists

One factory serves the whole run (`src/AppController_Init.cpp:425-513`). The Linear and Plane fixture factories return
their own backend for every tracker type (`src/Tracker/TrackerFixtureBackendBase.cpp:24-28`), and force the tracker type.
The GitHub one falls back to the real clients for the others (`AppController_Init.cpp:544-555`), so a Jira pane in that run
would use the network. The Jira one gives every other tracker an empty `FakeTrackerClient`
(`tests/support/ScriptedTrackerBackendFactory.h:26-31`). S8 lists neither file. So A4's bucket E test, and "one link per
tracker" in one run, cannot be written as planned.

- **Severity:** major
- **Disposition:** fix. Add a factory that serves one fixture per tracker, or extend `ScriptedTrackerBackendFactory`, to S8's
  files. State that no test run may reach a real client.

## 9. New files are missing from the slices' build lists

`tests/CMakeLists.txt` names every linked source and fails configuration for an unlisted test (`:2729-2747`). Only S5
names it. S1 and S6 add tests; S2 to S4 and S6 add sources that the test target must link (`GitHubNamedIssues.cpp`,
`PlaneNamedIssues.cpp`, `TrackerWebAddressPure.cpp`, `TrackerLinkGesturePure.cpp`, `TrackerLinkPlaces.cpp`). S6's fuzz target
also needs `tests/fuzz/CMakeLists.txt`. As written, those slices do not build alone.

`TrackerWebAddressPure` is created in S2 and extended in S3 and S4, so "S2 to S4 in any order" is also false.

- **Severity:** major
- **Disposition:** fix. Add both files to each slice, and either fix the order or create the unit in S1.

## 10. The GitHub request estimate is wrong for a repository spelled differently in Preferences

`FetchIssuesTogether` keeps a row only when its id equals the asked key exactly
(`src/Tracker/GitHubIssueHierarchy.cpp:322-363`), and row ids use GitHub's spelling
(`src/Tracker/GitHubIssueSearchMapping.cpp:91-113`). With `Acme/App` in Preferences and `acme/app` on GitHub, every issue is
read again on its own: 21 requests per sync and per poll for 20 plain issues. The remembered spelling is planned only for
`FetchIssueKeysForView`.

- **Severity:** minor
- **Disposition:** fix. Use the remembered spelling for the read as well, or compare without case there.

## 11. A filter chip on a named view looks active and does nothing

A chip is judged by its own clause (`src/Tracker/QueryFacetClausesPure.cpp:421-439`), so adding `status = Open` to
`key in (…)` draws a normal chip while the client drops the clause. On a view with other conditions the label stays
"1 more condition"; only the tooltip carries the note (`src/Ui/SmatchetGridFacetChipsUi.cpp:109-146`). With finding 1 fixed
as suggested, the same click instead turns the view back into the whole repository.

- **Severity:** minor
- **Disposition:** fix. Lock all facet fields when the query is a named view, and test it in `QueryFacetClausesPure`.

## 12. Pull request columns can be blanked for other panes

C2 says `pr.*` "stay empty in this view". The cache row is shared. A row of the same version is merged, but a newer version
replaces the old row (`src/Persistence/LocalCacheManager_Tickets.cpp:487-497`, `include/TicketSyncMeta.h:122-134`), and
`CarryForwardLazyFields` does not carry `pr.*`. After a pull request changes, a named view's sync removes those values for
the other view too, until that view syncs; offline they stay blank.

- **Severity:** minor
- **Disposition:** accept, with C2 corrected, or fix by carrying `pr.*` forward.

## 13. The refused-place message is shown as a query the tracker rejected

C4 returns `InvalidRequest` for a view of another place. `ResolveFirstFetch` maps that kind to `QueryRejected`, and the watch
says "%s rejected the query for these links" (`include/Ui/LinkGestureSession.h`,
`src/Ui/SmatchetGridPaneWindows.cpp`, `ServiceLinkWatch`). Nothing was sent, so the text is false, also for a workspace
mismatch found in Linear's answer (B5.4).

- **Severity:** minor
- **Disposition:** fix. For the three trackers show the error's own text, and add the case to `LinkGestureSession.test.cpp`.

## 14. Small gaps in the plan

- "Link view and pane are fixed to Jira … none" and "A refused Plane project … none" each need either a reason or a case.
  S7 changes the first; S4 changes what the second means for a view.
- The plan does not say whether a Plane link with a lower-case key (`/browse/web-7`) is folded. Plane compares keys exactly
  and `BuildPlaneIssueKeyQuery` folds to upper case, so an unfolded link would be reported as missing.
- `LinearClient` reads the active view's query from the store first, while GitHub and Plane read `cfg.JqlQuery` for keys.
  Say that keys and place come from one text, or a pane can check one view's place and read another's keys.
- B4.5 promises that a moved issue is reported as one that could not be read. For Linear an old key that no longer answers
  counts as "no such issue" (C1). QA step 5 only notes the result. Limit B4.5 to what a tracker reports.

- **Severity:** minor
- **Disposition:** fix
