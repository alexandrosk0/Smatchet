# A parent link of another workspace is read as an issue of this one

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

`cache_keys::LinkIsOnAnotherSite` compares hosts only. All workspaces of Linear share `linear.app`, and all of hosted Plane share `app.plane.so`; the workspace is the first part of the path. A pasted parent link such as `https://linear.app/other/issue/ENG-7` is therefore cut to `ENG-7`. If this workspace has an `ENG-7` too, the issue gets the wrong parent, without a message. Jira is not affected: each of its sites has its own host.

Found by reading the code in the review of #3441; not reproduced against a live workspace. The user can see the effect, so this can become a GitHub Issue.

## Proposed change

Compare the workspace in the link's path as well, and refuse the link when it names another one, with the message that a link of another host gets. Plane's cache key already holds its workspace. For Linear, #3441 remembers the URL name of the workspace with the account; while the account is not known, refuse nothing more than today. Test both trackers in `CacheBackendKeyPure` and `FieldEditPipelineService`.
