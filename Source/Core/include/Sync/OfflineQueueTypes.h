#ifndef SMATCHET_SYNC_OFFLINE_QUEUE_TYPES_H
#define SMATCHET_SYNC_OFFLINE_QUEUE_TYPES_H

#include <cstddef>
#include <cstdint>
#include <vector>

// Leaf home for the six offline-queue summary result structs shared by
// Sync/OfflineQueueService.h and AppController.h. Relocated out of AppController.h
// (where they were nested in the AppController class) to the top-level global
// namespace so the Sync layer can name them without including AppController.h,
// severing the Sync to AppController include back-edge (core-include-dag Phase 3).
// AppController re-exports each via a using-alias so its ~113 includers that
// reference the former nested names still see an identical type. All are
// plain data, dependency-free beyond the standard library.

/** Result of moving dead-letter create rows back to the active offline queue. */
struct DeadLetterRestoreSummary {
    int Restored = 0;
    int Failed = 0;
};

/** Result of permanently removing dead-letter create rows. */
struct DeadLetterDeleteSummary {
    int Deleted = 0;
    int Failed = 0;
};

/** Result of permanently removing active offline-queue create rows. */
struct PendingQueueDeleteSummary {
    int Deleted = 0;
    int Failed = 0;
};

/** Result of permanently removing active offline-queue field-edit rows. */
struct PendingFieldEditDeleteSummary {
    int Deleted = 0;
    int Failed = 0;
    int Missing = 0; ///< of Failed: rows that were gone already
};

/** Result of permanently removing dead-letter field-edit rows. */
struct DeadFieldEditDeleteSummary {
    int Deleted = 0;
    int Failed = 0;
};

/** Result of moving dead-letter field-edit rows back to the active queue. */
struct DeadFieldEditRestoreSummary {
    int Restored = 0;
    int Failed = 0;
};

/** Answer to "send the queued changes now": whether a replay starts, and what it sends. The counts are the
 *  rows that go now; when none does, those that wait for `Reason`. */
struct OfflineReplayStart {
    bool Started = false;
    /// Why nothing starts: `cache-unavailable`, `no-tracker`, `read-only`, `token-withheld`, `nothing-queued`,
    /// `held-rows`, `no-frame-loop` or `tracker-offline`. Empty when `Started`.
    std::string Reason;
    std::string Message; ///< the reason in plain words; empty when `Started`
    int Creates = 0;
    int FieldEdits = 0;
    int Actions = 0; ///< comments, worklogs, watches and attachments
};

/** The failed rows one panel action deletes or restores, by table. A `Restore...` id is the row's original id. Queued
 *  rows are discarded with an Undo instead (Sync/QueuedRowDiscards.h). */
struct OfflineRowActionRequest {
    std::vector<std::int64_t> DeleteDeadCreates;
    std::vector<std::int64_t> DeleteDeadFieldEdits;
    std::vector<std::int64_t> RestoreCreates;
    std::vector<std::int64_t> RestoreFieldEdits;

    std::size_t Size() const {
        return DeleteDeadCreates.size() + DeleteDeadFieldEdits.size() + RestoreCreates.size() +
               RestoreFieldEdits.size();
    }
};

/** How many of an OfflineRowActionRequest's rows were changed. */
struct OfflineRowActionResult {
    int Done = 0;
    int Failed = 0;
};

/** How the user settles a conflicted field edit; the members are ResolveFieldEditConflict's parameters. */
struct FieldEditResolution {
    std::int64_t Id = 0;
    std::string Value;
    std::string RichKind;
    std::string Kind = "text"; ///< text | scalar | scalar_mine | unverified
};

#endif // SMATCHET_SYNC_OFFLINE_QUEUE_TYPES_H
