// SystemOpener: the Linux / macOS launcher shared by links and attachments (#2702). A program that cannot
// be started is reported, and a finished one is reaped instead of staying a zombie until the app exits.

#include "SystemOpener.h"

#include <doctest/doctest.h>

#include <string>

#if defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
#define SMATCHET_TEST_POSIX_OPENER 1
#include <cerrno>
#include <chrono>
#include <sys/wait.h>
#include <thread>
#endif

namespace opener = smatchet::system_opener;

TEST_CASE("SystemOpener: nothing to launch is a failure") {
    CHECK_FALSE(opener::Launch(nullptr, "x"));
    CHECK_FALSE(opener::Launch("true", ""));
    CHECK(opener::OutstandingForTest() == 0);
}

#if defined(SMATCHET_TEST_POSIX_OPENER)

namespace {

// True when this process has no child at all, running or zombie. WNOWAIT leaves any child as it is.
bool HasNoChildren() {
    siginfo_t info = {};
    errno = 0;
    return waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) == -1 && errno == ECHILD;
}

bool WaitForNoOutstanding() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        opener::ReapFinished();
        if (opener::OutstandingForTest() == 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

} // namespace

TEST_CASE("SystemOpener: a missing program is reported and leaves no child") {
    CHECK_FALSE(opener::Launch("smatchet-no-such-opener", "/tmp/a.png"));
    CHECK(opener::OutstandingForTest() == 0);
}

TEST_CASE("SystemOpener: a finished opener is reaped") {
    const bool cleanStart = HasNoChildren(); // another test case may have left a child of its own
    REQUIRE(opener::Launch("true", "/tmp/a.png"));
    CHECK(opener::OutstandingForTest() == 1);
    REQUIRE(WaitForNoOutstanding());
    if (cleanStart) {
        CHECK(HasNoChildren()); // reaped, not just forgotten
    }
}

TEST_CASE("SystemOpener: Launch does not wait for a running opener, and keeps track of it") {
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(opener::Launch("sleep", "2"));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1500));
    opener::ReapFinished();
    CHECK(opener::OutstandingForTest() == 1);
    REQUIRE(opener::Launch("true", "x"));
    CHECK(WaitForNoOutstanding());
}

#endif
