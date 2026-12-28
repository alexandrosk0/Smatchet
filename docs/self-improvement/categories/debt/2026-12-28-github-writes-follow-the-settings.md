# A GitHub write can still miss the place it was made for

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-28
- **Status**: open

## What happened

A GitHub write follows the server of the settings. Since #3442 (actions) and #3444 (field edits, and a check in `GitHubClient::WriteAuth` for every write) nothing is sent once the settings name another server. Six gaps remain:

- A queued GitHub write carries no account mark. After a change of token it is sent as the other user.
- A pane whose cache key is the bare `GitHub` (no owner or repository configured) names no server, so nothing can be compared.
- A cache key leaves out the port and the path, so two servers on one host count as one.
- The GitHub token is not tied to the server it was saved for (`kSiteBoundSecrets` covers Jira and Plane). When only the server is changed, reads send the old token to the new one.
- The Projects v2 catalog in memory names no server (`EnsureProjectV2Catalog`). After a change of server and back, a board edit could use the other board's ids; GitHub should refuse it.
- A live create that a client refuses because of the settings is queued safely, but the message says "Offline detected". The same holds for Linear and Plane.

## Concrete next action

Give a refused live create the reason that `HeldForSite` gives an action (`LaunchIssueCreate_`). Tie the token to its server with the mechanism of Jira and Plane, and compare the base URL in `EnsureProjectV2Catalog`. Then decide whether a queued GitHub write should store its account, as a Linear one does.
