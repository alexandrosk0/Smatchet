// The live copies of a setting outside `d.cfg`, kept in step when a command changes it. See the header.

#include "Ui/SmatchetLiveConfigKey.h"

#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Logger.h"
#include "SmatchetUiSession.h"
#include "TrackerSetupPure.h"

#include <cstddef>
#include <string>

namespace smatchet {
namespace ui {
namespace {

template <std::size_t N> void CopyToBuffer(char (&dst)[N], const std::string& text) {
    const std::size_t n = text.copy(dst, N - 1);
    dst[n] = '\0';
}

} // namespace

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
        CopyToBuffer(d.gitCommitReposBuf, d.cfg.GitCommitRepos);
    } else if (jsonKey == "production_group_keyword") {
        CopyToBuffer(d.productionGroupKeywordBuf, d.cfg.ProductionGroupKeyword);
    } else if (jsonKey == "user_activity_day_window") {
        d.userActivityDayWindow = d.cfg.UserActivityDayWindow;
    } else if (jsonKey == "max_user_changes") {
        d.maxUserChanges = d.cfg.MaxUserChanges;
    } else if (jsonKey == "vcs_feed_layout") {
        d.vcsFeedLayoutIndex = d.cfg.VcsFeedLayout == "separate" ? 1 : 0;
    } else if (jsonKey == "read_only_mode") {
        // The command told the write guards itself. Publishing it again could undo a newer command's choice.
        d.readOnlySeen = d.cfg.ReadOnlyMode;
        d.readOnlySeenValid = true;
    }
}

void PublishReadOnlyChange(UiDrawSession& d) {
    if (!d.cfgInitialized) {
        return;
    }
    const bool on = d.cfg.ReadOnlyMode;
    if (d.readOnlySeenValid && d.readOnlySeen != on) {
        ConfigManager::PublishReadOnlyMode(on);
    }
    d.readOnlySeen = on;
    d.readOnlySeenValid = true;
}

void NoteFirstConnection(UiDrawSession& d) {
    if (ConfigManager::ReadOnlyModeChosen()) {
        d.cfg.ReadOnlyModeFirstRun = false;
    }
    if (TrackerSetupPure::ApplyFirstConnection(d.cfg)) {
        LOG_INFO("Tracker setup works: the read-only mode of the first run is off");
        PublishReadOnlyChange(d);
    }
    config_save::EnqueueTrackerConfig(d.cfg);
}

} // namespace ui
} // namespace smatchet
