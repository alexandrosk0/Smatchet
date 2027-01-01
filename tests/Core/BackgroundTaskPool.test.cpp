// BackgroundTaskPool on its own: which launches it takes, and what it waits for. A launch that no thread can serve, and
// the pool inside the app, are in AppControllerBackgroundTasks.posix.test.cpp.

#include <doctest/doctest.h>

#include "BackgroundTaskPool.h"
#include "FieldEditAuditSource.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using smatchet::BackgroundTaskPool;

TEST_CASE("BackgroundTaskPool runs each task on another thread, with the launcher's audit source") {
    std::string source;
    std::thread::id ranOn;
    BackgroundTaskPool pool;
    {
        const FieldEditAuditSource::ScopedOverride client("test_client");
        REQUIRE(pool.TryLaunch([&]() {
            source = FieldEditAuditSource::Current();
            ranOn = std::this_thread::get_id();
        }) == LaunchResult::Started);
    }
    pool.JoinAll();
    CHECK(source == "test_client");
    CHECK((ranOn != std::this_thread::get_id()));
}

TEST_CASE("BackgroundTaskPool refuses an empty task, and every task once shutdown has begun") {
    BackgroundTaskPool pool;
    std::atomic<int> ran{0};
    CHECK(pool.TryLaunch(std::function<void()>()) == LaunchResult::Refused);
    CHECK_FALSE(pool.IsClosing());

    pool.BeginClosing(); // the host is about to quit: work is still accepted
    CHECK(pool.IsClosing());
    CHECK_FALSE(pool.HasBegunShutdown());
    CHECK_FALSE(pool.ShutdownFlag()->load());
    CHECK(pool.TryLaunch([&ran]() { ++ran; }) == LaunchResult::Started);
    pool.JoinAll();
    CHECK(ran.load() == 1);

    pool.BeginShutdown();
    CHECK(pool.IsClosing());
    CHECK(pool.HasBegunShutdown());
    CHECK(pool.ShutdownFlag()->load());
    const auto capture = std::make_shared<int>(0);
    CHECK(pool.TryLaunch([&ran, capture]() { ++ran; }) == LaunchResult::Refused);
    CHECK(capture.use_count() == 1); // the refused task is gone
    pool.JoinAll();
    CHECK(ran.load() == 1);
}

TEST_CASE("BackgroundTaskPool contains a task that throws") {
    BackgroundTaskPool pool;
    std::atomic<int> ran{0};
    CHECK(pool.TryLaunch([]() { throw std::runtime_error("expected by the test"); }) == LaunchResult::Started);
    CHECK(pool.TryLaunch([]() { throw 1; }) == LaunchResult::Started);
    CHECK(pool.TryLaunch([&ran]() { ++ran; }) == LaunchResult::Started);
    pool.JoinAll();
    CHECK(ran.load() == 1);
}

TEST_CASE("BackgroundTaskPool::JoinAll waits for a running task and for its captures") {
    std::promise<void> running;
    bool destroyed = false; // no lock: the join orders the write before the read
    BackgroundTaskPool pool;
    std::shared_ptr<int> capture(new int(1), [&destroyed](int* p) {
        const std::unique_ptr<int> owned(p);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        destroyed = true;
    });
    REQUIRE(pool.TryLaunch([&running, capture = std::move(capture)]() {
        (void)capture;
        running.set_value();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }) == LaunchResult::Started);
    // A task that shutdown overtakes is skipped.
    REQUIRE(running.get_future().wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    pool.BeginShutdown();
    pool.JoinAll();
    CHECK(destroyed);
}

// A worker that JoinAll missed (#2308) ends the process when the pool is destroyed, so a lost one cannot go unseen.
TEST_CASE("BackgroundTaskPool leaves no worker unjoined when several threads launch while shutdown begins") {
    for (int round = 0; round < 40; ++round) {
        std::atomic<int> attempts{0};
        std::atomic<int> started{0};
        std::atomic<int> over{0};
        std::atomic<int> toldToStop{0};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        BackgroundTaskPool pool;
        std::vector<std::thread> launchers;
        for (int i = 0; i < 4; ++i) {
            launchers.emplace_back([&]() {
                LaunchResult last = LaunchResult::Started;
                while (last != LaunchResult::Refused && std::chrono::steady_clock::now() < deadline) {
                    ++attempts;
                    // Counted as its capture goes, so that a task shutdown made the worker skip counts too.
                    const std::shared_ptr<void> atEnd(nullptr, [&over](void*) { ++over; });
                    last = pool.TryLaunch([atEnd]() {});
                    started += last == LaunchResult::Started ? 1 : 0;
                }
                toldToStop += last == LaunchResult::Refused ? 1 : 0;
            });
        }
        while (started.load() < 8 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        pool.BeginShutdown();
        pool.JoinAll();
        for (std::thread& launcher : launchers) {
            launcher.join();
        }
        CHECK(started.load() >= 8);
        REQUIRE(toldToStop.load() == 4);
        CHECK(over.load() == attempts.load()); // run, skipped or refused: every task is gone
    }
}
