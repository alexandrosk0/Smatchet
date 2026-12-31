# Live comments on GitHub, Linear and Plane are missing from the audit trail, and live creates do not name their caller

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-31
- **Status**: open
- **Last-reviewed**: 2026-12-31

## What happened

A field edit, a transition and a write that is saved offline name their caller in the audit trail (`ui`, `lua` or `mcp`). Two kinds of write that go straight to the tracker do not:

- **A comment on GitHub, Linear or Plane writes no row.** `AddIssueCommentPlain` in `GitHubClient.cpp`, `LinearIssueMutation.cpp` and `PlaneIssueMutation.cpp` (`Source/Core/src/Tracker/`) appends nothing, and `PendingActionQueueService` writes a row only when a comment is queued or replayed. The Linear comment says that the caller writes the trail, and the GitHub and Plane ones that the Jira post is exempt too; neither is true (`JiraIssueMutation.cpp` writes `issue_add_comment`).
- **A create on any tracker, and a comment, worklog or attachment on Jira, names only the client** (`jira_client`, `github_client`, `linear_client`, `plane_client`).

So a filter for `mcp` misses the issues and comments that an MCP client made. Found by the code review of the #3501 change; #3559 did not change these rows.

## Proposed change

1. Write the `issue_add_comment` rows in the three clients, as the Jira client does, and correct the three code comments.
2. Keep the client's name as the source, and add the caller (`FieldEditAuditSource::Current()`, which follows a write to its worker) as a field of its own on the clients' rows, in one place that all of them use. The audit window then needs to show and filter it.

One test per client: a comment and a create made under `ScopedOverride(kMcp)` each leave a row that names `mcp`.
