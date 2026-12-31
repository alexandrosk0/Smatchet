// A cache file another program is using, for bucket-E tests.

#ifndef SMATCHET_TESTS_UI_HELPERS_FILE_IN_USE_H
#define SMATCHET_TESTS_UI_HELPERS_FILE_IN_USE_H

#include <SQLiteCpp/SQLiteCpp.h>

#include <exception>
#include <future>
#include <string>
#include <thread>
#include <utility>

namespace BucketE {

/// Holds a lock on a cache file from a thread and a connection of its own, until Release() or its destruction. The
/// usual lock keeps every other program out; `BEGIN IMMEDIATE` only its writes, also while the app has the file open.
struct FileInUse {
    bool Held = false;
    explicit FileInUse(const std::string& path,
                       const char* lockSql = "PRAGMA locking_mode=EXCLUSIVE; BEGIN EXCLUSIVE") {
        std::promise<bool> locked;
        std::future<bool> isLocked = locked.get_future();
        std::shared_future<void> released = release_.get_future().share();
        holder_ = std::thread(
            [path, lockSql, released](std::promise<bool> result) {
                bool answered = false;
                try {
                    // PILLAR2_WORKER_ONLY est-latency: 5ms
                    SQLite::Database db(path, SQLite::OPEN_READWRITE);
                    db.exec(lockSql);
                    result.set_value(true);
                    answered = true;
                    released.wait();
                } catch (const std::exception&) {
                    if (!answered) {
                        result.set_value(false);
                    }
                }
            },
            std::move(locked));
        Held = isLocked.get();
    }
    /// Lets the file go; a second call does nothing.
    void Release() {
        if (holder_.joinable()) {
            release_.set_value();
            holder_.join();
        }
    }
    ~FileInUse() { Release(); }
    FileInUse(const FileInUse&) = delete;
    FileInUse& operator=(const FileInUse&) = delete;

  private:
    std::promise<void> release_;
    std::thread holder_;
};

} // namespace BucketE

#endif // SMATCHET_TESTS_UI_HELPERS_FILE_IN_USE_H
