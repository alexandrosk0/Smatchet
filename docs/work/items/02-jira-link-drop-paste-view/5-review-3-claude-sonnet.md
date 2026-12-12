# 02 · Jira link drop / paste → view — Post-implementation review (pass 3)

Reviewed against `1-specification.md`, `2-design.md` and `3-plan.md`. The surface is the committed branch plus the uncommitted working tree, which holds the B6 bare-key work. I read that bare-key delta in full: `KnownJiraProjects.{h,cpp}`, the new `JiraLinkGesturePure` scan, resolve and plan changes, the `AwaitProjects` stage in `SmatchetLinkGestureUi.cpp`, `startLinkGestureProjectLookup`, and the `JiraClient` project-list cache fix. I did not re-audit the earlier committed slices (S1–S5). Rounds 1 and 2 covered them, and I read no sibling review file. Read-only pass: no builds, no tests run.

## Problems

1. **Keys-only separator set is wider than the spec's** — `JiraLinkGesturePure.cpp` `IsKeyListSeparator`.
   Spec B6.6 defines keys-only as bare keys plus "white space, commas, semicolons". The code also treats `: . ! ? ( ) [ ] { } < > " '` as separators. The tests pin this (`JiraLinkGesturePure.test.cpp:605-611`: `(BLOOP-109);`, `"A-1" 'B-2'.`). Effect: a paste that is only `UTF-8.` or `(SHA-256)` counts as keys-only, so it can trigger the live project list (the one request B6.3 reserves for keys-only text) and the unknown-project warning. A bare word with nothing else around it is a narrow input, and the lookup is still limited to the active site, online, and one request at a time.
   Disposition: **accept**, but record it. Add a line to the spec's B6.6 and design C10.1 saying wrapping brackets, quotes and sentence punctuation count as separators, so the documents match the code and the tests.

2. **`ListProjectsTyped` now loads the configuration on every call, including cache hits** — `JiraClient.cpp` `ListProjectsTyped`.
   The `ConfigManager::Load()` that used to run only on a cache miss now runs first, to build the site/account key. The key is correct (the cached list is served only to the site and account that fetched it), and the callers I saw are picker or worker paths. I did not confirm that no caller runs it per frame.
   Disposition: **accept** if the project picker is the only per-open caller. If any caller is per-frame, move the key onto a cheaper snapshot.

## No finding on

- Trust properties of B6.2/B6.4/B6.5. A bare key becomes a `JiraLink` carrying a configured row's authority and `FromBareKey`. `PlanGesture` drops any such row whose authority is no longer exactly one configured row, and `PrepareCommit` ends with a warning when that empties the plan. So no key can reach an **Add site** offer or name a new host.
- Thread safety of the lookup. The worker writes `Sites` and `ReadFailed`, then releases `Done`. The UI thread reads them only after an acquire on `Done`, and ignores a job that finishes after the 5 s deadline. The live-list guards hold: single flight, release on every path, the active site and account re-checked just before the request, and the backend kept alive by the captured request.
- The scan is a single forward pass. Look-ahead starts only after a boundary byte and is bounded by the key caps. URL words are skipped through `keyFreeUntil`, and a key that touches the cut of a truncated text is dropped.
- Stage handling. `AwaitProjects` refuses further candidates through the `Idle` checks on paste eligibility and drop acceptability. `ResetGesture` reinitialises the new session fields, and `DiscardForMobile` ends the stage.

## Spawned work

`Spawned.md` already carries the Windows follow-up. The design's accepted risk (a bare key can switch to an earlier-added additional site with no dialog) should be a `Spawned.md` entry; the design says "recorded in `Spawned.md`". I did not open that file to confirm the entry is there. Disposition: **fix** if it is missing.

## Verdict

```json
{"criteria": {"task_satisfaction": 0.88, "correctness": 0.88, "evidence_quality": 0.75,
  "regression_risk": 0.85, "security": 0.92, "project_invariants": 0.9,
  "scope_discipline": 0.9, "verification_completeness": 0.7},
 "confidence": 0.6, "hard_veto": false, "veto_reason": ""}
```
