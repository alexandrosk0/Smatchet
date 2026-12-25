# No test checks that every field a tracker lets you edit can wait in the offline queue

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-24
- **Observed on**: the review of tracker parity slice S4 (#2885).
- **Status**: open

## What happened

A catalog field without a `Family` keeps `TrackerFieldFamily::Unknown`, and `FieldEditPipelineService::FieldEditSupportsOfflineQueue` then refuses to queue its edits. Linear's new title and description had this fault until the review found it, and GitHub's built-in fields have always had it (#3299). The backend tests check field ids and options, and the queue tests build their own fields, so neither can see it.

## Concrete next action

- Add one test that takes the field catalog of each tracker client from the HTTP fixtures and checks `FieldEditSupportsOfflineQueue` for every field that is not read-only and that `FetchIssueEditMeta` marks editable.
- In the same test, check that `TryDescribeQueuedFieldValueReadable` finds the queued text in each `BuildFieldPayload` result, which is what the offline conflict dialog shows.
- Check too that the editor which commits each such field leaves a conflict base, rich or scalar. The long-text editor left none for a tracker without rich text, and only the review of the whole branch saw it.
