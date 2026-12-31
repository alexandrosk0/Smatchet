// The lock a change of a settings-folder file holds from its read to its write (DAT-07, #3076). Declared in
// ConfigManager_Internal.h.

#include "Config/ConfigFileWait.h"
#include "ConfigManager_Internal.h"
#include "FileIo.h"
#include "Logger.h"
#include "UiThreadAffinity.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace smatchet {

namespace config_file_wait {
namespace {

constexpr std::chrono::milliseconds kUiThreadWait{100}; // the project's limit for a frame without a visible cue
constexpr std::chrono::milliseconds kWorkerWait{2000};

// Plain pointers: no thread_local destructor runs in the Unreal editor's module after it is unloaded.
const std::chrono::steady_clock::time_point*& CurrentDeadline() {
    static thread_local const std::chrono::steady_clock::time_point* current = nullptr;
    return current;
}

} // namespace

ScopedDeadline::ScopedDeadline(std::chrono::steady_clock::time_point deadline)
    : deadline_(deadline), outer_(CurrentDeadline()) {
    CurrentDeadline() = &deadline_;
}

ScopedDeadline::~ScopedDeadline() { CurrentDeadline() = outer_; }

std::chrono::steady_clock::time_point WriteDeadline() {
    const std::chrono::steady_clock::time_point* const shared = CurrentDeadline();
    return shared != nullptr
               ? *shared
               : std::chrono::steady_clock::now() + (UiThreadAffinity::IsOnUiThread() ? kUiThreadWait : kWorkerWait);
}

} // namespace config_file_wait

namespace config_detail {
namespace {

const ConfigFileTransaction*& InnermostTransaction() {
    static thread_local const ConfigFileTransaction* innermost = nullptr;
    return innermost;
}

} // namespace

ConfigFileTransaction::ConfigFileTransaction(std::mutex& mutex, const std::string& path)
    : ConfigFileTransaction(mutex, path, config_file_wait::WriteDeadline()) {}

ConfigFileTransaction::ConfigFileTransaction(std::mutex& mutex, const std::string& path,
                                             std::chrono::steady_clock::time_point deadline)
    : path_(path), mutex_(&mutex), outer_(InnermostTransaction()) {
    for (const ConfigFileTransaction* held = outer_; held != nullptr; held = held->outer_) {
        if (held->mutex_ == &mutex) { // locking it again would be undefined behaviour, in practice a deadlock
            throw std::logic_error("ConfigManager: a change of '" + path + "' was started inside another one");
        }
    }
    std::chrono::milliseconds pause(1);
    for (;;) {
        std::unique_lock<std::mutex> lock(mutex);
        auto file = std::make_unique<fileio::ScopedFileLock>(path, std::chrono::milliseconds(0));
        if (!file->TimedOut()) {
            lock_ = std::move(lock);
            file_ = std::move(file);
            InnermostTransaction() = this; // last: nothing after it throws
            return;
        }
        // Another instance is at work. Wait without the mutex, which the UI thread may want.
        lock.unlock();
        if (std::chrono::steady_clock::now() >= deadline) {
            LOG_WARN("ConfigManager: another instance is using '%s', so it was not changed", path.c_str());
            return;
        }
        std::this_thread::sleep_for(pause);
        pause = (std::min)(pause * 2, std::chrono::milliseconds(20));
    }
}

ConfigFileTransaction::~ConfigFileTransaction() {
    if (Owns()) {
        InnermostTransaction() = outer_;
    }
}

bool ConfigFileTransaction::HeldByThisThread(const std::string& path) {
    for (const ConfigFileTransaction* held = InnermostTransaction(); held != nullptr; held = held->outer_) {
        if (held->path_ == path) {
            return true;
        }
    }
    return false;
}

std::unique_ptr<fileio::ScopedFileLock> LockForRead(const std::string& path) {
    // The file is replaced as a whole, so a read without the lock still sees one version of it. The lock only keeps the
    // read from getting in the way of a replace on Windows, which is no reason to hold up a frame.
    constexpr std::chrono::milliseconds kReadWait{250};
    if (ConfigFileTransaction::HeldByThisThread(path) || path == ConfigManager::GetDefaultSettingsPath()) {
        return nullptr; // the default settings are never written
    }
    return std::make_unique<fileio::ScopedFileLock>(
        path, UiThreadAffinity::IsOnUiThread() ? std::chrono::milliseconds(0) : kReadWait);
}

} // namespace config_detail
} // namespace smatchet
