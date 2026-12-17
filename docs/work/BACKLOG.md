# Backlog

`BL-NN` — product work the user is **committed** to: requested with confidence, or graduated from
[IDEAS.md](IDEAS.md). Already approved; a ready promotion candidate for goal-setting, no trigger.
Lifecycle and citation rules: [work-items.md → Tracking](../../agent-layer/docs/agent-rules/work-items.md#tracking).

Entry shape: `- **BL-NN — <title>** — <one-liner>; <source>`. This ledger holds only **open** and
**`Promoted → NN-slug`** entries — resolved ones are deleted (the durable record is the closing
item's summary + git history).

- **BL-01 — A session-level test of the bare-key stage, and bucket-E cases for its waits** — `StepProjects` / `FinishProjects` (a timeout, a late `Done`, the "looking up" cue, the could-not-check wording) are tested only through their pure helpers, and the fixture backend answers at once, so no bucket-E case reaches the 5 s deadline or the live project list; a test seam that hands the stage a job it controls, and a fixture hold on the project list, would cover them; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (post-implementation review round 3)
- **BL-02 — Five bucket-E cases of the link gesture are not written** — `Paste_InCodeViewer_KeepsViewerPaste_NoView`, `Drop_FileOverTestZone_ZoneClaims`, `QueryRejectedOnFirstFetch_Toasts`, `OpenPreferences_KnownHost_RevealsRow`, `AddSite_WithPreferencesOpen_RowSurvivesSave`; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (S5 implementation)
- **BL-03 — Give the `link-gesture-basic` and `link-gesture-auth-reject` fixtures a field catalog** — they script none, so their bucket-E cases run under a catalog Error banner with a read-only grid; give them the catalog the hold fixture has and re-check the cases; [02-jira-link-drop-paste-view](closed/02-jira-link-drop-paste-view.md) (first bucket-E run of S5)
- **BL-04 — Tidy the Windows drop-target tests** — rename the S6b case "Hover answers none for text, a link-only or a move-only source" (its object offers no format, so the title contradicts the text-drop rules) and give the fake data object offer flags for `CF_TEXT` and `HTML Format` with a case that proves such an object is refused at hover and at the drop with nothing read; [03-windows-link-drag](closed/03-windows-link-drag.md) (post-implementation review)
