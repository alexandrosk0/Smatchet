#ifndef SMATCHET_TRACKER_QUEUED_DRAFT_HOLD_PURE_H
#define SMATCHET_TRACKER_QUEUED_DRAFT_HOLD_PURE_H

#include "Config/CacheBackendKeyPure.h"
#include "StringUtil.h"
#include "Tracker/IssueDraft.h"

#include <string>

namespace smatchet {
namespace cache_keys {

/// Why a draft must wait before it is sent with `cfg`; empty when it may go. A draft that updates an issue is asked for
/// each of its fields, like a field edit: a Projects v2 field goes to the configured owner's project.
inline std::string DraftHoldReason(const TrackerConfig& cfg, const std::string& key, const IssueDraft& draft) {
    if (!IssueDraftHelpers::UpdatedIssueKey(draft).empty()) {
        for (const auto& field : draft.FieldValues) {
            if (TrimCopy(field.second).empty()) {
                continue; // an update leaves out an empty value
            }
            std::string hold = QueuedSiteHoldReason(cfg, key, field.first);
            if (!hold.empty()) {
                return hold;
            }
        }
    }
    return QueuedCreateHoldReason(cfg, key, draft.QueuedAccount, draft.ProjectKey);
}

} // namespace cache_keys
} // namespace smatchet

#endif // SMATCHET_TRACKER_QUEUED_DRAFT_HOLD_PURE_H
