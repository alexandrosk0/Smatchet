# GitHub writes go to the server in the settings, not the one of the client

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-28
- **Status**: open

## What happened

`GitHubClient` sends to `GitHubBaseUrl` of the configuration it is given. The Plane and Linear clients refuse a write once the settings name another site. For actions (comment, watch, work log, attachment) `PendingActionQueueService` now holds a live GitHub write while the settings name another server (#3442). Four gaps remain:

- The client itself has no such check, so every caller must have one. Live field edits have none (#3444, a bug of its own); live creates have not been traced.
- A queued GitHub write carries no account mark. After a change of token it is sent as the other user.
- A pane whose cache key is the bare `GitHub` (no owner or repository configured) names no server, so nothing can be compared.
- A cache key leaves out the port, so two servers on one host with different ports count as one.

## Concrete next action

Give `GitHubClient` the server it was built for and refuse a write when the settings name another one, as `LinearClient` does. Then add one table test over action kinds and trackers, each with a target of another site, which checks that nothing is sent.
