#include "AttachmentStagingStore.h"

#include "AttachmentCachePure.h"
#include "Commands/PathConfinement.h"
#include "Config/TunableLimits.h"
#include "FileIo.h"
#include "FileTimeSeconds.h"
#include "Logger.h"
#include "Sha256.h"

#include <ghc/filesystem.hpp>

#include <chrono>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <random>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace smatchet {
namespace staging {

namespace {

namespace fs = ghc::filesystem;

constexpr std::size_t kCopyChunkBytes = 1024u * 1024u;
constexpr std::uint64_t kMaxMetaBytes = 16u * 1024u;
constexpr const char* kPartSuffix = ".part";

std::int64_t NowSec() { return smatchet::filetime::ToEpochSeconds(std::chrono::system_clock::now()); }

/// True when `p` itself is a symbolic link, a junction or any other reparse point. ghc-filesystem reports a
/// junction as a plain directory, so a recursive delete would walk into whatever it points at: every
/// delete in this store checks this first and unlinks such an entry instead of entering it.
bool IsLinkOrReparse(const fs::path& p) {
#if defined(_WIN32)
    const std::wstring wide = p.wstring();
    const DWORD attrs = GetFileAttributesW(wide.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        return false;
    }
    // Only a name surrogate (symbolic link, junction) redirects; a cloud placeholder or deduplicated file is
    // an ordinary file. When the tag cannot be read, assume a link.
    HANDLE h = CreateFileW(wide.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return true;
    }
    FILE_ATTRIBUTE_TAG_INFO tag{};
    const bool tagOk = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) != 0;
    CloseHandle(h);
    return !tagOk || IsRefusedReparseTag(tag.ReparseTag);
#else
    struct stat st {};
    return ::lstat(p.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
#endif
}

/// Delete one entry directory without ever recursing: a link (at the entry or inside it) is unlinked, never
/// entered; files are removed; a nested real directory is left, so the entry stays and the failure is logged.
bool RemoveEntryDirFlat(const fs::path& dir) {
    std::error_code ec;
    if (IsLinkOrReparse(dir)) {
        fs::remove(dir, ec);
        return !ec;
    }
    std::vector<fs::path> children;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        children.push_back(it->path());
    }
    for (const fs::path& child : children) {
        std::error_code childEc;
        if (!IsLinkOrReparse(child) && fs::is_directory(fs::symlink_status(child, childEc))) {
            continue;
        }
        fs::remove(child, childEc);
    }
    fs::remove(dir, ec);
    return !ec;
}

// SMATCHET_DEVIATION(rule=duplication; reason=the attachment cache keeps its own bounded entry.json reader; the staging store must not reach into the download cache, and this one also refuses a non-regular file; owner=att-core; revisit=never)
bool ReadSmallFile(const std::string& path, std::uint64_t maxBytes, std::string& out) {
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    if (!fs::is_regular_file(fs::symlink_status(p, ec)) || ec) {
        return false;
    }
    const std::uintmax_t size = fs::file_size(p, ec);
    if (ec || size > maxBytes) {
        return false;
    }
    fs::ifstream in(p, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    out.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0) {
        in.read(&out[0], static_cast<std::streamsize>(size));
    }
    return static_cast<std::uintmax_t>(in.gcount()) == size;
}

/// A source file opened for reading after the path, type and reparse checks; the size is read from the open
/// handle, so it describes the file actually being read.
class SourceFile {
  public:
    SourceFile() = default;
    SourceFile(const SourceFile&) = delete;
    SourceFile& operator=(const SourceFile&) = delete;
    ~SourceFile() { Close(); }

    bool Open(const std::string& pathUtf8, std::string& outError);
    /// Bytes read (0 at the end); -1 on a read error.
    long long Read(unsigned char* buf, std::size_t n);
    std::uint64_t Size() const { return size_; }

  private:
    void Close();
    std::uint64_t size_ = 0;
#if defined(_WIN32)
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};

#if defined(_WIN32)

bool SameFile(HANDLE a, HANDLE b) {
    BY_HANDLE_FILE_INFORMATION ia{};
    BY_HANDLE_FILE_INFORMATION ib{};
    return GetFileInformationByHandle(a, &ia) && GetFileInformationByHandle(b, &ib) &&
           ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber && ia.nFileIndexHigh == ib.nFileIndexHigh &&
           ia.nFileIndexLow == ib.nFileIndexLow;
}

bool SourceFile::Open(const std::string& pathUtf8, std::string& outError) {
    const std::wstring wide = smatchet::fileio::Utf8ToWide(pathUtf8);
    if (wide.empty()) {
        outError = "The file name could not be read.";
        return false;
    }
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    // First open the path itself (not what a link points to) to see whether it is a link.
    // SECURITY_IDENTIFICATION: a server reached through a path may identify the user but never act as them.
    const DWORD sqos = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;
    HANDLE probe = CreateFileW(wide.c_str(), FILE_READ_ATTRIBUTES, share, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS | sqos, nullptr);
    if (probe == INVALID_HANDLE_VALUE) {
        outError = "The file could not be opened.";
        return false;
    }
    FILE_ATTRIBUTE_TAG_INFO tag{};
    const bool tagOk = GetFileInformationByHandleEx(probe, FileAttributeTagInfo, &tag, sizeof(tag)) != 0;
    if (!tagOk || (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        CloseHandle(probe);
        outError = tagOk ? "Folders cannot be attached." : "The file could not be opened.";
        return false;
    }
    if ((tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && IsRefusedReparseTag(tag.ReparseTag)) {
        CloseHandle(probe);
        outError = "Links and shortcuts to files cannot be attached; attach the file itself.";
        return false;
    }
    // Then open for reading normally, so a cloud placeholder hydrates, and make sure it is the same file and
    // a file on disk (not a pipe or a device reached through a UNC path).
    h_ = CreateFileW(wide.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | sqos,
                     nullptr);
    const bool same = h_ != INVALID_HANDLE_VALUE && SameFile(probe, h_) && GetFileType(h_) == FILE_TYPE_DISK;
    CloseHandle(probe);
    LARGE_INTEGER size{};
    if (!same || !GetFileSizeEx(h_, &size) || size.QuadPart < 0) {
        Close();
        outError = "Only regular files can be attached.";
        return false;
    }
    size_ = static_cast<std::uint64_t>(size.QuadPart);
    return true;
}

long long SourceFile::Read(unsigned char* buf, std::size_t n) {
    DWORD got = 0;
    if (!ReadFile(h_, buf, static_cast<DWORD>(n), &got, nullptr)) {
        return -1;
    }
    return static_cast<long long>(got);
}

void SourceFile::Close() {
    if (h_ != INVALID_HANDLE_VALUE) {
        CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
    }
}

#else

bool SourceFile::Open(const std::string& pathUtf8, std::string& outError) {
    // O_NONBLOCK so a FIFO cannot block the open; it is cleared once the descriptor is known to be a file.
    fd_ = ::open(pathUtf8.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd_ < 0) {
        outError = errno == ELOOP ? "Links to files cannot be attached; attach the file itself."
                                  : "The file could not be opened.";
        return false;
    }
    struct stat st {};
    if (::fstat(fd_, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        const bool isDir = S_ISDIR(st.st_mode);
        Close();
        outError = isDir ? "Folders cannot be attached." : "Only regular files can be attached.";
        return false;
    }
    const int flags = ::fcntl(fd_, F_GETFL);
    if (flags < 0 || ::fcntl(fd_, F_SETFL, flags & ~O_NONBLOCK) != 0) {
        Close();
        outError = "The file could not be opened.";
        return false;
    }
    size_ = static_cast<std::uint64_t>(st.st_size);
    return true;
}

long long SourceFile::Read(unsigned char* buf, std::size_t n) {
    for (;;) {
        const ssize_t got = ::read(fd_, buf, n);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        return static_cast<long long>(got);
    }
}

void SourceFile::Close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

#endif

std::string MiBText(std::uint64_t bytes) { return std::to_string(bytes / (1024u * 1024u)) + " MiB"; }

/// Copies `src` into `part` in chunks, hashing as it goes; `cancel` is checked between chunks and the copy
/// stops when it would pass `maxBytes` or the size the open handle reported. Owner-only on POSIX.
bool CopyToPart(SourceFile& src, const fs::path& part, std::uint64_t maxBytes, const std::atomic<bool>* cancel,
                std::uint64_t& outCopied, smatchet::hashing::Sha256Stream& hash, std::string& outError) {
    fs::ofstream out(part, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
#if !defined(_WIN32)
    std::error_code permEc;
    fs::permissions(part, fs::perms::owner_read | fs::perms::owner_write, permEc);
#endif
    std::vector<unsigned char> buf(kCopyChunkBytes);
    for (;;) {
        if (cancel != nullptr && cancel->load()) {
            outError = "Cancelled.";
            return false;
        }
        const long long got = src.Read(buf.data(), buf.size());
        if (got < 0) {
            outError = "The file could not be read.";
            return false;
        }
        if (got == 0) {
            break;
        }
        outCopied += static_cast<std::uint64_t>(got);
        if (outCopied > maxBytes || outCopied > src.Size()) {
            outError = "The file changed while it was being prepared; try again.";
            return false;
        }
        hash.Update(buf.data(), static_cast<std::size_t>(got));
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(got));
        if (!out) {
            return false;
        }
    }
    out.flush();
    out.close();
    return static_cast<bool>(out);
}

} // namespace

StagingLimits StagingLimits::FromTunables() {
    const auto& t = smatchet::limits::Get();
    StagingLimits l;
    l.MaxFileBytes = static_cast<std::uint64_t>(t.AttachmentUploadMaxMiB) * 1024u * 1024u;
    l.StoreCapBytes = static_cast<std::uint64_t>(t.AttachmentStagingStoreMaxMiB) * 1024u * 1024u;
    return l;
}

/// Space and an id held for a copy in flight, released on every path.
struct AttachmentStagingStore::Reservation {
    AttachmentStagingStore* Store;
    std::string Id;
    std::uint64_t Bytes;
    ~Reservation() { Store->ReleaseSpace(Id, Bytes); }
};

/// Removes a half-written entry directory unless the stage committed, including when an exception unwinds.
class AttachmentStagingStore::EntryDirGuard {
  public:
    explicit EntryDirGuard(std::string dir) : dir_(std::move(dir)) {}
    EntryDirGuard(const EntryDirGuard&) = delete;
    EntryDirGuard& operator=(const EntryDirGuard&) = delete;
    ~EntryDirGuard() {
        if (committed_) {
            return;
        }
        try {
            RemoveEntryDirFlat(fs::u8path(dir_));
        } catch (const std::exception&) { // catch-all-ok: a destructor must not throw; the sweep retries later
        }
    }
    void Commit() { committed_ = true; }

  private:
    std::string dir_;
    bool committed_ = false;
};

AttachmentStagingStore::AttachmentStagingStore(std::string userDataDir, std::int64_t sessionStartSec,
                                               StagingLimits limits)
    : userDataDir_(std::move(userDataDir)), sessionStartSec_(sessionStartSec), limits_(limits) {}

void AttachmentStagingStore::SetReferencedIdsProvider(std::function<std::set<std::string>()> provider) {
    std::lock_guard<std::mutex> lock(mutex_);
    referencedProvider_ = std::move(provider);
}

std::string AttachmentStagingStore::RootDir() const {
    return (fs::u8path(userDataDir_) / kStagingSubdir).u8string();
}

bool AttachmentStagingStore::RootIsSafe() const {
    const fs::path root = fs::u8path(RootDir());
    if (IsLinkOrReparse(root)) {
        LOG_WARN("AttachmentStagingStore: the store folder is a link; staging is turned off");
        return false;
    }
    return true;
}

// SMATCHET_DEVIATION(rule=duplication; reason=the same PathConfinement call the attachment cache makes for its own subdir; the two stores keep separate roots and must not share helpers; owner=att-core; revisit=never)
bool AttachmentStagingStore::ResolveEntryPath(const std::string& relativePath, std::string& out) const {
    std::string err;
    if (!smatchet::cmd::ConfinePathUnderSubdir(userDataDir_, kStagingSubdir, relativePath, out, err)) {
        LOG_WARN("AttachmentStagingStore: path rejected: %s", err.c_str());
        return false;
    }
    return true;
}

std::string AttachmentStagingStore::NewStagedId() {
    unsigned char bytes[kStagedIdBytes];
    std::uint64_t counter = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        counter = ++idCounter_;
    }
    try {
        std::random_device rd;
        for (std::size_t i = 0; i < kStagedIdBytes; i += 4) {
            const std::uint32_t v = rd();
            std::memcpy(bytes + i, &v, 4);
        }
    } catch (const std::exception&) { // catch-all-ok: no entropy source; time and counter keep ids unique
        const std::uint64_t t =
            static_cast<std::uint64_t>(std::chrono::high_resolution_clock::now().time_since_epoch().count());
        std::memcpy(bytes, &t, 8);
        std::memcpy(bytes + 8, &counter, 8);
    }
    return StagedIdFromBytes(bytes, kStagedIdBytes);
}

bool AttachmentStagingStore::CreateEntryDir(const std::string& id, std::string& outDir) const {
    if (id.empty() || !RootIsSafe() || !ResolveEntryPath(id, outDir)) {
        return false;
    }
    std::error_code ec;
    fs::create_directories(fs::u8path(RootDir()), ec);
    // create_directory is false when the directory already exists: an id collision is never reused.
    return !ec && fs::create_directory(fs::u8path(outDir), ec) && !ec;
}

std::set<std::string> AttachmentStagingStore::InFlightIds() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return inFlight_;
}

// SMATCHET_DEVIATION(rule=duplication; reason=the per-entry directory walk mirrors the attachment cache's scan by shape; this one skips links and copies in flight and must not share the download cache's code; owner=att-core; revisit=never)
std::vector<StagedEntryInfo> AttachmentStagingStore::ScanEntries(const std::set<std::string>& excludeIds) const {
    std::vector<StagedEntryInfo> out;
    if (!RootIsSafe()) {
        return out;
    }
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(RootDir()), ec), end; !ec && it != end; it.increment(ec)) {
        StagedEntryInfo info;
        info.Id = it->path().filename().u8string();
        if (!IsStagedId(info.Id) || excludeIds.count(info.Id) != 0) {
            continue;
        }
        std::error_code entryEc;
        // A link planted where an entry belongs is listed with no metadata and time 0, so the sweep unlinks it.
        if (IsLinkOrReparse(it->path())) {
            out.push_back(std::move(info));
            continue;
        }
        if (!fs::is_directory(fs::symlink_status(it->path(), entryEc))) {
            continue;
        }
        std::string metaJson;
        StagedMeta meta;
        info.HasMeta = ReadSmallFile((it->path() / kMetaFileName).u8string(), kMaxMetaBytes, metaJson) &&
                       ParseStagedMeta(metaJson, meta) && meta.Id == info.Id;
        if (info.HasMeta) {
            info.CreatedAtSec = meta.CreatedAtSec;
        } else {
            std::error_code timeEc;
            const auto written = fs::last_write_time(it->path(), timeEc);
            info.CreatedAtSec = timeEc ? 0 : smatchet::filetime::ToEpochSeconds(written);
        }
        for (fs::directory_iterator f(it->path(), entryEc), fend; !entryEc && f != fend; f.increment(entryEc)) {
            std::error_code sizeEc;
            if (!IsLinkOrReparse(f->path()) && fs::is_regular_file(fs::symlink_status(f->path(), sizeEc))) {
                const std::uintmax_t size = fs::file_size(f->path(), sizeEc);
                info.SizeBytes += sizeEc ? 0u : static_cast<std::uint64_t>(size);
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

bool AttachmentStagingStore::ReserveSpace(const std::string& id, std::uint64_t bytes, std::string& outError) {
    std::lock_guard<std::mutex> serial(reserveMutex_);
    std::function<std::set<std::string>()> provider;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        provider = referencedProvider_;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        // Snapshot the copies in flight and their reservation together: a copy that finishes after this
        // point is excluded from the scan but still counted through the snapshot's reservation.
        std::set<std::string> inFlight;
        std::uint64_t reserved = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            inFlight = inFlight_;
            reserved = reservedBytes_;
        }
        std::uint64_t used = 0;
        for (const auto& e : ScanEntries(inFlight)) {
            used = FitsStore(used, e.SizeBytes, ~0ull) ? used + e.SizeBytes : ~0ull;
        }
        if (FitsStore(used, reserved, limits_.StoreCapBytes) &&
            FitsStore(used + reserved, bytes, limits_.StoreCapBytes)) {
            std::lock_guard<std::mutex> lock(mutex_);
            reservedBytes_ += bytes;
            inFlight_.insert(id);
            return true;
        }
        if (attempt == 0 && provider) {
            EvictForSpaceSerialized(provider(), sessionStartSec_, bytes);
        }
    }
    outError = "Attachments waiting to be sent already use " + MiBText(limits_.StoreCapBytes) +
               "; send or remove some first.";
    return false;
}

void AttachmentStagingStore::ReleaseSpace(const std::string& id, std::uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    reservedBytes_ = reservedBytes_ >= bytes ? reservedBytes_ - bytes : 0;
    inFlight_.erase(id);
}

StageResult AttachmentStagingStore::StageFromPath(const std::string& srcUtf8, const std::string& origin,
                                                  const std::atomic<bool>* cancel) {
    try {
        return StageFromPathImpl(srcUtf8, origin, cancel);
    } catch (const std::exception& ex) {
        LOG_WARN("AttachmentStagingStore: staging a file threw: %s", ex.what());
        StageResult r;
        r.Error = "The file could not be prepared.";
        return r;
    }
}

StageResult AttachmentStagingStore::StageFromPathImpl(const std::string& srcUtf8, const std::string& origin,
                                                      const std::atomic<bool>* cancel) {
    StageResult r;
#if defined(_WIN32)
    const bool windowsRules = true;
#else
    const bool windowsRules = false;
#endif
    const SourcePathVerdict verdict = ClassifySourcePath(srcUtf8, windowsRules);
    if (!IsStageableSourcePath(verdict, origin)) {
        r.Error = verdict == SourcePathVerdict::Unc ? "Files on a network location can only be attached with Browse."
                                                    : "This file location cannot be attached.";
        return r;
    }
    SourceFile src;
    if (!src.Open(srcUtf8, r.Error)) {
        return r;
    }
    if (src.Size() > limits_.MaxFileBytes) {
        r.Error = "The file is larger than the " + MiBText(limits_.MaxFileBytes) + " attachment limit.";
        return r;
    }
    const std::string id = NewStagedId();
    if (!ReserveSpace(id, src.Size(), r.Error)) {
        return r;
    }
    Reservation hold{this, id, src.Size()};
    const std::string fileName =
        StagedDataFileName(smatchet::attachments::SanitizeFileName(fs::u8path(srcUtf8).filename().u8string()));
    std::string dir;
    std::string dataPath;
    std::string metaPath;
    if (!CreateEntryDir(id, dir) || !ResolveEntryPath(id + "/" + fileName, dataPath) ||
        !ResolveEntryPath(id + "/" + kMetaFileName, metaPath)) {
        r.Error = "The file could not be prepared.";
        return r;
    }
    EntryDirGuard guard(dir);
    std::uint64_t copied = 0;
    smatchet::hashing::Sha256Stream hash;
    std::error_code ec;
    const fs::path part = fs::u8path(dataPath + kPartSuffix);
    bool copiedOk = CopyToPart(src, part, limits_.MaxFileBytes, cancel, copied, hash, r.Error);
    if (copiedOk) {
        fs::rename(part, fs::u8path(dataPath), ec);
        copiedOk = !ec;
    }
    if (!copiedOk) {
        r.Error = r.Error.empty() ? "The file could not be prepared." : r.Error;
        LOG_WARN("AttachmentStagingStore: staging %s failed: %s", id.c_str(), r.Error.c_str());
        return r;
    }
    StagedMeta meta;
    meta.Id = id;
    meta.FileName = fileName;
    meta.SizeBytes = copied;
    meta.Sha256 = hash.FinalHex();
    meta.Origin = origin;
    meta.CreatedAtSec = NowSec();
    const std::string metaJson = SerializeStagedMeta(meta);
    smatchet::fileio::AtomicWriteOptions options;
    options.Durable = true;
    std::string writeErr;
    if (metaJson.empty() ||
        !smatchet::fileio::WriteFileAtomically(metaPath, metaJson.data(), metaJson.size(), options, writeErr)) {
        r.Error = "The file could not be prepared.";
        LOG_WARN("AttachmentStagingStore: staging %s failed: %s", id.c_str(), writeErr.c_str());
        return r;
    }
    guard.Commit();
    LOG_INFO("AttachmentStagingStore: staged %s (%llu bytes, %s)", id.c_str(),
             static_cast<unsigned long long>(copied), origin.c_str());
    r.Ok = true;
    r.StagedId = id;
    r.AbsPath = dataPath;
    r.FileName = fileName;
    r.SizeBytes = copied;
    return r;
}

StageResult AttachmentStagingStore::StageFromBytes(const std::vector<unsigned char>& bytes,
                                                   const std::string& fileName, const std::string& origin) {
    try {
        return StageFromBytesImpl(bytes, fileName, origin);
    } catch (const std::exception& ex) {
        LOG_WARN("AttachmentStagingStore: staging an image threw: %s", ex.what());
        StageResult r;
        r.Error = "The image could not be prepared.";
        return r;
    }
}

StageResult AttachmentStagingStore::StageFromBytesImpl(const std::vector<unsigned char>& bytes,
                                                       const std::string& fileName, const std::string& origin) {
    StageResult r;
    const auto size = static_cast<std::uint64_t>(bytes.size());
    if (size > limits_.MaxFileBytes) {
        r.Error = "The image is larger than the " + MiBText(limits_.MaxFileBytes) + " attachment limit.";
        return r;
    }
    const std::string id = NewStagedId();
    if (!ReserveSpace(id, size, r.Error)) {
        return r;
    }
    Reservation hold{this, id, size};
    const std::string name = StagedDataFileName(smatchet::attachments::SanitizeFileName(fileName));
    std::string dir;
    std::string dataPath;
    std::string metaPath;
    if (!CreateEntryDir(id, dir) || !ResolveEntryPath(id + "/" + name, dataPath) ||
        !ResolveEntryPath(id + "/" + kMetaFileName, metaPath)) {
        r.Error = "The image could not be prepared.";
        return r;
    }
    EntryDirGuard guard(dir);
    StagedMeta meta;
    meta.Id = id;
    meta.FileName = name;
    meta.SizeBytes = size;
    smatchet::hashing::Sha256Stream hash;
    hash.Update(bytes.data(), bytes.size());
    meta.Sha256 = hash.FinalHex();
    meta.Origin = origin;
    meta.CreatedAtSec = NowSec();
    const std::string metaJson = SerializeStagedMeta(meta);
    smatchet::fileio::AtomicWriteOptions options;
    options.Durable = true;
    std::string writeErr;
    const bool ok = !metaJson.empty() &&
                    smatchet::fileio::WriteFileAtomically(dataPath, bytes.data(), bytes.size(), options, writeErr) &&
                    smatchet::fileio::WriteFileAtomically(metaPath, metaJson.data(), metaJson.size(), options,
                                                          writeErr);
    if (!ok) {
        r.Error = "The image could not be prepared.";
        LOG_WARN("AttachmentStagingStore: staging %s failed: %s", id.c_str(), writeErr.c_str());
        return r;
    }
    guard.Commit();
    LOG_INFO("AttachmentStagingStore: staged %s (%llu bytes, %s)", id.c_str(), static_cast<unsigned long long>(size),
             origin.c_str());
    r.Ok = true;
    r.StagedId = id;
    r.AbsPath = dataPath;
    r.FileName = name;
    r.SizeBytes = size;
    return r;
}

bool AttachmentStagingStore::Resolve(const std::string& stagedId, std::string& outAbsPath,
                                     std::uint64_t& outSizeBytes) {
    if (!IsStagedId(stagedId) || !RootIsSafe()) {
        return false;
    }
    try {
        // The id is 32 hex digits, so root/id cannot escape the root; the path is used as written (a
        // canonicalized path would already have followed a symbolic link).
        const fs::path entry = fs::u8path(RootDir()) / stagedId;
        if (IsLinkOrReparse(entry)) {
            return false;
        }
        std::string metaJson;
        StagedMeta meta;
        if (!ReadSmallFile((entry / kMetaFileName).u8string(), kMaxMetaBytes, metaJson) ||
            !ParseStagedMeta(metaJson, meta) || meta.Id != stagedId) {
            return false;
        }
        const fs::path p = entry / fs::u8path(meta.FileName);
        std::error_code ec;
        if (IsLinkOrReparse(p) || !fs::is_regular_file(fs::symlink_status(p, ec)) || ec) {
            return false;
        }
        const std::uintmax_t size = fs::file_size(p, ec);
        if (ec || static_cast<std::uint64_t>(size) != meta.SizeBytes) {
            return false;
        }
        outAbsPath = p.u8string();
        outSizeBytes = meta.SizeBytes;
        return true;
    } catch (const std::exception& ex) {
        LOG_WARN("AttachmentStagingStore::Resolve failed: %s", ex.what());
        return false;
    }
}

void AttachmentStagingStore::Remove(const std::string& stagedId) {
    if (!IsStagedId(stagedId) || !RootIsSafe()) {
        return;
    }
    try {
        // As written, not canonicalized: a link planted as the entry is unlinked, never followed.
        if (!RemoveEntryDirFlat(fs::u8path(RootDir()) / stagedId)) {
            LOG_WARN("AttachmentStagingStore: could not remove %s", stagedId.c_str());
        }
    } catch (const std::exception& ex) {
        LOG_WARN("AttachmentStagingStore: removing %s threw: %s", stagedId.c_str(), ex.what());
    }
}

std::size_t AttachmentStagingStore::SweepOrphans(const std::set<std::string>& referencedIds, std::int64_t nowSec) {
    const std::vector<std::string> doomed =
        SelectOrphans(ScanEntries(InFlightIds()), referencedIds, nowSec, kStagedOrphanGraceSec);
    for (const auto& id : doomed) {
        Remove(id);
    }
    if (!doomed.empty()) {
        LOG_INFO("AttachmentStagingStore: swept %zu unreferenced staged file(s)", doomed.size());
    }
    return doomed.size();
}

bool AttachmentStagingStore::EvictForSpace(const std::set<std::string>& referencedIds, std::int64_t sessionStartSec,
                                           std::uint64_t bytesNeeded) {
    std::lock_guard<std::mutex> serial(reserveMutex_);
    return EvictForSpaceSerialized(referencedIds, sessionStartSec, bytesNeeded);
}

bool AttachmentStagingStore::EvictForSpaceSerialized(const std::set<std::string>& referencedIds,
                                                     std::int64_t sessionStartSec, std::uint64_t bytesNeeded) {
    std::set<std::string> inFlight;
    std::uint64_t reserved = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        inFlight = inFlight_;
        reserved = reservedBytes_;
    }
    const std::uint64_t need = FitsStore(reserved, bytesNeeded, ~0ull) ? reserved + bytesNeeded : ~0ull;
    const std::vector<std::string> doomed =
        SelectEvictionsForSpace(ScanEntries(inFlight), referencedIds, sessionStartSec, need, limits_.StoreCapBytes);
    for (const auto& id : doomed) {
        Remove(id);
    }
    if (!doomed.empty()) {
        LOG_INFO("AttachmentStagingStore: evicted %zu older staged file(s) to make room", doomed.size());
    }
    return !doomed.empty();
}

} // namespace staging
} // namespace smatchet
