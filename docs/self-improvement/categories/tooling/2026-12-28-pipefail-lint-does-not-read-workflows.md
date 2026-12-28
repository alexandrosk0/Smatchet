# The pipefail lint does not read workflow and action steps

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-28
- **Observed on**: the independent review of the pull request that moved `agent-layer` to ecfff2a0
- **Status**: open

## What happened

The layer's shell lint refuses `| grep -q` and an unguarded `| head` in `.sh` files that set pipefail. A `run:` block with `shell: bash` has pipefail on too, but no rule reads it. The blocks were fixed by hand, and `perf-pr-fast.yml` was missed at first: with two marker comments on a PR it could lose the id and post a third.

Four `cmake --version | head -1` or `clang-cl --version | head -1` lines and one `grep … | head -1` stay in `build-and-test.yml`, `mobile-emulator-smoke.yml`, `issue-janitor.yml` and `setup-pinned-llvm/action.yml`. Their output is short and no failure was seen.

## Concrete next action

Extend rules 6 and 12 of `agent-layer/agents/scripts/core/test-shell-lint.sh` to `run:` blocks in `.github/workflows` and `.github/actions` whose shell is bash, then guard the lines above.
