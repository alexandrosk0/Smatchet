- 2026-12-25 · code-review · [test] · P3 — Three layer suites report failures instead of skips when Python is missing, and some still delete a variable they never start empty
  Details: `teardown` in `coderabbit_triage.bats`, `capture_intent.bats` and `required_context_parity.bats`
  (`agent-layer/tests/bats/`) ends with `[ -n "$X" ] && rm -rf "$X"`. When `setup` skips, that test is false and bats
  reports the skip as a failure. Several other suites delete a variable that is set after a skip or only inside a test
  (for example `capture_intent` `PROJ_DIR`, `merge_watcher` `GTMP`), so an inherited value would be deleted. The names are
  unlikely in an environment; the likely ones were fixed in the-unwilling-agentic-bunch#70.
  Concrete next action: end those teardowns with `return 0`, start every variable a teardown deletes empty at file level,
  and add a lint over `agent-layer/tests/bats/*.bats` for both shapes: a `teardown()` whose last command is
  `[ … ] && rm …`, and a variable deleted in `teardown()` without an empty start at file level. Known bad cases: the three
  suites above for the first, `capture_intent` and `merge_watcher` for the second, all at layer commit 401e2df.
  Also reword the host's `.github/workflows/shell-lint.yml`, whose comment and step name still say "5-rule".
  Status: open
  Last-reviewed: 2026-12-25
