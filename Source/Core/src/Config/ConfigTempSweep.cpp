#include "ConfigTempSweep.h"

#include "ConfigManager.h"
#include "FileIo.h"
#include "FileTimeSeconds.h"
#include "Logger.h"
#include "UiThreadAffinity.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <exception>
#include <system_error>

namespace smatchet {
namespace config_temp_sweep {
namespace {

namespace fs = ghc::filesystem;

std::string JoinNames(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) {
        if (!out.empty()) {
            out += ", ";
        }
        out += name;
    }
    return out;
}

// One level of `folder`. A symlink is reported as not a regular file (symlink_status never follows it), so it
// can never be selected; an entry whose type or time cannot be read is skipped or treated as fresh.
std::vector<FolderEntry> ListFolder(const fs::path& folder, std::int64_t nowEpochSec) {
    std::vector<FolderEntry> entries;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code statusEc;
        const fs::file_status status = it->symlink_status(statusEc);
        FolderEntry entry;
        entry.Name = it->path().filename().string();
        entry.IsRegularFile = !statusEc && fs::is_regular_file(status);
        entry.LastModifiedEpochSec = nowEpochSec;
        if (entry.IsRegularFile) {
            std::error_code timeEc;
            const fs::file_time_type written = it->last_write_time(timeEc);
            if (!timeEc) {
                entry.LastModifiedEpochSec = smatchet::filetime::ToEpochSeconds(written);
            }
        }
        entries.push_back(std::move(entry));
    }
    if (ec) {
        LOG_TRACE("cache.configtemp: listing stopped early: %s", ec.message().c_str());
    }
    return entries;
}

} // namespace

const std::vector<std::string>& KnownConfigFileNames() {
    // Every AtomicWriteTextFile target in the config folder: ConfigManager::GetConfigPath, GetViewsPath and
    // GetPanesPath, DraftStore::DefaultPath and FieldCatalogCachePath (Tracker/FieldCatalogCache.cpp).
    static const std::vector<std::string> names = {
        "smatchet_config.json",
        "smatchet_views.json",
        "smatchet_panes.json",
        "smatchet_drafts.json",
        "smatchet_field_catalog_cache.json",
    };
    return names;
}

std::vector<std::string> SelectOrphanTemps(const std::vector<FolderEntry>& entries,
                                           const std::vector<std::string>& knownNames, std::int64_t nowEpochSec,
                                           std::int64_t graceSeconds) {
    std::vector<std::string> orphans;
    for (const FolderEntry& entry : entries) {
        if (!entry.IsRegularFile) {
            continue; // a symlink, a directory or anything else is never ours to delete
        }
        if (nowEpochSec - entry.LastModifiedEpochSec < graceSeconds) {
            continue; // possibly another instance's write in progress
        }
        const bool isTemp = std::any_of(knownNames.begin(), knownNames.end(), [&entry](const std::string& base) {
            return smatchet::fileio::IsTempSiblingOf(entry.Name, base);
        });
        if (isTemp) {
            orphans.push_back(entry.Name);
        }
    }
    std::sort(orphans.begin(), orphans.end());
    return orphans;
}

std::size_t SweepFolder(const std::string& folder, const std::vector<std::string>& knownNames, std::int64_t nowEpochSec,
                        std::int64_t graceSeconds) {
    std::size_t removed = 0;
    try {
        const fs::path root = fs::u8path(folder);
        std::error_code ec;
        if (folder.empty() || !fs::is_directory(root, ec)) {
            LOG_TRACE("cache.configtemp: skipped: no config folder");
            return 0;
        }
        const std::vector<FolderEntry> entries = ListFolder(root, nowEpochSec);
        const std::vector<std::string> orphans = SelectOrphanTemps(entries, knownNames, nowEpochSec, graceSeconds);
        std::vector<std::string> removedNames;
        for (const std::string& name : orphans) {
            std::error_code rmEc;
            // remove() unlinks the name itself; were it swapped for a symlink since the listing, only the link goes.
            if (fs::remove(root / fs::u8path(name), rmEc) && !rmEc) {
                ++removed;
                removedNames.push_back(name);
            } else if (rmEc) {
                LOG_WARN("ConfigTempSweep: could not delete orphaned temp '%s': %s", name.c_str(),
                         rmEc.message().c_str());
            }
        }
        if (Logger::Instance().ShouldLog(LogLevel::Trace)) {
            LOG_TRACE("cache.configtemp: scanned %zu entr(ies), %zu orphaned temp(s), %zu removed (grace %llds)%s%s",
                      entries.size(), orphans.size(), removed, static_cast<long long>(graceSeconds),
                      removedNames.empty() ? "" : ": ", JoinNames(removedNames).c_str());
        }
    } catch (const std::exception& ex) {
        LOG_WARN("ConfigTempSweep: sweep of the config folder failed: %s", ex.what());
    }
    return removed;
}

std::size_t SweepConfigFolder() {
    UiThreadAffinity::WarnIfOnUiThread("config_temp_sweep::SweepConfigFolder");
    const std::string folder = ConfigManager::GetUserDataDirectory();
    if (folder.empty()) {
        LOG_TRACE("cache.configtemp: skipped: no user-data directory");
        return 0;
    }
    const std::int64_t now = smatchet::filetime::NowEpochSeconds<ghc::filesystem::file_time_type::clock>();
    return SweepFolder(folder, KnownConfigFileNames(), now, kDefaultGraceSeconds);
}

} // namespace config_temp_sweep
} // namespace smatchet
