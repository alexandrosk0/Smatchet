#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace smatchet {

/// What the MCP server has done, for the MCP window and debug.mcp_status: the newest activity lines, and how many
/// requests clients have sent and when the last one came. Any thread may make any call. The request questions are
/// asked every frame and take no lock.
class McpActivityLog {
  public:
    McpActivityLog() = default;
    McpActivityLog(const McpActivityLog&) = delete;
    McpActivityLog& operator=(const McpActivityLog&) = delete;

    /// Adds `line` with the local time of day in front, then drops the oldest lines above `maxLines`.
    void Append(const std::string& line, std::size_t maxLines);
    /// The kept lines, oldest first.
    std::vector<std::string> Lines() const;

    /// A client request passed the auth gate.
    void NoteClientRequest() {
        clientRequests_.fetch_add(1, std::memory_order_relaxed);
        const std::chrono::nanoseconds now = std::chrono::steady_clock::now().time_since_epoch();
        lastClientRequestNs_.store(static_cast<std::uint64_t>(now.count()), std::memory_order_release);
    }
    std::uint64_t ClientRequestCount() const { return clientRequests_.load(std::memory_order_acquire); }
    /// False, leaving `out` as it is, before the first request or when `out` is null.
    bool TryGetLastClientRequest(std::chrono::steady_clock::time_point* out) const {
        const std::uint64_t ns = lastClientRequestNs_.load(std::memory_order_acquire);
        if (ns == 0 || out == nullptr) {
            return false;
        }
        *out = std::chrono::steady_clock::time_point(
            std::chrono::nanoseconds(static_cast<std::chrono::nanoseconds::rep>(ns)));
        return true;
    }

  private:
    mutable std::mutex linesMutex_; ///< guards lines_
    std::deque<std::string> lines_;
    std::atomic<std::uint64_t> clientRequests_{0};
    std::atomic<std::uint64_t> lastClientRequestNs_{0}; ///< steady_clock time since its epoch; 0 = none yet
};

} // namespace smatchet
