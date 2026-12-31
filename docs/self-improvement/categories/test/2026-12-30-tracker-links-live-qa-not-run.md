# GitHub, Linear and Plane links: one real link per tracker was never pasted

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-30
- **Observed on**: work item [04-tracker-links-new-view](../../../work/items/04-tracker-links-new-view/3-plan.md), Issue #3518, acceptance criterion A12
- **Status**: open

## What happened

Pasting and dropping GitHub, Linear and Plane issue links is tested with scripted servers, a fuzz target and UI tests with fake trackers. No test account exists, so no real link was opened on any of the three. The seven steps under "QA" in the plan were not run.

## What would close it

Run those steps once with a real account of each tracker and write the result here. The step that tells most is a Linear link copied from the browser with its title: whether Linear ever puts an escape in it is not known, and such a link is counted as unreadable.
