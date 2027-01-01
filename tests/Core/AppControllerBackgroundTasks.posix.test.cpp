// The background task pool of the real (headless) AppController. Shutdown is in AppControllerShutdown.posix.test.cpp.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <system_error>
#include <thread>

#if defined(__GLIBC__)
#include <pthread.h>
#endif

namespace {

constexpr std::chrono::seconds kPatience(20);

bool WaitUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

#if defined(__GLIBC__)
// While it lives no thread can start: each would need a stack larger than the address space.
class NoThreadCanStart {
  public:
    NoThreadCanStart() {
        pthread_attr_t none;
        REQUIRE(pthread_getattr_default_np(&saved_) == 0);
        REQUIRE(pthread_attr_init(&none) == 0);
        REQUIRE(pthread_attr_setstacksize(&none, static_cast<std::size_t>(1) << 50) == 0);
        REQUIRE(pthread_setattr_default_np(&none) == 0);
        pthread_attr_destroy(&none);
    }
    ~NoThreadCanStart() {
        pthread_setattr_default_np(&saved_);
        pthread_attr_destroy(&saved_);
    }
    NoThreadCanStart(const NoThreadCanStart&) = delete;
    NoThreadCanStart& operator=(const NoThreadCanStart&) = delete;

  private:
    pthread_attr_t saved_;
};
#endif

} // namespace

#if defined(__GLIBC__)
TEST_CASE("LaunchBackgroundTask runs its task on another thread, and throws when no thread can start") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const auto ran = std::make_shared<std::atomic<int>>(0);
    const std::weak_ptr<std::atomic<int>> held = ran;
    const auto away = std::make_shared<std::atomic<bool>>(false);
    {
        const NoThreadCanStart none;
        CHECK_THROWS_AS(app.LaunchBackgroundTask([ran]() { ran->fetch_add(1); }), std::system_error);
    }
    CHECK(held.use_count() == 1); // the failed task is gone
    CHECK_NOTHROW(app.LaunchBackgroundTask(std::function<void()>()));
    const std::thread::id here = std::this_thread::get_id();
    app.LaunchBackgroundTask([ran, away, here]() {
        away->store(std::this_thread::get_id() != here);
        ran->fetch_add(10);
    });
    REQUIRE(WaitUntil([&]() { return ran->load() != 0; }));
    CHECK(ran->load() == 10);
    CHECK(away->load());
}
#endif
