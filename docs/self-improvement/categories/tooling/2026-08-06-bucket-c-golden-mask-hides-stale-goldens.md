- 2026-08-06 · claude-code · [tooling] · P1 — bucket-C's sanctioned golden-diff step mask makes a *stale golden* indistinguishable from a *passing* one: a UI-pixel change ships, the capture stops matching, and nothing anywhere reports it

  Observed while making the `user-info-*` screenshot scenarios deterministic
  (PR #1962). Four `user-info-*` goldens deviate from a current capture at
  `y=[8,19] x=[273,296]`, `linf=81` — the menu-bar "Help" label, dim
  `(154,154,154)` in the golden vs bright `(232,232,232)` in the capture.
  Cause: PR #1937 (About dialog) moved `drawMenuBarHelpMenu(ctx)` outside the
  `trackerLocked` `BeginDisabled()` block
  ([`SmatchetUI_MainMenu.cpp:142-174`](../../../../Source/Core/src/Ui/SmatchetUI_MainMenu.cpp))
  and regenerated no goldens. Three more goldens
  (`code-syntax-coloring`, `command-palette-fuzzy`, `dock-gap-sentinel`,
  `linf≈240`) are stale from an older theme-palette change — window background
  `(15,15,15)` in the golden vs `(31,31,36)` in every capture; those files date
  to 2026-05-26/31. Seven stale goldens, none of which ever produced a signal.

  Mechanism. `AGENTS.md` § Merge gates lists bucket-C's golden diff as one of
  three sanctioned step-level masks — the step runs, the diff fails, the mask
  swallows the exit code, and the check reports green. The mask was justified by
  scenario nondeterminism (a flaky capture must not block merge), and that
  justification was real. But the mask is *total*: it discards the pass/fail
  signal entirely rather than downgrading it. A golden that is stale for a
  perfectly deterministic reason — a deliberate, permanent UI change the author
  simply did not regenerate for — is reported exactly like a clean run. The gate
  that exists to detect an unintended pixel change cannot report an intended one
  either, so goldens rot silently and the rot is only ever found by someone
  debugging something else.

  Compounding: nothing else keys on it. `postmortem-owed.sh` looks for
  merge-instant signals (non-SUCCESS checks, override labels, `Revert`, overdue
  deviations); a masked step emits none, so no owe is raised. The staleness has
  no expiry, no age nag, and no inventory — the only way to learn a golden is
  three months out of date is to diff it by hand.

  Proposed gate — **split reporting from blocking; never discard the verdict.**
  Two parts, either useful alone:

  1. **Report the diff even when the step is masked.** Have the bucket-C step
     always write its per-scenario verdicts (`name`, `linf`, band `y=[a,b]`,
     golden mtime) to a job-summary table / artifact regardless of the mask, and
     have the PR checks surface it. A stale golden then shows up on the PR that
     changed the pixels, attributable to that author, without gaining the power
     to block a flaky lane.
  2. **Graduate the now-deterministic subset to blocking.** PR #1962 removes the
     three nondeterminism sources behind the `user-info-*` flake (pre-`Draw`
     dispatcher-drain clobber, docked-tab focus, ephemeral update-modal focus
     theft) and measures 0/20 deviations twice. The flakiness that justified the
     mask no longer applies to that subset, so `user-info-*` can carry an
     unmasked diff while the remaining scenarios stay masked pending their own
     determinism work (the `ScenarioRunner::Tick` double-call is the known
     outstanding cause for scenarios that draw in `OnFrame`).

  Part 1 is the class fix and should land first — it converts *every* masked
  step from "silently discards its verdict" into "reports it," which is the
  property the other two sanctioned masks (fuzz-smoke's stochastic run, bucket-E's
  Mesa per-test run) lack for the same reason. Part 2 is the instance ratchet.

  **Status update 2026-08-15 — part 1 SHIPPED, part 2 still open.** The class fix
  landed: `scripts/dev/test-screenshot-diff.sh` writes a per-scenario verdict row
  (`scenario`, `verdict`, `linf`, `tol`, golden date, golden age in days) to its
  golden-report file on **every** outcome — pass, fail, bootstrap, missing
  capture, spawn failure — and the bucket-C job renders it into the job summary +
  uploads it as an artefact from a step that is `if: always()` and exits 0 on
  every branch, so reporting carries no blocking power. The two new steps sit
  **after** the lane-integrity step on purpose: a reporting step that could fail
  ahead of the teeth would skip them (lane-integrity carries no `if: always()`).
  `tests/bats/bucket_lane_launch_smoke.bats` pins the rows on the failing path,
  the git-sourced date on the passing path, the `-` fallback, and the opt-in (no
  env var → no file).

  **The date must come from git, not the filesystem** — caught by running the
  first build of this on the real lane (PR #2023, run 31904156001), where every
  row read `2026-08-15  0` while git dates those same goldens 2026-08-06/09. A
  CI checkout stamps every file with the checkout time, so an mtime-based age
  reports a months-old golden as brand new: the fresh-looking lie this report
  exists to kill, reintroduced by the report itself. The driver now dates each
  golden by the commit that last changed it and prints `-` when git cannot
  answer (untracked / shallow clone), never a number; the bucket-C checkout
  carries `fetch-depth: 0` so that history exists.

  **First-run finding (feeds part 2):** that same run reported all seven
  scenarios `fail` with `linf=-1` — the diff helper's *dimension mismatch*
  sentinel, not a pixel delta. Under llvmpipe on the CI runner the captures do
  not even match the goldens' dimensions, so part 2's ratchet cannot simply be
  flipped on for `user-info-*`: the CI-native capture size has to be reconciled
  first (or the ratchet scoped to a developer-GPU run). Lane status was `fail`,
  not `broken` (8 passed / 7 failed — the non-diff assertions pass), so
  lane-integrity stayed green and the mask swallowed all seven — exactly the
  silent rot described above, now visible on every run.

  **Reporting must not be able to block either** (CodeRabbit round 1 on #2023,
  both findings accepted). `if-no-files-found: ignore` covers only an *absent*
  file, so a genuine `upload-artifact` error (timeout, blob-storage 5xx) would
  have redded this advisory lane *after* lane-integrity already passed — the
  blocking power the design explicitly disclaims, reintroduced through the
  publication path. Every pure-reporting step in the lane now carries
  `continue-on-error: true` (the verdict report and its upload, plus the
  pre-existing capture-PNG and child-log uploads, which had the same flaw), so
  lane-integrity is the lane's only teeth by construction rather than by luck.
  The lane's checkout also takes `persist-credentials: false`: it runs
  branch-controlled code and needs only local `git log` reads, never an
  authenticated fetch or push (zizmor `artipacked`).

  Round 2 caught a *fourth* instance of the same class — the pre-existing
  `Surface bucket-C spawned-child log` step, whose body sets `-uo pipefail` but
  inherits `-e` from the Actions bash wrapper, so a failing `mkdir`/`cp`/`cat`
  would red the lane after the teeth passed. Three such steps across two review
  rounds is the signal that the property needs enforcing rather than re-arguing:
  `bucket_lane_launch_smoke.bats` now asserts the **lane shape** — exactly one
  lane-integrity step, it keeps its teeth, every step after it is
  `continue-on-error`, and the checkout carries `fetch-depth: 0` (dating a golden
  needs real history). The assertion was negative-tested: stripping
  `continue-on-error` from one upload fails it by name.

  Round 3 found the report contradicting its own driver: `dock-gap-sentinel`'s
  pink-clear scan is a NON-diff assertion, so a pink failure incremented `FAILED`
  while a clean image diff still wrote a `pass` row — the summary would have
  called the scenario healthy on a run the driver failed. Non-diff assertion
  results now propagate into the row as a distinct `fail-assert` verdict (its
  `linf` column can look healthy, which is exactly why it needs its own token),
  covering the bootstrap paths too. Negative-tested: with the fix reverted and
  the test kept, the row reads `pass` and the assertion fails.

  The rule generalises in
  [`merge-gates.md`](../../../../agent-layer/docs/agent-rules/merge-gates.md) § Sanctioned step-level
  masks: *a mask may suppress blocking, never reporting* — the property the other
  two sanctioned masks (fuzz-smoke's stochastic run, bucket-E's Mesa per-test
  run) still lack, and the natural next application of this shape.
  Part 2 (graduate the now-deterministic `user-info-*` subset to an unmasked
  diff) is unchanged and still needs the golden regeneration below.

  Prerequisite for both: the stale goldens need regenerating, which is
  approval-gated by
  [`golden-image-approval.md`](../../../../agent-layer/docs/agent-rules/golden-image-approval.md) —
  an unmasked gate over a stale golden is a red check, not a signal. PR #1962
  cleared four of the seven with explicit approval (the `user-info-*` set), so
  part 2's ratchet is unblocked for that subset. The remaining three
  (`code-syntax-coloring`, `command-palette-fuzzy`, `dock-gap-sentinel`) are
  still stale and still masked — they need their own determinism work first,
  since the `ScenarioRunner::Tick` double-call
  ([`debt/2026-08-06-scenario-runner-ticks-twice-per-frame.md`](../applied.md))
  double-draws any scenario that renders from `OnFrame`.
  Re-scoped 2026-10-04 (backlog-sweep-2026-10): the 'regenerate the stale goldens first' prerequisite appears met — tests/golden/PROVENANCE.tsv lists all 7 goldens as CI-native (bootstrap run 32049223602, Mesa 24.2.5, 1920x1009 / 480x1009). What remains is evidence, not code: collect the masked step's per-scenario verdicts from recent bucket-C job summaries, and graduate the user-info-* scenarios to an unmasked diff only once they show deterministic passes. Not doable from a container that cannot read CI job summaries.
  Update 2026-12-11 (part 2 applied, whole lane): the reporting from part 1 is what
    made the bisect possible. The goldens landed CI-native in #2620 (bootstrap run
    46279349001), then went stale twice while masked: #2629 (search-box placeholder
    text) moved the four `user-info-*` scenes to L_inf 94-95 on its own PR runs, and
    #2639 (facet-chip row) moved six scenes to 240. Both were intended UI changes
    whose PRs merged past the advisory verdict. Every develop run 2026-12-05..11 gave
    identical L_inf per scenario, so the lane is deterministic. With all seven
    regenerated in #2711, the whole lane graduated (not only `user-info-*`): a
    `Golden diff gate` step (`scripts/dev/check-bucket-c-golden-gate.sh`) blocks on
    any non-`pass` row, on a soft-passed `bootstrap` of a missing golden, on a
    missing/duplicate/unknown row, and on `check-golden-provenance.sh --strict`.
  Status: applied (part 1 shipped 2026-08-15; part 2 shipped 2026-12-11 for all
    seven scenarios)
  Last-reviewed: 2026-12-11
