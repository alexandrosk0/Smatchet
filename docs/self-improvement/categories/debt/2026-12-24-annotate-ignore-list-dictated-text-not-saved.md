- 2026-12-24 · code-review · [debt] · P3 — text dictated into the Annotate ignore list is not saved
  Details: the Annotate settings page now draws through `SmatchetLocalizedImGui`, so its ignore list
  (`DrawAnnotateAnalysisFields`, `Source/Core/src/Ui/AnnotateAnalysisUi_Preferences.cpp`) accepts dictation. Dictated text
  reaches the buffer without marking the field as edited, so `IsItemDeactivatedAfterEdit` stays false and leaving the
  field saves nothing unless a key was typed too. Comparing the list on every exit is no fix by itself: the buffer holds
  4096 bytes, so a longer saved list would be cut short by a visit.
  Concrete next action: compare with the buffer's text from when the field was activated, and add a bucket-E case for
  dictated text saved, an unedited visit saving nothing, and an oversized list surviving.
  Status: open
  Last-reviewed: 2026-12-24
