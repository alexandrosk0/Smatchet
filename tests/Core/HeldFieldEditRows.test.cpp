#include <doctest/doctest.h>

#include "FakeSyncCache.h"
#include "Sync/HeldFieldEditRows.h"

#include <memory>

using smatchet::sync::HeldFieldEditRows;

TEST_CASE("HeldFieldEditRows: a hold is on one row of one cache") {
    HeldFieldEditRows rows;
    const std::shared_ptr<ISyncCache> cache = std::make_shared<smatchet_tests::FakeSyncCache>();
    const std::shared_ptr<ISyncCache> other = std::make_shared<smatchet_tests::FakeSyncCache>();
    const std::int64_t ticket = rows.Hold(cache, 7);
    CHECK(ticket != 0);
    CHECK(rows.IsHeld(*cache, 7));
    CHECK_FALSE(rows.IsHeld(*cache, 8));
    CHECK_FALSE(rows.IsHeld(*other, 7)); // a recreated cache gives the same ids out again
    CHECK(rows.RowIn(*cache, ticket) == 7);
    CHECK(rows.RowIn(*other, ticket) == 0);
    rows.Release(ticket);
    CHECK_FALSE(rows.IsHeld(*cache, 7));
    CHECK(rows.RowIn(*cache, ticket) == 0);
}

TEST_CASE("HeldFieldEditRows: rows of the same id in two caches have a hold each") {
    HeldFieldEditRows rows;
    const std::shared_ptr<ISyncCache> cache = std::make_shared<smatchet_tests::FakeSyncCache>();
    const std::shared_ptr<ISyncCache> next = std::make_shared<smatchet_tests::FakeSyncCache>();
    const std::int64_t first = rows.Hold(cache, 7);
    const std::int64_t second = rows.Hold(next, 7);
    rows.Settle(first);
    CHECK(rows.SettledIn(*next).empty());
    CHECK(rows.IsHeld(*next, 7));
    CHECK(rows.IsHeld(*cache, 7)); // its own cache still exists, so its row still has to go
    CHECK(rows.SettledIn(*cache).size() == 1u);
    rows.Release(second);
    CHECK_FALSE(rows.IsHeld(*next, 7));
}

TEST_CASE("HeldFieldEditRows: a settled row stays held until it is released") {
    HeldFieldEditRows rows;
    const std::shared_ptr<ISyncCache> cache = std::make_shared<smatchet_tests::FakeSyncCache>();
    const std::int64_t ticket = rows.Hold(cache, 3);
    rows.Hold(cache, 4);
    CHECK(rows.SettledIn(*cache).empty());
    rows.Settle(ticket);
    const auto settled = rows.SettledIn(*cache);
    REQUIRE(settled.size() == 1u);
    CHECK(settled.front().Id == 3);
    CHECK(settled.front().Ticket == ticket);
    CHECK(rows.IsHeld(*cache, 3));
    rows.Release(ticket);
    CHECK(rows.SettledIn(*cache).empty());
    CHECK(rows.IsHeld(*cache, 4));
}

TEST_CASE("HeldFieldEditRows: a hold ends with its cache") {
    HeldFieldEditRows rows;
    std::shared_ptr<ISyncCache> cache = std::make_shared<smatchet_tests::FakeSyncCache>();
    rows.Hold(cache, 1);
    cache.reset();
    const std::shared_ptr<ISyncCache> next = std::make_shared<smatchet_tests::FakeSyncCache>();
    CHECK_FALSE(rows.IsHeld(*next, 1));
}
