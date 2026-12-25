# The nightly TSan AppController lane is the last one pinned to `ubuntu-24.04`

- **Category**: infra
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: the combination of alexandrosk0/Smatchet#2823 (Mobile lanes ported to `ubuntu-26.04`, their backlog entry archived) and #2846 (new `tsan-appcontroller` lane, pinned to `ubuntu-24.04` because of that entry).
- **Status**: open

## What happened

`tsan-appcontroller` in `.github/workflows/tsan-linux-nightly.yml` was pinned while bundled cpr did not compile on `ubuntu-26.04`. #2823 fixed that for the Mobile lanes and removed their pins. This lane runs nightly and on manual dispatch only, so no PR tests it, and it keeps its pin until someone runs it on the newer image.

## Concrete next action

1. On a branch, set `runs-on: ubuntu-26.04` for the job and replace `libclang-rt-18-dev` with the package of the image's clang version.
2. Dispatch the workflow on that branch. If the field-catalog cases run and pass, merge it and drop the comment about the pin.
