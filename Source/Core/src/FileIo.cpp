// FileIo — implementation of the layer-0 filesystem primitives declared in FileIo.h.
//
// The Win32 branches are NOT exercised by the Linux portability lane, so keep the two branches structurally parallel.

#include "FileIo.h"

#include "Logger.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace smatchet {
namespace fileio {

#if defined(_WIN32)
// The single definition in the codebase; `config_detail::Utf8ToWide` now delegates here.
std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty())
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 1)
        return std::wstring();
    std::wstring w(static_cast<std::size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}

std::string PathToUtf8(const std::string& path) {
    const int bytes = static_cast<int>(path.size());
    if (path.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), bytes, nullptr, 0) > 0) {
        return path;
    }
    const int wideLen = MultiByteToWideChar(CP_ACP, 0, path.data(), bytes, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>((std::max)(wideLen, 0)), L'\0');
    if (wideLen <= 0 || MultiByteToWideChar(CP_ACP, 0, path.data(), bytes, &wide[0], wideLen) != wideLen) {
        return path;
    }
    const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>((std::max)(utf8Len, 0)), '\0');
    if (utf8Len <= 0 ||
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, &utf8[0], utf8Len, nullptr, nullptr) != utf8Len) {
        return path;
    }
    return utf8;
}
#else
std::string PathToUtf8(const std::string& path) { return path; }
#endif

namespace {

constexpr const char* kTempMarker = ".part-";
// A write retries with a fresh suffix when the exclusive create finds the name taken (a stale temp whose
// pid was reused, or a name planted by another local user); more than this many collisions is hostile.
constexpr int kMaxTempCollisions = 8;
#if defined(_WIN32)
// How often, and how far apart, a publish that found the target busy is tried again: 60 ms in all.
constexpr int kPublishRetries = 6;
constexpr DWORD kPublishRetryPauseMs = 10;
#endif
// Chunk size for streaming compares; large enough to amortise syscalls, small enough to allocate per call.
constexpr std::size_t kCompareChunkBytes = 64 * 1024;
// Test seam (SetDataSyncFaultForTest): when not None, the Durable data sync reports that fault without
// calling the OS.
std::atomic<int> g_dataSyncFaultForTest(static_cast<int>(DataSyncFaultForTest::None));
// One warning per process for a filesystem without data sync; config saves are frequent.
std::atomic<bool> g_warnedDataSyncUnsupported(false);

DataSyncFaultForTest InjectedDataSyncFault() {
    return static_cast<DataSyncFaultForTest>(g_dataSyncFaultForTest.load(std::memory_order_relaxed));
}

void WarnDataSyncUnsupportedOnce(unsigned long code) {
    if (!g_warnedDataSyncUnsupported.exchange(true, std::memory_order_relaxed)) {
        LOG_WARN("FileIo: this filesystem does not support data sync / write-through (code=%lu); durable writes "
                 "publish without it",
                 code);
    }
}

std::uint64_t CurrentProcessId() {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

bool AllDigits(const std::string& s, std::size_t from, std::size_t to) {
    if (from >= to) {
        return false;
    }
    for (std::size_t i = from; i < to; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
    }
    return true;
}

#if defined(_WIN32)
std::string Win32ErrorText(const char* what) {
    return std::string(what) + " failed, err=" + std::to_string(static_cast<unsigned long>(GetLastError()));
}

// Writes `size` bytes, honouring WriteFile's DWORD length limit.
bool WriteAllHandle(HANDLE h, const char* data, std::size_t size) {
    constexpr std::size_t kMaxChunk = 1u << 30;
    while (size > 0) {
        const DWORD chunk = static_cast<DWORD>(size < kMaxChunk ? size : kMaxChunk);
        DWORD written = 0;
        if (!WriteFile(h, data, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        data += written;
        size -= written;
    }
    return true;
}

// FlushFileBuffers behind the test seam; on failure GetLastError() carries the reason. A handle whose
// filesystem has no flush (IsDataSyncUnsupportedWin32Error) counts as flushed, with `unsupportedOut` set:
// no write there can be durable, so the caller also skips the write-through move.
bool FlushFileData(HANDLE h, bool& unsupportedOut) {
    unsupportedOut = false;
    const DataSyncFaultForTest fault = InjectedDataSyncFault();
    bool ok = false;
    if (fault == DataSyncFaultForTest::IoError) {
        SetLastError(ERROR_WRITE_FAULT);
    } else if (fault == DataSyncFaultForTest::Unsupported) {
        SetLastError(ERROR_INVALID_FUNCTION);
    } else {
        ok = FlushFileBuffers(h) != 0;
    }
    if (!ok) {
        const DWORD err = GetLastError();
        if (IsDataSyncUnsupportedWin32Error(err)) {
            WarnDataSyncUnsupportedOnce(static_cast<unsigned long>(err));
            unsupportedOut = true;
            return true;
        }
    }
    return ok;
}

bool WriteFileAtomicallyImpl(const std::string& path, const void* data, std::size_t size,
                             const AtomicWriteOptions& options, std::string& errOut) {
    const std::wstring wDst = Utf8ToWide(path);
    if (wDst.empty()) {
        errOut = "path is empty or not valid UTF-8";
        return false;
    }
    std::string tmp;
    std::wstring wTmp;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < kMaxTempCollisions && h == INVALID_HANDLE_VALUE; ++attempt) {
        tmp = path + UniqueTempSuffix();
        wTmp = Utf8ToWide(tmp);
        if (wTmp.empty()) {
            errOut = "temp path is not valid UTF-8";
            return false;
        }
        h = CreateFileW(wTmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS &&
            GetLastError() != ERROR_ALREADY_EXISTS) {
            errOut = Win32ErrorText("CreateFileW(temp)");
            return false;
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        errOut = "could not create a unique temp file";
        return false;
    }
    bool ok = WriteAllHandle(h, static_cast<const char*>(data), size);
    bool flushUnsupported = false;
    if (!ok) {
        errOut = Win32ErrorText("WriteFile");
    } else if (options.Durable && !FlushFileData(h, flushUnsupported)) {
        // A Durable publish must not replace the old file with bytes that may not be on disk.
        ok = false;
        errOut = Win32ErrorText("FlushFileBuffers");
    }
    if (!CloseHandle(h) && ok) {
        ok = false;
        errOut = Win32ErrorText("CloseHandle");
    }
    if (!ok) {
        DeleteFileW(wTmp.c_str());
        return false;
    }
    const DWORD flags = static_cast<DWORD>(PublishMoveFlags(options.Durable, flushUnsupported));
    bool moved = MoveFileExW(wTmp.c_str(), wDst.c_str(), flags) != 0;
    DWORD moveErr = moved ? 0 : GetLastError();
    // Another process that reads `path` just now (a virus scanner, a second instance) can refuse the replace.
    for (int again = 0; again < kPublishRetries && IsFileBusyWin32Error(moveErr); ++again) {
        Sleep(kPublishRetryPauseMs);
        moved = MoveFileExW(wTmp.c_str(), wDst.c_str(), flags) != 0;
        moveErr = moved ? 0 : GetLastError();
    }
    if (!moved && ShouldRetryMoveWithoutWriteThrough(flags, moveErr)) {
        // A volume whose flush succeeded can still refuse the write-through move as unsupported. The data is
        // already flushed and write-through only guards the rename itself, so publish without it.
        WarnDataSyncUnsupportedOnce(static_cast<unsigned long>(moveErr));
        moved = MoveFileExW(wTmp.c_str(), wDst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    }
    if (!moved) {
        errOut = Win32ErrorText("MoveFileExW");
        DeleteFileW(wTmp.c_str());
        return false;
    }
    return true;
}
#else
// write(2) can return short or be interrupted, so it loops; the exclusive open needs no EINTR retry.
bool WriteAllFd(int fd, const char* data, std::size_t size, int& errnoOut) {
    while (size > 0) {
        const ssize_t n = ::write(fd, data, size);
        if (n < 0) {
            if (errno == EINTR) {
                continue; // interrupted before any byte moved — retry the same chunk.
            }
            errnoOut = errno;
            return false;
        }
        data += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

// fsync behind the test seam; on failure `errnoOut` carries the reason. A filesystem without fsync
// (IsDataSyncUnsupportedErrno) counts as synced: no write there can be durable.
bool SyncFileData(int fd, int& errnoOut) {
    const DataSyncFaultForTest fault = InjectedDataSyncFault();
    int err = 0;
    if (fault == DataSyncFaultForTest::IoError) {
        err = EIO;
    } else if (fault == DataSyncFaultForTest::Unsupported) {
        err = ENOTSUP;
    } else if (::fsync(fd) != 0) {
        err = errno;
    }
    if (err == 0) {
        return true;
    }
    if (IsDataSyncUnsupportedErrno(err)) {
        WarnDataSyncUnsupportedOnce(static_cast<unsigned long>(err));
        return true;
    }
    errnoOut = err;
    return false;
}

void SyncParentDirectory(const std::string& path) {
    const std::string::size_type slash = path.find_last_of('/');
    const std::string dir = (slash == std::string::npos) ? std::string(".")
                            : (slash == 0)               ? std::string("/")
                                                         : path.substr(0, slash);
    const int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) {
        LOG_WARN("FileIo: open parent dir '%s' for fsync failed errno=%d", dir.c_str(), errno);
        return;
    }
    if (::fsync(dfd) != 0) {
        const int err = errno;
        if (IsDataSyncUnsupportedErrno(err)) {
            WarnDataSyncUnsupportedOnce(static_cast<unsigned long>(err));
        } else {
            LOG_WARN("FileIo: fsync on parent dir '%s' failed errno=%d", dir.c_str(), err);
        }
    }
    ::close(dfd);
}

bool WriteFileAtomicallyImpl(const std::string& path, const void* data, std::size_t size,
                             const AtomicWriteOptions& options, std::string& errOut) {
    std::string tmp;
    int fd = -1;
    for (int attempt = 0; attempt < kMaxTempCollisions && fd < 0; ++attempt) {
        tmp = path + UniqueTempSuffix();
        // O_EXCL: never reuse or truncate an existing name. O_NOFOLLOW: a symlink planted at the name is
        // refused instead of followed (with O_EXCL it already fails EEXIST; kept as defence in depth).
        const mode_t mode = options.OwnerOnly ? (S_IRUSR | S_IWUSR) : (S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
        fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
        if (fd < 0 && errno != EEXIST) {
            errOut = "open(temp) failed, errno=" + std::to_string(errno);
            return false;
        }
    }
    if (fd < 0) {
        errOut = "could not create a unique temp file";
        return false;
    }
    // O_CREAT's mode is masked by umask; fchmod pins 0600 on the fd before any byte is written.
    if (options.OwnerOnly && ::fchmod(fd, S_IRUSR | S_IWUSR) != 0) {
        LOG_WARN("FileIo: fchmod 0600 on '%s' failed errno=%d; file may be group/world-readable", tmp.c_str(), errno);
    }
    int writeErrno = 0;
    const bool writeOk = WriteAllFd(fd, static_cast<const char*>(data), size, writeErrno);
    // A Durable publish must not replace the old file with bytes that may not be on disk, so a failed
    // data sync fails the write like a failed write does.
    int syncErrno = 0;
    const bool syncOk = !writeOk || !options.Durable || SyncFileData(fd, syncErrno);
    const int closeRc = ::close(fd);
    const int closeErrno = errno;
    if (!writeOk || !syncOk || closeRc != 0) {
        // Remove the temp before building the message: a bad_alloc there must not strand it.
        ::unlink(tmp.c_str());
        errOut = !writeOk  ? ("write failed, errno=" + std::to_string(writeErrno))
                 : !syncOk ? ("fsync failed, errno=" + std::to_string(syncErrno))
                           : ("close failed, errno=" + std::to_string(closeErrno));
        return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        const int renameErrno = errno;
        ::unlink(tmp.c_str());
        errOut = "rename failed, errno=" + std::to_string(renameErrno);
        return false;
    }
    if (options.Durable) {
        // fsync(fd) persisted the data; the directory entry that now points at it needs its own sync.
        // Best-effort: a miss is logged and never undoes the atomic publish.
        SyncParentDirectory(path);
    }
    return true;
}
#endif

} // namespace

bool IsDataSyncUnsupportedErrno(int err) { return err == EINVAL || err == ENOTSUP || err == EOPNOTSUPP; }

bool IsFileBusyWin32Error(unsigned long err) {
    return err == 5ul || err == 32ul || err == 33ul; // ERROR_ACCESS_DENIED, _SHARING_VIOLATION, _LOCK_VIOLATION
}

bool IsDataSyncUnsupportedWin32Error(unsigned long err) {
    // ERROR_INVALID_FUNCTION and ERROR_NOT_SUPPORTED, spelled as numbers so this builds without <windows.h>.
    return err == 1ul || err == 50ul;
}

unsigned long PublishMoveFlags(bool durable, bool flushUnsupported) {
    // MOVEFILE_REPLACE_EXISTING and MOVEFILE_WRITE_THROUGH, spelled as numbers so this builds without <windows.h>.
    return (durable && !flushUnsupported) ? (1ul | 8ul) : 1ul;
}

bool ShouldRetryMoveWithoutWriteThrough(unsigned long moveFlags, unsigned long moveErr) {
    return (moveFlags & 8ul) != 0 && IsDataSyncUnsupportedWin32Error(moveErr);
}

#if defined(_WIN32)
static_assert(ERROR_ACCESS_DENIED == 5 && ERROR_SHARING_VIOLATION == 32 && ERROR_LOCK_VIOLATION == 33,
              "Win32 error codes changed");
static_assert(ERROR_INVALID_FUNCTION == 1 && ERROR_NOT_SUPPORTED == 50, "Win32 error codes changed");
static_assert(MOVEFILE_REPLACE_EXISTING == 1 && MOVEFILE_WRITE_THROUGH == 8, "MoveFileExW flags changed");
#endif

void SetDataSyncFaultForTest(DataSyncFaultForTest fault) {
    g_dataSyncFaultForTest.store(static_cast<int>(fault), std::memory_order_relaxed);
}

std::string UniqueTempSuffix() {
    static std::atomic<std::uint64_t> counter(0);
    const std::uint64_t k = counter.fetch_add(1, std::memory_order_relaxed);
    return std::string(kTempMarker) + std::to_string(CurrentProcessId()) + "-" + std::to_string(k);
}

bool IsTempSiblingOf(const std::string& name, const std::string& base) {
    const std::string marker(kTempMarker);
    if (name.size() <= base.size() + marker.size() || name.compare(0, base.size(), base) != 0 ||
        name.compare(base.size(), marker.size(), marker) != 0) {
        return false;
    }
    const std::size_t pidFrom = base.size() + marker.size();
    const std::size_t dash = name.find('-', pidFrom);
    return dash != std::string::npos && AllDigits(name, pidFrom, dash) && AllDigits(name, dash + 1, name.size());
}

bool WriteFileAtomically(const std::string& path, const void* data, std::size_t size, const AtomicWriteOptions& options,
                         std::string& errOut) {
    // Building the failure text can itself throw (bad_alloc); the contract is "never throws", so a failed
    // assignment leaves the reason empty rather than escaping.
    const auto assignErrorNoThrow = [](std::string& out, const char* prefix, const char* detail) noexcept {
        try {
            out = prefix;
            out += detail;
        } catch (...) {
            out.clear(); // a std::string clear never throws; the reason is simply lost
        }
    };
    errOut.clear();
    if (path.empty()) {
        errOut = "empty path";
        return false;
    }
    if (data == nullptr && size != 0) {
        errOut = "null data with non-zero size";
        return false;
    }
    try {
        if (WriteFileAtomicallyImpl(path, data, size, options, errOut)) {
            return true;
        }
    } catch (const std::exception& e) {
        assignErrorNoThrow(errOut, "exception: ", e.what());
    } catch (...) {
        assignErrorNoThrow(errOut, "unknown exception", "");
    }
    LOG_ERROR("FileIo: atomic write of '%s' failed: %s", path.c_str(), errOut.c_str());
    return false;
}

namespace {

struct FileCloser {
    void operator()(std::FILE* f) const {
        if (f != nullptr) {
            std::fclose(f);
        }
    }
};

std::FILE* OpenForRead(const std::string& path) {
#if defined(_WIN32)
    const std::wstring w = Utf8ToWide(path);
    return w.empty() ? nullptr : _wfopen(w.c_str(), L"rb");
#else
    return std::fopen(path.c_str(), "rb");
#endif
}

} // namespace

bool FileContentEquals(const std::string& path, const void* data, std::size_t size) {
    if (data == nullptr && size != 0) {
        return false;
    }
    try {
        const std::unique_ptr<std::FILE, FileCloser> f(OpenForRead(path));
        if (!f) {
            return false;
        }
        std::vector<char> buf(kCompareChunkBytes);
        const char* expect = static_cast<const char*>(data);
        std::size_t remaining = size;
        while (remaining > 0) {
            const std::size_t want = remaining < buf.size() ? remaining : buf.size();
            if (std::fread(buf.data(), 1, want, f.get()) != want || std::memcmp(buf.data(), expect, want) != 0) {
                return false;
            }
            expect += want;
            remaining -= want;
        }
        // The file must end exactly here: one more byte means it is longer than `data`.
        return std::fread(buf.data(), 1, 1, f.get()) == 0 && std::feof(f.get()) != 0;
    } catch (const std::exception& e) {
        LOG_WARN("FileIo: compare of '%s' failed: %s", path.c_str(), e.what());
        return false;
    }
}

ScopedFileLock::ScopedFileLock(const std::string& path, std::chrono::milliseconds timeout)
    : lockPath_(path + ".lock"),
#if defined(_WIN32)
      handle_(INVALID_HANDLE_VALUE)
#else
      fd_(-1)
#endif
{
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + timeout;
    std::chrono::milliseconds pause(1);
    for (;;) {
        unsigned long error = 0;
        const Try result = TryAcquire(error);
        if (result == Try::Held) {
            return; // nothing after this may throw: the destructor of a half-built object does not run
        }
        if (result == Try::Unavailable) {
            LOG_WARN("FileIo: no lock on '%s' (error %lu) — proceeding without exclusive access", lockPath_.c_str(),
                     error);
            return;
        }
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timedOut_ = true;
            return;
        }
        std::this_thread::sleep_for(
            (std::min)(pause, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now) +
                                  std::chrono::milliseconds(1)));
        pause = (std::min)(pause * 2, std::chrono::milliseconds(20));
    }
}

ScopedFileLock::~ScopedFileLock() { Release(); }

bool ScopedFileLock::Held() const {
#if defined(_WIN32)
    return handle_ != INVALID_HANDLE_VALUE;
#else
    return fd_ >= 0;
#endif
}

#if defined(_WIN32)

ScopedFileLock::Try ScopedFileLock::TryAcquire(unsigned long& error) noexcept {
    HANDLE h = INVALID_HANDLE_VALUE;
    try {
        h = CreateFileW(Utf8ToWide(lockPath_).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        error = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    } catch (const std::exception&) { // no memory for the wide path
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (h == INVALID_HANDLE_VALUE) {
        return error == ERROR_SHARING_VIOLATION ? Try::InUse : Try::Unavailable;
    }
    OVERLAPPED ov{};
    if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, MAXDWORD, &ov)) {
        error = GetLastError();
        CloseHandle(h);
        return error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING ? Try::InUse : Try::Unavailable;
    }
    handle_ = h;
    return Try::Held;
}

void ScopedFileLock::Release() noexcept {
    if (handle_ != INVALID_HANDLE_VALUE) {
        OVERLAPPED ov{};
        UnlockFileEx(handle_, 0, MAXDWORD, MAXDWORD, &ov);
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }
}

#else

ScopedFileLock::Try ScopedFileLock::TryAcquire(unsigned long& error) noexcept {
    const int fd = ::open(lockPath_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        error = static_cast<unsigned long>(errno);
        return errno == EINTR ? Try::InUse : Try::Unavailable;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int err = errno;
        ::close(fd);
        error = static_cast<unsigned long>(err);
        return err == EWOULDBLOCK || err == EINTR ? Try::InUse : Try::Unavailable;
    }
    fd_ = fd;
    return Try::Held;
}

void ScopedFileLock::Release() noexcept {
    if (fd_ >= 0) {
        ::flock(fd_, LOCK_UN);
        ::close(fd_);
        fd_ = -1;
    }
}

#endif

#if defined(_WIN32)

FileLease::Result FileLease::TryAcquire(const std::string& path, std::unique_ptr<FileLease>& out) {
    // No sharing: a second open fails while this handle lives, and the file goes with the last handle.
    const HANDLE handle = ::CreateFileW(Utf8ToWide(path).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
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

} // namespace fileio
} // namespace smatchet
