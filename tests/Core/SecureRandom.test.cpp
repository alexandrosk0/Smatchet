// SecureRandomHex: length, alphabet, and no repeat.

#include "doctest_smatchet.h"

#include "SecureRandom.h"

#include <set>
#include <string>

TEST_CASE("SecureRandomHex returns two lowercase hex characters per byte") {
    CHECK(smatchet::SecureRandomHex(0).empty());
    CHECK_EQ(smatchet::SecureRandomHex(5).size(), 10u);
    const std::string token = smatchet::SecureRandomHex(32);
    CHECK_EQ(token.size(), 64u);
    CHECK_EQ(token.find_first_not_of("0123456789abcdef"), std::string::npos);
}

TEST_CASE("SecureRandomHex does not repeat itself") {
    std::set<std::string> seen;
    for (int i = 0; i < 1000; ++i) {
        seen.insert(smatchet::SecureRandomHex(16));
    }
    CHECK_EQ(seen.size(), 1000u);
}
