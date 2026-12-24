#ifndef SMATCHET_SYNC_OFFLINE_QUEUE_TYPES_H
#define SMATCHET_SYNC_OFFLINE_QUEUE_TYPES_H

// Leaf home for the six offline-queue summary result structs shared by
// Sync/OfflineQueueService.h and AppController.h. Relocated out of AppController.h
// (where they were nested in the AppController class) to the top-level global
// namespace so the Sync layer can name them without including AppController.h,
// severing the Sync to AppController include back-edge (core-include-dag Phase 3).
// AppController re-exports each via a using-alias so its ~113 includers that
// reference the former nested names still see an identical type. The six
// are trivial PODs (two ints); OfflineReplayStart adds text.

#include <string>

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

/** Answer to "send the queued changes now": whether a replay starts, and what waits for the focused tracker. */
struct OfflineReplayStart {
    bool Started = false;
    /// Why nothing starts: `cache-unavailable`, `no-tracker`, `read-only`, `token-withheld`, `nothing-queued`,
    /// `held-rows` or `no-frame-loop`. Empty when `Started`.
    std::string Reason;
    std::string Message; ///< the reason in plain words; empty when `Started`
    int Creates = 0;
    int FieldEdits = 0;
    int Actions = 0; ///< comments, worklogs, watches and attachments
};

#endif // SMATCHET_SYNC_OFFLINE_QUEUE_TYPES_H
