# A throttled 403 on Plane's issue list counts as a refused project

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-27
- **Status**: open

## What happened

`FetchPlaneIssuePage` (`Source/Core/src/Tracker/PlaneIssueSearch.cpp`) classifies a refused answer with `TrackerErrorFromHttpStatus`, which does not look at `Retry-After`. A 403 that only means "too many requests" is then taken for a project that the account may not read. A read by key that covers two projects leaves that project out, and a sync can delete its saved parent rows. Plane itself answers 429, so this needs a proxy or a firewall in front of it.

## Concrete next action

Use `ClassifyRejectedTrackerResponse` there, as the reads of one issue do, with a test for a 403 with `Retry-After` on the list of one of two projects.
