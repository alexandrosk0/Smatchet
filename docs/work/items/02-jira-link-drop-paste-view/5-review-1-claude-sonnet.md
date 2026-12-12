# 02 · Open dragged or pasted Jira links as a view — Post-implementation review (pass 1)

Problems only. Reviewed `a1547a3` (S1–S4) and `e3794b3` (S5 and docs) on `claude/jira-link-drop-paste-view`, against `1-specification.md`, `2-design.md` and `3-plan.md`. Read-only pass: no build, no test run; coverage judged by reading the tests and their case lists.

Solo-launched leg: harness `claude`, model tag `sonnet`, round 1. Written before reading any sibling `5-review-*` file.

Read in full: `SmatchetLinkGestureUi.cpp`, `JiraLinkGesturePure.cpp`, `DroppedTextPure.cpp`, `SmatchetLinkGestureDrop.cpp`, `LinkGestureSession.h`, `SmatchetViewsDashboardUi_LinkView.cpp`. The diffs of `Views.cpp`, `TicketSyncService.cpp`, `SmatchetGridPaneWindows.cpp`, `SmatchetFileDrop.cpp`, `SmatchetUI.cpp`, the Preferences TUs, `SyncSessionStats.h` and `AppController_PaneContexts.cpp` were read against their surroundings.

No finding reaches Critical or High. I tried to break these paths and could not:

- The trust chain: authority grammar, Cloud test, known-site and ambiguity rules, the consent binding to the host, the re-plan in Commit, the `FindByHost` agreement check, the Add-site arm delay, and Cancel keeping the keyboard.
- The `Views::Create` refactor into `PrepareNewView` keeps its behaviour.
- The 511-byte query budget arithmetic matches `BuildKeyInJql`.
- The control-byte and scheme rules in `SplitDroppedEntries`.
- The RenderPre paste hook, the same pattern as `SmatchetToast.cpp:146-195`.

Two minor problems remain.

---

## 1. A Jira link cut by the 64 KiB limit is counted as "not a Jira link"

`ParseLinkText` (`Source/Core/src/Tracker/JiraLinkGesturePure.cpp:376-391`): a token that touches the cut (`reachesCut`) falls into the `else` branch and does `++out.NotJira`. That is correct for the rule "a token touching the cut is dropped" (B1.4). But `PushResultToast` (`SmatchetLinkGestureUi.cpp:361`) turns `NotJira > 0` into "%d link(s) were not Jira issue links." That line is false for a cut link, which may well be a Jira link. The toast also sets `leftOut` from it.

Scenario: a 70 KiB text holds a Jira link whose URL straddles byte 65536, plus one other Jira link before it. The toast says one link was not a Jira link, next to "Only the first 64 KiB of the text was read." The user is told something wrong about the link that was lost.

Smallest fix: do not count a `reachesCut` token in `NotJira`; the truncation line already says text was lost. Pin it with a `JiraLinkGesturePure` case.

- **Disposition:** fix.

## 2. The design's S5-start check of the code-editor widget is not recorded, and the case that would hold it is unwritten

Design § Risks ("Paste from any window") promised that the third-party code editor is checked at the start of S5 for reporting `io.WantTextInput`, and that a failure is recorded as a deviation. Neither a result nor a deviation appears in `3-plan.md` § Implementation log or § Deviations. `Paste_InCodeViewer_KeepsViewerPaste_NoView` is one of the five bucket-E cases in `Spawned.md` § Backlog.

The behaviour is right: `TextEditor::HandleKeyboardInputs` (`Source/Core/ThirdParty/ImGuiColorTextEdit/TextEditor.cpp:612-613`) sets `io.WantTextInput = true` whenever its window is focused, read-only included. The paste hook reads that flag at RenderPre, after every window has drawn. So P5's "a viewer that owns the keyboard keeps its own Ctrl+V" holds in code today. What is missing is the record and an automated guard. A later change to the widget, or to the order of the hook against the viewer draw, would turn this into a double effect (the editor pastes and a view opens) with nothing to fail.

- **Disposition:** fix the record: one line in the plan's Implementation log or Verification (actual) saying the check was made and what it found, with the file and line above. The case itself is already `defer (→ Spawned.md)`; no new entry.

---

## Spawned-work sweep

Every deferral, idea, backlog entry and bug this item produced reached `Spawned.md`: the Windows OLE follow-up, the `Links:` view that does not remember its site, shortcut-file drops, the in-process drag source, the drop-consumer-must-ask rule, the five unwritten bucket-E cases, the site-switch bug for writes in flight, and the four ideas. Nothing found while reading is missing from it.

## Verdict

```json
{"criteria": {"task_satisfaction": 0.9, "correctness": 0.88, "evidence_quality": 0.85,
  "regression_risk": 0.88, "security": 0.93, "project_invariants": 0.9,
  "scope_discipline": 0.93, "verification_completeness": 0.7},
 "confidence": 0.7, "hard_veto": false, "veto_reason": ""}
```
