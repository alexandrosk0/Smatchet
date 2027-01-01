#include <doctest/doctest.h>

#include "Ui/KeptEditRows.h"

#include <cstdint>
#include <memory>
#include <vector>

using smatchet::grid::commit::KeptEditRows;

TEST_CASE("KeptEditRows: an edit's row is written once and removed when it settles") {
    KeptEditRows rows(2);
    std::int64_t next = 10;
    std::vector<std::int64_t> removed;
    const auto write = [&]() { return next++; };
    const auto remove = [&](std::int64_t id) { removed.push_back(id); };

    CHECK(rows.Keep(0, write));
    CHECK(rows.Keep(0, write)); // a second save before the edit has its result
    CHECK(next == 11);
    rows.Settle(0, remove);
    CHECK(removed == std::vector<std::int64_t>{10});
    rows.Settle(0, remove);
    CHECK(removed.size() == 1u);
}

TEST_CASE("KeptEditRows: no row is written for an edit that has its result") {
    KeptEditRows rows(1);
    int writes = 0;
    rows.Settle(0, [](std::int64_t) {});
    CHECK(rows.Keep(0, [&]() {
        ++writes;
        return std::int64_t{1};
    }));
    CHECK(writes == 0);
}

TEST_CASE("KeptEditRows: the rows of an earlier save go with the ones that take their place") {
    const std::shared_ptr<KeptEditRows> earlier = std::make_shared<KeptEditRows>(1);
    KeptEditRows rows(1);
    REQUIRE(earlier->Keep(0, []() { return std::int64_t{3}; }));
    rows.Replace(earlier);
    REQUIRE(rows.Keep(0, []() { return std::int64_t{4}; }));
    std::vector<std::int64_t> removed;
    rows.SettleAll([&](std::int64_t id) { removed.push_back(id); });
    CHECK(removed == std::vector<std::int64_t>{3, 4});
}

TEST_CASE("KeptEditRows: a row that could not be written is not safe, and is tried again") {
    KeptEditRows rows(1);
    CHECK_FALSE(rows.Keep(0, []() { return std::int64_t{0}; }));
    CHECK(rows.Keep(0, []() { return std::int64_t{5}; }));
    std::vector<std::int64_t> removed;
    rows.SettleAll([&](std::int64_t id) { removed.push_back(id); });
    CHECK(removed == std::vector<std::int64_t>{5});
}
