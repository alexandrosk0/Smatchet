// When a queue's replay pass may start, per tracker (#3303).

#include <doctest/doctest.h>

#include "Sync/ReplaySchedule.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using smatchet::sync::ReplaySchedule;
using Clock = std::chrono::steady_clock;

namespace {

const char* const kJira = "Jira@one.example";
const char* const kGitHub = "GitHub@api.github.com/owner/repo";
const char* const kLinearUnknown = "Linear@api.linear.app/TEAM#k123";
const char* const kLinearKnown = "Linear@api.linear.app/TEAM#w1.u1";

/// Runs an empty pass for `key` that asks for the next one in `delay`.
void RunPass(ReplaySchedule& schedule, const std::string& key, std::chrono::seconds delay) {
    const std::shared_ptr<ReplaySchedule::Pass> pass = schedule.TryBegin(key, 0);
    REQUIRE(static_cast<bool>(pass));
    pass->NextIn(delay);
}

} // namespace

TEST_CASE("ReplaySchedule: one pass at a time per tracker, and trackers do not wait for each other (#3303)") {
    const auto schedule = std::make_shared<ReplaySchedule>();
    const std::shared_ptr<ReplaySchedule::Pass> jira = schedule->TryBegin(kJira, 0);
    REQUIRE(static_cast<bool>(jira));
    CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kJira, 0)));
    CHECK(static_cast<bool>(schedule->TryBegin(kGitHub, 0)));
    jira->NextIn(std::chrono::seconds(0));
    jira->End();
    const std::shared_ptr<ReplaySchedule::Pass> next = schedule->TryBegin(kJira, 0);
    CHECK(static_cast<bool>(next));
    jira->End(); // again: it must not free the lane the next pass holds
    CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kJira, 0)));
}

TEST_CASE("ReplaySchedule: two keys of Linear never run together, since their rows can change key (#3303)") {
    const auto schedule = std::make_shared<ReplaySchedule>();
    std::shared_ptr<ReplaySchedule::Pass> pass = schedule->TryBegin(kLinearUnknown, 0);
    REQUIRE(static_cast<bool>(pass));
    CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kLinearKnown, 0)));
    pass.reset();
    CHECK(static_cast<bool>(schedule->TryBegin(kLinearKnown, 0))); // the wait is the other key's
}

TEST_CASE("ReplaySchedule: a pass that threw or never ran frees its lane and is retried later (#3303)") {
    const auto schedule = std::make_shared<ReplaySchedule>();
    const Clock::time_point before = Clock::now();
    try {
        const std::shared_ptr<ReplaySchedule::Pass> pass = schedule->TryBegin(kJira, 0);
        REQUIRE(static_cast<bool>(pass));
        pass->HeldAtSettings(0);
        throw std::runtime_error("database is locked");
    } catch (const std::runtime_error&) {
        CHECK(schedule->NextAt(kJira) >= before + ReplaySchedule::DefaultDelay());
    }
    CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kJira, 0)));
    schedule->RestartAll(Clock::now());
    CHECK(static_cast<bool>(schedule->TryBegin(kJira, 0)));
}

TEST_CASE("ReplaySchedule: each tracker keeps its own wait (#3303)") {
    const auto schedule = std::make_shared<ReplaySchedule>();
    RunPass(*schedule, kJira, std::chrono::seconds(300));
    CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kJira, 0)));
    CHECK(static_cast<bool>(schedule->TryBegin(kGitHub, 0)));

    SUBCASE("an outage never shortens a wait") {
        const Clock::time_point was = schedule->NextAt(kJira);
        schedule->PushForward(kJira, Clock::now() + std::chrono::seconds(20));
        CHECK(schedule->NextAt(kJira) == was);
    }
    SUBCASE("an outage of a tracker nothing was sent to yet") {
        const Clock::time_point until = Clock::now() + std::chrono::seconds(20);
        schedule->PushForward(kLinearKnown, until);
        CHECK(schedule->NextAt(kLinearKnown) == until);
        CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kLinearKnown, 0)));
    }
}

TEST_CASE("ReplaySchedule: a settings change ends the wait of the tracker whose rows were held (#3303)") {
    const auto schedule = std::make_shared<ReplaySchedule>();
    {
        const std::shared_ptr<ReplaySchedule::Pass> pass = schedule->TryBegin(kJira, 7);
        REQUIRE(static_cast<bool>(pass));
        pass->NextIn(std::chrono::seconds(300));
        pass->HeldAtSettings(7);
    }
    RunPass(*schedule, kGitHub, std::chrono::seconds(300));
    CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kJira, 7)));
    SUBCASE("the settings change") {
        CHECK(static_cast<bool>(schedule->TryBegin(kJira, 8)));
        CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kGitHub, 8))); // held nothing: it waits on
    }
    SUBCASE("the tracker goes down first: its wait is the outage's, and a change does not end it") {
        const Clock::time_point until = Clock::now() + std::chrono::seconds(20);
        schedule->PushForward(kJira, until);
        CHECK(schedule->NextAt(kJira) == until);
        CHECK_FALSE(static_cast<bool>(schedule->TryBegin(kJira, 8)));
    }
}

TEST_CASE("ReplaySchedule: a pass can outlive the queue that started it (#3303)") {
    auto schedule = std::make_shared<ReplaySchedule>();
    std::shared_ptr<ReplaySchedule::Pass> pass = schedule->TryBegin(kJira, 0);
    schedule.reset();
    REQUIRE(static_cast<bool>(pass));
    pass.reset();
}

TEST_CASE("ReplaySchedule: threads that ask together get one pass per tracker (#3303)") {
    const auto schedule = std::make_shared<ReplaySchedule>();
    std::atomic<int> running{0};
    std::atomic<int> passes{0};
    std::atomic<bool> overlapped{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&]() {
            for (int i = 0; i < 500; ++i) {
                const std::shared_ptr<ReplaySchedule::Pass> pass = schedule->TryBegin(kJira, 0);
                if (pass) {
                    ++passes;
                    if (++running != 1) {
                        overlapped = true;
                    }
                    pass->NextIn(std::chrono::seconds(0));
                    --running;
                }
                schedule->PushForward(kGitHub, Clock::now());
                schedule->RestartAll(Clock::now());
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(passes > 0);
    CHECK_FALSE(overlapped);
}
