- 2026-05-17 · code-review · [debt] · P3 — PR #146 `Source/Core/src/Commands/Scenarios/*.cpp` manual `extern UiDrawSession g_ui;` duplicated across files
  Details: Duplicated across `CommandPaletteFuzzyScenario.cpp` + `DockGapSentinelScenario.cpp` + `BuiltinCommands_Debug.cpp`.
  Concrete next action: promote to an unconditional `extern` in `SmatchetUiSession.h`. Surfaced by retrospective code-review sweep on PR #146.
  Re-filed 2026-10-04 (backlog-sweep-2026-10): moved from process.md — this is product tech-debt, not workflow friction.
  Re-scoped 2026-10-04 (backlog-sweep-2026-10): the header half is done — SmatchetUiSession.h declares an unconditional global-scope extern UiDrawSession g_ui (no #if). What remains is mechanical: ~49 TUs (Commands/, Commands/Scenarios/, Commands/Builtin/, Source/Standalone/, tests/ui/) still re-declare it, several with stale 'header-side extern is gated' comments. Deleting them is safe by construction (every one includes the header) but only the Source/Core half compiles on Linux; do it in a PR that can watch the MSVC + UI-test lanes.
  Re-scoped 2026-12-22: every file under Source/ now takes the declaration from SmatchetUiSession.h, and tests/Core/UiSessionDeclaration.test.cpp fails when a Source/ file declares it again. What remains is the same deletion in about 44 files under tests/ui/, kept for a follow-up PR so each stays reviewable; that PR widens the check to tests/.
  Status: partially applied (2026-12-22: Source/ done; remaining: tests/ui/)
  Last-reviewed: 2026-12-22
