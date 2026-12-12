# 02 · Open dragged or pasted Jira links as a view — Pre-implementation review (pass 2)

Problems only. Reviewed the staged, uncommitted B6 / C10 / S9 amendment on top of commit `2164248`
(`02-jira-link-drop-paste-view`) against `1-specification.md`, `2-design.md`, and `3-plan.md` as a set.
No praise, no restatement.

Solo-launched leg (no launcher): the output path `4-review-2-claude-opus.md` was given in the
invocation (round 2, harness `claude`, model `opus`). `HEAD` itself only records post-implementation
review round 2. The subject of this gate is the bare-key amendment that is staged in the index
(`git diff --cached`: spec B6 / A14–A20, design C10 / checklist 15–17, plan items 39–44 / S9 /
§ QA Bare keys). S9 states that it "go[es] through the panel's pre gate before any code". No S9 code
exists in the tree (`BareKey`, `AwaitProjects` and `StartKnownJiraProjects` have no hits under
`Source/` or `tests/`). The amendment should be committed before the panel's other legs run, so that
they review the same bytes.

---

## 1. B6.3 contradicts itself on whether an unknown site is asked

B6.3(c) says that the active site's **live** project list is asked when the tracker is online and
a Jira pane has the focus. That case is exactly a site not yet known (from (a) or (b)) to have the
project. The same item then ends: "A site that is not known to have the project is never asked." Read
literally, that last sentence forbids (c). The design (C10.3) asks the active site whenever "some
asked-for project is still unknown on the active site", which is (c), not the closing sentence. The
sentence was evidently meant as "a site **other than the active one** is never asked".

**Disposition: fix.** Reword the last sentence of B6.3 so it says that non-active sites are never
asked.

## 2. The live lookup, and its cue, fire for ordinary prose, breaking B6.6 / A15

The scan (C10.1) collects every boundary-clean `[A-Z][A-Z0-9_]*-[0-9]+` token. In
`Fixed UTF-8 handling, see SHA-256 and COVID-19.` that is `UTF-8`, `SHA-256` and `COVID-19`, so
`BareKeys` is not empty and the stage `AwaitProjects` starts (C10.4). Then:

- Online, with a Jira pane focused, C10.3 calls `projects::LoadProjectList` on the active site
  because `UTF` / `SHA` / `COVID` are unknown there. Any pasted prose that contains an
  acronym-with-number therefore costs a tracker request whenever the saved project list has expired.
- B6.7 and C10.4 show the "project is being looked up" info toast once the wait passes 0.3 s with
  `LiveAsked`.

B6.6 and A15 promise that such a text "produces no message and changes nothing". On a slow or remote
link, the cue toast breaks that promise for exactly the A15 input. The bucket-E case
`BareKeys_UnknownProjectInSentence_NoViewNoToast` will not catch this, because the fake answers
inside 0.3 s. The gesture also holds the slot for up to 5 s, refusing a real link paste the user makes
right after it (B1.6).

**Disposition: fix.** Choose one rule and write it into B6.3, B6.7 and C10.3/C10.4. One option: ask
the live list, and show the cue, only when `ParsedLinks::BareKeysOnly` is true, the same predicate that
already decides the B6.6 warning. A sentence would then be decided from (a) and (b) alone. Add an
A-level session case: a sentence with an unknown key and a held job produces no cue past 0.3 s.

## 3. Re-planning at Commit can turn a bare key into an "Add site" offer, against C10.2 / A16

C10.2 says "`OfferAddSite` cannot arise from a key". C10.6 says `PrepareCommit`'s re-plan "plans
from the already-resolved `parsed.Links` against the live site table". The current `PrepareCommit`
(`src/Ui/SmatchetLinkGestureUi.cpp:261`) does exactly that, and on `NeedsConsent` it goes back to
`RouteAfterPlan` and from there to the consent dialog. A bare-key row carries the authority of the
row it was placed on at planning time. Suppose that row is removed, or its domain is edited, while the
gesture waits in `AwaitProjects`, `AwaitEditsDrain` or Commit's pane wait (up to 5 s + 2 s + 2 s). The
re-plan then sees an unknown Cloud authority with a Cloud first site and returns `OfferAddSite`. Bare
keys would then offer to re-add a site the user just removed. That breaks B6.2 ("nothing in the text
can add a site … No consent dialog") and A16 ("[no bare key] opens a consent dialog"). `JiraLink` has
no field recording where a row came from, so the re-plan cannot tell the two kinds of row apart.

A16 is also ambiguous. Through B6.2, B2.3's rules apply unchanged, so a bare key placed on an
inheriting self-hosted row or an ambiguous host **does** open the B3 dialog, in its
**Open Preferences / Cancel** form. A16's "opens a consent dialog" should say that it means the
**Add site** offer, or the E case cannot be written against it.

**Disposition: fix.** Give `JiraLink` a `FromBareKey` flag, or keep the bare-key rows apart until
`PlanGesture` runs. At re-plan, drop a bare-key row whose authority is no longer exactly one configured
row, and count it as "no project known on this site". Never let such a row lead to `OfferAddSite`.
Add a plan-table A case for this. Reword A16 to "never offers **Add site**".

## 4. The new `AppController_KnownProjects.cpp` fails the `app-controller-fan-in` gate

Plan item 41 adds a **new TU** that includes `AppController.h`. `appcontroller_fan_in_audit.py --diff`
fails closed when the includer count at HEAD exceeds the merge-base count, which a new includer causes
unless another is removed. Only a `SMATCHET_DEVIATION(rule=app-controller-fan-in; …)` marker above the
include escapes it. The plan's § Risks / non-goals lists this gate only as "the gesture TU must not
include `AppController.h`". Neither item 41 nor S9's decisions mention the new includer, a deviation
marker, or putting the code into an existing `AppController_*.cpp`.

**Disposition: fix.** Either put `StartKnownJiraProjects` in an existing AppController TU that is
still under the 1,200-line ceiling, or record the deviation in item 41 and § Risks with its reason.

## 5. Plan item 42 does not say where the job is started, and S9's write set has no `SmatchetUI.h` row

Item 42 says the job "is started through a `SmatchetUI` member in
`src/Ui/SmatchetGridPaneWindows.cpp`'s neighbour TU that already holds `app`". "Neighbour TU" names no
file. `applyPendingLinkGesture(AppController&, …)` in `SmatchetLinkGestureUi.cpp` already receives
`app`, but that file cannot call a member function on it without `AppController.h`. So the new member
needs a definition site in an existing `AppController.h` includer (as `linkGestureSiteSwitchSafe` and
`serviceLinkGestureWatches` have in `SmatchetGridPaneWindows.cpp`). It also needs a declaration in
`include/Ui/SmatchetUI.h`. That header is item 15 of S5 and is not in items 39–44. As written, the
slice owner has to guess where the job starts, and S9's write set is incomplete.

**Disposition: fix.** Name the member (for example `startLinkGestureProjectLookup(AppController&,
UiDrawSession&)`) and its TU (`SmatchetGridPaneWindows.cpp`). Add `include/Ui/SmatchetUI.h` to S9's
write set, and update design C4's "six in all" member count.

## 6. Downstream cascade: "link gesture" still means "carries a Jira link" in the spec Terms and the shipped docs, and S9 owns no doc or QA.md refresh

- Spec § Terms: "**Link gesture** — one drop or one paste that carries at least one Jira link." B1.3
  now makes a text with only bare keys of a known project a link gesture. The Terms line was not
  amended.
- `docs/CONTEXT.md:20` ("text that holds Jira issue links") and `docs/guides/keyboard-shortcuts.md:387`
  ("the Jira issue links on the clipboard open … Text without a Jira link changes nothing") were
  written by S8. Once S9 lands, both are false: a clipboard holding `BLOOP-109` opens a view.
- `QA.md` was generated from § QA at the end of S8, which is already logged as done. The new
  `### Bare keys` scenario is in the plan's § QA but not in `QA.md`. S9's write set (items 39–44) has
  no docs row and no `QA.md` regeneration, and S8 does not run again. At close, the drained QA would
  miss the scenario.

**Disposition: fix.** Amend § Terms. Add to S9 a docs row covering `docs/CONTEXT.md`,
`docs/guides/keyboard-shortcuts.md` and regenerating `QA.md` from § QA.

## 7. "In both gestures" has no drop path in this item, and no criterion or test covers a dropped bare key

The user decision reads "**Yes**, in both gestures". In this item, the only drop delivery is X11
through `PostFileDrop`. There, `droptext::SplitDroppedEntries` (C2) sends only `http`/`https` entries
to `LinkText`, and every other entry stays a **path** routed to drop zones and Plan Docs. A dropped
entry `BLOOP-109`, if GLFW delivered it at all, would be opened as a file and never reach
`ParseLinkText`'s bare-key pass. GLFW only accepts `text/uri-list`, so a dragged text selection is not
delivered at all. The Windows text drop is the follow-up. The only drop route that would carry a bare
key is the `PostLinkTextDrop` seam. A14–A20 and their tests are all about paste, and no case drives a
bare key through the seam (the A10 analogue is `TextDropThroughSeam_OpensView`, which uses links only).

**Disposition: fix.** In B6, say that in this item a dropped bare key works only through the text seam
(the Windows follow-up). On X11, plain text is not delivered and a non-URL entry stays a path, as in
B1.3. Add one bucket-E case, `TextDropThroughSeam_BareKey_OpensView`, or state in the plan that the
seam case covers it because the seam and paste share `StartGesture`.

## 8. QA "Bare keys" step 4 has a precondition the build cannot reach as written

"With two sites, paste a key of a project only the second has: the active site switches and the view
opens." B6.3 asks the live list only for the **active** site. The second (non-active) site is known to
have the project only from (a) its saved picker list or (b) a cached ticket. A tester who has never
opened that project on the second site gets the B6.6 warning instead, and the step reads as a failure.
The step also does not say that the second site needs its own e-mail and token, or that both sites
must be Cloud (B2.3 / A18). Otherwise the result is the Preferences dialog.

**Disposition: fix.** Add the precondition: "a project you have already opened on the second site
(through its project picker or a view), where the second site has its own account or both sites are
Atlassian Cloud".

## 9. QA "Bare keys" steps 2 and 5 restate bucket-E cases

- Step 5 ("Go offline and paste a key of a project you have opened before: the pane opens and shows
  the cached row") is `BareKey_Offline_KnownFromSavedList_OpensView` /
  `BareKey_KnownFromCache_OpensView` with nothing manual added. The one manual part in the parallel
  Paste step 5, the freshness cue, is left out.
- Step 2 (`UTF-8` / `SHA-256` sentence: nothing happens) restates
  `BareKeys_UnknownProjectInSentence_NoViewNoToast`. It earns a manual step only for what the fake
  cannot show: a real site's live-list latency and the cue of finding 2.

**Disposition: fix.** Drop step 5, or make it check the freshness cue. Keep step 2 only if it is
reworded to test, online against a real site, that no "looking up" toast appears (after finding 2's
fix).

## 10. B6.4 can place a key on an unusable row when a later site could open it

B6.4 places a key with no link on "the first configured site, in Preferences order," that knows the
project. If that row is an inheriting self-hosted site or an ambiguous host, `PlanGesture` returns
`PreferencesOnly` and the user gets the B3 dialog. That happens even when a later configured site with
its own credentials also knows the project and could have opened it. For links this cannot happen,
because a link names its host. For bare keys, the choice belongs to the design and the outcome is
avoidable. The C10.2 resolver table in A17/A18 has no row for it.

**Disposition: fix.** In `ResolveBareKeys`, skip a row whose plan would be `PreferencesOnly`
(`KnownWouldInherit` / `AmbiguousSite`) when another row that knows the project is usable. Add a
resolver-table row for this. Alternatively, accept it and say so in B6.4, so the dialog is expected
behaviour.

## 11. The B6.7 cue and the B6.6 left-out clause have no automated case

The plan's verification rows A14–A20 do not cover (a) the 0.3 s "looking up" toast (shown only with
`LiveAsked`, and once only) or (b) the result-toast clause "N key(s) not opened: no project known on
this site". A17's resolver table counts the keys but does not check the message. `LinkGestureSession`
is already doctested with a clock, so the cue's timing is a cheap A case. The existing
`ResultToast_NamesCountHostAndLeftOuts` E case can take one bare-key left-out.

**Disposition: fix.** Add both cases to the § Verification rows of A17 and A20.
