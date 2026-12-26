- 2026-11-22 · input-ux-w2-drafts-undo · [debt] · P2 — Drafts and Undo leftovers: a worklog case, the draft store worker tests and dictated long text

Details:
`docs/plans/input-ux-w2-drafts-undo.md` (Wave 2 piece 4.3, PR #2439) added the draft store and the toast Undo
(`SmatchetToast::PushUndoable`, Ctrl+Z). These were left out because another plan-lock held their files; those
locks have since been released:

- **Worklog Time remaining restore has no bucket-E case.** `docs/plans/shipped/input-ux-w2-create-drafts.md`
  keeps it (unit-tested through `WorklogRemainingDraftText`). The case belongs in
  `tests/ui/duration_inline_edit_commit.test.cpp`, held by the `input-ux-w3-grid-s2` plan-lock: type a Time
  remaining, close Log work, reopen, and check it comes back with the restored line and Clear puts the estimate back.
- **`DraftStore` worker tests** live in bucket E (`DraftStore_PersistsWithoutStopAndReloads`) because
  `DraftStore.cpp` is not in `SmatchetTests`' source list; add it and move the worker cases back into
  `tests/Core/IssueDraft.test.cpp`.
- **Dictation into the long-text editor** changes the buffer without a text-changed event, so it is not stored
  until the next typed edit.

Concrete next action:
View-delete Undo, the conflict "Discard my edit" Undo (#116), the create drafts and Undo for discarded queue rows
(`docs/plans/active/input-ux-leftover-30.md`) shipped. Next: the Time remaining bucket-E case, beside the existing
cases of its file. Delete each bullet as it lands.

Status: open
Last-reviewed: 2026-12-23 (the queue's "Open as draft" now settles a finished create; the fr-FR rows are in)
