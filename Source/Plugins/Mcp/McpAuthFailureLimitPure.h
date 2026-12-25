#ifndef SMATCHET_PLUGINS_MCP_MCP_AUTH_FAILURE_LIMIT_PURE_H
#define SMATCHET_PLUGINS_MCP_MCP_AUTH_FAILURE_LIMIT_PURE_H

// Pure limit on wrong MCP tokens, so a token cannot be found by trying many. No httplib and no clock:
// the caller owns the mutex and passes a monotonic `nowMs`.

#include <cstddef>
#include <iterator>
#include <map>
#include <string>

namespace smatchet {
namespace mcp {
namespace pure {

// At namespace scope: a C++14 class constant needs a definition elsewhere once a reference binds to it.
constexpr int kAuthFailureBurst = 10;
constexpr long long kAuthFailureForgetOneMs = 6000;
constexpr std::size_t kAuthFailureMaxAddresses = 256;

/// Counts wrong tokens per remote address. An address may be wrong kAuthFailureBurst times at once and then
/// once per kAuthFailureForgetOneMs.
class McpAuthFailureLimiter {
  public:
    /// Milliseconds until `address` may try again, 0 when it may now.
    long long BlockedForMs(const std::string& address, long long nowMs) const {
        const auto it = clearAtMs_.find(SlotFor(address));
        const long long blockedUntil =
            it == clearAtMs_.end() ? nowMs : it->second - (kAuthFailureBurst - 1) * kAuthFailureForgetOneMs;
        return blockedUntil > nowMs ? blockedUntil - nowMs : 0;
    }

    /// Records one wrong token from `address`.
    void RecordFailure(const std::string& address, long long nowMs) {
        if (clearAtMs_.size() >= kAuthFailureMaxAddresses) {
            DropCleared(nowMs);
        }
        long long& clearAt = clearAtMs_[SlotFor(address)];
        if (clearAt < nowMs) {
            clearAt = nowMs;
        }
        // Requests that passed the check together may overshoot; the wait never exceeds one full burst.
        const long long longest = nowMs + kAuthFailureBurst * kAuthFailureForgetOneMs;
        clearAt = clearAt + kAuthFailureForgetOneMs < longest ? clearAt + kAuthFailureForgetOneMs : longest;
    }

    std::size_t TrackedAddresses() const { return clearAtMs_.size(); }

  private:
    /// Addresses beyond the cap share one slot, so memory stays bounded and none goes uncounted.
    std::string SlotFor(const std::string& address) const {
        const bool own = clearAtMs_.size() < kAuthFailureMaxAddresses || clearAtMs_.count(address) != 0;
        return own ? address : std::string("(others)");
    }

    void DropCleared(long long nowMs) {
        for (auto it = clearAtMs_.begin(); it != clearAtMs_.end();) {
            it = it->second <= nowMs ? clearAtMs_.erase(it) : std::next(it);
        }
    }

    std::map<std::string, long long> clearAtMs_; ///< when all failures of that address are forgotten
};

} // namespace pure
} // namespace mcp
} // namespace smatchet

#endif // SMATCHET_PLUGINS_MCP_MCP_AUTH_FAILURE_LIMIT_PURE_H
