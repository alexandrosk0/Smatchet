# `dup_audit.py` and `function_size_audit.py` run for more than 10 minutes with `--diff` on Windows

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-12-08
- **Observed on**: PR #2659 (#2446 fix), during the project `code-review` agent's pass on the staged diff, on a Windows host.
- **Status**: open

## What happened

The reviewer ran the delta gates over a 6-file diff:
- `agent-layer/agents/scripts/core/dup_audit.py --diff origin/develop`
- `agent-layer/agents/scripts/core/function_size_audit.py --diff origin/develop`

Neither finished within 10 minutes. The reviewer gave up on both, and a manual reading of the touched functions stood in for the size and clone checks. Neither gate failed: they never returned. On the same diff, `scripts/dev/pre-ship.sh --ack-review origin/develop` later passed, so the gates do finish when run through the pre-ship driver.

## Why (unconfirmed)

Not investigated. Leading guesses, cheapest to tell apart first:
1. The scripts run directly scan the whole tree, or the merge-base tree, instead of the changed files. Pre-ship may pass a narrower file list or a cached base.
2. Per-file `git show <base>:<path>` subprocesses are slow on Windows, where each one costs tens of milliseconds. Over a large tree that adds up to minutes.
3. Under Git Bash, a path-conversion or CRLF mismatch makes the base-side lookup miss, so the scripts fall back to a full scan.

## Proposed fix

1. Time both scripts with `--diff origin/develop` on a Windows checkout, once run directly and once through `pre-ship.sh`, and profile the slow one (`python -X importtime`, then `cProfile` on the main loop).
2. If guess 2 holds, batch the base-side reads into one `git cat-file --batch` process.
3. Add a wall-clock budget, so a run that cannot finish says so and names the phase it is in, rather than running silently. Add a note to the `code-review` agent that these gates are run through `pre-ship.sh`.

**Done when**: both scripts finish with `--diff origin/develop` on Windows in under 60 s for a diff of about 10 files, and a bats case pins the budget message.

Update 2026-12-22: fixed in the agent-layer repo by its PR #52, but not timed on Windows. Both scripts started one `git show` per first-party file; they now read the base only for changed files, and a run over `SMATCHET_AUDIT_BUDGET_SECS` (default 60) names its phase. On Linux the function-size run went from 31-37 s to 7-12 s and the duplication run from 31-36 s to 20-27 s. What is left needs a Windows machine: time both with `--diff origin/develop` after the pin bump, and archive this if each stays under 60 s.

Last-reviewed: 2026-12-22
