#pragma once

#include <string>

/// Pure invalidation predicate for the Preferences → General → Storage snapshot (#2044).
/// The section used to stat + parse `smatchet_storage_mode.txt` and re-resolve both displayed
/// paths on EVERY frame it was expanded (Pillar-2 CRITICAL). The values are now cached in
/// `UiDrawSession` and refreshed only when this predicate reports the cache stale. Staleness is
/// keyed on the runtime-asset dir the snapshot was resolved FOR — not a frame counter — since a
/// different dir resolves a different marker file. The other invalidation edge is the explicit
/// `valid = false` write on Preferences-window close. The file work itself runs on a worker (`StorageModeResult`).
namespace smatchet {
namespace prefs_storage {

/// True when the cached snapshot must be re-resolved: never populated / explicitly invalidated
/// (`cachedValid == false`), or resolved for a different runtime-asset directory.
inline bool StorageSnapshotStale(bool cachedValid, const std::string& cachedRuntimeAssetDir,
                                 const std::string& currentRuntimeAssetDir) {
    return !cachedValid || cachedRuntimeAssetDir != currentRuntimeAssetDir;
}

/// One storage-mode job: the UI thread fills it, a worker writes the marker (when asked), reads it back and returns it,
/// and the UI thread installs it as the new snapshot.
struct StorageModeResult {
    std::string RuntimeAssetDir;
    std::string UserDataDir;
    std::string MarkerPath;
    std::string WriteError; ///< Why the marker was not written; empty after a write that worked.
    int PrefIndex = 1;      ///< To write; then as the file says: 0 = Portable, 1 = Shared.
    bool WriteAsked = false;
    bool WriteOk = false;
};

} // namespace prefs_storage
} // namespace smatchet
