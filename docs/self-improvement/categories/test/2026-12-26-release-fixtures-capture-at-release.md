# The release workflow does not capture the release's fixture set by itself

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-26
- **Status**: open
- **Last-reviewed**: 2026-12-28 (waits for the pull request #3417, which rewrites the same jobs of `release.yml`)

## What happened

Release gate R4 ([plan](../../../plans/shipped/release-gate-r4-release-fixtures.md)) keeps the data each published build writes under `tests/fixtures/releases/<version>/` and opens every set with current code in `tests/Core/ReleaseFixturesCompat.test.cpp`. The sets for v0.6.9 and v0.7.0 were captured by dispatching `.github/workflows/release-fixtures-capture.yml`. Nothing makes the next release add its own set: the release workflow was being changed by another pull request (release gates R1 and R2) when R4 landed, so the capture was left as a manual dispatch described in `tests/fixtures/releases/README.md` § Adding the set for a new release. A release that skips it leaves that version's data format untested from then on, and nothing fails.

## Concrete next action

The R1/R2 change is on develop. `.github/workflows/release.yml` now runs `prove-commit` → `release` (builds, signs and uploads a draft; its packages are the artifact `smatchet-release-<tag>`) → `verify-shipped` and `verify-release-tests` → `publish` (makes the draft public, only when both passed).

1. Add a job `capture-fixtures` on `windows-2022` with `needs: [prove-commit, release]` and `contents: read`. It downloads the artifact `smatchet-release-<tag>` as `verify-shipped` does, and runs `python scripts/publish/capture-release-fixtures.py capture --version <tag> --zip <the windows-portable zip from the artifact> --out <scratch>/out --work <scratch>/work-<tag> --input tests/fixtures/releases/_capture-input/linear-backend.json`, then `verify --root <scratch>/out --require <tag>` over an index naming that tag (the steps of `release-fixtures-capture.yml` can be reused; `--zip` replaces the download, so the bytes captured are the bytes this run built). It uploads the set as an artifact. Add the job to `publish`'s `needs`, so a build whose data cannot be captured stays a draft.
2. After `publish`, a job with `contents: write` and `pull-requests: write` opens a pull request that adds `tests/fixtures/releases/<tag>/` and the `index.json` entry from that artifact. It never pushes to develop.
3. Make a missing set fail: a check in the release workflow, or in `ReleaseFixturesCompat.test.cpp`, that the newest published tag has a set (the test's floor list is fixed at v0.6.9 and v0.7.0 today).
4. Neither stored set holds a `smatchet_field_catalog_cache.json` (the Linear fixture backend publishes no catalog). A set that does needs a reader in `ReleaseFixturesCompat.test.cpp` first; the test fails on a file it cannot read.
5. The capture drives each build through its command endpoint (`view.create`, `config.set`, `ticket.create` with `offline`). If a release changes or removes one of them the capture fails at that step; update the script then, never a stored set.
