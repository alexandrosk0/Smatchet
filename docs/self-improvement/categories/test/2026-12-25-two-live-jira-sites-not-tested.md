# Two Jira sites side by side are only tested against local fake sites

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-25
- **Observed on**: Issue #2445 (`docs/plans/active/side-by-side-jira-sites.md`)
- **Status**: open

## What happened

The tests of #2445 run two fake Jira sites on the local machine. They show which site a request, a saved list or a queued change goes to. They cannot show how Jira Cloud itself answers: a token revoked on one site only, two accounts, custom fields that differ between sites, and real request limits.

## What would close it

- A bucket-E case in `scripts/dev/test-ui-grid-pane-windows.sh` with two fake sites: sync, edit, comment, attach, go offline and come back, with one site's token refused and custom fields that differ. It belongs to slice 9, which switches the feature on.
- An opt-in script, never run in CI, that takes two Jira test sites from the environment, repeats the reads and one edit on each, and prints the request counts. It needs two test sites from the owner.
