#pragma once

// StagedCopyLeases — which staged copies (AttachmentStagingStore) a live create is using right now, although no queue
// row names them. A draft opened from a queued create shares its files with that row. If the row is replayed while the
// draft's own create is in flight, nothing in the queues names the files between the row's removal and the draft being
// queued again, so the replay would delete files the new row needs. Whoever deletes copies therefore asks here too.
// Covers this process only: a second Smatchet on the same user-data folder has its own table. Thread-safe. A lease may
// outlive this object and may be released on any thread.

#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace staging {

class StagedCopyLeases {
  private:
    struct State {
        std::mutex DeletionMutex; ///< taken before CountsMutex; never by a release, which may run on the UI thread
        std::mutex CountsMutex;   ///< guards Counts
        std::map<std::string, std::size_t> Counts;
    };

  public:
    /// The ids one holder leases, each counted once per mention. Used by one thread at a time.
    class Held {
      public:
        Held(std::shared_ptr<State> state, std::vector<std::string> ids)
            : state_(std::move(state)), ids_(std::move(ids)) {}
        Held(const Held&) = delete;
        Held& operator=(const Held&) = delete;
        ~Held() {
            const std::lock_guard<std::mutex> lock(state_->CountsMutex);
            for (std::size_t i = 0; i < taken_; ++i) {
                DropLocked(ids_[i]);
            }
        }
        /// Ends the lease of `id` alone: the holder no longer uses that copy, so it may be deleted.
        void LetGo(const std::string& id) {
            const std::lock_guard<std::mutex> lock(state_->CountsMutex);
            for (std::size_t i = 0; i < taken_;) {
                if (ids_[i] != id) {
                    ++i;
                    continue;
                }
                DropLocked(id);
                ids_.erase(ids_.begin() + static_cast<std::ptrdiff_t>(i));
                --taken_;
            }
        }

      private:
        friend class StagedCopyLeases;
        void Take() {
            const std::lock_guard<std::mutex> lock(state_->CountsMutex);
            for (; taken_ < ids_.size(); ++taken_) { // counted one by one: a throw releases what was taken
                ++state_->Counts[ids_[taken_]];
            }
        }
        void DropLocked(const std::string& id) {
            const auto it = state_->Counts.find(id);
            if (it != state_->Counts.end() && --it->second == 0) {
                state_->Counts.erase(it);
            }
        }

        const std::shared_ptr<State> state_;
        std::vector<std::string> ids_;
        std::size_t taken_ = 0;
    };

    using Lease = std::shared_ptr<Held>; ///< the ids stay leased until the last copy of this goes

    StagedCopyLeases() : state_(std::make_shared<State>()) {}
    StagedCopyLeases(const StagedCopyLeases&) = delete;
    StagedCopyLeases& operator=(const StagedCopyLeases&) = delete;

    /// Worker only: waits while a deletion runs, so a copy is never deleted under a lease. Null when `ids` is empty.
    Lease Acquire(std::vector<std::string> ids) {
        if (ids.empty()) {
            return Lease();
        }
        const auto held = std::make_shared<Held>(state_, std::move(ids));
        const std::lock_guard<std::mutex> noDeletion(state_->DeletionMutex);
        held->Take();
        return held;
    }

    /// Any thread, the UI thread included: never waits for a deletion. A deletion that is already running may still
    /// take one of the copies, so the worker calls Acquire before it opens them. Null when `ids` is empty.
    Lease AcquireWithoutWaiting(std::vector<std::string> ids) {
        if (ids.empty()) {
            return Lease();
        }
        const auto held = std::make_shared<Held>(state_, std::move(ids));
        held->Take();
        return held;
    }

    /// Hold the result over the whole of "collect the ids in use, then delete the others". Collect the leased ids
    /// before reading the queues: a holder releases its lease only after its own row is written.
    std::unique_lock<std::mutex> LockForDeletion() { return std::unique_lock<std::mutex>(state_->DeletionMutex); }

    /// Adds every leased id to `out`.
    void AddLeased(std::set<std::string>& out) const {
        const std::lock_guard<std::mutex> lock(state_->CountsMutex);
        for (const auto& entry : state_->Counts) {
            out.insert(entry.first);
        }
    }

    /// Worker only: deletes each of `ids` that is neither leased nor in the set `collect` fills. `collect(named)` reads
    /// the queues and returns false when it cannot; then nothing is deleted and this returns false. `remove(id)`
    /// deletes one copy. Acquire waits while this runs; a copy AcquireWithoutWaiting leases meanwhile is kept, unless
    /// its deletion has begun.
    template <typename Collect, typename Remove>
    bool DeleteUnused(const std::vector<std::string>& ids, Collect collect, Remove remove) {
        const std::unique_lock<std::mutex> acquireWaits = LockForDeletion();
        std::set<std::string> named;
        AddLeased(named);
        if (!collect(named)) {
            return false;
        }
        for (const std::string& id : ids) {
            if (named.count(id) == 0 && !IsLeased(id)) {
                remove(id);
            }
        }
        return true;
    }

  private:
    bool IsLeased(const std::string& id) const {
        const std::lock_guard<std::mutex> lock(state_->CountsMutex);
        return state_->Counts.count(id) != 0;
    }

    const std::shared_ptr<State> state_;
};

} // namespace staging
} // namespace smatchet
