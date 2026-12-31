# GitHub, Linear and Plane links: one real link per tracker was never pasted

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-30
- **Observed on**: work item [04-tracker-links-new-view](../../../work/items/04-tracker-links-new-view/3-plan.md), Issue #3518, acceptance criterion A12
- **Status**: open

## What happened

Pasting and dropping GitHub, Linear and Plane issue links is tested with scripted servers, a fuzz target and UI tests with fake trackers. No test account exists, so no real link was opened on any of the three. The seven steps below were not run.

## What would close it

Run those steps once with a real account of each tracker and write the result here. The step that tells most is a Linear link copied from the browser with its title: whether Linear ever puts an escape in it is not known, and such a link is counted as unreadable.

## Steps

1. Paste one real link per tracker: its issue opens in a `Links: …` pane.
2. Paste a GitHub pull request and a closed issue together: both show.
3. Paste a link to a GitHub issue that was moved to another repository, with one that was not: the second opens, and the message says one could not be read.
4. Paste a Linear link copied from the browser, with its title: it opens.
5. Paste a Linear issue that has moved to another team, by its old link: note what comes back.
6. Paste an archived Linear issue: it shows. Paste one that was deleted: it is reported as not returned.
7. Paste two Plane links of different projects on a self-hosted server: both open, and a status edit works on the issue of the first one's project. On the other issue the edit is refused, a known limit.
