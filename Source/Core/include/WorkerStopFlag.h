#ifndef SMATCHET_WORKER_STOP_FLAG_H
#define SMATCHET_WORKER_STOP_FLAG_H

#include <atomic>
#include <mutex>

namespace smatchet {

/// Sets the stop flag of a worker that waits on a condition variable. `workerMutex` must be the mutex the worker
/// waits with, not held by the caller; notify after this returns. Set outside that mutex, the flag and the notify
/// can both fall between the worker's predicate check and its wait, and the worker sleeps through the stop (#3154).
template <typename Mutex> void SetWorkerStopFlag(Mutex& workerMutex, std::atomic<bool>& stopFlag) {
    std::lock_guard<Mutex> lock(workerMutex);
    stopFlag.store(true, std::memory_order_release);
}

} // namespace smatchet

#endif // SMATCHET_WORKER_STOP_FLAG_H
