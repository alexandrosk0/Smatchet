#ifndef SMATCHET_FILE_IO_H
#define SMATCHET_FILE_IO_H

// Layer-0 filesystem primitives shared across subsystems (BACKLOG_CODE_REVIEW.md § C5).
//
// Holds ONLY primitives with a real cross-subsystem consumer. The first was
// `ScopedFileLock`, hoisted out of `Source/Core/src/Config/ConfigManager_Internal.h`
// (a src-private header no non-Config TU may include) so `Persistence/` can guard the
// audit-trail append with the same cross-process lock the config writers already use.
//
// `WriteFileAtomically` is the one binary atomic-replace primitive (unique temp sibling, exclusive
// create, rename); `ConfigManager::AtomicWriteTextFile` stays the public text entry point for six
// TUs and delegates here. It is the WRONG primitive for an append-only log: whole-file replace
// would force a read-modify-rewrite of the entire file per appended line.
//
// Layer rank 0 (no subdirectory) under the `core-include-dag` gate, so Config/ (1),
// Persistence/ (2) and anything above may depend on it while it depends on nothing
// first-party in return.

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

namespace smatchet {
namespace fileio {

#if defined(_WIN32)
// UTF-8 to UTF-16 for a path handed to a wide Win32 API. Declared here so the Config layer
// shares this one definition rather than keeping a second copy (dup gate, Pillar 5); the
// declaration is Win32-only because no other platform has a use for it.
std::wstring Utf8ToWide(const std::string& s);
#endif

// `path` in UTF-8, for SQLite and ghc::filesystem::u8path. On Windows a folder that came from an ANSI API or from argv
// is in the active code page, where a user name such as "Joerg" with an umlaut is not UTF-8; text that is valid UTF-8
// is returned as it is. Other platforms: the bytes as they are.
std::string PathToUtf8(const std::string& path);

// Options for WriteFileAtomically.
struct AtomicWriteOptions {
    // POSIX: create the file mode 0600 and pin it with fchmod before the first byte is written, so a
    // secret-bearing or private file is never group/world readable. Windows: ignored (the profile
    // directory's ACL applies).
    bool OwnerOnly = true;
    // fsync the file before the rename and the parent directory after it (POSIX), FlushFileBuffers and a
    // write-through move (Windows), so a published file survives a crash or power loss. A failed file data
    // sync fails the write (temp removed, `path` left as it was); the parent-directory sync is best-effort.
    // A filesystem that does not support the data sync at all (IsDataSyncUnsupportedErrno /
    // IsDataSyncUnsupportedWin32Error) cannot give durability to any write, so the write publishes without
    // it (Windows: also without the write-through move) and logs one warning per process instead of failing
    // every save.
    // Costs a few milliseconds; leave off for a cache entry that can simply be fetched again.
    bool Durable = false;
};

// True when a failed POSIX fsync's errno means the filesystem has no data sync (EINVAL / ENOTSUP /
// EOPNOTSUPP) rather than that the sync failed. The fd is always a regular file or directory this module
// opened, never a pipe or socket, so EINVAL means "not supported" here.
bool IsDataSyncUnsupportedErrno(int err);
// Windows twin for FlushFileBuffers / a write-through MoveFileExW: ERROR_INVALID_FUNCTION (1) or
// ERROR_NOT_SUPPORTED (50). Takes the raw code so it is testable on every platform.
bool IsDataSyncUnsupportedWin32Error(unsigned long err);
// True for a Win32 error that a file another process has open, or is replacing, gives for a moment. "Access denied" is
// also the lasting answer for a file that may not be touched, so try again a few times only.
bool IsFileBusyWin32Error(unsigned long err);

// Windows MoveFileExW flags that publish a temp file: MOVEFILE_REPLACE_EXISTING (1), plus MOVEFILE_WRITE_THROUGH
// (8) for a Durable write whose flush did not report "unsupported". Raw values so it is testable on every platform.
unsigned long PublishMoveFlags(bool durable, bool flushUnsupported);
// True when a failed publish move should be tried again without write-through: write-through was requested and
// the move's error is IsDataSyncUnsupportedWin32Error.
bool ShouldRetryMoveWithoutWriteThrough(unsigned long moveFlags, unsigned long moveErr);

// Test-only seam: what every Durable write's file data sync (fsync / FlushFileBuffers) reports instead of
// calling the OS. IoError is a real failure (POSIX EIO, Windows ERROR_WRITE_FAULT); Unsupported is a
// filesystem without the sync (POSIX ENOTSUP, Windows ERROR_INVALID_FUNCTION). Process-wide; production
// code never calls it. Reset it to None when the test ends.
enum class DataSyncFaultForTest { None, IoError, Unsupported };
void SetDataSyncFaultForTest(DataSyncFaultForTest fault);

// A fresh sibling suffix of the form ".part-<pid>-<counter>" (digits only), unique within the process
// and, through the pid, across concurrent processes. Safe from any thread.
std::string UniqueTempSuffix();

// True when `name` is `base` followed by exactly a UniqueTempSuffix() form. This is the whole rule used
// to recognise an orphaned temp: "spec.pdf.part-12-3" is a temp sibling of "spec.pdf", while
// "spec.part-2.pdf", "spec.pdf.part-2" and "spec.pdf.part-2-x" are not.
bool IsTempSiblingOf(const std::string& name, const std::string& base);

// Replace `path` with `size` bytes of `data`: the bytes go to a unique temp sibling of `path` (created
// exclusively; on POSIX also O_NOFOLLOW, so a planted file or symlink at a guessed name is never
// written through or reused), then one rename publishes it. A reader sees the old file or the new one,
// never a torn mix; any failure removes the temp and leaves `path` as it was. The parent directory must
// exist. Never throws: on failure returns false and sets `errOut` (a short reason with the errno or
// Win32 error). `data` may be null only when `size` is 0.
bool WriteFileAtomically(const std::string& path, const void* data, std::size_t size, const AtomicWriteOptions& options,
                         std::string& errOut);

// True when the regular file at `path` holds exactly the `size` bytes at `data`. Streams in fixed-size
// chunks and stops at the first difference, so a mismatch costs at most one chunk beyond it; any open
// or read error is "not equal". Never throws.
bool FileContentEquals(const std::string& path, const void* data, std::size_t size);

// Cross-process advisory lock held for the lifetime of the object, taken on a
// `<path>.lock` sidecar rather than on `path` itself. The sidecar indirection is what
// makes the lock survive an atomic temp-then-rename replace of `path`: renaming swaps
// the inode out from under any lock held on the original file, whereas the sidecar's
// identity is stable.
//
// Best-effort by contract: it waits at most `timeout`, never throws for a lock it does not get, and has three outcomes:
//   Held()      the lock is ours.
//   TimedOut()  someone else held it to the end of the wait. A writer that replaces a file must skip the write and say
//               so, or it can undo what the other one is writing.
// When both are false, no lock can be had here: missing permissions, a read-only mount or a filesystem without locks.
// That is logged, and the caller goes on without one, as nobody else can have it either.
//
// NOT reentrant and NOT a substitute for an in-process mutex. On POSIX the lock is
// `flock(2)`, which is per-open-file-description: two ScopedFileLock objects alive in the
// same process on the same path hold two descriptions and exclude each other. Do not sleep in here while holding a
// mutex the UI thread can want: pass a zero timeout and wait outside the mutex, as ConfigFileTransaction does.
//
// The sidecar stays on disk. FileLease below removes its file, which needs a check that a version of Smatchet that is
// already installed does not make, so the two must not be used on one path.
//
// `handle_` / `fd_` are typed as `void*` / `int` so consumers need no <windows.h>. On
// Windows, `void*` is layout-compatible with `HANDLE` (itself a `void*` typedef).
class ScopedFileLock {
  public:
    explicit ScopedFileLock(const std::string& path, std::chrono::milliseconds timeout = std::chrono::seconds(2));
    ~ScopedFileLock();
    ScopedFileLock(const ScopedFileLock&) = delete;
    ScopedFileLock& operator=(const ScopedFileLock&) = delete;

    // The sidecar path actually locked (`path + ".lock"`). Exposed so callers can clean it
    // up and so tests can assert the lock was taken against the intended file.
    const std::string& LockPath() const { return lockPath_; }

    // True when the advisory lock is genuinely held.
    bool Held() const;
    // True when another holder did not release it in time.
    bool TimedOut() const { return timedOut_; }

  private:
    enum class Try { Held, InUse, Unavailable };
    // One attempt that never waits; `error` gets the errno / Win32 error of an Unavailable one.
    Try TryAcquire(unsigned long& error) noexcept;
    void Release() noexcept;

    std::string lockPath_;
#if defined(_WIN32)
    void* handle_;
#else
    int fd_;
#endif
    bool timedOut_ = false;
};

/// An exclusive lock on a small file, held for the object's lifetime and dropped by the OS when the process dies. Two
/// leases on one path exclude each other within a process too. The file is removed on release.
class FileLease {
    struct Key {
        explicit Key() {}
    };

  public:
    enum class Result {
        Held,
        InUse,      ///< someone else holds it
        Unavailable ///< the lock file cannot be made or this filesystem has no locks
    };
    static Result TryAcquire(const std::string& path, std::unique_ptr<FileLease>& out);
#if defined(_WIN32)
    FileLease(Key, void* handle) : handle_(handle) {}
#else
    FileLease(Key, int fd, const std::string& path) : fd_(fd), path_(path) {}
#endif
    ~FileLease();
    FileLease(const FileLease&) = delete;
    FileLease& operator=(const FileLease&) = delete;

  private:
#if defined(_WIN32)
    void* handle_;
#else
    int fd_;
    std::string path_;
#endif
};

} // namespace fileio
} // namespace smatchet

#endif // SMATCHET_FILE_IO_H
