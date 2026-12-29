# The daily sweep for red checks on `develop` stops at the first failed read

- **Category**: infra
- **Priority**: P2
- **Date**: 2026-12-29
- **Observed on**: #3443 (see its entry in `postmortems.md`)
- **Status**: open

## What happened

`develop-red-sweep.yml` opens an Issue for a check that is red on `develop`. It is the only scheduled alarm for the jobs that run after a merge; the session-start note reads the newest commit only, and ignores jobs that still wait for a runner. Its runs of 2026-12-27 and 2026-12-28 failed with `cannot read develop's check runs` (runs 52125035337 and 52354613112), and nothing reported that either. The script asks for the check runs of up to 30 commits, and stops as a whole when one of these requests fails. The request's error text is thrown away (`2>/dev/null` in `_dt_api`), so the log does not say what failed. The likely cause is the time limit: `_dt_api` allows 10 seconds for all pages of a read together, and from this container the check runs of two of the last 30 commits took 10.4 s (`00cd9d84b`, 12 pages) and 16.1 s (`17054d52d`, 16 pages).

The sweep also looks once a day, and opens an Issue only after three red runs. When `Windows x64 installer smoke` failed on `develop` from 02:06 UTC on 2026-12-29, the next sweep was hours away.

## Concrete next action

In `agent-layer/agents/scripts/core/develop-tip-required-green.sh`: apply the time limit to each page, or raise it; log why a request failed, a timeout (exit code 124) included; and when a commit still cannot be read, go on without it and name it in the log. Test it with a `gh` stub that fails for one commit. Then decide whether a compile error in a post-merge job should wait for three runs and for the next morning.
