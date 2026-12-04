# `archive-backlog-entry.sh` dies with "Argument list too long" on Windows before archiving anything

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-28
- **Observed on**: archiving `debt/2026-11-26-legacy-find-field-by-id-pinned-accessor.md` from the nested worktree `build/wt-b28b` (Git Bash, Python 3.14).
- **Status**: open

## What happened

`bash agent-layer/agents/scripts/core/archive-backlog-entry.sh --dry-run <entry>` printed its `-> applied.md (re-depth prefix 'debt/')` line, then failed at line 98 with `/c/Python314/python: Argument list too long`. Line 98 is the `"$PY" - "$@"` call in `archive_py`, so one of its modes is handed more argv than Windows allows (about 32 KB for a whole command line), most likely the repo-wide file list for the inbound scan. Even `--dry-run` fails, so the script cannot archive any entry on this host. The entry was archived by hand (body appended under the `Latest first` marker in `applied.md`, source `git rm`'d). That was safe only because the body had no relative links and its one referrer was the generated `_plan-locks.generated.md`.

## Concrete next action

- Pass the file list to `archive_py` on stdin or through a temporary file instead of argv, and add a bats case that runs the inbound scan over more than 32 KB of path names.

Update 2026-12-01: hit again with the same error at line 98 while archiving `test/2026-11-28-catalog-restore-settle-single-drain.md` for PR #2589 (Git Bash, Python 3.14). Archived by hand again; safe only because the body had no relative links and nothing referred to it.
