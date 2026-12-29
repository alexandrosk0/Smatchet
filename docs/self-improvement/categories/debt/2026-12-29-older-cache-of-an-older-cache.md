# An older cache that another older cache still had to take over

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

Two small gaps are left around an older cache A whose queued changes a second older cache B still had to take over when B was imported (state I12 of `docs/plans/active/local-cache-queue-survival.md`):

1. **A is named only once.** When A is not at a planned place, the launch that imports B names it in Preferences, with the text for a file that "was found", although nobody looked at it. Later starts say nothing. The changes are not lost: B takes them over when it is opened again.
2. **A in a read-only folder can be taken twice.** No record can be written beside A. When the new cache takes A over and the user then goes back to B, which still owes A, both hold its changes and both would send them. This is older than #3487.

## Proposed change

Store the named files with the import and give them their own text. For the second gap, B should ask the database it was copied to (`<B>.queue-copied`) whether that one holds a receipt for A before it takes A over.
