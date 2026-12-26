# The release workflow does not capture the release's fixture set by itself

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-26
- **Status**: open
- **Last-reviewed**: 2026-12-26

## What happened

Release gate R4 ([plan](../../../plans/shipped/release-gate-r4-release-fixtures.md)) keeps the data each published build writes under `tests/fixtures/releases/<version>/` and opens every set with current code in `tests/Core/ReleaseFixturesCompat.test.cpp`. The sets for v0.6.9 and v0.7.0 were captured by dispatching `.github/workflows/release-fixtures-capture.yml`. Nothing makes the next release add its own set: the release workflow was being changed by another pull request (release gates R1 and R2) when R4 landed, so the capture was left as a manual dispatch described in `tests/fixtures/releases/README.md` § Adding the set for a new release. A release that skips it leaves that version's data format untested from then on, and nothing fails.

## Concrete next action

After the R1/R2 change to `.github/workflows/release.yml` is on develop:

1. Add a job after the publish step that runs `python scripts/publish/capture-release-fixtures.py capture --version <tag>` on `windows-2022` (the steps of `release-fixtures-capture.yml` can be reused as they are), then `verify`, and opens a pull request that adds `tests/fixtures/releases/<tag>/` and the `index.json` entry.
2. Make a missing set fail: a check in the release workflow, or in `ReleaseFixturesCompat.test.cpp`, that the newest published tag has a set (the test's floor list is fixed at v0.6.9 and v0.7.0 today).
3. Neither stored set holds a `smatchet_field_catalog_cache.json` (the Linear fixture backend publishes no catalog). A set that does needs a reader in `ReleaseFixturesCompat.test.cpp` first; the test fails on a file it cannot read.
4. The capture drives each build through its command endpoint (`view.create`, `config.set`, `ticket.create` with `offline`). If a release changes or removes one of them the capture fails at that step; update the script then, never a stored set.
