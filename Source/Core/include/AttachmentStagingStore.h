#pragma once

// AttachmentStagingStore — the app's own copies of the files a user stages on a draft or a comment (plan
// input-ux-w3-attachments-drop-paste, contract 14; layout and rules in AttachmentStagingPure.h). A staged
// file is copied, with every cap checked before a byte is read, into
// <user data>/staged_attachments/<staged id>/<sanitized name> beside staged.json; the draft or queue row then
// carries only the staged id. Every method does file I/O: call it from a worker, never the UI thread.
// Thread-safe.

#include "AttachmentStagingPure.h"
#include "StagedCopyLeases.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace smatchet {
namespace staging {

/// The caps the store enforces, in bytes.
struct StagingLimits {
    std::uint64_t MaxFileBytes = 0;  ///< attachment_upload_max_mib
    std::uint64_t StoreCapBytes = 0; ///< attachment_staging_store_max_mib
    /// The current tunables.
    static StagingLimits FromTunables();
};

/// One staged file, or why it was refused.
struct StageResult {
    bool Ok = false;
    std::string StagedId;
    std::string AbsPath; ///< the staged copy (UTF-8)
    std::string FileName;
    std::uint64_t SizeBytes = 0;
    std::string Sha256; ///< 64 lowercase hex digits, of the bytes that were copied
    std::string Error;  ///< user-facing reason when !Ok; never a source path
};

/// A staged copy checked and held open for one upload (OpenVerified).
struct VerifiedStagedFile {
    std::string AbsPath;
    /// Keeps the checked file open. On Windows that file cannot be written, renamed or deleted until this is released;
    /// on POSIX it only keeps the checked inode alive. The uploader opens AbsPath again, so a process that can write
    /// to the store could still redirect the path in between (swap the entry folder, or on POSIX the file).
    std::shared_ptr<void> Hold;
};

/* PILLAR2_WORKER_ONLY */ // est-latency: copy <= ~2 s per 100 MiB local; a network path is unbounded
class AttachmentStagingStore {
  public:
    /// `sessionStartSec` marks this session: space eviction never removes an entry staged since then. The
    /// caps are read from the tunables at every stage, so a config reload applies at once.
    AttachmentStagingStore(std::string userDataDir, std::int64_t sessionStartSec);
    /// Fixed caps (tests).
    AttachmentStagingStore(std::string userDataDir, std::int64_t sessionStartSec, StagingLimits limits);

    /// Names the database this run queues into; "" (the start value) is the default one. The store is shared by every
    /// database of the user-data folder, so a copy records its owner, and a run sweeps and evicts only its own.
    void SetOwner(const std::string& owner);

    /// Fills the staged ids that queue rows reference; space eviction never removes them. Without a provider, or
    /// when it returns false (the rows could not be read), the store evicts nothing and refuses the new file
    /// instead. The provider runs on the staging worker while the store
    /// holds its reserve lock, so it must not call back into the store. `leases` (may be null; must
    /// outlive the store's last call) names the copies live creates use: they are never evicted or swept, and no lease
    /// is taken while either runs. Lock order: the reserve lock, then the leases'.
    void SetReferencedIdsProvider(std::function<bool(std::set<std::string>&)> provider,
                                  StagedCopyLeases* leases = nullptr);

    /// Copy the regular file at `srcUtf8`. Refuses an unsafe path (ClassifySourcePath), a directory, a
    /// symbolic link or junction, a file over MaxFileBytes (also one that grows past it while copied), and a
    /// copy that would not fit the store after eviction. `cancel` (may be null) is checked between chunks;
    /// a cancelled copy leaves no entry.
    StageResult StageFromPath(const std::string& srcUtf8, StageOrigin origin, const std::atomic<bool>* cancel);

    /// Store `bytes` (a pasted image) under the sanitized `fileName`, with the same caps.
    StageResult StageFromBytes(const std::vector<unsigned char>& bytes, const std::string& fileName,
                               StageOrigin origin);

    /// The staged copy of `stagedId`, if it is still there and its size matches staged.json.
    bool Resolve(const std::string& stagedId, std::string& outAbsPath, std::uint64_t& outSizeBytes);

    /// Open the staged copy of `stagedId` without following a link and check that it has one name, is exactly
    /// `expectedSize` bytes and hashes to `expectedSha256`. The expected values come from the queue row or the
    /// draft, never from staged.json, which sits beside the file. False when the file is gone or differs. Keep
    /// `out.Hold` until the upload has finished.
    bool OpenVerified(const std::string& stagedId, std::uint64_t expectedSize, const std::string& expectedSha256,
                      VerifiedStagedFile& out);

    /// Delete the entry of `stagedId` (only an id-shaped directory under the store root).
    void Remove(const std::string& stagedId);

    /// Makes this run's database the owner of the copies its queue rows name: a row that came from another database
    /// file takes its copy along, so the sweep of the database it left cannot delete it.
    void AdoptReferenced(const std::set<std::string>& referencedIds);

    /// Delete every entry not in `referencedIds` that is older than kStagedOrphanGraceSec at `nowSec`,
    /// including an interrupted copy. Returns how many entries were removed.
    std::size_t SweepOrphans(const std::set<std::string>& referencedIds, std::int64_t nowSec);

    /// SweepOrphans with the ids in use as the provider and the leases name them (SetReferencedIdsProvider). False, and
    /// nothing deleted, when they cannot be read. Worker only.
    bool SweepUnused(std::int64_t nowSec, std::size_t& outRemoved);

    /// Delete unreferenced entries staged before `sessionStartSec`, oldest first, until `bytesNeeded` more
    /// bytes fit the store. False (and nothing deleted) when that cannot make room.
    bool EvictForSpace(const std::set<std::string>& referencedIds, std::int64_t sessionStartSec,
                       std::uint64_t bytesNeeded);

    /// The store root (`<user data>/staged_attachments`).
    std::string RootDir() const;

  private:
    struct Reservation;
    class EntryDirGuard;
    StageResult StageFromPathImpl(const std::string& srcUtf8, StageOrigin origin, const std::atomic<bool>* cancel);
    StageResult StageFromBytesImpl(const std::vector<unsigned char>& bytes, const std::string& fileName,
                                   StageOrigin origin);
    /// The caps in force now: the fixed ones, or the current tunables.
    StagingLimits Limits() const;
    /// Creates the entry directory for a fresh id; false when the root is unsafe or the id already exists.
    bool CreateEntryDir(const std::string& id, std::string& outDir) const;
    bool ReserveSpace(const std::string& id, std::uint64_t bytes, std::string& outError);
    /// The ids no deletion may touch. `noNewLease` makes StagedCopyLeases::Acquire wait until the caller has
    /// deleted the rest; a submit that leases without waiting (AcquireWithoutWaiting) is not seen.
    bool CollectInUse(std::unique_lock<std::mutex>& noNewLease, std::set<std::string>& out);
    void ReleaseSpace(const std::string& id, std::uint64_t bytes);
    bool EvictForSpaceSerialized(const std::set<std::string>& referencedIds, std::int64_t sessionStartSec,
                                 std::uint64_t bytesNeeded);
    /// Entries under the root, skipping `excludeIds` (copies in flight); empty when the root is a link.
    std::vector<StagedEntryInfo> ScanEntries(const std::set<std::string>& excludeIds) const;
    std::set<std::string> InFlightIds() const;
    bool HasEntryDir(const std::string& stagedId) const;
    bool RootIsSafe() const;
    bool ResolveEntryPath(const std::string& relativePath, std::string& out) const;
    std::string NewStagedId();
    std::string Owner() const;

    const std::string userDataDir_;
    const std::int64_t sessionStartSec_;
    const bool fixedLimits_;
    const StagingLimits limits_; ///< used only when fixedLimits_
    /// Serializes "measure the store, then reserve" so two copies cannot both fit into the same room.
    std::mutex reserveMutex_;
    mutable std::mutex mutex_; ///< guards reservedBytes_, inFlight_, referencedProvider_, leases_, owner_, idCounter_
    std::uint64_t reservedBytes_ = 0;
    std::set<std::string> inFlight_; ///< ids being copied; their bytes are counted in reservedBytes_
    std::function<bool(std::set<std::string>&)> referencedProvider_;
    StagedCopyLeases* leases_ = nullptr;
    std::string owner_;
    std::uint64_t idCounter_ = 0;
};

} // namespace staging
} // namespace smatchet
