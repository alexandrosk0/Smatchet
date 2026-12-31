#ifndef SMATCHET_COMMANDS_SERIAL_WORK_LANE_H
#define SMATCHET_COMMANDS_SERIAL_WORK_LANE_H

// SerialWorkLane: runs jobs one after another, in the order they were submitted, on background workers.
//
// A script on the UI thread that writes the same ticket twice (`set_field` then `transition`) got its order from the
// blocking calls. With one worker per write the second could reach the tracker first, and a loop over many tickets
// would start that many threads. A lane keeps at most one worker running and drains the jobs in order.
//
// A job whose worker the app's quit destroyed before it ran gets `OnUnrun` instead of `Run`, exactly once, under the
// rules of LaunchClaim's release: leaf locks only, launch nothing. A job reached while the app is already quitting
// still runs, so `Run` itself checks whether to send or only to queue.

#include "Commands/IAppThreading.h"
#include "FieldEditAuditSource.h"
#include "LaunchClaim.h"
#include "Logger.h"

#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace smatchet {
namespace cmd {

class SerialWorkLane : public std::enable_shared_from_this<SerialWorkLane> {
  public:
    struct Job {
        std::function<void()> Run;     ///< required
        std::function<void()> OnUnrun; ///< may be empty
    };

    SerialWorkLane() = default;
    SerialWorkLane(const SerialWorkLane&) = delete;
    SerialWorkLane& operator=(const SerialWorkLane&) = delete;

    /// Appends `job` and starts a worker when none is draining. Rethrows when the worker cannot be started; neither
    /// function of `job` is called then. The lane must be owned by a std::shared_ptr. Any thread.
    void Submit(IAppThreading& threading, Job job) {
        // The audit trail names who started an edit from a thread-local; carry the submitter's over to the worker.
        job.Run = AsSubmitter(std::move(job.Run));
        job.OnUnrun = AsSubmitter(std::move(job.OnUnrun));
        const std::shared_ptr<SerialWorkLane> self = shared_from_this();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            jobs_.push_back(std::move(job));
            if (draining_) {
                return; // the running worker reaches it
            }
            draining_ = true; // `jobs_` was empty: a lane that is not draining holds no job
        }
        std::shared_ptr<LaunchClaim> claim;
        try {
            claim = std::make_shared<LaunchClaim>([self]() { self->ReleaseUnrun(); });
            threading.LaunchBackgroundTask([self, claim]() {
                if (claim->TakeForRun()) {
                    self->Drain();
                }
            });
        } catch (...) {
            if (!claim || claim->TakeForRun()) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    jobs_.pop_front(); // `job`: its caller learns of the failure from the rethrow
                }
                ReleaseUnrun(); // jobs added behind it, whose callers were told they had started
            }
            throw;
        }
    }

  private:
    // `fn` under the audit source of the thread that calls this; empty stays empty.
    static std::function<void()> AsSubmitter(std::function<void()> fn) {
        if (!fn) {
            return fn;
        }
        return [source = FieldEditAuditSource::Current(), fn = std::move(fn)]() {
            const FieldEditAuditSource::ScopedOverride attribution(source);
            fn();
        };
    }

    void Drain() {
        for (;;) {
            Job job;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (jobs_.empty()) {
                    draining_ = false;
                    return;
                }
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            Call(job.Run, "job");
        }
    }

    void ReleaseUnrun() {
        std::deque<Job> unrun;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            unrun.swap(jobs_);
            draining_ = false;
        }
        for (const Job& job : unrun) {
            Call(job.OnUnrun, "unrun handler");
        }
    }

    // One failing job must not end the lane: the jobs behind it are other writes.
    static void Call(const std::function<void()>& fn, const char* what) {
        if (!fn) {
            return;
        }
        try {
            fn();
        } catch (const std::exception& ex) {
            LOG_ERROR("SerialWorkLane: a %s threw: %s", what, ex.what());
        } catch (...) {
            LOG_ERROR("SerialWorkLane: a %s threw a non-std exception", what);
        }
    }

    std::mutex mutex_; ///< leaf lock
    std::deque<Job> jobs_;
    bool draining_ = false;
};

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_COMMANDS_SERIAL_WORK_LANE_H
