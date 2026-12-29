#include "Persistence/LocalCacheQueueLedger.h"

#include "FileIo.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "StringUtil.h"
#include "Tracker/TrackerHttpPure.h" // UrlEncode

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <random>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace smatchet {
namespace persistence {

namespace {

namespace fs = ghc::filesystem;

constexpr int kLedgerVersion = 1;
/// A state file holds a handful of short entries; anything larger is not ours.
constexpr std::size_t kMaxLedgerBytes = 256u * 1024u;
constexpr std::size_t kMaxLedgerEntries = 64;

/// Paths are UTF-8 on Windows but any bytes on POSIX, and JSON text must be valid UTF-8: stored percent-encoded.
std::string EncodePath(const std::string& path) { return UrlEncode(path); }

int HexDigit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

std::string DecodePath(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const int high = HexDigit(text[i + 1]);
            const int low = HexDigit(text[i + 2]);
            if (high >= 0 && low >= 0) {
                out += static_cast<char>((high << 4) | low);
                i += 2;
                continue;
            }
        }
        out += text[i];
    }
    return out;
}

#if !defined(_WIN32)
struct CloseFile {
    void operator()(std::FILE* file) const { (void)std::fclose(file); }
};
using ScopedFile = std::unique_ptr<std::FILE, CloseFile>;

/// Opens a regular file for reading: never through a link, and without waiting on a FIFO. Null (errno set) otherwise.
ScopedFile OpenRegularFile(const std::string& path, struct stat& info) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return ScopedFile();
    }
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        ::close(fd);
        errno = EINVAL;
        return ScopedFile();
    }
    ScopedFile file(::fdopen(fd, "rb"));
    if (!file) {
        ::close(fd);
    }
    return file;
}
#endif

bool HasControlCharacter(const std::string& text) {
    return std::any_of(text.begin(), text.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return u < 0x20 || u == 0x7f;
    });
}

/// "//server/share" in lower case for a network path, "" for any other; `device` is true for "//?/" and "//./".
std::string NetworkShareOf(const std::string& path, bool& device) {
    std::string text = path;
    std::replace(text.begin(), text.end(), '\\', '/');
    device = text.compare(0, 4, "//?/") == 0 || text.compare(0, 4, "//./") == 0;
    if (text.compare(0, 2, "//") != 0) {
        return std::string();
    }
    const std::size_t server = text.find('/', 2);
    const std::size_t share = server == std::string::npos ? server : text.find('/', server + 1);
    text.resize((std::min)(share, text.size()));
    return ToLowerAsciiCopy(text);
}

/// The names RebuildFreshAfterCorruption gives a file it moves aside: ".corrupt-" and then digits and dashes.
bool IsQuarantineSuffix(const std::string& suffix) {
    static const std::string kPrefix = ".corrupt-";
    return suffix.size() > kPrefix.size() && suffix.size() < 64 && suffix.compare(0, kPrefix.size(), kPrefix) == 0 &&
           suffix.find_first_not_of("0123456789-", kPrefix.size()) == std::string::npos;
}

/// State files hold absolute paths, whatever the working directory is when they are read.
std::string AbsolutePath(const std::string& path) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(fs::u8path(path), ec);
    return ec ? path : absolute.u8string();
}

/// The whole of a small file. `missing` is true when there is no such file. False on any other failure.
bool ReadSmallFile(const std::string& path, std::string& out, bool& missing) {
    missing = false;
    out.clear();
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(fs::u8path(path), ec);
    if (status.type() == fs::file_type::not_found) {
        missing = true;
        return false;
    }
    if (ec) {
        return false;
    }
    if (status.type() != fs::file_type::regular) {
        LOG_WARN("LocalCacheQueueLedger: '%s' is not a regular file; ignored", path.c_str());
        return true; // reads as malformed
    }
    std::string text(kMaxLedgerBytes + 1, '\0'); // one more than allowed, so an over-long file fails the parse cap
#if defined(_WIN32)
    fs::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) {
        return false;
    }
    in.read(&text[0], static_cast<std::streamsize>(text.size()));
    if (in.bad()) {
        return false;
    }
    text.resize(static_cast<std::size_t>(in.gcount()));
#else
    struct stat info;
    const ScopedFile in = OpenRegularFile(path, info);
    if (!in) {
        return false;
    }
    if (info.st_uid != ::geteuid()) {
        LOG_WARN("LocalCacheQueueLedger: '%s' is not a file of the current user; ignored", path.c_str());
        missing = true;
        return false;
    }
    text.resize(std::fread(&text[0], 1, text.size(), in.get()));
    if (std::ferror(in.get()) != 0) {
        return false;
    }
#endif
    out.swap(text);
    return true;
}

/// The array `key` of a current-version state file. False when the file could not be read; a missing or malformed file
/// yields an empty array.
bool ReadEntries(const std::string& path, const char* key, nlohmann::json& entries) {
    entries = nlohmann::json::array();
    std::string text;
    bool missing = false;
    if (!ReadSmallFile(path, text, missing)) {
        if (!missing) {
            LOG_WARN("LocalCacheQueueLedger: '%s' could not be read", path.c_str());
        }
        return missing;
    }
    std::string error;
    const nlohmann::json root = json_safe::ParseBounded(text, error, kMaxLedgerBytes);
    if (error.empty() && root.is_object()) {
        const nlohmann::json::const_iterator version = root.find("v");
        const nlohmann::json::const_iterator list = root.find(key);
        if (version != root.end() && version->is_number_integer() && version->get<int>() == kLedgerVersion &&
            list != root.end() && list->is_array() && list->size() <= kMaxLedgerEntries) {
            entries = *list;
            return true;
        }
    }
    LOG_ERROR("LocalCacheQueueLedger: '%s' is not a state file this version understands; ignored", path.c_str());
    return true;
}

bool WriteEntries(const std::string& path, const char* key, const nlohmann::json& entries, std::string& error) {
    if (entries.empty()) {
        std::error_code ec;
        fs::remove(fs::u8path(path), ec);
        if (ec) {
            error = ec.message();
            return false;
        }
        return true;
    }
    if (entries.size() > kMaxLedgerEntries) {
        error = "too many entries"; // a longer list would be read as none
        return false;
    }
    nlohmann::json root = nlohmann::json::object();
    root["v"] = kLedgerVersion;
    root[key] = entries;
    const std::string text = root.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    fileio::AtomicWriteOptions options;
    options.Durable = true; // the whole point is to survive a power loss
    return fileio::WriteFileAtomically(path, text.data(), text.size(), options, error);
}

std::string StringField(const nlohmann::json& entry, const char* key) {
    const nlohmann::json::const_iterator it = entry.find(key);
    return it != entry.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::int64_t IntField(const nlohmann::json& entry, const char* key) {
    const nlohmann::json::const_iterator it = entry.find(key);
    if (it == entry.end() || !it->is_number_integer()) {
        return 0;
    }
    if (it->is_number_unsigned() && it->get<std::uint64_t>() > static_cast<std::uint64_t>(kMaxQueueNumber)) {
        return kMaxQueueNumber;
    }
    return std::max<std::int64_t>(0, it->get<std::int64_t>());
}

bool ParseOwed(const std::string& dbPath, const nlohmann::json& entry, OwedQueueSource& out) {
    if (!entry.is_object()) {
        return false;
    }
    out.Token = StringField(entry, "token");
    out.Reason = StringField(entry, "reason");
    const std::string kind = StringField(entry, "kind");
    const std::string where = DecodePath(StringField(entry, kind == "quarantine" ? "suffix" : "path"));
    if (out.Token.empty() || where.empty()) {
        return false;
    }
    std::replace_if(
        out.Reason.begin(), out.Reason.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; }, ' ');
    if (kind == "quarantine") {
        if (!IsQuarantineSuffix(where)) {
            return false;
        }
        const nlohmann::json::const_iterator copies = entry.find("copies");
        if (copies != entry.end() && copies->is_array()) {
            for (nlohmann::json::const_iterator it = copies->begin(); it != copies->end(); ++it) {
                if (it->is_string()) {
                    out.Copies.push_back(it->get<std::string>());
                }
            }
        }
        out.SourceKind = OwedQueueSource::Kind::Quarantine;
        out.Main = dbPath + where;
        out.Wal = dbPath + "-wal" + where;
        return true;
    }
    if (kind == "legacy") {
        if (HasControlCharacter(where) || !fs::u8path(where).is_absolute()) {
            return false;
        }
        out.SourceKind = OwedQueueSource::Kind::Legacy;
        out.Main = where;
        out.Wal = where + "-wal";
        return true;
    }
    return false;
}

bool ParseCopy(const std::string& sourcePath, const nlohmann::json& entry, QueueCopyRecord& out) {
    if (!entry.is_object()) {
        return false;
    }
    out.Token = StringField(entry, "token");
    out.Target = DecodePath(StringField(entry, "target"));
    const nlohmann::json::const_iterator done = entry.find("done");
    out.Done = done != entry.end() && done->is_boolean() && done->get<bool>();
    const nlohmann::json::const_iterator continues = entry.find("continues");
    out.Continues = continues != entry.end() && continues->is_boolean() && continues->get<bool>();
    const nlohmann::json::const_iterator tables = entry.find("tables");
    if (out.Token.empty() || tables == entry.end() || !tables->is_object()) {
        return false;
    }
    if (!IsFollowableTarget(out.Target, sourcePath)) {
        LOG_WARN("LocalCacheQueueLedger: '%s' names a database that is not looked at",
                 QueueCopiedPath(sourcePath).c_str());
        out.Target.clear();
    }
    for (nlohmann::json::const_iterator it = tables->begin(); it != tables->end(); ++it) {
        if (it->is_object()) {
            CopiedQueueRows rows;
            rows.AfterId = IntField(*it, "after_id");
            rows.MaxId = IntField(*it, "max_id");
            rows.MaxCreatedAt = IntField(*it, "max_created");
            out.Tables[it.key()] = rows;
        }
    }
    return true;
}

nlohmann::json CopyEntry(const QueueCopyRecord& copy) {
    nlohmann::json tables = nlohmann::json::object();
    for (std::map<std::string, CopiedQueueRows>::const_iterator it = copy.Tables.begin(); it != copy.Tables.end();
         ++it) {
        nlohmann::json rows = nlohmann::json::object();
        rows["after_id"] = it->second.AfterId;
        rows["max_id"] = it->second.MaxId;
        rows["max_created"] = it->second.MaxCreatedAt;
        tables[it->first] = rows;
    }
    nlohmann::json entry = nlohmann::json::object();
    entry["token"] = copy.Token;
    entry["target"] = copy.Target.empty() ? std::string() : EncodePath(AbsolutePath(copy.Target));
    entry["done"] = copy.Done;
    entry["continues"] = copy.Continues;
    entry["tables"] = tables;
    return entry;
}

} // namespace

std::string NewQueueToken() {
    static std::atomic<unsigned> counter{0};
    unsigned long long noise = 0;
    try {
        std::random_device entropy; // may throw where the platform has no entropy source: time and the counter remain
        noise = (static_cast<unsigned long long>(entropy()) << 32) | entropy();
    } catch (const std::exception&) {
        noise = static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count());
    }
    char buffer[80];
    std::snprintf(buffer, sizeof(buffer), "%llx-%llx-%x",
                  static_cast<unsigned long long>(std::chrono::system_clock::now().time_since_epoch().count()), noise,
                  counter.fetch_add(1));
    return buffer;
}

std::string OwedQueuesPath(const std::string& dbPath) { return dbPath + ".queue-owed"; }
std::string QueueCopiedPath(const std::string& dbPath) { return dbPath + ".queue-copied"; }

bool ReadOwedQueues(const std::string& dbPath, std::vector<OwedQueueSource>& out) {
    out.clear();
    nlohmann::json entries;
    if (!ReadEntries(OwedQueuesPath(dbPath), "owed", entries)) {
        return false;
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        OwedQueueSource source;
        if (ParseOwed(dbPath, entries[i], source)) {
            out.push_back(source);
        } else {
            LOG_ERROR("LocalCacheQueueLedger: an entry of '%s' is not valid; ignored", OwedQueuesPath(dbPath).c_str());
        }
    }
    return true;
}

bool WriteOwedQueues(const std::string& dbPath, const std::vector<OwedQueueSource>& owed, std::string& error) {
    nlohmann::json entries = nlohmann::json::array();
    for (std::size_t i = 0; i < owed.size(); ++i) {
        nlohmann::json entry = nlohmann::json::object();
        entry["token"] = owed[i].Token;
        entry["reason"] = owed[i].Reason;
        if (owed[i].SourceKind == OwedQueueSource::Kind::Quarantine) {
            if (owed[i].Main.size() <= dbPath.size() || owed[i].Main.compare(0, dbPath.size(), dbPath) != 0) {
                error = "a quarantined file must sit beside its database";
                return false;
            }
            const std::string suffix = owed[i].Main.substr(dbPath.size());
            if (!IsQuarantineSuffix(suffix)) {
                error = "'" + suffix + "' is not the suffix of a quarantined file";
                return false;
            }
            entry["kind"] = "quarantine";
            entry["suffix"] = EncodePath(suffix);
            if (!owed[i].Copies.empty()) {
                entry["copies"] = owed[i].Copies;
            }
        } else {
            entry["kind"] = "legacy";
            entry["path"] = EncodePath(AbsolutePath(owed[i].Main));
        }
        entries.push_back(entry);
    }
    return WriteEntries(OwedQueuesPath(dbPath), "owed", entries, error);
}

bool ReadQueueCopies(const std::string& sourcePath, std::vector<QueueCopyRecord>& out) {
    out.clear();
    nlohmann::json entries;
    if (!ReadEntries(QueueCopiedPath(sourcePath), "copies", entries)) {
        return false;
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        QueueCopyRecord record;
        if (ParseCopy(sourcePath, entries[i], record)) {
            out.push_back(record);
        }
    }
    return true;
}

bool WriteQueueCopies(const std::string& sourcePath, const std::vector<QueueCopyRecord>& copies, std::string& error) {
    nlohmann::json entries = nlohmann::json::array();
    // Newest first: beyond the cap the oldest are dropped, which only count when none of the newer copies was made.
    for (std::size_t i = 0; i < (std::min)(copies.size(), kMaxLedgerEntries); ++i) {
        entries.push_back(CopyEntry(copies[i]));
    }
    return WriteEntries(QueueCopiedPath(sourcePath), "copies", entries, error);
}

std::string EncodeQueueCopy(const QueueCopyRecord& copy) { return CopyEntry(copy).dump(); }

bool DecodeQueueCopy(const std::string& text, const std::string& beside, QueueCopyRecord& out) {
    std::string error;
    const nlohmann::json entry = json_safe::ParseBounded(text, error, kMaxLedgerBytes);
    return error.empty() && ParseCopy(beside, entry, out);
}

bool IsFollowableTarget(const std::string& target, const std::string& sourcePath) {
    if (target.empty() || HasControlCharacter(target) || !fs::u8path(target).is_absolute()) {
        return false;
    }
    bool device = false;
    const std::string share = NetworkShareOf(target, device);
    if (share.empty()) {
        return true;
    }
    bool sourceDevice = false;
    return !device && share == NetworkShareOf(sourcePath, sourceDevice);
}

#if defined(_WIN32)

bool CopyFilePrivately(const std::string& from, const std::string& to, std::string& error) {
    // The copy inherits the folder's access list, as every file the cache makes there.
    std::error_code ec;
    if (fs::symlink_status(fs::u8path(from), ec).type() != fs::file_type::regular) {
        error = "'" + from + "' is not a regular file";
        return false;
    }
    const bool copied = fs::copy_file(fs::u8path(from), fs::u8path(to), ec);
    if (!copied) {
        error = ec ? ec.message() : "'" + to + "' exists";
    }
    return copied;
}

#else

bool CopyFilePrivately(const std::string& from, const std::string& to, std::string& error) {
    struct stat info;
    const ScopedFile in = OpenRegularFile(from, info);
    const int fd = in ? ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600) : -1;
    if (fd < 0) {
        error = std::generic_category().message(errno);
        return false;
    }
    ScopedFile out(::fdopen(fd, "wb"));
    bool copied = out != nullptr;
    if (!out) {
        ::close(fd);
    }
    std::vector<char> buffer(256u * 1024u);
    for (std::size_t got = 1; copied && got != 0;) {
        got = std::fread(buffer.data(), 1, buffer.size(), in.get());
        copied = std::ferror(in.get()) == 0 && std::fwrite(buffer.data(), 1, got, out.get()) == got;
    }
    if (out) {
        copied = std::fclose(out.release()) == 0 && copied; // the last block may only fail here
    }
    if (!copied) {
        error = std::generic_category().message(errno);
        (void)::unlink(to.c_str());
    }
    return copied;
}

#endif

std::string EncodeLedgerPath(const std::string& path) { return EncodePath(AbsolutePath(path)); }
std::string DecodeLedgerPath(const std::string& text) { return DecodePath(text); }

bool MarkQueueCopyDone(const std::string& sourcePath, const std::string& token) {
    std::vector<QueueCopyRecord> copies;
    if (!ReadQueueCopies(sourcePath, copies)) {
        return false;
    }
    bool changed = false;
    for (std::size_t i = 0; i < copies.size(); ++i) {
        if (copies[i].Token == token && !copies[i].Done) {
            copies[i].Done = true;
            changed = true;
        }
    }
    std::string error;
    if (changed && !WriteQueueCopies(sourcePath, copies, error)) {
        LOG_WARN("LocalCacheQueueLedger: could not note beside '%s' that its queue was copied: %s", sourcePath.c_str(),
                 error.c_str());
        return false;
    }
    return true;
}

#if defined(_WIN32)

FileLease::Result FileLease::TryAcquire(const std::string& path, std::unique_ptr<FileLease>& out) {
    // No sharing: a second open fails while this handle lives, and the file goes with the last handle.
    const HANDLE handle = ::CreateFileW(fs::u8path(path).wstring().c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE |
                                            FILE_FLAG_OPEN_REPARSE_POINT, // never delete what a link points to
                                        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = ::GetLastError();
        // A file being deleted answers "access denied" for a moment; a directory that refuses every file does so for
        // ever, and the caller then learns it from its own next write.
        return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION ? Result::InUse : Result::Unavailable;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (::GetFileInformationByHandle(handle, &info) == 0 ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        ::CloseHandle(handle);
        return Result::Unavailable;
    }
    out = std::make_unique<FileLease>(Key(), static_cast<void*>(handle));
    return Result::Held;
}

FileLease::~FileLease() { ::CloseHandle(static_cast<HANDLE>(handle_)); }

#else

FileLease::Result FileLease::TryAcquire(const std::string& path, std::unique_ptr<FileLease>& out) {
    // The holder removes the file before it unlocks, so a lock can land on a file that is no longer at `path`: check,
    // and try again on the new one.
    for (int attempt = 0; attempt < 16; ++attempt) {
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) {
            return Result::Unavailable;
        }
        if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            const int error = errno;
            ::close(fd);
            return error == EWOULDBLOCK ? Result::InUse : Result::Unavailable;
        }
        struct stat locked;
        struct stat current;
        if (::fstat(fd, &locked) == 0 && ::stat(path.c_str(), &current) == 0 && locked.st_ino == current.st_ino &&
            locked.st_dev == current.st_dev) {
            out = std::make_unique<FileLease>(Key(), fd, path);
            return Result::Held;
        }
        ::close(fd);
    }
    return Result::InUse;
}

FileLease::~FileLease() {
    (void)::unlink(path_.c_str());
    ::close(fd_); // releases the lock
}

#endif

} // namespace persistence
} // namespace smatchet
