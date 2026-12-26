#pragma once

/// The local cache database's format version, kept in SQLite's `PRAGMA user_version` (a 4-byte field in the file
/// header, written atomically with the transaction that sets it).
///
///   0  unstamped: every file made before the stamp existed, and a file that was just created.
///   1  the additive schema `LocalCacheManager::InitSchema` builds.
///
/// The number says which versioned step a file has been through, not which columns it has: the schema is
/// additive-only (Persistence AGENTS.md), so an added column or table does NOT bump it. A bump is reserved for the
/// rare change the additive rule forbids, which needs its own approved plan. That step must be safe for builds
/// already released: they open the newer file as is (the precedent is `tickets_v2`, a new table set beside the old).
///
/// Until such a step exists the stamp is a record, never a gate:
///   - an unstamped file is stamped on open, and nothing else about it changes;
///   - a file with a HIGHER stamp (written by a newer build) opens normally and keeps its stamp: additive-only means
///     this build can still read and write everything it knows about, and lowering the number would lie to the newer
///     build the user may go back to;
///   - a build that predates the stamp never reads or writes it, and SQLite carries it through that build's writes.
///
/// Pure: no SQLite, no I/O.

namespace smatchet {
namespace persistence {

constexpr int kCacheFormatVersion = 1;

enum class CacheFormatStamp {
    /// The file is unstamped (or holds a value no build wrote): write the current version.
    Stamp,
    /// The file already holds the current version: nothing to do.
    Current,
    /// A newer build stamped the file: leave the stamp alone and carry on.
    NewerOnDisk,
};

/// What an open does about the stamp, given the `user_version` it read. A negative value is not one any build
/// writes; it is treated as unstamped rather than trusted.
constexpr CacheFormatStamp DecideCacheFormatStamp(int onDisk) noexcept {
    return onDisk > kCacheFormatVersion    ? CacheFormatStamp::NewerOnDisk
           : onDisk == kCacheFormatVersion ? CacheFormatStamp::Current
                                           : CacheFormatStamp::Stamp;
}

} // namespace persistence
} // namespace smatchet
