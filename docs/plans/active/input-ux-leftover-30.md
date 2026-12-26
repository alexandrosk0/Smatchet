# Plan — Input UX audit: the last 30 findings

> **Slug**: `input-ux-leftover-30` (matches this file's basename without `.md`).
>
> **Status**: `active`
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

`docs/audits/INPUT_UX_AUDIT.md` § 9 lists 30 findings that are Partly done or Open. The user asked for all of them. The scope below was checked against the code on 2026-12-23; about half the findings are smaller than the audit text says. After this lands, § 9 has one open finding, #102 (see § Deviations from plan).

### Decisions (the user, 2026-12-23: "Yes, all 11")

- **#34**: one save toast that updates in place, with Undo. Saves stay one at a time, which keeps their order. *
- **#90**: remove the confirm where Undo exists (view delete, clear chat, queued-row discard, layout reset). Queued-row discard and layout reset get their Undo first. Remote deletes and the database wipe keep their confirm.
- **#64**: in the Views editor Enter runs the query unsaved, Ctrl+Enter saves.
- **#55**: a focused description or comment box takes Ctrl+B / Ctrl+I; elsewhere Ctrl+B toggles the side bar.
- **#104**: optional tap to start and stop, off by default; auto-send waits 1.5 s and Esc cancels it.
- **#100**: Enter during a reply queues one message, which can be cancelled.
- **#52**: a remembered "Create another" checkbox.
- **#11**: Chinese, Japanese and Korean glyphs from system fonts, as a setting that is off by default.
- **#106**: hint text, `/clear` and `/model` only; no @ mentions. *
- **#1 / #9**: move only the fields where text is lost or often replaced, not every field. *
- **#140**: a thin dim line while the panel is hidden.

\* Less than the audit asks. The user accepted these scopes as Done; § 9 states them.

## Approach

Three PRs. A and B are independent and share only `SmatchetLocalization.cpp`. C comes last because it overlaps B in the grid header, Annotate and comments windows.

- **A. Assistant and dictation**: #100, #101, #102, #103 (dictation while the panel is closed), #104, #106.
- **B. Grid, field editors, issue creation, keys**: #2 and #36 (512-byte inline edit, 1,024-byte worklog text), #34, #35, #42 (ask the tracker for its labels), #44 (time as text), #46, #47 (recent worklog values), #52, #10 (Labels in the new-issue row), #55 (Ctrl+B / Ctrl+I), #91 (held Esc).
- **C. Views, queries, dialogs, offline queue, other screens**: #1, #9, #64, #70, #90, #94, #95, #114, #57, #107 (live frame count), #140, #11, and the audit § 9 update.

Decision logic goes into pure helpers with unit tests; the draw code stays thin. New keyed texts each get a French row in the same commit.

## Interface contracts

- **Labels lookup (#42)**: reuse an existing catalog or option call when one serves; otherwise one defaulted virtual on the owning tracker role interface, meaning "not offered". The implementing slice records the exact signature under § Deviations.
- **Configuration**: additive keys only, each with a default that keeps today's behaviour (create another, tap dictation, CJK glyphs, recent worklog values).
- **No** MCP schema or SQLite schema change. Queued-row Undo restores the archived row through the queue service, not through SQL in the UI.

## Files to modify

1. **A**: `Source/Core/src/Ui/SmatchetAiAssistantUi.cpp` (1,829 lines, so new code goes to companion files), `Source/Core/src/DictationInsertionRouter_Whisper.cpp`, `Source/Plugins/Whisper/WhisperPlugin.cpp`, `Source/Plugins/Whisper/WhisperPreferencesPage.cpp`, `Source/Core/src/Ui/SmatchetWhisperOverlayUi.cpp`, the config struct, codec and texts.
2. **B**: `Source/Core/src/TicketFieldEditor.cpp`, `Source/Core/src/TicketFieldEditor_Worklog.cpp`, `Source/Core/src/TicketFieldEditor_Modal.cpp`, `Source/Core/include/SpreadsheetState.h`, `Source/Core/src/SmatchetGridFieldEditPipeline.cpp`, `Source/Core/src/Tracker/TrackerLabelsEditor.cpp`, `Source/Core/src/Tracker/TrackerDateTimeFieldEditor.cpp`, `Source/Core/src/Ui/SmatchetGridHeaderUi.cpp`, `Source/Core/src/Ui/SmatchetNewIssueDraftUi.cpp`, `Source/Core/src/Ui/SmatchetQuickCreateIssueUi.cpp`, and the raw Esc reads.
3. **C**: `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp`, `Source/Core/src/Ui/SmatchetGridSearchUi.cpp`, `Source/Core/src/Ui/SmatchetOfflineQueueUi.cpp`, `Source/Core/src/Ui/SmatchetBulkTicketsUi.cpp`, `Source/Core/src/Ui/AnnotateAnalysisUi_Window.cpp`, `Source/Core/src/Ui/SmatchetImGuiFonts.cpp`, the dialog helper, the main menu and the panel strip.

## Existing utilities reused

- `DialogReadKeys` and `ConfirmFooter` for dialog keys and buttons.
- `FilterDropdown` for suggestion lists with the caret in the field.
- `ToastManager::PushUndoable` for Undo.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — no split is planned; a file near the 1,200-line ceiling gets its new code in a companion file.

## UX Pillar callouts

- **Pillar 1 (perf)**: draw-path additions are constant time per visible cell. Glyph merging (#11) runs only when the font atlas is built and is off by default.
- **Pillar 2 (UI never freezes)**: the label lookup, file import and layout restore do no blocking work on the UI thread.
- **Pillar 3 (never crash)**: growing text buffers use the shared resize callback and keep a hard cap.
- **Pillar 4 (accessibility)**: improves it; every new action has a key and a visible hint.

## Perf-review-system gates (mandatory when diff touches `Source/Core/`; else `N/A — <reason>`)

1. **PR-fast CI**: fires; B and C touch the grid draw path (`grid.scroll` family in the scenario map).
2. **Pillar 2 static scanner**: label lookup runs on the existing worker path; no new sync I/O from draw code.
3. **Dispatcher drain**: N/A — unchanged.
4. **Visible-cue bucket-E harness**: N/A — no new stall over 100 ms.
5. **Marker inventory**: N/A — no new markers.

## Risks / non-goals

- The tracker parity plan (`docs/plans/tracker-parity.md`) edits the same Views files in S6 and shared create code in S1: C merges before S6 or is based on it, and #52 is re-checked against S1.
- The people search and draft fixes (#2838) already changed the new-issue row and the grid header and are in the base: keep that behaviour.
- Removing a confirm is only safe once its Undo is tested, so each confirm goes in the same commit as its Undo test or later.

## Implementation handoff

- **A** and **B** in parallel worktrees, then **C**. One commit series per finding group.
- Order inside B: buffers (#2, #36) before the editor work that builds on them (#46, #47).
- Order inside C: Undo for queued rows and layout reset before their confirms go.

## Verification

- **Test-first**: characterization tests land before the product commit where behaviour changes (saved toast, Enter in the Views editor, Clear in the grid search, removed confirms).
- **Bucket A**: pure helpers for the send queue, prompt history, tap latch, auto-send delay, time parsing, duration filtering, recent values, label merge, line diff and frame count.
- **Bucket E**: one case per surface beside its existing tests.
- **Build gate**: `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target).
- **Doc validation**: `scripts/dev/test-docs.sh`.
- **Plan stress-test — `grill-with-docs`**: scope and terms were checked against the code and the 11 decisions; the outcome is the decisions list above.
- **Real devices**: tap-to-talk runs in bucket E with a canned transcription through the hotkey's own press and release paths. A real microphone and key, and CJK input with a real IME, are tracked in [`2026-12-24-input-ux-real-microphone-and-ime-lanes.md`](../../self-improvement/categories/test/2026-12-24-input-ux-real-microphone-and-ime-lanes.md).

## Open questions

None.

## Out of scope (flagged, not designed)

- Parallel saves (#34), @ mentions in the assistant (#106) and moving every raw text field (#1 / #9): the user accepted the smaller scope.

## Implementation log

- **A** (assistant and dictation): #100, #101, #103, #104 and #106 are done. #102 has its size rules only (see Deviations).
- **B** (grid, field editors, issue creation, keys): #2, #10, #34, #35, #36, #42, #44, #46, #47, #52, #55 and #91 are done, #2, #10 and #34 in the scope that audit § 9 states.
- **C** (views, queries, dialogs, offline queue, other screens): #1, #9, #11, #64, #70, #90, #94, #95, #114 and #140 are done, one commit series per group. Issues #3281 and #3282 are fixed with #64.

## Deviations from plan

- **A, #102**: only the height and counter helper (`AiComposerSizePure.h`) and its tests. Wiring it into the box waits for the paste fixes of #3187 and #3226, which change the same callback; tracked in [`2026-12-24-assistant-box-height-not-wired.md`](../../self-improvement/categories/debt/2026-12-24-assistant-box-height-not-wired.md).
- **C, #57 and #107**: a separate batch had them on `develop` first (#3347), so part C has no code for them.
- **C, #64 and #70**: a query that was run and not saved lives in the view itself, so any save of the views wrote it. The app now puts the saved query back before it leaves a view, and says nothing about the lost one; keeping it per view is tracked in [`2026-12-25-unsaved-view-query-dropped-without-asking.md`](../../self-improvement/categories/debt/2026-12-25-unsaved-view-query-dropped-without-asking.md). A pane that shows the same view, or stays on screen after losing the focus, asks for the query its header shows.
- **C, #90**: "Discard changes?" in the Views editor, tracker deletes and the database wipe still ask.
- **C, #114**: the resolver window fits its contents each time it opens, because it now shows two marked versions.
- **B, #42**: no existing call returns labels, so `ITrackerFieldCatalog` gains three defaulted virtuals: `Result<std::vector<std::string>, TrackerError> FetchLabels(const TrackerConfig&, const std::string& projectKey)`, `bool SupportsLabelList() const` (default `false`) and `bool LabelListIsPerProject() const` (default `false`). Jira and GitHub implement them; Linear and Plane already list labels as field options.

## Verification (actual)

Part C, 2026-12-26, on `develop` with parts A and B:

- **Unit suite**: 6,179 passed, 1 skipped; run under a debugger it ends with exit code 0.
- **UI groups**: every touched group and its neighbours pass on their own. The 14 Jira fixture drivers of the CI lane pass on the final code.
- **Whole UI suite in one app** on a new profile, as CI runs it: 956 of 957 at 1280x800 and at CI's 1028x709, and before the last fixes also at 1028x709 under AddressSanitizer. No crash and no memory error. The one case that fails there is the Backend Audit case of [`2026-12-25-audit-window-test-depends-on-the-icon-font.md`](../../self-improvement/categories/test/2026-12-25-audit-window-test-depends-on-the-icon-font.md).
- **Found by the full run**: the line of a hidden side panel (#140) vanished when any window touched it, which a first-run banner always does. Only the covered part is left out now.
- **Found by the last runs**: a refresh of the offline queue asked for while a read was running was lost (`PublishedSnapshot.h`, on `develop` before part C). The view is now read once more.
- **Builds**: `SmatchetStandalone` and `SmatchetCore_DX12`.
- **Not tested**: a real input method for Chinese, Japanese and Korean text, a real microphone, and Windows on another drive than `C:`.
