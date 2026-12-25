- 2026-12-25 · code-review · [debt] · P3 — Bulk Import does not say its preview is out of date after dictation into the source box

Details:
An edit in the Bulk Import source box shows "The text changed after this preview was made" (`DrawBulkImportRunControls` in
`Source/Core/src/Ui/SmatchetBulkTicketsUi.cpp`). Text dictated into the box goes into the buffer through the dictation
router, which has ImGui reload it, and a reload is not reported as an edit. The line stays away, and Run import sends the
rows of the old preview.

Concrete next action:
Compare the source with the text last parsed (or mark the preview out of date when the router reloads this field), with a
bucket-E case beside `BulkImport/Source_EditMarksThePreviewStale` in `tests/ui/bulk_import_source.test.cpp`.

Status: open
Last-reviewed: 2026-12-25
