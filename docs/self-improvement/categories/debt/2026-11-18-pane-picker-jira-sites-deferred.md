- 2026-11-18 · code-review + CodeRabbit on #2451 (#2444) · [debt] · P2 — "+ ▾" Jira site picker: offline coverage and stale wording

Details:
Deferred from the #2444 review rounds (plan `docs/plans/pane-picker-jira-sites.md` § Deviations):
- The caret tooltip `pane.backend.picker.tooltip` says "Open a new pane on a different tracker backend"; with
  only two Jira sites every row is the same backend on another site.
- Row labels (`New <Backend>[ · host] pane`) are English-only, as the pre-#2444 label was (P2-M18).
- `GridPanes/TwoJiraSitesRowOpensPaneOffline` checks the cached rows, not the freshness cue drawn over them.
- The comment on `AppController::TryRenderCachedLuaField` still counts editmeta into `isReadOnly`; `allowEdits` already holds
  the drawing pane's answer (`AppController.h` is under the `att-w3-s7b-comments` plan-lock).

Concrete next action:
- Reword the tooltip and add French labels (`SmatchetLocalization.cpp`: visual-validation exception).

Status: open
Last-reviewed: 2026-12-22 (needs `SmatchetLocalization.cpp`, under the `att-w3-s7b-comments` plan-lock, and a look at the new text)
