#include <doctest/doctest.h>

#include "Sync/CacheRecreateReportPure.h"

#include <string>

using namespace smatchet::sync;

TEST_CASE("CacheRecreateStartRefusal: names why a recreate cannot start, and is empty when it can") {
    CHECK(CacheRecreateStartRefusal(false, false, false).empty());
    CHECK(CacheRecreateStartRefusal(true, false, false) == "Local cache database path is not set.");
    CHECK(CacheRecreateStartRefusal(false, true, false) == "Application is shutting down.");
    CHECK(CacheRecreateStartRefusal(false, false, true) == "The local cache is already being recreated.");
    CHECK(CacheRecreateStartRefusal(false, false, false, true).find("not open on its database file") !=
          std::string::npos);
    CHECK(CacheRecreateStartRefusal(false, false, false, false, false, true).find("older location") !=
          std::string::npos);
    // A missing path is reported before the others: it can never be fixed by waiting.
    CHECK(CacheRecreateStartRefusal(true, true, true) == "Local cache database path is not set.");
}

TEST_CASE("DescribeCacheRecreateOutcome: success is silent, a failure says whether the cache was wiped") {
    CacheRecreateOutcome ok;
    ok.Ok = true;
    ok.Wiped = true;
    CHECK(DescribeCacheRecreateOutcome(ok).empty());

    CacheRecreateOutcome untouched;
    untouched.Error = "Could not inspect cache.db: denied";
    const std::string notWiped = DescribeCacheRecreateOutcome(untouched);
    CHECK(notWiped.find("was not recreated") != std::string::npos);
    CHECK(notWiped.find("denied") != std::string::npos);

    CacheRecreateOutcome gone;
    gone.Wiped = true;
    gone.Error = "Failed to open new database: disk full";
    const std::string wiped = DescribeCacheRecreateOutcome(gone);
    CHECK(wiped.find("was wiped") != std::string::npos);
    CHECK(wiped.find("disk full") != std::string::npos);
    CHECK(wiped.find("was not recreated") == std::string::npos);
}

TEST_CASE("CacheRepairStartRefusal: every recreate refusal applies, and a cache with no reported damage is refused") {
    CHECK(CacheRepairStartRefusal(false, false, false, false, false, false, true).empty());
    CHECK(CacheRepairStartRefusal(false, false, false, false, false, false, false).find("nothing to repair") !=
          std::string::npos);
    // The recreate's refusals win: a session-only cache and a borrowed older file cannot be repaired either.
    CHECK(
        CacheRepairStartRefusal(false, false, false, true, false, false, true).find("not open on its database file") !=
        std::string::npos);
    CHECK(CacheRepairStartRefusal(false, false, false, false, false, true, true).find("older location") !=
          std::string::npos);
    CHECK(CacheRepairStartRefusal(false, false, false, false, true, false, true).find("still opening") !=
          std::string::npos);
    CHECK(CacheRepairStartRefusal(false, false, true, false, false, false, true).find("already being recreated") !=
          std::string::npos);
    CHECK(CacheRepairStartRefusal(true, false, false, false, false, false, false) ==
          "Local cache database path is not set.");
}

TEST_CASE("Repair outcome wording: success counts the carried-over rows and names the tables that came across partly") {
    CacheRecreateOutcome repaired;
    repaired.Ok = true;
    repaired.Repaired = true;
    repaired.RecoveredRows = 3;
    CHECK(DescribeCacheRecreateOutcome(repaired).empty());
    const std::string whole = DescribeCacheRepairSuccess(repaired);
    CHECK(whole.find("3 queued item(s)") != std::string::npos);
    CHECK(whole.find("Could not read") == std::string::npos);

    repaired.IncompleteTables.push_back("pending_creates");
    repaired.IncompleteTables.push_back("pending_actions");
    const std::string partial = DescribeCacheRepairSuccess(repaired);
    CHECK(partial.find("pending_creates, pending_actions") != std::string::npos);
}

TEST_CASE("Repair outcome wording: a failure says whether the damaged file was already moved aside") {
    CacheRecreateOutcome notMoved;
    notMoved.Repaired = true;
    notMoved.Error = "The local cache is still in use by a background task.";
    const std::string before = DescribeCacheRecreateOutcome(notMoved);
    CHECK(before.find("was not repaired") != std::string::npos);
    CHECK(before.find("still in use") != std::string::npos);

    CacheRecreateOutcome moved = notMoved;
    moved.Wiped = true;
    moved.Error = "disk full";
    const std::string after = DescribeCacheRecreateOutcome(moved);
    CHECK(after.find("moved aside") != std::string::npos);
    CHECK(after.find("disk full") != std::string::npos);
    CHECK(after.find("was wiped") == std::string::npos); // a repair never deletes the file

    // A recreate outcome keeps its own wording.
    CacheRecreateOutcome recreate;
    recreate.Wiped = true;
    recreate.Error = "x";
    CHECK(DescribeCacheRecreateOutcome(recreate).find("was wiped") != std::string::npos);
}
