# The recording Jira stand-in does not check that a request came from the client under test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

The recording stand-in for Jira (`scripts/publish/lib/differential_jira.py`, used by the differential run of release gate R5 and by the request snapshots of gate R6) listens on a loopback port and records every request it receives. It does not check who sent one. Another process on the same machine that reaches the port during a run adds a request to the record. The effect is a false failure (a request one build "sent" and the other did not), or one more line in a snapshot that somebody regenerates locally. The review of #3468 named this; that pull request left it open, and no backlog entry was written then.

On a hosted CI runner nothing else talks to the port, so the gate's verdicts there are not affected. The control today is the review of a regenerated file's diff.

## Proposed change

A marker per run on every client request: the run generates a random value, the client under test is started with it (a request header the stand-in requires, set through the per-source base URL or a test-only setting), and the stand-in refuses and counts a request without it. A refused request fails the run as a harness problem and is never recorded. This needs a way to make the published builds send the marker, which the old build of a pair does not have, so the first step is to find out whether the path of the base URL can carry it.
