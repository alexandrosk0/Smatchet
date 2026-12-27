#pragma once

// AttachmentCachePure — the decisions behind the attachment disk cache (Quality Pillar 6): where an
// attachment is stored, which entries to evict, and the entry metadata codec. Pure (no I/O, no Logger.h)
// so every rule is unit-tested bare; AttachmentDiskCache does the file work.
//
// Layout: <user data>/attachment_cache/<entry key>/<sanitized file name> plus entry.json. One directory per
// attachment URL within a namespace (the Jira site and account the file was downloaded for, see EntryKeyFor):
// two sites never share an entry, and neither do two accounts on one site.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {
namespace attachments {

constexpr const char* kCacheSubdir = "attachment_cache";
constexpr const char* kEntryMetaFileName = "entry.json";
/// Total size the cache is pruned back to after each download.
constexpr std::uint64_t kCacheCapBytes = 256ull * 1024ull * 1024ull;
/// An entry used within this window is never evicted: a preview window may still be reading the file.
constexpr std::int64_t kEvictionGraceSeconds = 10 * 60;
/// Longest stored file name, in bytes (the extension is kept when a longer name is shortened).
constexpr std::size_t kMaxFileNameBytes = 120;

/// Lowercase-hex SHA-256 of `url`: the entry directory name of an un-namespaced entry (the only kind older
/// builds wrote).
std::string EntryKeyForUrl(const std::string& url);

/// The entry directory name for `url` within `ns`: SHA-256 of `ns + '\n' + url`, or exactly EntryKeyForUrl when
/// `ns` is empty. A namespaced key never equals a legacy one, so an entry written by an older build is never
/// served to a namespaced lookup (the attachment is downloaded once more) and needs no migration.
std::string EntryKeyFor(const std::string& ns, const std::string& url);

/// True when `name` has the shape EntryKeyForUrl produces (64 lowercase hex digits). Pruning only ever
/// deletes directories with this shape.
bool IsEntryKey(const std::string& name);

/// A file name that is safe as one path component on Windows, macOS and Linux: path separators and
/// reserved characters become '_', control characters are dropped, leading dots and spaces and trailing
/// dots and spaces are removed, a reserved device name (CON, NUL, COM1, ...) gets a '_' prefix, and the
/// result is at most kMaxFileNameBytes (cut on a UTF-8 boundary, extension kept). Never empty.
/// Unicode text-direction controls (U+200E, U+200F, U+202A..U+202E, U+2066..U+2069) are dropped as well: a
/// file manager applies them when it shows a name, so the name on disk would not read as its bytes are.
std::string SanitizeFileName(const std::string& name);

/// True when `name` is one SanitizeFileName returns unchanged, or would if it kept direction controls. For
/// reading back the name of a file of the user's own that waits in the offline upload queue: one saved
/// before direction controls were dropped must still resolve, or the queued upload is lost. A name that
/// came from a tracker is held to SanitizeFileName itself.
bool IsStoredUploadFileName(const std::string& name);

/// The sanitized `filename`, with `extension` (".png") appended when the name has none.
std::string StoredFileName(const std::string& filename, const std::string& extension);

/// StoredFileName for a file that shares its folder with entry.json: that name, in any case, gets a '_' prefix, or
/// the entry's own description would overwrite the attachment.
std::string EntryDataFileName(const std::string& filename, const std::string& extension);

struct CacheEntryInfo {
    std::string Key;
    std::uint64_t SizeBytes = 0; ///< excludes StaleFiles: they are about to be deleted
    std::int64_t LastUsedEpochSec = 0;
    bool Complete = true; ///< false when entry.json is missing: an interrupted download
    /// Names of orphaned temp files in the entry directory (SelectStaleEntryFiles); deleted by Prune.
    std::vector<std::string> StaleFiles;
};

/// One regular file in an entry directory.
struct EntryFileInfo {
    std::string Name;
    std::int64_t LastModifiedEpochSec = 0;
};

/// The files in one entry directory that are orphaned temps: `X` is stale when another file `B` in the
/// same directory exists with `X == B + ".part-<digits>-<digits>"` (the exact suffix the atomic writer
/// stages through, FileIo.h IsTempSiblingOf) and `X` was last written at least `graceSeconds` before
/// `nowEpochSec` (a younger one may still be being written). `liveDataFileName` is the file entry.json
/// names; it is never stale however it is spelled, because the attachment's own name comes from the
/// tracker and may itself look like a temp ("entry.json.part-1-2"). entry.json is never stale either.
/// Nothing else is ever stale: a user file that merely resembles a temp, such as "spec.part-2.pdf" next to
/// "spec.pdf", is kept. Sorted by name.
std::vector<std::string> SelectStaleEntryFiles(const std::vector<EntryFileInfo>& files,
                                               const std::string& liveDataFileName, std::int64_t nowEpochSec,
                                               std::int64_t graceSeconds);

/// The entry keys to delete, least recently used first. An interrupted entry older than `graceSeconds`
/// is always deleted. The rest are deleted oldest first until the total fits `capBytes`, except that an
/// entry used within `graceSeconds` of `nowEpochSec` is never deleted (the cache may then stay over its
/// cap until those entries age).
std::vector<std::string> SelectEvictions(std::vector<CacheEntryInfo> entries, std::uint64_t capBytes,
                                         std::int64_t nowEpochSec, std::int64_t graceSeconds);

/// What entry.json records: the URL the file came from and the namespace it was downloaded for (a lookup must
/// match both exactly), its MIME type, and the stored file name. `Namespace` is omitted from the JSON when
/// empty, so an un-namespaced entry is byte-identical to what older builds wrote.
struct EntryMeta {
    std::string Url;
    std::string Mime;
    std::string FileName;
    std::string Namespace;
};

/// "" when the metadata cannot be serialized.
std::string SerializeEntryMeta(const EntryMeta& meta);

/// False on malformed JSON, an empty URL, or a file name that is not already a sanitized single path
/// component (a tampered entry.json can never point outside its entry directory).
bool ParseEntryMeta(const std::string& json, EntryMeta& out);

} // namespace attachments
} // namespace smatchet
