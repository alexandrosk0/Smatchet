# Answers to architecture findings in one comment share one edit time

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-28
- **Observed on**: CodeRabbit review 6531385279 of #3462
- **Status**: open

## What happened

The CR gate accepts a line `cr-arch-disposition: <review id>#<n> <reason>` when its comment is newer than the last edit of the review. The time belongs to the whole comment. If CodeRabbit edits a review so that position `n` holds another finding, and someone then edits a different line of the same comment, the unchanged line counts as an answer to the new finding.

It needs an edited review whose rows changed places, and an edit by a maintainer who does not re-read the other lines. No review on record had its rows changed.

## Concrete next action

Bind an answer to the text of its finding: print a short hash of the row in the gate's log line (`<review id>#<n>:<hash>`) and accept an answer only while the hash matches. The edit times are then no longer needed.
