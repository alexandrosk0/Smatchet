- 2026-12-25 · security-review · [debt] · P3 — reading a tracker's label list does not stop between pages at shutdown
  Details: `LabelListCacheService::Fetch` (`Source/Core/src/Persistence/LabelListCacheService.cpp`) asks
  `IsShuttingDown()` once, before `FetchLabels`. `CollectLabelPages` (`Tracker/TrackerLabelListPure.h`) then reads up to
  the page limit without asking again, so closing the app while a slow tracker answers waits for the pages still to come.
  Each request has its own timeout, so the wait ends.
  Concrete next action: give `FetchLabels` the cancel token the search path already takes and check it before each page.
  Status: open
  Last-reviewed: 2026-12-25
