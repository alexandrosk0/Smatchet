# Leftovers around an older cache that still owes something

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

`docs/plans/active/local-cache-queue-survival.md` leaves four small gaps (states I10, I12 and S3c). No change is lost in any of them.

1. **The text for an unfinished repair is vague.** When the repair of an older cache was cut short, Preferences says that the file "could not be checked for unsent changes". It does not say what helps: start Smatchet once with the storage setting that uses that file, which finishes the repair.
2. **A still older cache is not named.** When the imported cache was itself owed the queue of a cache that is not at a planned place, nobody says so. The changes stay there until the imported cache is opened itself.
3. **An older cache in a read-only folder can be taken twice.** No record can be written beside it. When the new cache takes it over and the user then goes back to another older cache that still owes it, both would send its changes. This is older than #3487.
4. **A failed withdrawal fails the open.** When a take-back stops half-way and its marker in the other database cannot be removed either, the open fails and the next one settles it. That is right for a lock or a full disk; if the other database were damaged at exactly that place, every start would fail until the file is removed. No way to produce that was found, because the row was written by the same connection just before.

## Proposed change

Give the first case its own text in English and French. For the third, ask the database a cache was copied to (`.queue-copied`) whether it holds a receipt for the still older one. For the fourth, park the rows on a corruption code instead of failing.
