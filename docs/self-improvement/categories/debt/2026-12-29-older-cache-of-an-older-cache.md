# Leftovers around an older cache that still owes something

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

`docs/plans/active/local-cache-queue-survival.md` leaves three small gaps (states I12 and S3c). No change is lost in any of them.

1. **A still older cache is not named.** When the imported cache was itself owed the queue of a cache that is not at a planned place, nobody says so. The changes stay there until the imported cache is opened itself.
2. **An older cache in a read-only folder can be taken twice.** No record can be written beside it. When the new cache takes it over and the user then goes back to another older cache that still owes it, both would send its changes. This is older than #3487.
3. **A failed withdrawal fails the open.** When a take-back stops half-way and its marker in the other database cannot be removed either, the open fails and the next one settles it. That is right for a lock or a full disk. Damage in the other database can cause it too: a delete may read a neighbouring page that the insert did not need. By reading the code that costs one failed start, because the next one cannot store the marker and puts the rows in the failed list.

## Proposed change

For the first, a log line with the number of such queues, without a path. For the second, ask the database a cache was copied to (`.queue-copied`) whether it holds a receipt for the still older one. For the third, park the rows on a corruption code instead of failing; test it by damaging the left neighbour of the last page of `cache_meta`.
