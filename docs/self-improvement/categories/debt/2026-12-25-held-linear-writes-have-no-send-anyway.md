# Queued Linear writes held after an API key change can only be discarded

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-25
- **Observed on**: the review of tracker parity slices S1 to S4 (#2922).
- **Status**: open

## What happened

A queued Linear comment, or an issue queued without a team id, waits when the API key is no longer the one it was written with, because the new key may belong to another workspace. A key replaced within the same workspace looks the same, and once the old key is revoked the rows can only be discarded and written again.

## Concrete next action

- Store the Linear workspace id instead of a hash of the key, when it is known, so a new key for the same workspace releases the rows.
- Otherwise add "Send anyway" to a held row in the Offline Queue panel, with a confirmation that names the current team.
