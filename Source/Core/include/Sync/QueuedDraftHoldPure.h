#ifndef SMATCHET_SYNC_QUEUED_DRAFT_HOLD_PURE_H
#define SMATCHET_SYNC_QUEUED_DRAFT_HOLD_PURE_H

#include "Config/CacheBackendKeyPure.h"
#include "Tracker/IssueDraft.h"

#include <string>

namespace smatchet {
namespace sync {

/// Why a draft must wait before it is sent with `cfg`; empty when it may go. A draft that updates an issue is asked for
/// each of its fields, like a field edit: a Projects v2 field goes to the configured owner's project.
inline std::string DraftHoldReason(const TrackerConfig& cfg, const std::string& key, const IssueDraft& draft) {
    if (!draft.ExistingIssueKey.empty()) {
        for (const auto& field : draft.FieldValues) {
            std::string hold = cache_keys::QueuedSiteHoldReason(cfg, key, field.first);
            if (!hold.empty()) {
                return hold;
            }
        }
    }
    return cache_keys::QueuedCreateHoldReason(cfg, key, draft.QueuedAccount, draft.ProjectKey);
}

} // namespace sync
} // namespace smatchet

#endif // SMATCHET_SYNC_QUEUED_DRAFT_HOLD_PURE_H
