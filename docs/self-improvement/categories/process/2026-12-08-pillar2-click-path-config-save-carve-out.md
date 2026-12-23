# Pillar 2's "sync I/O on the UI thread = CRITICAL" rule needs a stated carve-out for a one-shot config save on a click

- **Category**: process
- **Priority**: P3
- **Date**: 2026-12-08
- **Observed on**: PR #2659 (#2446 fix), in the project `code-review` agent's pass.
- **Status**: open
- **Last-reviewed**: 2026-12-22 (needs the owner: the carve-out relaxes a blocking pillar rule, and the same kind of save was fixed as a bug in #2577, #2145 and #2026, so the alternative is to move these two saves to the worker as well)

## What happened

The #2446 fix makes Preferences Save & Sync call `ConfigManager::Save(d.cfg)` at once when the active Jira site changes. Every Jira mutation reads the saved configuration, so it must be on disk before any pane syncs.

That is a blocking file write on the UI thread. It runs once per click, never per frame, and mirrors the existing `switchActiveJiraSite` save in `SmatchetViewsDashboardUi.cpp`.

`agent-layer/docs/agent-rules/quality-pillars.md` § Pillar 2 makes any synchronous filesystem I/O that reaches the UI thread a code-review CRITICAL. Read literally, that rule blocks the save. The reviewer had to reason its way to Medium (accepted), citing the precedent, and flagged that the checklist gives no basis for that call. A different reviewer or CodeRabbit could reasonably block the same diff.

## Why

The CRITICAL wording covers I/O whose cost is unbounded or can exceed 100 ms: HTTP, SQLite, p4, a contended lock. It does not separate those from a bounded local write of a small file, made once in direct response to a user's click. That write is usually a few milliseconds, and correctness can need it: here, persist-before-sync. The existing click-path saves are unlabelled precedent, not documented exceptions.

## Proposed fix

Add a narrow, named carve-out under § Pillar 2 in `quality-pillars.md`, mirrored in the `code-review` agent's checklist and in `coderabbit-triage` row 8. A blocking write is allowed when all of these hold:
- it writes the app's own config or settings file, local and small;
- it runs once per explicit user action, never per frame and never in a loop;
- an ordering invariant needs it on disk before the next step (cite the invariant in a comment at the call);
- it carries a `// pillar2-click-save:` marker naming that invariant.

Anything else stays CRITICAL. Optionally, a lint rule can list unmarked `ConfigManager::Save(` calls in `Source/Core/src/Ui/**` as a WARN, so the existing call sites get marked or moved to the debounced `MarkPrefsDirty` path.

**Done when**: the carve-out text is in `quality-pillars.md` and the reviewer checklists, and the two existing call sites carry the marker:
- `switchActiveJiraSite` in `SmatchetViewsDashboardUi.cpp`;
- the site-change save in `SmatchetUI::onPreferencesSaveAndSync`, in `SmatchetPreferencesUi.cpp`.
