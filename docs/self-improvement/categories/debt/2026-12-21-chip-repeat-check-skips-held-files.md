- 2026-12-21 · attachments-s7b-review · [debt] · P3 — A file dropped again while its kept copy is being checked or held by a post shows twice

Details:
Found by the opus code-review of attachments S7b (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`). `PollChips` (`Source/Core/src/Ui/SmatchetAttachmentChips.cpp`) skips a landed copy whose name and SHA-256 match a file already attached (`HasSameFile`), but it only looks at the surface's ready files. The comments window keeps two more lists: kept files still being checked at open (`Restoring`) and kept files an earlier post still owns (`HeldByPost`, which show no chip). A user who drops the same file again in either window (likely for a held file, since it shows no chip) gets a second chip once the check finishes or the post's result returns the held file, and a post then uploads it twice.

Concrete next action:
Give `PollChips` an optional list of extra files to compare against (or a predicate), pass `Restoring` and `HeldByPost` from the comments window, and add a bucket-E case to `tests/ui/attachment_comments.test.cpp`: reopen while a post is held at the upload (`FakeTrackerClient::HoldUploadAttachment`), drop the same file, refuse the upload, and expect one chip.

Status: open
Last-reviewed: 2026-12-21
