// Stopping the log file sink never waits for a worker that missed its wake-up (#3154): that hung the exit.

#include "Logger.h"
#include "ScopedTempDir.h"
#include "WorkerStopFlag.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <string>

namespace fs = ghc::filesystem;

namespace {

/// Notes what the stop flag held when the mutex was taken and when it was given back.
struct RecordingMutex {
    explicit RecordingMutex(const std::atomic<bool>& flag) : Flag(flag) {}
    void lock() {
        ++Locks;
        SetAtLock = Flag.load();
    }
    void unlock() {
        ++Unlocks;
        SetAtUnlock = Flag.load();
    }

    const std::atomic<bool>& Flag;
    int Locks = 0;
    int Unlocks = 0;
    bool SetAtLock = false;
    bool SetAtUnlock = false;
};

} // namespace

TEST_CASE("Worker stop flag — it is set while the worker's mutex is held") {
    std::atomic<bool> stop(false);
    RecordingMutex mutex(stop);

    smatchet::SetWorkerStopFlag(mutex, stop);

    CHECK(stop.load());
    CHECK(mutex.Locks == 1);
    CHECK(mutex.Unlocks == 1);
    CHECK_FALSE(mutex.SetAtLock);
    CHECK(mutex.SetAtUnlock);
}

// The missed wake-up is rare, so this loop finds it only sometimes; the case above is the exact one.
TEST_CASE("Logger file sink — every stop returns, however the worker is timed") {
    constexpr int kRounds = 2000;
    constexpr std::chrono::seconds kStuckAfter(20); // a stop takes well under a millisecond

    const smatchet_tests::ScopedTempDir tmp("smatchet_logstop_");
    const std::string path = (fs::path(tmp.Path()) / "stop.log").string();
    Logger& log = Logger::Instance();
    const LogLevel savedLevel = log.GetMinLevel();
    log.SetMinLevel(LogLevel::Info);

    int stuckRound = -1;
    for (int round = 0; round < kRounds && stuckRound < 0; ++round) {
        log.SetFileSinkPath(path);
        // The missed wake-up needs the stop to arrive while the worker is about to wait, so vary when it does.
        const auto stopAt = std::chrono::steady_clock::now() + std::chrono::microseconds(round % 200);
        std::future<void> stopped = std::async(std::launch::async, [&log, stopAt] {
            while (std::chrono::steady_clock::now() < stopAt) {
            }
            log.SetFileSinkPath("");
        });
        if (stopped.wait_for(kStuckAfter) != std::future_status::ready) {
            stuckRound = round;
            // A log line wakes the stuck worker, so the join returns and the test fails instead of hanging.
            log.Log(LogLevel::Error, "waking the stuck log worker");
        }
        stopped.get();
    }

    log.SetFileSinkPath("");
    log.SetMinLevel(savedLevel);
    CHECK_MESSAGE(stuckRound == -1, "the stop hung in round ", stuckRound);
}
