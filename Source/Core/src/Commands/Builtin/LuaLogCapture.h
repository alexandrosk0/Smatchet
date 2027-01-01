#pragma once

#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace cmd {

// What debug.lua_log_test's sinks collect. A sink cannot be unregistered and runs on the UI thread and on the
// automation worker, so the lines are guarded and collected only while the command runs (#3099).
class LuaLogCapture {
  public:
    void Log(const std::string& line) { Append(log_, line); }
    void Error(const std::string& line) { Append(errors_, line); }
    /// End the capture and hand out the lines; a later line is dropped.
    void Finish(std::vector<std::string>& outLog, std::vector<std::string>& outErrors) {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
        outLog = std::move(log_);
        outErrors = std::move(errors_);
        log_.clear();
        errors_.clear();
    }

  private:
    void Append(std::vector<std::string>& lines, const std::string& line) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (active_) {
            lines.push_back(line);
        }
    }

    std::mutex mutex_;
    bool active_ = true;
    std::vector<std::string> log_;
    std::vector<std::string> errors_;
};

} // namespace cmd
} // namespace smatchet
