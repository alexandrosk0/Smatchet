# The pipefail lint does not read workflow and action steps

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-28
- **Observed on**: the independent review of the pull request that moved `agent-layer` to ecfff2a0
- **Status**: open

## What happened

The layer's shell lint refuses `| grep -q` and an unguarded `| head` in `.sh` files that set pipefail. A `run:` block with `shell: bash` has pipefail on too, but no rule reads it. The blocks were fixed by hand, and `perf-pr-fast.yml` was missed at first: with two marker comments on a PR it could lose the id and post a third.

Five such lines remain, and no failure was seen in any of them:

- `cmake --version | head -1` in `build-and-test.yml` and `mobile-emulator-smoke.yml`, and `clang-cl --version | head -1` in `setup-pinned-llvm/action.yml`: a few lines of output.
- `grep … | head -1` in `issue-janitor.yml`: a small file.
- `cmake --build --preset ninja-iter-unreal-msvc -- -n 2>&1 | head -200` in `build-and-test.yml`: its output can be long, so this one is the most likely to fail.

## Concrete next action

Extend rules 6 and 12 of `agent-layer/agents/scripts/core/test-shell-lint.sh` to `run:` blocks in `.github/workflows` and `.github/actions` whose shell is bash, then guard the lines above.
