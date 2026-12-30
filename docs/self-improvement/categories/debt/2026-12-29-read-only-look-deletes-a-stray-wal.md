# Looking for later changes in an older cache can delete a stray WAL

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

SQLite deletes a WAL that lies beside an empty database at the first read, even of a read-only connection. The import and the open of the cache check for that (`WalBesideEmptyDatabase`). `CountUntakenRows` in `Source/Core/src/Persistence/LocalCacheOlderFile.cpp`, which later starts use to look for changes an older version queued, does not: a probe showed the WAL gone after it. Three read-only opens in `LocalCacheQueueCopy.cpp` follow the same pattern and were read, not probed. The state needs a repair that was killed between its two moves and a next open that was killed as well.

## Proposed change

One shared check before every read-only open of a cache file (regular file of this user, a journal of its own, no WAL beside an empty file), used by the import, `CountUntakenRows` and the opens in `LocalCacheQueueCopy.cpp`. Until the check passes, `CountUntakenRows` reports the number of rows as unknown.
