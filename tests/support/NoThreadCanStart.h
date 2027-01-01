#pragma once

// Makes every thread start fail for a while, as a process that has run out of threads sees it. glibc only: a test that
// uses it goes inside `#if defined(__GLIBC__)`.

#if defined(__GLIBC__)

#include <doctest/doctest.h>

#include <cstddef>

#include <pthread.h>

namespace smatchet_tests {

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

} // namespace smatchet_tests

#endif // defined(__GLIBC__)
