#include "AttachmentStagingStore.h"

#include "AttachmentCachePure.h"
#include "Commands/PathConfinement.h"
#include "Config/TunableLimits.h"
#include "FileIo.h"
#include "FileTimeSeconds.h"
#include "Logger.h"
#include "Sha256.h"

#include <ghc/filesystem.hpp>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <random>
#include <system_error>
#include <thread>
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
#include <dirent.h>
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

/// What a path is, for the link checks: `Unknown` when it exists but could not be inspected.
enum class LinkState { NotLink, Link, Unknown };

/// Whether `p` itself is a symbolic link, a junction or any other name-surrogate reparse point. ghc-filesystem
/// reports a junction as a plain directory, so a recursive delete would walk into whatever it points at: every
/// delete in this store checks this first and unlinks such an entry instead of entering it.
LinkState LinkStateOf(const fs::path& p) {
#if defined(_WIN32)
    const std::wstring wide = p.wstring();
    const DWORD attrs = GetFileAttributesW(wide.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? LinkState::NotLink : LinkState::Unknown;
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        return LinkState::NotLink;
    }
    // Only a name surrogate (symbolic link, junction) redirects; a cloud placeholder or deduplicated file is
    // an ordinary file. When the tag cannot be read the answer is Unknown (callers that delete fail closed).
    HANDLE h = CreateFileW(wide.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return LinkState::Unknown;
    }
    FILE_ATTRIBUTE_TAG_INFO tag{};
    const bool tagOk = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) != 0;
    CloseHandle(h);
    if (!tagOk) {
        return LinkState::Unknown;
    }
    return IsRefusedReparseTag(tag.ReparseTag) ? LinkState::Link : LinkState::NotLink;
#else
    // POSIX opens and removals here use O_NOFOLLOW / AT_SYMLINK_NOFOLLOW / unlinkat, so a failed lstat only
    // needs to be reported, not guarded against.
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0) {
        return errno == ENOENT ? LinkState::NotLink : LinkState::Unknown;
    }
    return S_ISLNK(st.st_mode) ? LinkState::Link : LinkState::NotLink;
#endif
}

/// Fails closed: a path that could not be inspected counts as a link.
bool IsLinkOrReparse(const fs::path& p) { return LinkStateOf(p) != LinkState::NotLink; }

#if defined(_WIN32)

/// Removes the files and links directly inside `dir` (never entering a link or a nested directory).
void RemoveEntryChildren(const fs::path& dir) {
    std::error_code ec;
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
}

/// Delete one entry directory without ever recursing: a link (at the entry or inside it) is unlinked, never
/// entered; files are removed; a nested real directory is left, so the entry stays and the failure is logged.
/// The entry is held open without delete sharing while its children are removed, so it cannot be renamed
/// away and replaced by a junction between the check and the deletes.
bool RemoveEntryDirFlat(const fs::path& dir) {
    std::error_code ec;
    const std::wstring wide = dir.wstring();
    // FILE_LIST_DIRECTORY, not only FILE_READ_ATTRIBUTES: Windows ignores the share mode of an attribute-only
    // handle, so without data access the missing FILE_SHARE_DELETE would not block a rename.
    HANDLE hold =
        CreateFileW(wide.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (hold == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
    }
    FILE_ATTRIBUTE_TAG_INFO tag{};
    const bool tagOk = GetFileInformationByHandleEx(hold, FileAttributeTagInfo, &tag, sizeof(tag)) != 0;
    const bool isLink =
        !tagOk || ((tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && IsRefusedReparseTag(tag.ReparseTag));
    const bool isDir = tagOk && (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (!isLink && isDir) {
        RemoveEntryChildren(dir);
    }
    CloseHandle(hold);
    fs::remove(dir, ec); // a link is unlinked, never followed
    return !ec;
}

#else

/// Delete one entry directory without ever recursing, through a descriptor opened without following a link:
/// a link at the entry is unlinked; inside it, files and links are unlinked relative to that descriptor and a
/// nested real directory is left (so the entry stays). A rename-and-swap of the entry cannot redirect it.
bool RemoveEntryDirFlat(const fs::path& dir) {
    const int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) {
        if (errno == ENOENT) {
            return true;
        }
        // A link (ELOOP; EMLINK on the BSDs; ENOTDIR) is unlinked, never followed; any other failure is reported.
        return (errno == ELOOP || errno == EMLINK || errno == ENOTDIR) && ::unlink(dir.c_str()) == 0;
    }
    DIR* d = ::fdopendir(dfd);
    if (d == nullptr) {
        ::close(dfd);
        return false;
    }
    // Names first, then unlink: removing entries while readdir walks can skip some on a few filesystems.
    std::vector<std::string> names;
    while (const struct dirent* ent = ::readdir(d)) {
        if (std::strcmp(ent->d_name, ".") != 0 && std::strcmp(ent->d_name, "..") != 0) {
            names.emplace_back(ent->d_name);
        }
    }
    for (const std::string& name : names) {
        struct stat st{};
        if (::fstatat(dfd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode)) {
            ::unlinkat(dfd, name.c_str(), 0);
        }
    }
    ::closedir(d); // also closes dfd
    return ::rmdir(dir.c_str()) == 0;
}

#endif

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

    /// With `exclusive`, the file must have a single name and, on Windows, nothing else may write, rename or
    /// delete it while it is open.
    bool Open(const std::string& pathUtf8, std::string& outError, bool exclusive = false);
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

bool SourceFile::Open(const std::string& pathUtf8, std::string& outError, bool exclusive) {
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
    h_ = CreateFileW(wide.c_str(), GENERIC_READ, exclusive ? FILE_SHARE_READ : share, nullptr, OPEN_EXISTING,
                     FILE_FLAG_SEQUENTIAL_SCAN | sqos, nullptr);
    if (h_ == INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
        outError = "The file could not be opened.";
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const bool oneName = !exclusive || (GetFileInformationByHandle(h_, &info) && info.nNumberOfLinks == 1);
    const bool same = oneName && SameFile(probe, h_) && GetFileType(h_) == FILE_TYPE_DISK;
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

bool SourceFile::Open(const std::string& pathUtf8, std::string& outError, bool exclusive) {
    // O_NONBLOCK so a FIFO cannot block the open; it is cleared once the descriptor is known to be a file.
    fd_ = ::open(pathUtf8.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd_ < 0) {
        outError = errno == ELOOP ? "Links to files cannot be attached; attach the file itself."
                                  : "The file could not be opened.";
        return false;
    }
    struct stat st{};
    if (::fstat(fd_, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || (exclusive && st.st_nlink != 1)) {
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

/// The `.part` file a copy is written to: created new and exclusive (never an existing file, never through a
/// link planted at its name), owner-only on POSIX from the start.
class PartFile {
  public:
    PartFile() = default;
    PartFile(const PartFile&) = delete;
    PartFile& operator=(const PartFile&) = delete;
    ~PartFile() { Close(); }

#if defined(_WIN32)
    bool Create(const fs::path& path) {
        h_ = CreateFileW(path.wstring().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        return h_ != INVALID_HANDLE_VALUE;
    }
    bool Write(const unsigned char* data, std::size_t n) {
        while (n > 0) {
            DWORD wrote = 0;
            if (!WriteFile(h_, data, static_cast<DWORD>(n), &wrote, nullptr) || wrote == 0) {
                return false;
            }
            data += wrote;
            n -= wrote;
        }
        return true;
    }
    bool Close() {
        const bool ok = h_ == INVALID_HANDLE_VALUE || CloseHandle(h_) != 0;
        h_ = INVALID_HANDLE_VALUE;
        return ok;
    }

  private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    bool Create(const fs::path& path) {
        fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        return fd_ >= 0;
    }
    bool Write(const unsigned char* data, std::size_t n) {
        while (n > 0) {
            const ssize_t wrote = ::write(fd_, data, n);
            if (wrote < 0 && errno == EINTR) {
                continue;
            }
            if (wrote <= 0) {
                return false;
            }
            data += wrote;
            n -= static_cast<std::size_t>(wrote);
        }
        return true;
    }
    bool Close() {
        const bool ok = fd_ < 0 || ::close(fd_) == 0;
        fd_ = -1;
        return ok;
    }

  private:
    int fd_ = -1;
#endif
};

/// Copies `src` into `part` in chunks, hashing as it goes; `cancel` is checked between chunks. The copy must
/// end at exactly the size the open handle reported: a file that grows past it (or past `maxBytes`) or that
/// ends short of it changed while it was copied, and is refused.
bool CopyToPart(SourceFile& src, const fs::path& part, std::uint64_t maxBytes, const std::atomic<bool>* cancel,
                std::uint64_t& outCopied, smatchet::hashing::Sha256Stream& hash, std::string& outError) {
    PartFile out;
    if (!out.Create(part)) {
        return false;
    }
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
        if (!out.Write(buf.data(), static_cast<std::size_t>(got))) {
            return false;
        }
    }
    if (outCopied != src.Size()) {
        outError = "The file changed while it was being prepared; try again.";
        return false;
    }
    return out.Close();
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

AttachmentStagingStore::AttachmentStagingStore(std::string userDataDir, std::int64_t sessionStartSec)
    : userDataDir_(std::move(userDataDir)), sessionStartSec_(sessionStartSec), fixedLimits_(false), limits_() {}

AttachmentStagingStore::AttachmentStagingStore(std::string userDataDir, std::int64_t sessionStartSec,
                                               StagingLimits limits)
    : userDataDir_(std::move(userDataDir)), sessionStartSec_(sessionStartSec), fixedLimits_(true), limits_(limits) {}

StagingLimits AttachmentStagingStore::Limits() const { return fixedLimits_ ? limits_ : StagingLimits::FromTunables(); }

void AttachmentStagingStore::SetReferencedIdsProvider(std::function<bool(std::set<std::string>&)> provider,
                                                      StagedCopyLeases* leases) {
    std::lock_guard<std::mutex> lock(mutex_);
    referencedProvider_ = std::move(provider);
    leases_ = leases;
}

void AttachmentStagingStore::SetOwner(const std::string& owner) {
    std::lock_guard<std::mutex> lock(mutex_);
    owner_ = owner;
}

std::string AttachmentStagingStore::Owner() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return owner_;
}

std::string AttachmentStagingStore::RootDir() const { return (fs::u8path(userDataDir_) / kStagingSubdir).u8string(); }

bool AttachmentStagingStore::RootIsSafe() const {
    const fs::path root = fs::u8path(RootDir());
    const LinkState state = LinkStateOf(root);
    if (state != LinkState::NotLink) {
        LOG_WARN("AttachmentStagingStore: the store folder %s; staging is turned off",
                 state == LinkState::Link ? "is a link" : "could not be checked");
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
    if (ec) {
        return false;
    }
#if defined(_WIN32)
    // create_directory is false when the directory already exists: an id collision is never reused.
    return fs::create_directory(fs::u8path(outDir), ec) && !ec;
#else
    // Owner-only from the start, so other users cannot list the staged file names; EEXIST refuses a reused id.
    std::error_code permEc;
    fs::permissions(fs::u8path(RootDir()), fs::perms::owner_all, permEc);
    if (permEc) {
        LOG_WARN("AttachmentStagingStore: the store folder could not be made owner-only (%d)", permEc.value());
    }
    return ::mkdir(outDir.c_str(), 0700) == 0;
#endif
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
    const std::string owner = Owner();
    std::error_code ec;
    for (fs::directory_iterator it(fs::u8path(RootDir()), ec), end; !ec && it != end; it.increment(ec)) {
        StagedEntryInfo info;
        info.Id = it->path().filename().u8string();
        if (!IsStagedId(info.Id) || excludeIds.count(info.Id) != 0) {
            continue;
        }
        std::error_code entryEc;
        // A link planted where an entry belongs is listed with no metadata and time 0, so the sweep unlinks it.
        // An entry that could not be inspected (a transient lock) is skipped this pass, never deleted.
        const LinkState state = LinkStateOf(it->path());
        if (state == LinkState::Unknown) {
            continue;
        }
        if (state == LinkState::Link) {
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
            info.OtherOwner = meta.Owner != owner;
        } else {
            std::error_code timeEc;
            const auto written = fs::last_write_time(it->path(), timeEc);
            info.CreatedAtSec = timeEc ? 0 : smatchet::filetime::ToEpochSeconds(written);
        }
        for (fs::directory_iterator f(it->path(), entryEc), fend; !entryEc && f != fend; f.increment(entryEc)) {
            std::error_code sizeEc;
            // Counted unless it is a link: a file that could not be inspected still takes space.
            if (LinkStateOf(f->path()) != LinkState::Link &&
                fs::is_regular_file(fs::symlink_status(f->path(), sizeEc))) {
                const std::uintmax_t size = fs::file_size(f->path(), sizeEc);
                info.SizeBytes += sizeEc ? 0u : static_cast<std::uint64_t>(size);
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

void AttachmentStagingStore::AdoptReferenced(const std::set<std::string>& referencedIds) {
    if (referencedIds.empty() || !RootIsSafe()) {
        return;
    }
    const std::string owner = Owner();
    for (const std::string& id : referencedIds) {
        std::string metaPath;
        std::string metaJson;
        StagedMeta meta;
        if (!IsStagedId(id) || LinkStateOf(fs::u8path(RootDir()) / id) != LinkState::NotLink ||
            !ResolveEntryPath(id + "/" + kMetaFileName, metaPath) ||
            !ReadSmallFile(metaPath, kMaxMetaBytes, metaJson) || !ParseStagedMeta(metaJson, meta) || meta.Id != id ||
            meta.Owner == owner) {
            continue;
        }
        meta.Owner = owner;
        metaJson = SerializeStagedMeta(meta);
        smatchet::fileio::AtomicWriteOptions options;
        options.Durable = true;
        std::string error;
        if (metaJson.empty() ||
            !smatchet::fileio::WriteFileAtomically(metaPath, metaJson.data(), metaJson.size(), options, error)) {
            LOG_WARN("AttachmentStagingStore: %s keeps its old owner: %s", id.c_str(), error.c_str());
        }
    }
}

bool AttachmentStagingStore::ReserveSpace(const std::string& id, std::uint64_t bytes, std::string& outError) {
    std::lock_guard<std::mutex> serial(reserveMutex_);
    const std::uint64_t capBytes = Limits().StoreCapBytes;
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
        if (FitsStore(used, reserved, capBytes) && FitsStore(used + reserved, bytes, capBytes)) {
            std::lock_guard<std::mutex> lock(mutex_);
            reservedBytes_ += bytes;
            inFlight_.insert(id);
            return true;
        }
        std::set<std::string> referenced;
        std::unique_lock<std::mutex> noNewLease;
        if (attempt == 0 && CollectInUse(noNewLease, referenced)) {
            EvictForSpaceSerialized(referenced, sessionStartSec_, bytes);
        }
    }
    outError = "Attachments waiting to be sent already use " + MiBText(capBytes) + "; send or remove some first.";
    return false;
}

void AttachmentStagingStore::ReleaseSpace(const std::string& id, std::uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    reservedBytes_ = reservedBytes_ >= bytes ? reservedBytes_ - bytes : 0;
    inFlight_.erase(id);
}

StageResult AttachmentStagingStore::StageFromPath(const std::string& srcUtf8, StageOrigin origin,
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

StageResult AttachmentStagingStore::StageFromPathImpl(const std::string& srcUtf8, StageOrigin origin,
                                                      const std::atomic<bool>* cancel) {
    StageResult r;
    const StagingLimits limits = Limits();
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
    if (src.Size() > limits.MaxFileBytes) {
        r.Error = "The file is larger than the " + MiBText(limits.MaxFileBytes) + " attachment limit.";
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
    bool copiedOk = CopyToPart(src, part, limits.MaxFileBytes, cancel, copied, hash, r.Error);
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
    meta.Origin = StageOriginName(origin);
    meta.CreatedAtSec = NowSec();
    meta.Owner = Owner();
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
    LOG_INFO("AttachmentStagingStore: staged %s (%llu bytes, %s)", id.c_str(), static_cast<unsigned long long>(copied),
             StageOriginName(origin));
    r.Ok = true;
    r.StagedId = id;
    r.AbsPath = dataPath;
    r.FileName = fileName;
    r.SizeBytes = copied;
    r.Sha256 = meta.Sha256;
    return r;
}

StageResult AttachmentStagingStore::StageFromBytes(const std::vector<unsigned char>& bytes, const std::string& fileName,
                                                   StageOrigin origin) {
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
                                                       const std::string& fileName, StageOrigin origin) {
    StageResult r;
    const StagingLimits limits = Limits();
    const auto size = static_cast<std::uint64_t>(bytes.size());
    if (size > limits.MaxFileBytes) {
        r.Error = "The image is larger than the " + MiBText(limits.MaxFileBytes) + " attachment limit.";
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
    meta.Origin = StageOriginName(origin);
    meta.CreatedAtSec = NowSec();
    meta.Owner = Owner();
    const std::string metaJson = SerializeStagedMeta(meta);
    smatchet::fileio::AtomicWriteOptions options;
    options.Durable = true;
    std::string writeErr;
    const bool ok =
        !metaJson.empty() &&
        smatchet::fileio::WriteFileAtomically(dataPath, bytes.data(), bytes.size(), options, writeErr) &&
        smatchet::fileio::WriteFileAtomically(metaPath, metaJson.data(), metaJson.size(), options, writeErr);
    if (!ok) {
        r.Error = "The image could not be prepared.";
        LOG_WARN("AttachmentStagingStore: staging %s failed: %s", id.c_str(), writeErr.c_str());
        return r;
    }
    guard.Commit();
    LOG_INFO("AttachmentStagingStore: staged %s (%llu bytes, %s)", id.c_str(), static_cast<unsigned long long>(size),
             StageOriginName(origin));
    r.Ok = true;
    r.StagedId = id;
    r.AbsPath = dataPath;
    r.FileName = name;
    r.SizeBytes = size;
    r.Sha256 = meta.Sha256;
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

bool AttachmentStagingStore::HasEntryDir(const std::string& stagedId) const {
    std::error_code ec;
    return IsStagedId(stagedId) && fs::is_directory(fs::symlink_status(fs::u8path(RootDir()) / stagedId, ec));
}

bool AttachmentStagingStore::OpenVerified(const std::string& stagedId, std::uint64_t expectedSize,
                                          const std::string& expectedSha256, VerifiedStagedFile& out) {
    std::string path;
    std::uint64_t size = 0;
    // A virus scanner or a sync tool can hold the copy for a moment, and on Windows its metadata cannot be opened while
    // AdoptReferenced replaces it: neither is a changed file.
    constexpr int kOpenTries = 4;
    bool resolved = Resolve(stagedId, path, size);
    for (int i = 1; !resolved && i < kOpenTries && HasEntryDir(stagedId); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        resolved = Resolve(stagedId, path, size);
    }
    if (!resolved || size != expectedSize) {
        return false;
    }
    const auto file = std::make_shared<SourceFile>();
    std::string error;
    bool opened = file->Open(path, error, /*exclusive=*/true);
    for (int i = 1; !opened && i < kOpenTries; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        opened = file->Open(path, error, /*exclusive=*/true);
    }
    if (!opened || file->Size() != expectedSize) {
        LOG_WARN("AttachmentStagingStore: %s could not be opened for upload: %s", stagedId.c_str(), error.c_str());
        return false;
    }
    smatchet::hashing::Sha256Stream hash;
    std::vector<unsigned char> buf(kCopyChunkBytes);
    std::uint64_t total = 0;
    for (;;) {
        const long long got = file->Read(buf.data(), buf.size());
        if (got < 0) {
            return false;
        }
        if (got == 0) {
            break;
        }
        total += static_cast<std::uint64_t>(got);
        if (total > expectedSize) {
            return false;
        }
        hash.Update(buf.data(), static_cast<std::size_t>(got));
    }
    if (total != expectedSize || hash.FinalHex() != expectedSha256) {
        LOG_WARN("AttachmentStagingStore: %s is not the file that was staged; not uploading it", stagedId.c_str());
        return false;
    }
    out.AbsPath = path;
    out.Hold = file;
    return true;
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

bool AttachmentStagingStore::CollectInUse(std::unique_lock<std::mutex>& noNewLease, std::set<std::string>& out) {
    std::function<bool(std::set<std::string>&)> provider;
    StagedCopyLeases* leases = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        provider = referencedProvider_;
        leases = leases_;
    }
    if (leases != nullptr) {
        noNewLease = leases->LockForDeletion();
        leases->AddLeased(out); // before the queues: a lease goes only once its row is written
    }
    return provider && provider(out);
}

bool AttachmentStagingStore::SweepUnused(std::int64_t nowSec, std::size_t& outRemoved) {
    outRemoved = 0;
    std::set<std::string> inUse;
    std::unique_lock<std::mutex> noNewLease;
    if (!CollectInUse(noNewLease, inUse)) {
        return false;
    }
    outRemoved = SweepOrphans(inUse, nowSec);
    return true;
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
        SelectEvictionsForSpace(ScanEntries(inFlight), referencedIds, sessionStartSec, need, Limits().StoreCapBytes);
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
