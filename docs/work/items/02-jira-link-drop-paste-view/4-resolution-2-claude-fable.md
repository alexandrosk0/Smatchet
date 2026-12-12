# 02-jira-link-drop-paste-view — Review resolution (round 2, pre; the bare-key amendment)

Addresser: the authoring session (harness `claude`). Round 2 of the pre gate reviewed the
2026-12-12 amendment (spec B6, A14–A20, P11–P13; design C10; plan S9). Two legs, `claude-opus`
(11 findings) and `claude-sonnet` (10); the other harnesses' CLIs are not installed here. The two legs
overlap heavily; the findings are merged below. Every one was checked against the artifacts and, where
it depended on code, the tree.

## R1 — B6.3 forbade the live list it also allowed
- **Raised by:** opus §1
- **Disposition:** fix. The closing sentence now reads "A site other than the active one is never asked."

## R2 — The live lookup and its cue fired for ordinary prose, against A15
- **Raised by:** opus §2
- **Disposition:** fix. The live list, its wait and its cue are limited to a keys-only text
  (`BareKeysOnly`, the predicate that already gates the B6.6 warning); a sentence is decided from the
  saved list and cached ticket ids alone. Written into B6.3, B6.7, C10.3, C10.4 and P12; A20 gains the
  "never for a sentence" case.

## R3 — Re-planning at Commit could turn a bare key into an Add-site offer; A16 said "consent dialog"
- **Raised by:** opus §3; sonnet §2
- **Disposition:** fix. `JiraLink::FromBareKey`; `PlanGesture` drops a bare-key row whose authority
  is not exactly one configured row (`GesturePlan::BareKeysDropped`) and never plans an offer from it.
  A16 now says "offers **Add site**" and B6.2 says the Preferences-only dialog can still show for an
  inheriting or ambiguous row. Plan A table added.

## R4 — The new TU would add an `AppController.h` includer
- **Raised by:** opus §4
- **Disposition:** fix, by design. The reader moves to a Core-root unit without `AppController.h`
  (`known_projects`, the model of `ProjectListLookup`); the UI member that starts it lives in
  `SmatchetGridPaneWindows.cpp`, a TU that already includes it; the one new accessor,
  `SyncCacheShared()`, joins `LookupCacheShared()` in its existing TU. The fan-in set does not grow.

## R5 — Where the job starts; the member count; the write set
- **Raised by:** opus §5; sonnet §6
- **Disposition:** fix. Named `startLinkGestureProjectLookup` in `SmatchetGridPaneWindows.cpp`, declared
  in `SmatchetUI.h` (seven members); plan items 15, 18, 41, 42 and design C4 updated.

## R6 — Downstream docs: Terms, CONTEXT, shortcuts guide, QA.md
- **Raised by:** opus §6
- **Disposition:** fix. Terms amended (*Link gesture*, *Bare key*, *Known project*); plan item 45 owns
  `docs/CONTEXT.md`, the shortcuts guide and the regeneration of `QA.md` at the end of S9.

## R7 — "In both gestures": no drop path carries a bare key in this item
- **Raised by:** opus §7; sonnet §4
- **Disposition:** fix. Decision row and new B6.8: paste and the text-drop seam only; X11 delivers no
  dragged text and a non-URL entry stays a path. New E case `TextDropThroughSeam_BareKey_OpensView`.

## R8 — QA preconditions and duplicates
- **Raised by:** opus §8, §9; sonnet §8
- **Disposition:** fix. § QA reworked: a live-lookup step (a never-opened project on the active site),
  the sentence step now checks that no cue shows, the two-site check folded into `Second site` with its
  precondition, the offline step kept as the freshness-cue check.

## R9 — B6.4 could pick an unusable row when a later one could open the key
- **Raised by:** opus §10
- **Disposition:** fix. `KnownSiteVerdict` (factored out of `DecideKnownSite`) lets the resolver prefer a
  row a link could switch to. B6.4, A18, C10.2 and the resolver table updated.

## R10 — The cue and the left-out clause had no case
- **Raised by:** opus §11
- **Disposition:** fix. A17 gains the result-toast clause case, A20 the cue timing.

## R11 — Design Shape and the Pillar callouts still said "no new thread / network / blocking I/O"
- **Raised by:** sonnet §1
- **Disposition:** fix. Shape paragraph and the Pillar 2 and 6 callouts name what C10 adds.

## R12 — A3 and B1.3 still promised "no Jira link changes nothing"
- **Raised by:** sonnet §3
- **Disposition:** fix. Both reworded; the keys-only warning is the one exception.

## R13 — The warning blamed the site on a timeout or an offline miss
- **Raised by:** sonnet §5
- **Disposition:** fix. B6.6 and C10.5 give a second wording ("could not be checked") chosen by
  `projectsTimedOut` and the job's `Offline` flag; A20 pins it.

## R14 — Interface contracts and probes omitted the C10 surfaces and claims
- **Raised by:** sonnet §7
- **Disposition:** fix. Contracts 10–12 and probes 13–14 added; probe 13 is settled by the picker's
  precedent (`StartAllProjectsFetch` runs `LoadProjectList` on a worker the same way).

## R15 — Plan header, Approach and log
- **Raised by:** sonnet §9
- **Disposition:** fix. Header says C1–C10, Approach names the new unit, C4's stage list gains
  `AwaitProjects`, the log marks S9 not started so the item cannot close before it lands.

## R16 — The tuning values were not put to the user
- **Raised by:** sonnet §10
- **Disposition:** fix. P11–P13 added to the proposals table, to be confirmed with the post-implementation
  sign-off; no decision was re-opened.

## Self-improvement
Empty.
