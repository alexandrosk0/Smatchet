# 02 · Open dragged or pasted Jira links as a view — Pre-implementation review (pass 2)

Problems only. Reviewed commit `2164248` (`02-jira-link-drop-paste-view`) against `1-specification.md`,
`2-design.md`, and `3-plan.md` as a set. No praise, no restatement.

Run solo (user-invoked, no launcher); the filename is the one the invocation named. `git show HEAD`
touches only the post-implementation review files and the plan's Verification (actual). The set under
review is therefore the **working tree**, which holds the staged S9 / bare-key amendment (spec B6,
A14–A20; design C10; plan items 39–44, A14–A20 rows, § QA "Bare keys"). Findings were formed before
reading any sibling `4-review-*` file.

---

## 1. Design § Shape still says "no new thread, no new network call, no new blocking I/O"; C10 adds all three

`2-design.md` lines 38–41 state that everything runs on the UI thread from latched state with no new
thread, network call or blocking I/O. C10.3 adds a `LaunchBackgroundTask` worker, cache reads
(`ILookupCache`, `ISyncCache::GetAllTicketIds`) and, for the active site, one live
`projects::LoadProjectList` call. The same claim recurs in the plan's § UX Pillar callouts (Pillar 2: "no new
blocking call"; Pillar 6) and in C1's remark that nothing between gesture and consent can reach a host.
The last one stays true only because the lookup is for configured sites, and the text never says so.
Whoever implements S9 from C1–C9 and the Shape paragraph gets the wrong threading and network
contract.

- **Disposition:** fix — rewrite the Shape paragraph and the Pillar 2/6 callouts to say what C10 adds
  (one worker, reads of the local cache, one live project-list call on the active, already-configured
  site, online only). Keep the C1 "no host named by the text is ever contacted" claim, worded to match.

## 2. A16 contradicts B6.2 and A18 on whether a bare key can show a dialog

A16: "No bare key … opens a consent dialog." B6.2 and A18 say B2.3's rules for switching to a known
site apply to a bare key unchanged. C10.2 puts the key on a configured row's authority, so
`PlanGesture` runs its normal table. A key whose only site is an inheriting non-Cloud row, or an
ambiguous-port row, therefore yields `PreferencesOnly / KnownWouldInherit` or `AmbiguousSite`.
B2.3 shows that as the B3 dialog (Open Preferences / Cancel). The plan row for A16 asserts the opposite
with the `RequestedDomainLog` recorder, and a test written to it fails on the rows A18 requires.

- **Disposition:** fix — A16 (and its plan row) should say "no bare key offers **Add site**, calls an
  unconfigured host or writes the configuration". Say in B6.2 that the Preferences-only dialog is shown
  in the two B2.3 cases.

## 3. A3 and B1.3 now contradict B6 and A14/A15

A3: "Text with no Jira link changes nothing in either gesture." B1.3 repeats it for paste ("does what
it does today"). After B6 a text with no link but a known bare key opens a view (A14). A bare-keys-only
text of an unknown project shows a warning toast (A15, B6.6). B1.3 was amended only in its first
clause, "no Jira link and no bare key of a known project", and the second sentence of the amended
text still promises no change. The plan's A3 row (`Paste_NoJiraLink_NoChange`) is stale for the same
reason.

- **Disposition:** fix — A3 and B1.3: "no Jira link, no bare key of a known project, and not a
  keys-only text (B6.6)" changes nothing; point at B6.6 for the one exception.

## 4. The spec promises bare keys "in both gestures", but nothing in this item can deliver one by drop

Decision-table row 5 says yes, "in both gestures". The only drop path this item ships is X11
through `PostFileDrop` → `SplitDroppedEntries`. Design C2 sends only `http`/`https` entries to
`LinkText`; every other entry (`BLOOP-109` included) stays in `Paths` and goes to the drop zones and
Plan Docs. GLFW also does not deliver plain-text drags on X11. The Windows text drop is a follow-up.
So the only drop route for a bare key is the `PostLinkTextDrop` seam. No acceptance criterion, E case
or QA step covers a bare-key drop, and B1.3 ("a dropped file goes where it goes today") collides with
a dragged `BLOOP-109` that reaches Core as a "path".

- **Disposition:** fix — state in B6 and the decisions row that, in this item, bare keys arrive by
  paste and through the `PostLinkTextDrop` seam only (the follow-up feeds it); add the seam case to A14's
  E list (`TextDropThroughSeam_BareKey_OpensView`) and say that an X11 entry without a scheme is
  still a path.

## 5. B6.6's warning blames the site when the lookup merely timed out or was offline

B6.7 gives up "as 'not known'" after 5 s, and offline only the saved list and cached tickets decide
(B6.3). B6.6 then shows, for a keys-only text, the toast "no Jira site you use is known to have
`BLOOP`". After a timeout, a slow tracker or a cold cache the key's project may exist and the toast is
false. The pointer ("open a view of that project once") fits the cold-cache case but not the timeout.
Nothing in the spec, design or plan distinguishes the cases, and A20 pins only "ends as not known
without a stalled frame".

- **Disposition:** fix — give the timeout and the offline-with-empty-cache case their own wording
  ("could not check", not "no site is known"), carry a `TimedOut` flag from the stage into the message
  choice (C10.4, C10.5), and add one doctest row to A20.

## 6. The plan does not say where the job is started, and "six private members" is now wrong

Plan item 42 says the job is started "through a `SmatchetUI` member in `src/Ui/SmatchetGridPaneWindows.cpp`'s
neighbour TU that already holds `app`". "Neighbour TU" names no file. Item 15 and design C4 still
say the `SmatchetUI.h` change is six private members. Item 18 lists `SmatchetGridPaneWindows.cpp`
without this starter. The S9 write set (items 39–44) therefore does not own the one file that
starts the worker, nor the seventh member. The `app-controller-fan-in` gate and the slice's
write-set locking depend on this being exact.

- **Disposition:** fix — name the member and its TU in items 15, 18 and 42 (it belongs in
  `SmatchetGridPaneWindows.cpp`, the TU that already includes `AppController.h`; seven members), and
  update C4.

## 7. Plan § Interface contracts and § Probes omit every new C10 surface and claim

§ Interface contracts lists nine surfaces and ends "No `ITracker*` role interface … is added".
S9 adds `AppController::StartKnownJiraProjects`, `KnownProjectsJob`
(`include/Tracker/JiraKnownProjects.h`), new `ParsedLinks` fields, `ResolveBareKeys` and
`ChooseSiteAuthority`, and a write to the lookup cache (the live list is "saved for next time"). None
is listed. § Probes has no row for the C10 claims the design could not verify: that
`projects::LoadProjectList` may be called from a worker thread on the focused backend while the UI
thread uses it; that `ISyncCache::GetAllTicketIds` is cheap on a large cache; and that
`ILookupCache::TryGetLookup(projects/all)` is safe against a cache being recreated. The first is the
one that decides whether C10.3 can be built as written.

- **Disposition:** fix — add the surfaces to § Interface contracts and one probe row per claim, each
  settled in S9 by a code read before the worker is written. If the focused backend is not
  thread-safe, C10.3 needs the call routed through the existing project-picker path; that is a design
  change to find before code.

## 8. § QA under-covers B6 and one step has an unreachable precondition

- B6.3(c) (the live project list on the active site) and B6.7's 0.3 s "looking up" toast are
  manually verifiable only against a real site, yet no QA step exercises them: every Bare-keys step
  is satisfied from the cache, or is the offline case. Add: paste a key of a project on your active
  site that you have never opened, online, and read the toast.
- "With two sites, paste a key of a project only the second has: the active site switches" cannot
  happen unless the second site's cache or saved project list already holds that project (B6.3: a
  non-active site is never asked). The step omits that setup, so a tester on a fresh second site sees
  the B6.6 warning instead of a switch.
- The step also repeats the setup of `Second site` step 2, and "Go offline and paste a key…" repeats
  `Paste` step 5 for a key instead of a link. One playthrough covers each pair.

- **Disposition:** fix — add the live-lookup step; state the precondition (a project already used on
  the second site); fold the two-site bare-key check into `Second site` and the offline one into
  `Paste` 5 rather than a separate scenario.

## 9. Plan header and Approach still describe the item as C1–C9, and the log files S9 nowhere

`3-plan.md` line 3 says it implements "components C1–C9"; § Approach says "Three pure units". Neither
mentions C10 or the `Stage::AwaitProjects` addition to C4's stage table, where C4 still lists five
stages and the per-frame table has no step for the job poll. § Implementation log, § Deviations and
§ Verification (actual) describe a finished S1–S5/S8 and the SessionStart banner says "next: retro +
close", but S9 is unbuilt. A reader (or the close skill) cannot tell whether the item is closing or
still has a slice to build.

- **Disposition:** fix — header and Approach name C10; add `AwaitProjects` and its poll to C4's
  stage list and per-frame table; mark S9 "not started" in the implementation log so the close is
  blocked until it lands.

## 10. B6's tuning values were never put to the user

The spec says the P-table was "signed off at the pre-implementation gate" and lists P1–P10. B6 adds
design-made numbers and policies the user did not decide: 200 bare keys examined, a 5 s give-up, a
0.3 s cue, live lookup on the active site only, the byte allow-lists, a 512-project bound on the worker.
Only "yes, bare keys, on a site that has the project" is recorded as the user's answer.

- **Disposition:** fix — record these as proposals P11–P13 in the "proposed by the design" table so
  the user's sign-off on this pass covers them; no decision is re-opened.
