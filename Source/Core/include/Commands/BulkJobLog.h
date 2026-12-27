#pragma once

// What each ticket.set_field_bulk / ticket.revert_bulk job wrote, so ticket.revert_bulk can put it back
// (docs/plans/active/bulk-edit-rows.md). In memory only, lost at exit: the newest jobs, up to kMaxBulkJobs of them
// and kMaxBulkJobBytes of values. Thread-safe, because commands and their background workers run off the UI thread.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

/// One row a job saved or queued.
struct BulkJobRow {
    std::string Id;
    std::vector<std::string> Before; ///< the values that put the previous value back
    std::string BeforeDisplay;       ///< the previous value as the ticket showed it
    std::vector<std::string> After;  ///< the values the job wrote
    std::string Wrote;               ///< the written value as the ticket shows it (empty: cleared)
    bool HasWrote = false;           ///< false: the write reported no display value, so a later change goes unseen
    bool Restorable = false;         ///< false: the previous value is unknown or cannot be written back
};

struct BulkJobRecord {
    std::uint64_t Id = 0;
    std::string BackendKey; ///< the tracker the job wrote to
    std::string Account;    ///< the mark of its account there (PendingActionTarget::QueuedAccount)
    std::string FieldId;
    std::vector<BulkJobRow> Rows;
    bool Running = true;
};

constexpr std::size_t kMaxBulkJobs = 50;
constexpr std::size_t kMaxBulkJobBytes = 32 * 1024 * 1024;

/// The bytes of values `job` holds.
inline std::size_t BulkJobBytes(const BulkJobRecord& job) {
    std::size_t bytes = 0;
    for (const BulkJobRow& row : job.Rows) {
        bytes += row.Id.size() + row.BeforeDisplay.size() + row.Wrote.size();
        for (const std::string& value : row.Before) {
            bytes += value.size();
        }
        for (const std::string& value : row.After) {
            bytes += value.size();
        }
    }
    return bytes;
}

class BulkJobLog {
  public:
    enum class Lookup { Found, Unknown, Running };

    /// Opens a running job and returns its id (ids start at 1 and never repeat).
    std::uint64_t Open(const std::string& backendKey, const std::string& account, const std::string& fieldId) {
        std::lock_guard<std::mutex> lock(mutex_);
        BulkJobRecord record;
        record.Id = ++lastId_;
        record.BackendKey = backendKey;
        record.Account = account;
        record.FieldId = fieldId;
        jobs_.push_back(std::move(record));
        Trim();
        return lastId_;
    }

    /// The job is done: keep what it saved or queued. A job that wrote nothing leaves the log, and so does one that
    /// is over kMaxBulkJobBytes by itself (the older jobs stay). True when the job is kept.
    bool Finish(std::uint64_t id, std::vector<BulkJobRow> rows) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
            if (it->Id != id) {
                continue;
            }
            it->Rows = std::move(rows);
            it->Running = false;
            if (it->Rows.empty() || BulkJobBytes(*it) > kMaxBulkJobBytes) {
                jobs_.erase(it);
                return false;
            }
            Trim(); // jobs are ordered by when they opened, so this may drop the one that just finished
            return std::any_of(jobs_.begin(), jobs_.end(),
                               [id](const BulkJobRecord& record) { return record.Id == id; });
        }
        return false;
    }

    Lookup Read(std::uint64_t id, BulkJobRecord& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const BulkJobRecord& record : jobs_) {
            if (record.Id == id) {
                if (record.Running) {
                    return Lookup::Running;
                }
                out = record;
                return Lookup::Found;
            }
        }
        return Lookup::Unknown;
    }

    /// Takes a finished job out, so two callers cannot revert it twice. False when it is gone or still running.
    bool Claim(std::uint64_t id, BulkJobRecord& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
            if (it->Id == id && !it->Running) {
                out = std::move(*it);
                jobs_.erase(it);
                return true;
            }
        }
        return false;
    }

    /// Puts a claimed job back, in its old place, when its revert could not start.
    void Restore(BulkJobRecord record) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto at = jobs_.begin();
        while (at != jobs_.end() && at->Id < record.Id) {
            ++at;
        }
        jobs_.insert(at, std::move(record));
        Trim();
    }

    /// After a revert of the claimed `job`: the rows it did not write stay under the job's id, to be reverted again.
    /// Rows that can never be put back are not kept.
    void RestoreUnwritten(BulkJobRecord job, const std::vector<BulkJobRow>& written) {
        std::set<std::string> done;
        for (const BulkJobRow& row : written) {
            done.insert(row.Id);
        }
        job.Rows.erase(
            std::remove_if(job.Rows.begin(), job.Rows.end(),
                           [&done](const BulkJobRow& row) { return !row.Restorable || done.count(row.Id) != 0; }),
            job.Rows.end());
        if (!job.Rows.empty()) {
            Restore(std::move(job));
        }
    }

  private:
    // Drops the oldest finished jobs while the log is over either limit. A running job stays. Call with mutex_ held.
    void Trim() {
        std::size_t bytes = 0;
        for (const BulkJobRecord& record : jobs_) {
            bytes += BulkJobBytes(record);
        }
        auto it = jobs_.begin();
        while (it != jobs_.end() && (jobs_.size() > kMaxBulkJobs || bytes > kMaxBulkJobBytes)) {
            if (it->Running) {
                ++it;
                continue;
            }
            bytes -= BulkJobBytes(*it);
            it = jobs_.erase(it);
        }
    }

    mutable std::mutex mutex_;
    std::deque<BulkJobRecord> jobs_; // oldest first
    std::uint64_t lastId_ = 0;
};

} // namespace cmd
} // namespace smatchet
