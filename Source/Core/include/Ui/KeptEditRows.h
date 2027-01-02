#pragma once

// The offline-queue rows that keep grid edits safe while they are still in memory: written by a save before suspend,
// removed once the edit has its result. The save and the commit worker run side by side, so for each edit one of them
// comes first: a row is never written for a settled edit, and a settled edit never keeps its row.
// Free of ImGui and of the queue: the caller passes how a row is written and removed, and what names it.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace smatchet {
namespace grid {
namespace commit {

class KeptEditRows {
  public:
    using Write = std::function<std::int64_t()>;
    using Remove = std::function<void(std::int64_t)>;

    explicit KeptEditRows(std::size_t edits) : ids_(edits, 0), settled_(edits, 0) {}

    /// Called before the first Keep. While it is not used, a failed edit needs no worker to look for a row.
    void MarkUsed() { used_.store(true); }
    bool Used() const { return used_.load(); }

    /// Writes the row of edit `i` unless it has one or is settled. True when the edit is safe: written, or settled.
    /// `write` returns what names the row, 0 when it could not write.
    bool Keep(std::size_t i, const Write& write) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (settled_.at(i) == 0 && ids_[i] == 0) {
            ids_[i] = write();
        }
        return settled_[i] != 0 || ids_[i] != 0;
    }

    /// The edit has its result: its row, if any, is removed and none is written any more.
    void Settle(std::size_t i, const Remove& remove) {
        std::lock_guard<std::mutex> lock(mutex_);
        SettleLocked(i, remove);
    }

    void SettleAll(const Remove& remove) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (earlier_) {
            earlier_->SettleAll(remove);
        }
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            SettleLocked(i, remove);
        }
    }

    /// These rows take the place of `earlier`, whose rows go with them unless they were removed before. Called before
    /// any other thread knows this object.
    void Replace(std::shared_ptr<KeptEditRows> earlier) { earlier_ = std::move(earlier); }

  private:
    void SettleLocked(std::size_t i, const Remove& remove) {
        settled_.at(i) = 1;
        const std::int64_t id = ids_[i];
        ids_[i] = 0;
        if (id != 0) {
            remove(id);
        }
    }

    std::atomic<bool> used_{false};
    std::mutex mutex_; ///< held while a row is written or removed: workers only
    std::vector<std::int64_t> ids_;
    std::vector<char> settled_;
    std::shared_ptr<KeptEditRows> earlier_;
};

} // namespace commit
} // namespace grid
} // namespace smatchet
