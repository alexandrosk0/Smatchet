# A repair of the local database does not say that the assistant conversation is lost

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

Repair, and the automatic rebuild of a damaged file, carry over the tables in `kSalvageTables` (`Source/Core/src/Persistence/LocalCacheManager_Salvage.cpp`): the queues, their failed lists and `cache_meta`. `ai_chat_messages` is not among them, so the saved assistant conversation stays only in the damaged copy that is set aside. Neither the Repair text nor `prefs.local_db.last_rebuilt` says so, while the Recreate text does since #3467. A reader may conclude that Repair keeps the conversation. The gap came with #2566.

## Proposed change

Salvage `ai_chat_messages` (its rows need a limit like the queues), or say in both texts, English and French, that the conversation is not carried over. Add a test that lists every table of a fresh cache and requires each one in `kSalvageTables` or in a list of tables that are left behind on purpose, with the reason.
