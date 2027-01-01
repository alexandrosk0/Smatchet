#ifndef SMATCHET_CONFIG_FILE_WAIT_H
#define SMATCHET_CONFIG_FILE_WAIT_H

#include <chrono>

namespace smatchet {
namespace config_file_wait {

/// While one is alive, the writes of settings, views and panes files on this thread wait for another instance's lock
/// until `deadline` at most, all of them together, instead of each for its own time. Once it has passed they still try
/// once each. The save worker uses it, so that five files another instance holds do not cost five waits.
class ScopedDeadline {
  public:
    explicit ScopedDeadline(std::chrono::steady_clock::time_point deadline);
    ~ScopedDeadline();
    ScopedDeadline(const ScopedDeadline&) = delete;
    ScopedDeadline& operator=(const ScopedDeadline&) = delete;

  private:
    std::chrono::steady_clock::time_point deadline_;
    const std::chrono::steady_clock::time_point* outer_;
};

/// Until when a write that starts now may wait: the deadline above, else 100 ms on the UI thread and 2 s elsewhere.
std::chrono::steady_clock::time_point WriteDeadline();

} // namespace config_file_wait
} // namespace smatchet

#endif // SMATCHET_CONFIG_FILE_WAIT_H
