#include "Diagnostics/McpActivityLog.h"

#include <ctime>

namespace smatchet {

namespace {

/// `line` with "HH:MM:SS " in front, or as it is when the local time cannot be told.
std::string WithTimeOfDay(const std::string& line) {
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &now) != 0) {
        return line;
    }
#else
    if (localtime_r(&now, &local) == nullptr) {
        return line;
    }
#endif
    char timeOfDay[32];
    if (std::strftime(timeOfDay, sizeof(timeOfDay), "%H:%M:%S", &local) == 0) {
        return line;
    }
    return std::string(timeOfDay) + " " + line;
}

} // namespace

void McpActivityLog::Append(const std::string& line, std::size_t maxLines) {
    std::lock_guard<std::mutex> lock(linesMutex_); // held while the time is read, so the lines stay in time order
    lines_.push_back(WithTimeOfDay(line));
    while (lines_.size() > maxLines) {
        lines_.pop_front();
    }
}

std::vector<std::string> McpActivityLog::Lines() const {
    std::lock_guard<std::mutex> lock(linesMutex_);
    return std::vector<std::string>(lines_.begin(), lines_.end());
}

} // namespace smatchet
