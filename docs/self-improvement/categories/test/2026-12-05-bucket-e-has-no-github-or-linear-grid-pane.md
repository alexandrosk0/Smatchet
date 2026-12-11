# Bucket E cannot draw a GitHub or Linear grid pane

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-05
- **Status**: open

## What happened

Input UX Wave 3 S3 (`docs/plans/input-ux-w3-filter-without-jql.md`) planned a bucket-E case: an `OR` typed in a GitHub pane's search box shows the "will ignore part of the query" line before Enter. The UI-test harness has one deterministic backend, the Jira fixture (`SMATCHET_TEST_JIRA_BACKEND_FIXTURE`, `tests/support/ScriptedTrackerBackendFactory.h`). A pane's `backendKey` follows the app's tracker type (`syncFocusedPaneWithActiveView`), and an unfocused pane's key drives `EnsurePaneContextLive`, so a test cannot make one pane a GitHub pane without switching the whole app's tracker. The decision behind the line, `GridSearchQueryProblem` (`Source/Core/include/Ui/GridSearchBoxPure.h`), is covered in bucket A for GitHub, Linear, Plane and Jira; the line widget is covered in bucket E on a Jira pane. What no test covers is the wiring that passes a GitHub or Linear pane's backend key to it. S6's planned bucket-E case "two panes on different trackers" needs the same thing. So do the #2489 status-picker cases in [`2026-12-11-status-picker-split-has-no-two-tracker-bucket-e-case.md`](2026-12-11-status-picker-split-has-no-two-tracker-bucket-e-case.md).

## Concrete next action

Let the UI-test boot add a second, non-Jira credentialed backend in the fixture (the factory already returns a bare `FakeTrackerClient(<kind>)` for any other kind), so the "+" pane menu offers a GitHub pane, and add the S3 case to `tests/ui/grid_search_apply.test.cpp` on that pane.
