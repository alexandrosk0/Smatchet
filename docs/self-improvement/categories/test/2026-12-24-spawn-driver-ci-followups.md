# Two small follow-ups for the new spawn drivers in CI

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-24
- **Observed on**: independent review of the combined cloud PR (#3021, #3026, #3166)
- **Status**: open

## What happened

- `scripts/dev/test-spawn-mcp-default-auth.sh` does not set `SMATCHET_DB_PATH`. By reading, its app may open the local cache in the current directory instead of the throwaway profile. The other new drivers get the path from `ui_test_isolate_home`.
- The Jira fixture job of `build-and-test.yml` has a 45 minute limit, took about 25 minutes before, and now runs three more drivers with two attempts each. If several of them retry, the job could be cancelled and hide which driver failed. It would still be red.

## What would close it

Set the path in the script, and raise the job's limit or split the job once its new normal duration is known.
