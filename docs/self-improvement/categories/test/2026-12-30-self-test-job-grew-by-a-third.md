- 2026-12-30 · ci-watch · [test] · P2 — The required self-test job grew by a third in one day, and two suites are most of it
  Details: `Agentic self-tests (bats)` had a median of 13 minutes (longest 18) before #3487 was merged on 2026-12-29 and 18
  (longest 24.2 of the 25 allowed) after it. The limit is now 40; the time is not. In run 52628211945 the 307 suites were 4877
  seconds of work on four workers and took 1437.
  1. `release_upgrade_matrix.bats` (743 s) runs the whole matrix in nearly all of its 102 cases, and #3487 took the matrix from
     three rows to seven. One full run starts the stand-in app 44 times: 14.6 s locally, 8.4 s of it CPU. Most cases switch on
     one defect that one kind of row must catch. #3476 added about 40 s more. `release_differential.bats` (561 s) drives the
     builds in 57 of its 124 cases and grew with #3505.
  2. The upgrade matrix starts 694 s into the run and ends last, so three workers were idle for the last
     236 to 316 seconds. It splits itself in four, so not all of that time is lost.
  Concrete next action: (1) give `upgrade-matrix.py run` a tests-only row filter that the release workflow cannot use by
  accident, let each defect case name the rows that must catch it, and keep the full matrix for the passing cases and for
  every case about the row count, the order of rows or the report. A downgrade row needs the upgrade row of its release:
  alone it fails without any defect. Prove it by listing, before and after, the check each case
  fails on. (2) Start the suites that split themselves first in `run-selftests-parallel.sh`. Measured in one
  container with four cores: a full run took 712 seconds instead of 809. The agent layer holds the canonical copy of that
  script, so the change goes there first and the host copy follows with the pointer.
  Progress 2026-12-30: (1) is done with `--only-rows`; a run that leaves a row out exits with 3 even when its rows pass. The
  suite runs 248 rows instead of 725 and took 202 seconds instead of 544 in one container with four cores. Each row that
  still runs failed the same checks as before. For (2) the two suites carry the line `# selftests: first`; it takes effect
  once the layer pointer holds the runner that reads it.
  Status: open
  Last-reviewed: 2026-12-30
