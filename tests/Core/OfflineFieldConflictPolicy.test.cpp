#include <doctest/doctest.h>

#include "OfflineFieldConflictPolicy.h"

using OfflineFieldConflictPolicy::ServerMovedFromBase;
using OfflineFieldConflictPolicy::TrimWhitespace;

TEST_CASE("ServerMovedFromBase — server unchanged → no conflict") {
    // base == theirs → server has not moved → replay (false).
    CHECK_FALSE(ServerMovedFromBase("In Progress", "In Progress"));
    CHECK_FALSE(ServerMovedFromBase("10001", "10001"));
    CHECK_FALSE(ServerMovedFromBase("", ""));
}

TEST_CASE("ServerMovedFromBase — server moved → conflict") {
    // base != theirs → server moved since the user looked → ask (true).
    CHECK(ServerMovedFromBase("In Progress", "Done"));
    CHECK(ServerMovedFromBase("alice", "bob"));
    CHECK(ServerMovedFromBase("High", "Low"));
}

TEST_CASE("ServerMovedFromBase — whitespace-only difference is not a conflict") {
    // Leading/trailing whitespace drift from re-serialization must not false-conflict.
    CHECK_FALSE(ServerMovedFromBase("In Progress", "  In Progress  "));
    CHECK_FALSE(ServerMovedFromBase("Done\n", "Done"));
    CHECK_FALSE(ServerMovedFromBase("\t10001 ", "10001"));
    // Interior whitespace is NOT normalized — a real semantic difference.
    CHECK(ServerMovedFromBase("In Progress", "InProgress"));
}

TEST_CASE("ServerMovedFromBase — empty base → no detection (documented residue)") {
    // No reference captured → cannot ask → replay (last-write-wins residue).
    CHECK_FALSE(ServerMovedFromBase("", "Done"));
    CHECK_FALSE(ServerMovedFromBase("   ", "Done")); // all-whitespace base trims to empty
}

TEST_CASE("ServerMovedFromCapturedBase — presence flag drives detection (ADR-0016)") {
    using OfflineFieldConflictPolicy::ServerMovedFromCapturedBase;
    // hasBase=false → never detect (legacy / no-base residue), regardless of values.
    CHECK_FALSE(ServerMovedFromCapturedBase(false, "", "Done"));
    CHECK_FALSE(ServerMovedFromCapturedBase(false, "In Progress", "Done"));
    // hasBase=true → a captured BLANK base is a real reference: blank→non-blank IS a move.
    CHECK(ServerMovedFromCapturedBase(true, "", "Done"));
    CHECK(ServerMovedFromCapturedBase(true, "In Progress", "Done"));
    // hasBase=true, unchanged (incl. blank==blank after trim) → not a move.
    CHECK_FALSE(ServerMovedFromCapturedBase(true, "Done", "Done"));
    CHECK_FALSE(ServerMovedFromCapturedBase(true, "", ""));
    CHECK_FALSE(ServerMovedFromCapturedBase(true, "  ", "")); // both trim to empty
}

TEST_CASE("TrimWhitespace — strips leading + trailing ASCII whitespace") {
    CHECK(TrimWhitespace("  hi  ") == "hi");
    CHECK(TrimWhitespace("\t\nx\r\n") == "x");
    CHECK(TrimWhitespace("no-trim") == "no-trim");
    CHECK(TrimWhitespace("   ").empty());
    CHECK(TrimWhitespace("").empty());
}

TEST_CASE("SameFieldValue — a date-time is compared as an instant, other text as written") {
    using OfflineFieldConflictPolicy::SameFieldValue;
    CHECK(SameFieldValue("2026-01-05T10:00:00.000+0100", "2026-01-05T09:00:00.000Z"));
    CHECK_FALSE(SameFieldValue("2026-01-05T10:00:00.000+0100", "2026-01-05T10:00:00.000Z"));
    CHECK(SameFieldValue(" Done ", "Done"));
    CHECK_FALSE(SameFieldValue("Done", "done"));
    CHECK_FALSE(SameFieldValue("2026-01-05", "2026-01-06"));
    // The replay check compares the same way: a stamp the tracker returns in another zone is not a move.
    CHECK_FALSE(OfflineFieldConflictPolicy::ServerMovedFromCapturedBase(true, "2026-01-05T10:00:00.000+0100",
                                                                        "2026-01-05T09:00:00.000Z"));
}

TEST_CASE("OfflineFieldConflictPolicy: a recorded mine is trusted only when it is the queued value") {
    using OfflineFieldConflictPolicy::RecordedMineIsQueuedValue;
    CHECK(RecordedMineIsQueuedValue(true, true, true, "a", "a")); // the context says so
    CHECK_FALSE(RecordedMineIsQueuedValue(true, false, true, "a", ""));
    CHECK(RecordedMineIsQueuedValue(false, false, true, "a", "b"));       // an older context: a value that was read
    CHECK_FALSE(RecordedMineIsQueuedValue(false, false, true, "a", "a")); // the pre-edit value stood in for it
    CHECK(RecordedMineIsQueuedValue(false, false, false, "", "5"));
}

TEST_CASE("OfflineFieldConflictPolicy: each part of a queued edit changes its key") {
    using OfflineFieldConflictPolicy::QueuedEditKey;
    const std::string key = QueuedEditKey("site", "A-1", "summary", "{}");
    CHECK(key == QueuedEditKey("site", "A-1", "summary", "{}"));
    CHECK(key != QueuedEditKey("other", "A-1", "summary", "{}"));
    CHECK(key != QueuedEditKey("site", "A-2", "summary", "{}"));
    CHECK(key != QueuedEditKey("site", "A-1", "labels", "{}"));
    CHECK(key != QueuedEditKey("site", "A-1", "summary", "[]"));
}

TEST_CASE("OfflineFieldConflictPolicy: a kept resolution returns only to the edit it was typed for") {
    using OfflineFieldConflictPolicy::KeptResolutionBase;
    using OfflineFieldConflictPolicy::KeptResolutionBelongs;
    const std::string kept = KeptResolutionBase("one", "");
    CHECK(KeptResolutionBelongs(kept, "one", "", ""));
    CHECK_FALSE(KeptResolutionBelongs(kept, "two", "", "")); // another edit that also opens empty
    CHECK_FALSE(KeptResolutionBelongs(KeptResolutionBase("one", "a"), "two", "a", ""));
    CHECK_FALSE(KeptResolutionBelongs(KeptResolutionBase("one", "a"), "one", "b", "")); // a side changed

    // Kept by an older build: the base is what the field opened with, and nothing more.
    CHECK(KeptResolutionBelongs("a", "one", "a", ""));
    CHECK(KeptResolutionBelongs("a", "one", "", "a"));
    CHECK_FALSE(KeptResolutionBelongs("b", "one", "", "a"));
    CHECK_FALSE(KeptResolutionBelongs("", "one", "", ""));
}
