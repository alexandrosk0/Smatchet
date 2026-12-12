# 02-jira-link-drop-paste-view — Review resolution (round 3, post; the bare-key slice S9)

Addresser: the authoring session (harness `claude`). Round 3 reviewed S9 (bare issue keys) at `001b129` plus the
working tree. Two legs, `claude-opus` (2 findings) and `claude-sonnet` (2 problems and one question); the other
harnesses' CLIs are not installed here. Both legs read the code without building, so every finding was checked
against the tree. Neither raised a veto (`hard_veto: false`).

## R1 — A failed live list over a stale saved list read as "not known", not "could not be checked"
- **Raised by:** 5-review-3-claude-opus §1
- **Disposition:** fix
- **Resolution:** Verified: `AskLiveList` returned `!outcome.Failed || outcome.FromSaved`, but the saved copy
  `LoadProjectList` falls back to is the list step (a) had just read, so it cannot answer what the live ask was
  for. It now returns `!outcome.Failed`; the test's second fixture expects `ReadFailed`. Plan § Deviations.

## R2 — The real-cache worker test and the stage test the plan named were not written
- **Raised by:** 5-review-3-claude-opus §2
- **Disposition:** fix (the portable test) and defer (the stage test)
- **Resolution:** `tests/Core/KnownJiraProjectsLocalCache.posix.test.cpp` added (real `LocalCacheManager` through
  `SqliteMemFixture`; the ticket ids and the saved list are found under `JiraSiteCacheKey` for each site; offline;
  another account does not count), registered in `SmatchetCommandsTests`; 3 cases pass here. The stage test
  (`StepProjects` / `FinishProjects` through a timeout, a late `Done`, the cue) needs a `UiDrawSession`; the pure
  helpers are tested and the rest is recorded as a reduction in plan § Deviations and as a backlog entry in
  `Spawned.md`. Plan item 44 and the A14 row now name the files that exist.

## R3 — The keys-only separator set is wider than spec B6.6 says
- **Raised by:** 5-review-3-claude-sonnet §1
- **Disposition:** accept, and make the documents say what the code does
- **Resolution:** Brackets, quotes and sentence punctuation around a key count as separators (B6.1's boundary sets).
  `UTF-8.` alone is a keys-only text, so it may trigger the one live project-list ask and the warning; the ask is
  still limited to the active site, online, one at a time. Spec B6.6 and design C10.1 reworded.

## R4 — `ListProjectsTyped` now loads the configuration on every call
- **Raised by:** 5-review-3-claude-sonnet §2
- **Disposition:** no change
- **Resolution:** Checked in the code review of S9: `ConfigManager::Load()` serves a cached copy under a mutex, and
  the only Jira caller of `ListProjectsTyped` is `projects::LoadProjectList`, which runs on workers (the project
  picker's background task and the new reader). Nothing on the UI thread reaches it.

## R5 — The accepted residual should be in `Spawned.md`
- **Raised by:** 5-review-3-claude-sonnet (spawned-work sweep)
- **Disposition:** already done
- **Resolution:** `Spawned.md` § Ideas carries the consent-step idea and the non-active-site live list.

## Self-improvement
Empty.
