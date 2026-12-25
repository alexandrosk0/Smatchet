- 2026-07-05 · claude-code · [infra] · P2 — mobile-texture-guard CI lane is advisory until its corrected command has a record of green runs

  Details: the `Mobile texture-guard smoke (Mesa headless GL, advisory)` job was held advisory because its
  `--spawn` run "hung under llvmpipe". It did not. The step ran
  `./Smatchet.exe scenario.run --name=mobile-texture-guard … --spawn`, without the `cmd` token that puts the exe in
  CLI mode (`Source/Standalone/CliCommandRunner.cpp`), so it booted the GUI, never started the scenario, and was
  killed at the 300 s bound. Evidence, 2026-12-22: every one of the 155 executions of the job in the
  `build-and-test.yml` runs since 2026-12-11 failed, and the log of job 157223388009 has the GL boot lines but no
  `[spawn] launching` line. Fixed 2026-12-22: the step runs `./Smatchet.exe cmd scenario.run …`, and
  `tests/bats/workflow_test_commands.bats` fails any `--spawn` call without `cmd`.

  Concrete next action: re-graduate the lane once it has about 10 consecutive green runs on the corrected command
  (the step outcome, not the job conclusion: the mask keeps the job green; a failing step uploads the
  `mobile-texture-guard-exe-*` artifact). Drop the step's `continue-on-error` and the ", advisory" name suffix, and
  update `docs/guides/testing-surface.md` plus the layer's `AGENTS.md` § Merge gates and
  `docs/agent-rules/merge-gates.md`, which name this lane as the one user of the `advisory` escape. If the scenario
  itself fails, that is a texture-guard defect to file as a GitHub Issue.

  Cross-ref: `docs/plans/shipped/all-gates-blocking.md` § Deviations.

  Status: open — needs the run record
  Last-reviewed: 2026-12-22
