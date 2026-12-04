# `sort-applied-md.sh` treats an unknown flag as a normal run and rewrites `applied.md`

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-04
- **Observed on**: a read-only code-review agent reviewing PR #2589.
- **Status**: open

## What happened

The reviewer ran `bash agent-layer/agents/scripts/core/sort-applied-md.sh --help` to read its usage. The script only checks `"${1:-}" = "--check"`, so `--help` fell through to the default mode and re-sorted `docs/self-improvement/categories/applied.md` in place. The agent noticed and restored the file with `git checkout`, so nothing shipped. A read-only reviewer should not be able to change the tree by asking a script for usage.

Other layer scripts may share the shape (a mutating default reached by any unrecognised argument). That was not audited.

## Concrete next action

- Make `sort-applied-md.sh` accept only no arguments or `--check`, print usage on `-h` / `--help` and exit 0, and exit 2 with usage on anything else. Add a bats case that runs it with `--help` and an unknown flag against a fixture and asserts the file is unchanged.
- Sweep `agent-layer/agents/scripts/core/*.sh` for scripts whose default mode writes files and that do not reject unknown arguments, and apply the same pattern.
