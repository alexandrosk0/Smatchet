// Whether the offline queues may send to a tracker, per tracker (#3303).

#include <doctest/doctest.h>

#include "Sync/ReplayReachability.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using smatchet::sync::ReplayGate;
using smatchet::sync::ReplayReachability;
using std::chrono::seconds;

namespace {
const char* const kJira = "Jira@one.example";
const char* const kGitHub = "GitHub@api.github.com/owner/repo";
const ReplayReachability::TimePoint kStart = ReplayReachability::TimePoint() + std::chrono::hours(1);
} // namespace

TEST_CASE("ReplayReachability: a tracker that is down holds only its own rows (#3303)") {
    ReplayReachability reach;
    CHECK(reach.Ask(kJira, kStart) == ReplayGate::Send);
    reach.NoteDown(kJira, kStart);
    CHECK(reach.Ask(kJira, kStart) == ReplayGate::Wait);
    CHECK(reach.Ask(kGitHub, kStart) == ReplayGate::Send);
    CHECK(reach.Ask(kJira, kStart + seconds(19)) == ReplayGate::Wait);
    reach.NoteDown(kJira, kStart + seconds(15)); // its pane fails again: the planned check stays
    CHECK(reach.Ask(kJira, kStart + seconds(20)) == ReplayGate::CheckFirst);
}

TEST_CASE("ReplayReachability: one check at a time, and each failed one waits longer (#3303)") {
    ReplayReachability reach;
    reach.NoteDown(kJira, kStart);
    ReplayReachability::TimePoint now = kStart + seconds(20);
    for (const int wait : {40, 80, 120, 120}) {
        REQUIRE(reach.TakeCheck(kJira, now) == ReplayGate::CheckFirst);
        CHECK(reach.TakeCheck(kJira, now) == ReplayGate::Wait); // another queue's pass
        CHECK(reach.Ask(kJira, now + std::chrono::hours(1)) == ReplayGate::Wait);
        reach.NoteCheckFailed(kJira, now);
        CHECK(reach.Ask(kJira, now + seconds(wait - 1)) == ReplayGate::Wait);
        now += seconds(wait);
    }
    REQUIRE(reach.TakeCheck(kJira, now) == ReplayGate::CheckFirst);
    CHECK(reach.NoteAnswered(kJira, now));
    CHECK(reach.TakeCheck(kJira, now) == ReplayGate::Send);
    reach.NoteDown(kJira, now); // a new outage starts with the short wait again
    CHECK(reach.Ask(kJira, now + seconds(20)) == ReplayGate::CheckFirst);
}

TEST_CASE("ReplayReachability: when one tracker is back, the others are checked at once (#3303)") {
    ReplayReachability reach;
    reach.NoteDown(kJira, kStart);
    reach.NoteDown(kGitHub, kStart);
    CHECK(reach.NoteAnswered(kGitHub, kStart + seconds(2)));
    CHECK(reach.Ask(kJira, kStart + seconds(2)) == ReplayGate::CheckFirst);
    CHECK_FALSE(reach.NoteAnswered(kGitHub, kStart + seconds(3))); // it was not down any more
}

TEST_CASE("ReplayReachability: after a failed send the tracker is asked before the next one (#3303)") {
    ReplayReachability reach;
    reach.NoteSuspect(kJira, kStart);
    CHECK(reach.Ask(kJira, kStart) == ReplayGate::CheckFirst);
    SUBCASE("it answers") { CHECK_FALSE(reach.NoteAnswered(kJira, kStart)); } // no outage ended
    SUBCASE("it is down") {
        reach.NoteCheckFailed(kJira, kStart);
        reach.NoteSuspect(kJira, kStart); // of another queue: the wait stays
        CHECK(reach.Ask(kJira, kStart) == ReplayGate::Wait);
        reach.CheckAll(kStart); // "retry now"
        CHECK(reach.Ask(kJira, kStart) == ReplayGate::CheckFirst);
    }
}

TEST_CASE("ReplayReachability: the check waits for the connectivity monitor's own (#3303)") {
    ReplayReachability reach;
    reach.NoteCheckFailed(kJira, kStart, seconds(15));
    CHECK(reach.Ask(kJira, kStart + seconds(34)) == ReplayGate::Wait);
    CHECK(reach.Ask(kJira, kStart + seconds(35)) == ReplayGate::CheckFirst);
}

TEST_CASE("ReplayReachability: passes that ask together take one check (#3303)") {
    ReplayReachability reach;
    std::atomic<int> checking{0};
    std::atomic<bool> overlapped{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&]() {
            for (int i = 0; i < 500; ++i) {
                reach.NoteSuspect(kJira, kStart);
                if (reach.TakeCheck(kJira, kStart) == ReplayGate::CheckFirst) {
                    if (++checking != 1) {
                        overlapped = true;
                    }
                    --checking;
                    (void)reach.NoteAnswered(kJira, kStart);
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK_FALSE(overlapped);
}
