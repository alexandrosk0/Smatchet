# No release gate compares whether a build completes replayed issues without a sync being asked for

- **Category**: test
- **Priority**: P1
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

The `replay` and `github-replay` sessions of the differential run (`scripts/publish/differential-run.py`, release gate R5) start a build with two creates in its offline queue, wait until the tracker has received both and the queue is empty, and then send `sync.incremental` before they list anything. The sync is asked for because the sync a build runs at its start may list the issues before the queue delivers them and store its answer after; which of the two wins is timing, in every build.

With that step the run no longer examines one thing a user sees: after queued creates are delivered, does the build itself bring the new issues to a complete row (status, assignee, priority, dates, description) in the same session, with no sync asked for? The published v0.6.9 and v0.7.0 had the status of every replayed issue 0.2 s after the queue was empty (job 162620594942 of the lane, measured by a wait this entry's change removed). In one draft run against a develop build (job 162506947857) the candidate held only the issue type and the summary of the two new issues until the next session. That is one run and not proven; by reading, the path is the create branch of `OfflineQueueService.cpp` near line 2518. A build that regressed here would pass R5.

## Proposed change

One of two:

1. A step in the replay sessions that lists the issues after the queue is empty and the build is quiet, before any sync is asked for, compared as a stream of its own and marked as timing-dependent in the old build only when the old build is seen to vary. The explicit sync and the present comparison follow it unchanged.
2. A bucket-E test that queues a create offline, reconnects and asserts the complete row without a sync command. It covers the candidate only, not the comparison with the previous release.

Until then `scripts/publish/INSTALLER_SMOKE_TEST.md` (limits of the differential run) states that this is not compared.
