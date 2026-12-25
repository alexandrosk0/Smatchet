# No UI test checks the query label and "Open in browser" for each tracker

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-25
- **Observed on**: Issue #2887 (tracker parity, slice S6)
- **Status**: open

## What happened

The Filter tab of the Views dashboard said "JQL" for every tracker but Plane and opened the Jira site for a GitHub or Linear query. S6 fixes both. Unit tests pin each tracker's address and query; nothing drives the tab itself, because a UI test needs the Windows UI-test build.

## What would close it

A bucket-E case beside `tests/ui/views_editor_header.test.cpp`, once per tracker: the label reads "JQL" for Jira, "Plane filter" for Plane and "Query" for GitHub and Linear; "Open in browser" is off for Plane and Linear, and hands `OpenUrl` a GitHub address for a GitHub view. The fixture backends need a `BuildQueryBrowseUrl` for the last part.

A second case for User Info's "add to view query": a key the pane's tracker cannot query leaves the view's query as it was and shows the message.
