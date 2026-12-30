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

/// Puts what one edit wrote into `ticket`: the display values, and the documents (FieldEditResult::UpdatedRichValues).
/// Readers and the next edit's conflict base prefer the rich value, so the old one of an edited field must not outlive
/// the edit.
inline void PutFieldEditValues(const std::unordered_map<std::string, std::string>& values,
                               const std::unordered_map<std::string, std::string>& richValues, CachedTicket& ticket) {
    for (const auto& value : values) {
        ticket.fieldValues[value.first] = value.second;
        const auto rich = richValues.find(value.first);
        if (rich != richValues.end()) {
            ticket.fieldRichValues[value.first] = rich->second;
        } else {
            ticket.fieldRichValues.erase(value.first);
        }
    }
}

class UnappliedFieldEdits {
  public:
    using Values = std::unordered_map<std::string, std::string>; ///< by field id

    /// Records a saved or queued edit; returns the id to pass to Remove once the grid's ticket holds it. `richValues`
    /// are the documents it wrote (FieldEditResult::UpdatedRichValues). An edit whose completion a quit discards stays
    /// recorded on purpose: the jobs that quit left unrun are queued afterwards and build on it. Any thread.
    std::uint64_t Add(const std::string& backendKey, const std::string& issueId, Values values, Values richValues) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::uint64_t id = ++lastId_;
        edits_.push_back(Edit{id, backendKey, issueId, std::move(values), std::move(richValues)});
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
            PutFieldEditValues(edit.NewValues, edit.NewRichValues, ticket);
        }
    }

  private:
    struct Edit {
        std::uint64_t Id;
        std::string BackendKey;
        std::string IssueId;
        Values NewValues;
        Values NewRichValues;
    };

    mutable std::mutex mutex_; ///< leaf lock
    std::deque<Edit> edits_;   ///< applied in order, so the front goes first; a few at most while frames run
    std::uint64_t lastId_ = 0;
};

#endif // SMATCHET_UNAPPLIED_FIELD_EDITS_H
