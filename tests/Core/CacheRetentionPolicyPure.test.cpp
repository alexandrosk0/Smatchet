// CacheRetentionPolicyPure — which cached namespaces the retention sweep ages out (cache-hardening RP-5): the 90-day
// edge, the first-seen stamp, a stamp from a clock that went backwards, the queue hold, and when the sweep is due.

#include <doctest/doctest.h>

#include "Persistence/CacheRetentionPolicyPure.h"

using namespace smatchet::persistence;

namespace {

constexpr std::int64_t kNow = 1800000000;

CacheNamespaceStat Seen(std::int64_t lastSeenAgoSec, bool queued = false) {
    CacheNamespaceStat s;
    s.BackendKey = "Jira@old.example#abc";
    s.Seen = true;
    s.LastSeenAtSec = kNow - lastSeenAgoSec;
    s.HasQueuedRows = queued;
    return s;
}

} // namespace

TEST_CASE("DecideCacheRetention: the constants are the agreed 90 days and 24 hours") {
    CHECK(kCacheNamespaceMaxAgeSec == 90 * 24 * 3600);
    CHECK(kRetentionSweepIntervalSec == 24 * 3600);
}

TEST_CASE("DecideCacheRetention: a namespace is purged only once it is MORE than 90 days unused") {
    CHECK_FALSE(DecideCacheRetention(Seen(kCacheNamespaceMaxAgeSec - 1), false, kNow).Purge);
    CHECK_FALSE(DecideCacheRetention(Seen(kCacheNamespaceMaxAgeSec), false, kNow).Purge); // exactly 90 d stays
    CHECK(DecideCacheRetention(Seen(kCacheNamespaceMaxAgeSec + 1), false, kNow).Purge);
    CHECK_FALSE(DecideCacheRetention(Seen(kCacheNamespaceMaxAgeSec + 1), false, kNow).StampNow);
}

TEST_CASE("DecideCacheRetention: a key the configuration reaches is stamped and never purged, however old") {
    const CacheRetentionDecision d = DecideCacheRetention(Seen(10 * kCacheNamespaceMaxAgeSec), true, kNow);
    CHECK(d.StampNow);
    CHECK_FALSE(d.Purge);
}

TEST_CASE("DecideCacheRetention: a namespace the sweep never saw starts its clock now and is not purged") {
    CacheNamespaceStat s;
    s.BackendKey = "Plane@x/y";
    const CacheRetentionDecision d = DecideCacheRetention(s, false, kNow);
    CHECK(d.StampNow);
    CHECK_FALSE(d.Purge);
}

TEST_CASE("DecideCacheRetention: a stamp from the future (the clock went back) is stamped again, never trusted") {
    CHECK(DecideCacheRetention(Seen(-(kRetentionClockSkewSec + 1)), false, kNow).StampNow);
    CHECK_FALSE(DecideCacheRetention(Seen(-(kRetentionClockSkewSec + 1)), false, kNow).Purge);
    // Within the skew allowance it is simply a recent stamp.
    const CacheRetentionDecision near = DecideCacheRetention(Seen(-60), false, kNow);
    CHECK_FALSE(near.StampNow);
    CHECK_FALSE(near.Purge);
}

TEST_CASE("DecideCacheRetention: a queued offline write holds an old namespace") {
    const CacheRetentionDecision d = DecideCacheRetention(Seen(kCacheNamespaceMaxAgeSec + 1, true), false, kNow);
    CHECK_FALSE(d.Purge);
    CHECK_FALSE(d.StampNow);
}

TEST_CASE("DecideCacheRetention: the empty key is never touched") {
    CacheNamespaceStat s = Seen(10 * kCacheNamespaceMaxAgeSec);
    s.BackendKey.clear();
    const CacheRetentionDecision d = DecideCacheRetention(s, false, kNow);
    CHECK_FALSE(d.Purge);
    CHECK_FALSE(d.StampNow);
}

TEST_CASE("RetentionSweepDue: never run, an interval ago, and a stored time from the future") {
    CHECK(RetentionSweepDue(kNow, 0));
    CHECK_FALSE(RetentionSweepDue(kNow, kNow - 1));
    CHECK_FALSE(RetentionSweepDue(kNow, kNow - kRetentionSweepIntervalSec + 1));
    CHECK(RetentionSweepDue(kNow, kNow - kRetentionSweepIntervalSec));
    CHECK(RetentionSweepDue(kNow, kNow + kRetentionClockSkewSec + 1)); // the clock went back: sweep again
    CHECK_FALSE(RetentionSweepDue(kNow, kNow + 5));                    // small skew: not due
}
