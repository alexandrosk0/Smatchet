// The sums and strides scenarios build from their arguments (Commands/Scenarios/ScenarioFrameMathPure.h).

#include <doctest/doctest.h>

#include "Commands/Scenarios/ScenarioFrameMathPure.h"

#include <limits>

using smatchet::cmd::SaturatingAdd;
using smatchet::cmd::StrideForRatio;

TEST_CASE("SaturatingAdd: adds, and stops at both ends of int") {
    const int most = (std::numeric_limits<int>::max)();
    const int least = (std::numeric_limits<int>::min)();
    CHECK(SaturatingAdd(6, 6) == 12);
    CHECK(SaturatingAdd(8, -3) == 5);
    CHECK(SaturatingAdd(most, 0) == most);
    CHECK(SaturatingAdd(most - 1, 1) == most);
    CHECK(SaturatingAdd(most, 1) == most);
    CHECK(SaturatingAdd(most, most) == most);
    CHECK(SaturatingAdd(least + 1, -1) == least);
    CHECK(SaturatingAdd(least, -1) == least);
    CHECK(SaturatingAdd(least, least) == least);
    CHECK(SaturatingAdd(least, most) == -1);
}

TEST_CASE("StrideForRatio: one row in every 1/ratio, and none for a ratio that marks none") {
    const int most = (std::numeric_limits<int>::max)();
    CHECK(StrideForRatio(50, 0.04f) == static_cast<int>(1.0f / 0.04f)); // the scenario's defaults
    CHECK(StrideForRatio(50, 1.0f) == 1);
    CHECK(StrideForRatio(50, 7.0f) == 1);
    CHECK(StrideForRatio(50, 0.0f) == 50);
    CHECK(StrideForRatio(50, -1.0f) == 50);
    CHECK(StrideForRatio(50, std::numeric_limits<float>::quiet_NaN()) == 50);
    CHECK(StrideForRatio(50, 1.0e-30f) == 50);
    CHECK(StrideForRatio(50, std::numeric_limits<float>::denorm_min()) == 50);
    CHECK(StrideForRatio(most, 0.0f) == most);
    CHECK(StrideForRatio(0, 0.0f) == 1);
}
