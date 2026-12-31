# The audit trail does not say who started a create, comment, worklog, attachment or transition

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-31
- **Status**: open
- **Last-reviewed**: 2026-12-31

## What happened

A field edit and a write that is saved offline name their caller in the audit trail (`ui`, `lua` or `mcp`). A create, comment, worklog, attachment or transition that goes straight to the tracker is written by the tracker client, which names itself: `"jira_client"` in `Source/Core/src/Tracker/JiraIssueMutation.cpp`, `"linear_client"` in `LinearIssueMutation.cpp`. A filter for `mcp` therefore misses the comments and issues an MCP client made. Found by the code review of the #3501 change; #3559 did not change these rows.

## Proposed change

Keep the client's name as the source, and add the caller (`FieldEditAuditSource::Current()`, which follows a write to its worker) as a field of its own on these rows, in one place that all tracker clients use. The audit window then needs to show and filter it. One test per client: a write made under `ScopedOverride(kMcp)` names `mcp` as its caller.
