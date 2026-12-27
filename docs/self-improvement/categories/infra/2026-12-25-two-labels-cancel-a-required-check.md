- 2026-12-25 · coordinator · [infra] · P3 — Two labels added at once cancel one run of a required check, which can leave a green PR blocked
  Details: `coverage-gate.yml` (`Test-delta gate`) and `perf-pr-fast.yml` (`Perf PR-fast (windows-2022)`) run on `labeled`
  with `cancel-in-progress: true`, and both checks are in `required_contexts`. Two labels in the same second start two runs
  and one is cancelled. GitHub appears to count the check of the newest check suite, also when that is the cancelled one.
  `All checks green` had the same shape until #2870 made it a commit status: #3342 was green but `blocked` for about
  100 minutes that way (reported by the coordinator). On #3347 the cancelled run was the older one, so it did no harm.
  Workaround: re-run the cancelled run.
  Concrete next action: stop those two workflows from cancelling a run of the same commit, and add a bats case that reads
  every workflow behind `required_contexts` in `project.config.json` and fails on `labeled` together with
  `cancel-in-progress: true`. Known bad case: both files as of 6d471bd9d.
  Status: open
  Last-reviewed: 2026-12-25
