#pragma once

// ConfigTempSweep — removes the temp files a crash leaves in the config folder.
//
// ConfigManager::AtomicWriteTextFile (through fileio::WriteFileAtomically) writes each config file through a
// unique `<name>.part-<pid>-<n>` sibling, created owner-only, then renames it into place. A crash between the
// write and the rename leaves that sibling behind: a copy of the config content, which can hold secrets. The
// sweep deletes such a file only when it sits directly in the folder (no recursion) as a regular file (never a
// symlink or a directory), its name is exactly a temp sibling (fileio::IsTempSiblingOf) of one of
// KnownConfigFileNames(), and it was last written at least `graceSeconds` ago, so another instance's write in
// progress is never touched. Anything else in the folder is never deleted.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {
namespace config_temp_sweep {

/// How old a temp must be before the sweep deletes it. A live atomic write finishes in milliseconds.
constexpr std::int64_t kDefaultGraceSeconds = 10 * 60;

/// The file names the app writes into the config folder (ConfigManager::GetUserDataDirectory()) through
/// AtomicWriteTextFile: the config, views, panes, drafts and field catalog cache files.
const std::vector<std::string>& KnownConfigFileNames();

/// One entry of the config folder, as the sweep sees it.
struct FolderEntry {
    std::string Name;
    std::int64_t LastModifiedEpochSec = 0;
    bool IsRegularFile = false; ///< false for a symlink (never followed), a directory or anything else
};

/// The names in `entries` to delete under the rules above, sorted. Pure.
std::vector<std::string> SelectOrphanTemps(const std::vector<FolderEntry>& entries,
                                           const std::vector<std::string>& knownNames, std::int64_t nowEpochSec,
                                           std::int64_t graceSeconds);

/// Lists `folder` (one level), deletes the orphaned temps SelectOrphanTemps picks and returns how many were
/// deleted. `nowEpochSec` is on the file-time clock (FileTimeSeconds.h). Blocking file I/O: worker thread only.
/// Never throws; a failure is logged and counted as not deleted.
std::size_t SweepFolder(const std::string& folder, const std::vector<std::string>& knownNames, std::int64_t nowEpochSec,
                        std::int64_t graceSeconds);

/// SweepFolder over the config folder with KnownConfigFileNames(), the current time and kDefaultGraceSeconds.
/// Does nothing when no user-data directory is set (the config paths would be relative to the working directory,
/// which is not ours to sweep). Worker thread only.
std::size_t SweepConfigFolder();

} // namespace config_temp_sweep
} // namespace smatchet
