# Persistence

The subsystem that owns Smatchet's per-user on-disk state — the local cache of tracker issues, the offline write queue, and the audit trail. Rules: [`AGENTS.md`](AGENTS.md). System-wide glossary: [`../../../../docs/CONTEXT.md`](../../../../docs/CONTEXT.md).

## Language

**Local cache**:
The whole per-user on-disk store — cached tickets, the pending-write queues, meta flags, and AI chat history — owned by one `LocalCacheManager` per app.
_Avoid_: "the database", "the SQLite" (substrate, not the concept)

**Sync cache** (`ISyncCache`):
The slice of the local cache that the sync/replay machinery reads and writes — cached tickets, pending writes, dead letters, and meta flags; chat and schema migration are NOT part of it.
_Avoid_: ILocalCache (the renamed working title — it overclaimed the whole local cache), "the cache interface"

**Cached ticket**:
The local copy of one tracker issue's field values, namespaced by backend key.

**Backend key**:
The namespace string that partitions cached rows per tracker site and account (`Jira@<host>#<account hash>`, `Plane@<host>/<workspace>`, `Linear@<host>/<team>#<workspace hash>.<user hash>`, …), so a Jira row can never serve a GitHub view or another Jira site.
_Avoid_: "tracker type" (a config concept; the key is the cache-side namespace)

**Format version**:
The number in the local cache file (`PRAGMA user_version`) that says which versioned step the file has been through. A record, never a gate: no build refuses a file over it.
_Avoid_: "schema version" (an added column or table does not bump it)

**Release fixture set**:
The user data one published build wrote, kept forever under `tests/fixtures/releases/<version>/` and opened by current code in a unit test.
_Avoid_: "golden" (a set is never regenerated)

**Session-only cache**:
The memory-only cache that serves reads and sync for one run when the durable file could not be opened. Durable enqueues are refused with a reason rather than lost at exit, and "Recreate database" is off; the next launch tries the file again. States: opening, ready, session-only.
_Avoid_: "unavailable" (reads still work, and it collides with the freshness state of the same word)

**Pending write**:
A create or field edit queued while offline (or after a transport failure), awaiting replay against the live backend. Two kinds: **pending create** and **pending field edit**.
_Avoid_: "offline edit" (ambiguous with the UI editing mode)

**Replay**:
Draining a pending write through the same live pipeline a connected write uses; replay order is FIFO by enqueue order.

**Dead letter**:
A pending write archived after replay gave up on it; restorable back into the queue by user action, listed newest-first.
_Avoid_: "failed edit" (a dead letter is parked, not lost)

**Meta flag**:
An idempotent, one-way named marker on the local cache (set-once, never unset) used to remember that a one-time transition already happened.

**Meta value**:
A mutable named value in `cache_meta` (JSON in `value`), unlike a **meta flag** it is overwritten, and it is read only through its own accessor, never through `HasCacheMetaFlag`. Today: `last_corruption_recovery_v1`, the record of the last rebuild after a damaged file (what was salvaged, what was not, where the damaged copy is kept).
_Avoid_: calling it a flag (a flag is set-once and tested for presence only)

**Owned id set**:
The ticket ids one grid pane's own syncs admitted under one **backend key** (`PaneOwnedTicketIdStore`). It scopes the pane's read of the shared namespace and keeps its rows from ageing out of the cache. Saved in `lookup_cache` as kind `pane_owned_ids` (cache key = pane id), it keeps the pane's last non-empty set under the backend key the pane last synced under (ids a drop removed are not kept, and a drop that empties the set saves an empty one) and is restored once per launch unless the tab was closed, after the cache opens; until that restore has read the table (a failed read is retried, never taken as an empty result), the clean-up of old rows and its writes wait.
_Avoid_: tracked set (that is the change monitor's in-memory `ActiveTickets` keys, Tracker `CONTEXT.md`, never persisted)

**Staging store**:
The app's own copies of files a user attaches to a draft or a comment (`AttachmentStagingStore`, under `<user data>/staged_attachments/`). Each copy lives in a directory named by its **staged id** (32 lowercase hex digits, random, no user data) beside `staged.json` (name, size, SHA-256, origin, time). Drafts and queue rows carry only the staged id, so a file moved or deleted after it was attached still uploads. Only id-shaped directories under the store root are ever deleted: an unreferenced entry once it is older than 7 days, or, when the store is full, unreferenced entries from an earlier session, oldest first. See ADR-0027.
_Avoid_: attachment cache (that is `AttachmentDiskCache`, downloads of files already on the tracker)

## Relationships

- The **local cache** contains the **sync cache** plus chat history and migration state.
- A **cached ticket** belongs to exactly one **backend key** namespace.
- A **pending write** either completes **replay** (deleted), or becomes a **dead letter** (archived, restorable).
- The Sync subsystem consumes the **sync cache**; nothing outside Persistence touches the rest of the **local cache** except through `LocalCacheManager`.

## Example dialogue

> **Dev:** "After the user switches from Jira to GitHub, does replay write the queued Jira edit into the GitHub view?"
> **Domain expert:** "No — the **pending write** replays under the **backend key** it was queued against, so the resulting **cached ticket** lands in the Jira namespace. And if replay keeps failing it becomes a **dead letter**, not a silent drop."

## Flagged ambiguities

- "ILocalCache" was the working name for the service-facing cache interface — resolved: the interface is the **sync cache** (`ISyncCache`); **local cache** stays the name of the whole store. An interface to the whole store does not exist and should not be implied.
