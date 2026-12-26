# A PR merges on checks that ran before develop changed the same file

- **Category**: infra
- **Priority**: P1
- **Date**: 2026-12-24
- **Observed on**: PR #2923 after PR #2880.
- **Status**: open
- **Last-reviewed**: 2026-12-24

## What happened

#2880 (with `ec04a7386`) added a pause check to both offline replay ticks. #2923, whose head did not contain it, moved the site key read into one latch in the same two functions. Git merged them without a conflict, and #2923's checks were green on the older base. `develop` then failed two tests until #3163.

## Why

`develop` runs with strict status checks off by design (`agent-layer/docs/agent-rules/merge-gates.md`), so nothing asks whether `develop` changed a file the PR also changes after the PR's checks ran. This gate narrows that.

## Proposed fix

`safe-merge.sh` refuses a merge when a `develop` commit that the PR head lacks touches a file the PR changes. The PR then takes `develop` and reruns its checks. A bats case pins the refusal and the pass on disjoint files.
