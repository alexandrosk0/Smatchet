// Limit on wrong MCP tokens per remote address (McpAuthFailureLimitPure.h). No sockets, no clock.

#include "doctest_smatchet.h"

#include "McpAuthFailureLimitPure.h"

#include <string>

using Limiter = smatchet::mcp::pure::McpAuthFailureLimiter;

namespace {

void Fail(Limiter& limiter, const std::string& address, int times, long long nowMs) {
    for (int i = 0; i < times; ++i) {
        limiter.RecordFailure(address, nowMs);
    }
}

} // namespace

TEST_CASE("McpAuthFailureLimiter allows a few wrong tokens, then makes the address wait") {
    Limiter limiter;
    CHECK_EQ(limiter.BlockedForMs("10.0.0.5", 1000), 0);
    Fail(limiter, "10.0.0.5", smatchet::mcp::pure::kAuthFailureBurst - 1, 1000);
    CHECK_EQ(limiter.BlockedForMs("10.0.0.5", 1000), 0);
    Fail(limiter, "10.0.0.5", 1, 1000);
    CHECK_EQ(limiter.BlockedForMs("10.0.0.5", 1000), smatchet::mcp::pure::kAuthFailureForgetOneMs);
    CHECK_EQ(limiter.BlockedForMs("10.0.0.6", 1000), 0); // another address is not affected
}

TEST_CASE("McpAuthFailureLimiter gives one more try per interval and forgets everything in time") {
    Limiter limiter;
    Fail(limiter, "a", smatchet::mcp::pure::kAuthFailureBurst, 0);
    const long long next = smatchet::mcp::pure::kAuthFailureForgetOneMs;
    CHECK_EQ(limiter.BlockedForMs("a", next - 1), 1);
    CHECK_EQ(limiter.BlockedForMs("a", next), 0);
    Fail(limiter, "a", 1, next); // the one try, wrong again
    CHECK_EQ(limiter.BlockedForMs("a", next), smatchet::mcp::pure::kAuthFailureForgetOneMs);
    const long long later =
        next + smatchet::mcp::pure::kAuthFailureBurst * smatchet::mcp::pure::kAuthFailureForgetOneMs;
    Fail(limiter, "a", smatchet::mcp::pure::kAuthFailureBurst - 1, later);
    CHECK_EQ(limiter.BlockedForMs("a", later), 0);
}

TEST_CASE("McpAuthFailureLimiter never blocks for longer than one burst takes to forget") {
    Limiter limiter;
    Fail(limiter, "a", 1000, 0);
    CHECK_EQ(limiter.BlockedForMs("a", 0), smatchet::mcp::pure::kAuthFailureForgetOneMs);
}

TEST_CASE("McpAuthFailureLimiter bounds its memory and still counts addresses beyond the cap") {
    Limiter limiter;
    for (std::size_t i = 0; i < smatchet::mcp::pure::kAuthFailureMaxAddresses + 50; ++i) {
        limiter.RecordFailure("10.0." + std::to_string(i / 256) + "." + std::to_string(i % 256), 0);
    }
    CHECK_LE(limiter.TrackedAddresses(), smatchet::mcp::pure::kAuthFailureMaxAddresses + 1);
    CHECK_GT(limiter.BlockedForMs("192.168.1.1", 0), 0); // the shared slot is over the limit
    CHECK_EQ(limiter.BlockedForMs("10.0.0.1", 0), 0);    // an address with its own slot is not
    limiter.RecordFailure("192.168.1.1",
                          10 * smatchet::mcp::pure::kAuthFailureBurst * smatchet::mcp::pure::kAuthFailureForgetOneMs);
    CHECK_EQ(limiter.TrackedAddresses(), 1u); // cleared addresses were dropped
}
