# The conflict dialog's merge field cuts two long texts without saying so

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-24
- **Observed on**: the branch review of tracker parity S1 to S4 (#2885).
- **Status**: open

## What happened

`SmatchetOfflineQueueUi.cpp` fills the text dialog's merge field with both versions of a description in one 64 KB buffer. When they are longer together, the end of the server's version is cut without a message, and "Save resolved" would save the shortened text. "Use Mine" and "Use Theirs" send the full texts.

## Concrete next action

- Size the buffer to the seeded text plus room for typing, or show a notice and disable "Save resolved" when the seed was cut.
- Test the choice with two 40 KB texts.
