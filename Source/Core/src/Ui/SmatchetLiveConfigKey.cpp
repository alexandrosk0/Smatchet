// The live copies of a setting outside `d.cfg`, kept in step when a command changes it. See the header.

#include "Ui/SmatchetLiveConfigKey.h"

#include "Logger.h"
#include "SmatchetUiSession.h"

#include <string>

namespace smatchet {
namespace ui {

void SyncSessionWithConfigKey(UiDrawSession& d, const std::string& jsonKey) {
    if (jsonKey == "show_performance_window") {
        d.showPerformance = d.cfg.ShowPerformanceWindow;
    } else if (jsonKey == "show_log_window") {
        d.showLogWindow = d.cfg.ShowLogWindow;
    } else if (jsonKey == "log_min_level") {
        Logger::Instance().SetMinLevel(Logger::ParseLogLevelString(d.cfg.LogMinLevel, LogLevel::Info));
    } else if (jsonKey == "log_tracker_http_bodies") {
        Logger::Instance().SetLogTrackerHttpBodies(d.cfg.LogTrackerHttpBodies);
    } else if (jsonKey == "git_commit_repos") {
        d.gitCommitReposText = d.cfg.GitCommitRepos;
    } else if (jsonKey == "production_group_keyword") {
        d.productionGroupKeywordText = d.cfg.ProductionGroupKeyword;
    } else if (jsonKey == "user_activity_day_window") {
        d.userActivityDayWindow = d.cfg.UserActivityDayWindow;
    } else if (jsonKey == "max_user_changes") {
        d.maxUserChanges = d.cfg.MaxUserChanges;
    } else if (jsonKey == "vcs_feed_layout") {
        d.vcsFeedLayoutIndex = d.cfg.VcsFeedLayout == "separate" ? 1 : 0;
    }
}

} // namespace ui
} // namespace smatchet
