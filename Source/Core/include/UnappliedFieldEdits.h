#ifndef SMATCHET_UNAPPLIED_FIELD_EDITS_H
#define SMATCHET_UNAPPLIED_FIELD_EDITS_H

// UnappliedFieldEdits: what field edits made on a worker changed, until the UI thread has put it into the grid's
// tickets.
//
// An edit takes its conflict base, and the estimate it sends along, from the published ticket. When a script edits one
// ticket twice, the second edit starts before a frame has applied the first: without this it would be built from the
// old values, conflict with the first edit on replay, or send back an estimate the first one just changed.

#include "CachedTicketTypes.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

class UnappliedFieldEdits {
  public:
    using Values = std::unordered_map<std::string, std::string>; ///< field id to its new display value

    /// Records a saved or queued edit; returns the id to pass to Remove once the grid's ticket holds it. Any thread.
    std::uint64_t Add(const std::string& backendKey, const std::string& issueId, Values values) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::uint64_t id = ++lastId_;
        edits_.push_back(Edit{id, backendKey, issueId, std::move(values)});
        return id;
    }

    void Remove(std::uint64_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = std::find_if(edits_.begin(), edits_.end(), [id](const Edit& edit) { return edit.Id == id; });
        if (it != edits_.end()) {
            edits_.erase(it);
        }
    }

    /// Puts the values of every recorded edit of `ticket` into it, the latest last. Any thread.
    void ApplyTo(const std::string& backendKey, CachedTicket& ticket) const {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const Edit& edit : edits_) {
            if (edit.IssueId != ticket.id || edit.BackendKey != backendKey) {
                continue;
            }
            for (const auto& value : edit.NewValues) {
                ticket.fieldValues[value.first] = value.second;
            }
        }
    }

  private:
    struct Edit {
        std::uint64_t Id;
        std::string BackendKey;
        std::string IssueId;
        Values NewValues;
    };

    mutable std::mutex mutex_; ///< leaf lock
    std::deque<Edit> edits_;   ///< applied in order, so the front goes first; a few at most while frames run
    std::uint64_t lastId_ = 0;
};

#endif // SMATCHET_UNAPPLIED_FIELD_EDITS_H
