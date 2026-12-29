# Opening the cache while another process repairs it

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

A review with random overlapping runs (Linux) found a window that is older than #3487: one process repairs the local cache while another one has just opened the same file and holds no lock yet. `RebuildFreshAfterCorruption` moves the file aside, and the second process goes on in the renamed file (`LocalCacheManager::OpenAt_`), but SQLite looks for the `-wal` by the old name, which now belongs to the fresh file. Queued changes were then sent twice in some runs. Windows was not tested; an open file cannot be renamed there.

## Proposed change

After the first lock of an open, check that the path still names the file that was opened (device and inode), and open again if not. Test it with a second process that is stopped between its open and its first lock.
