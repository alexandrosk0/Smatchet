# Ctrl+Enter right after a programmatic Comments reopen is not posted

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-17
- **Observed on**: plan `input-ux-w3-description-templates`, slice S5 (bucket-E case `People_CommentsPostBox`).
- **Status**: open

## What happened

`People_CommentsPostBox` replaces the Comments viewer with another issue, reopens the first issue with `OpenCommentsModal(..., CommentsOpenFocus::Composer)`, waits for the caret to land in the post box (`ComposerActive`), then presses Ctrl+Enter. With no further frames between the caret landing and the key, nothing was posted: no "Posting comment" toast, no `AddIssueCommentPlain` call, the box kept its text. Three more frames before Ctrl+Enter and it posts. On the first open (no replace) Ctrl+Enter posted at once.

The existing `Comments_DraftSurvivesReplaceAndComesBack` (`tests/ui/field_viewer_modal.test.cpp`) also waits three frames after the reopen, so the behaviour probably predates S5; the S5 code review judged the composer's key claims an unlikely cause (it claims keys only while the people popup is open, and Ctrl+P). Not checked against `develop`.

## What to do

Reproduce on `develop` with a bucket-E case that reopens a replaced Comments viewer and presses Ctrl+Enter as soon as `ComposerActive` is true. If a user can lose the key the same way (the caret is shown in the box while the key does nothing), find where the reopen frames drop it (`OpenOrBringBackModalPopup` / the dialog scope's first frames) and fix it; if only the test engine's timing can hit it, close this as a test-timing note.

Last-reviewed: 2026-12-22. Still open: `SmatchetCommentsModalUi.cpp`, where the fix would go, is locked by the attachments work (`att-w3-s7b-comments`). Reproduce it once that lands.
