#pragma once

// AttachmentStagingPure — the decisions behind the attachment staging store (plan
// input-ux-w3-attachments-drop-paste, contract 13): which source paths may be staged, the id and metadata
// codec, which entries the orphan sweep and the space eviction remove, and the name a pasted image gets.
// Pure (no I/O, no Logger.h); AttachmentStagingStore does the file work.
//
// Layout: <user data>/staged_attachments/<staged id>/<sanitized file name> plus staged.json. The staged id
// is 32 lowercase hex digits (128 random bits) and holds no user data.

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace smatchet {
namespace staging {

constexpr const char* kStagingSubdir = "staged_attachments";
constexpr const char* kMetaFileName = "staged.json";
/// An entry no queue row references is swept once it is older than this (a saved comment draft's files are
/// protected only by this grace, because the draft store cannot list a surface).
constexpr std::int64_t kStagedOrphanGraceSec = 7 * 24 * 60 * 60;
/// An entry created further ahead of the clock than this is treated as expired by the sweep.
constexpr std::int64_t kFutureCreatedSlackSec = 24 * 60 * 60;
constexpr std::size_t kStagedIdBytes = 16;

/// True when `s` is exactly 32 lowercase hex digits. Only such directories are ever deleted.
bool IsStagedId(const std::string& s);

/// A SHA-256 digest as the store writes it: 64 lowercase hex digits.
bool IsSha256Hex(const std::string& s);

/// Lowercase hex of `n` bytes; "" unless `n == kStagedIdBytes`.
std::string StagedIdFromBytes(const unsigned char* bytes, std::size_t n);

/// Why a source path may or may not be staged. Checked before the file is opened.
enum class SourcePathVerdict { Ok, Empty, NotAbsolute, DeviceNamespace, EmbeddedNul, Unc };

/// Classify a UTF-8 source path: empty, an embedded NUL, a relative path and the Windows device namespaces
/// (`\\?\`, `\\.\`, either slash direction) are refused; a UNC path (`\\server\share\...`) is reported as
/// Unc. `windowsRules` selects Windows path syntax (drive letters, backslashes); POSIX accepts `/...` only.
SourcePathVerdict ClassifySourcePath(const std::string& pathUtf8, bool windowsRules);

/// Where a staged file came from. Only `Picker` lets a network (UNC) path through, so it must be passed only
/// by the native file-picker code path: a drop, a paste, a script or a command argument never maps to it.
enum class StageOrigin { Picker, Drop, Paste, Create, Other };

/// The fixed name of `origin`, for staged.json and the log (never a caller-supplied string).
const char* StageOriginName(StageOrigin origin);

/// Ok may always be staged. A network (UNC) path only when the user picked it: a path from a drop or the
/// clipboard can come from another process, and opening `\\host\share\...` sends the user's credentials to
/// that host.
inline bool IsStageableSourcePath(SourcePathVerdict v, StageOrigin origin) {
    return v == SourcePathVerdict::Ok || (v == SourcePathVerdict::Unc && origin == StageOrigin::Picker);
}

/// A reparse point that is a name surrogate (a symbolic link, a junction / mount point) is refused; other
/// reparse points (a OneDrive placeholder, a deduplicated file) are ordinary files. `tag` is the Windows
/// reparse tag; the name-surrogate bit is 0x20000000.
bool IsRefusedReparseTag(std::uint32_t tag);

/// The name a staged copy is stored under: `sanitizedName`, with a '_' prefix when it would collide
/// (ignoring case) with the entry's own staged.json or one of its temp siblings, so a user file named
/// "staged.json" can never overwrite, or be confused with, the metadata.
std::string StagedDataFileName(const std::string& sanitizedName);

/// What staged.json records for one entry.
struct StagedMeta {
    std::string Id;
    std::string FileName; ///< sanitized single path component
    std::uint64_t SizeBytes = 0;
    std::string Sha256; ///< 64 lowercase hex digits
    std::string Origin; ///< StageOriginName of the origin (diagnostics only)
    std::int64_t CreatedAtSec = 0;
    /// The database whose queue may name this copy (AttachmentStagingStore::SetOwner); "" for the default one.
    std::string Owner;
};

/// "" when the metadata cannot be serialized.
std::string SerializeStagedMeta(const StagedMeta& meta);

/// False on malformed JSON, an id that is not IsStagedId, a file name that is not already sanitized or that
/// StagedDataFileName would rename, a SHA-256 that is not 64 lowercase hex digits, or a missing size or
/// creation time.
bool ParseStagedMeta(const std::string& json, StagedMeta& out);

/// One entry directory as the sweep sees it.
struct StagedEntryInfo {
    std::string Id;
    bool HasMeta = false;          ///< staged.json present and parsed
    std::int64_t CreatedAtSec = 0; ///< from staged.json, or the directory's write time when it has none
    std::uint64_t SizeBytes = 0;
    bool OtherOwner = false; ///< another database's copy: only that one knows whether it still needs it
};

// SMATCHET_DEVIATION(rule=duplication; reason=the two orphan sweeps share the shape of their declarations only; owner=att-core; revisit=never)
/// Neither function below ever returns an entry with OtherOwner set.
/// Ids to delete: entries not in `referencedIds` whose CreatedAtSec is at least `graceSec` before `nowSec` (or
/// more than kFutureCreatedSlackSec after it),
/// including an entry without metadata (an interrupted copy). An id that is not IsStagedId is never
/// returned. Sorted.
std::vector<std::string> SelectOrphans(const std::vector<StagedEntryInfo>& entries,
                                       const std::set<std::string>& referencedIds, std::int64_t nowSec,
                                       std::int64_t graceSec);

/// Ids to delete, oldest first, to make room for `bytesNeeded` more bytes under `capBytes`: only entries
/// not in `referencedIds` and created before `sessionStartSec` qualify. Returns an empty list when even
/// removing every qualifying entry would not make room (so nothing is deleted for nothing).
std::vector<std::string> SelectEvictionsForSpace(const std::vector<StagedEntryInfo>& entries,
                                                 const std::set<std::string>& referencedIds,
                                                 std::int64_t sessionStartSec, std::uint64_t bytesNeeded,
                                                 std::uint64_t capBytes);

/// `used + add <= cap`, without overflow.
bool FitsStore(std::uint64_t used, std::uint64_t add, std::uint64_t cap);

/// "pasted-image-YYYYMMDD-HHMMSS.png" for a UTC epoch second.
std::string PastedImageFileName(std::int64_t epochSec);

} // namespace staging
} // namespace smatchet
