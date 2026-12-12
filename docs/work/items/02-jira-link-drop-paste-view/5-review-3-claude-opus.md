# 02 · Open dragged or pasted Jira links as a view — Post-implementation review (pass 3)

Against `1-specification.md`, `2-design.md` and `3-plan.md` (spec B6, design C10, plan items 39–45 and
§ Deviations S9), at `001b129` plus the uncommitted S9 working tree (bare issue keys: `JiraLinkGesturePure`,
`KnownJiraProjects`, `AppController::SyncCacheShared`, `JiraClient::ListProjectsTyped`, `LinkGestureSession.h`,
`SmatchetLinkGestureUi.cpp`, `SmatchetGridPaneWindows.cpp`, localization, tests, fuzz corpus, docs).

Read-only pass, code inspection only; no builds or test runs.

## Findings

### 1. [P3] A failed live project list over a stale saved list reports "not known", not "could not be checked" — `Source/Core/src/KnownJiraProjects.cpp:121`

`AskLiveList` returns `!outcome.Failed || outcome.FromSaved`. The live list is asked only when the
saved list (already read in step (a)) did not hold the project, and `projects::LoadProjectList` asks the
tracker only when that saved list is missing, empty, at the cap or older than its lifetime. When the
request then fails (a transport error while the app is not yet flagged offline, or a 5xx), `LoadProjectList`
falls back to the same saved list (`FromSaved = true`). `AskLiveList` counts that as an answer, so
`job.ReadFailed` stays false and `ChooseBareKeyWarning` picks `Unknown`. The user sees "No Jira site you use is
known to have the project BLOOP. Open a view of that project once…" although the live answer never
arrived.

Spec B6.6 keeps "no site is known to have it" for the case where every lookup answered. It uses "could not be
checked … try again online" for the case where the answer could not be had. The fallback copy holds nothing
step (a) did not already read, so it cannot be the answer that the live ask was made to get. The test
`KnownJiraProjects.test.cpp:295` ("…unless a saved copy answered") encodes the mismatch: its fixture's saved list
is "an older saved list that does not hold BLOOP".

Scenario: online, the picker's saved list for the active site is a day old (past `LookupCacheTtlSec`), and
`BLOOP` was created since. The user pastes `BLOOP-109` during a network blip and is told to open a view of
`BLOOP` once, which is the wrong advice. A retry is what works.

Fix: make a failed live list unchecked whatever `FromSaved` says (`return !outcome.Failed;`), and flip the
test's second fixture to `CHECK(fallback.ReadFailed)`.

**Disposition: fix.**

### 2. [P3] Plan fidelity: the real-cache worker test and the stage test named by the plan were not written, and no deviation says so — `docs/work/items/02-jira-link-drop-paste-view/3-plan.md:163`, `:309`, `:320`

- Plan item 44 and verification row A14 name a **new** `tests/Core/KnownJiraProjects.posix.test.cpp` (the A14 row
  calls it `AppControllerKnownProjects.posix.test.cpp`): "the reader over a real `LocalCacheManager`, offline
  and online with a fake backend". What landed is `tests/Core/KnownJiraProjects.test.cpp`, and its header says
  "Fakes only". That leaves no Linux-run test showing that `GetAllTicketIds(JiraSiteCacheKey(cfg, domain))` and
  the saved project row are found under the keys that sync and the picker actually write. Only the
  Windows-only bucket-E cases cover that join.
- Row A20 names "a session test with a gated job and the clock (the stage ends at the deadline, late `Done`
  ignored, the cue after 0.3 s only with `LiveAsked`, the could-not-check wording after a timeout and
  offline)". What landed tests only the three pure helpers (`StepProjectWait`, `ProjectCueDue`,
  `ChooseBareKeyWarning`). Nothing drives `StepProjects` / `FinishProjects` through a timeout, a late `Done` or
  the cue. No bucket-E case covers the live-list path either (A14's "online, project never opened"), so that
  path rests on QA step "Bare keys 1".

§ Deviations S9 records four other departures but not these two, contrary to the plan-doc rule that a deferred
§ Files-to-modify row needs a same-turn deviation and a backlog entry.

Fix: write the real-cache test (it is portable and cheap), or record both reductions in § Deviations with a
`Spawned.md` entry.

**Disposition: fix** (the test, or the deviation plus `Spawned.md`).

## Checked and not raised

- Scan (`ReadBareKeyAt`, `ReadUrlToken`'s `keyFreeUntil`): the boundary sets match B6.1 byte for byte. A cut-final
  `.` is handled, and so are 65-byte prefixes, 11-digit numbers, `ABC-123-456` and `browse/`/`host.` prefixes.
  Lookahead is bounded at each boundary position, so the scan stays linear.
- `ResolveBareKeys` / `SiteForBareKey` against B6.4: the active row first, then a usable row in table order,
  then the fallback. With links, a key joins only the chosen site. A key never reaches `OfferAddSite`
  (`WithoutOrphanedBareKeys` also covers the re-plan at Commit). `LinkGestureSiteRefs` indexes line up with
  `BuildSiteTable` rows.
- Live-list guards: the active row, the focused key and the live authority must agree. `LiveSiteCurrent` is
  checked on the worker, the single-flight latch is released by RAII, and the backend is kept alive. The
  `JiraClient` per-site list cache now keys on site and account.
- Session lifetime: `ResetGesture` clears the job. A late `Done` after the deadline is ignored. A second gesture
  is refused while `stage != Idle`.
- Spec-sanctioned: a link plus prose such as `UTF-8` counts the prose key as "not opened" in the result toast
  (B6.4 / B6.6). Spec-internal: B6.2 allows an ambiguous row at resolve time but B6.5 drops a row that is "not
  exactly one site" at Commit; the code keeps an ambiguous row (Preferences-only dialog), which is the safe
  outcome.

## Spawned-work sweep

`Spawned.md` carries the two S9 ideas (a consent step for a key-caused switch; a live list for a non-active
site), matching design § Risks and § Deviations. Finding 2's reductions are the only spawned scope not yet
recorded there.

## Verdict

```json
{"criteria": {"task_satisfaction": 0.9, "correctness": 0.85, "evidence_quality": 0.8,
  "regression_risk": 0.85, "security": 0.9, "project_invariants": 0.9,
  "scope_discipline": 0.85, "verification_completeness": 0.65},
 "confidence": 0.7, "hard_veto": false, "veto_reason": ""}
```
