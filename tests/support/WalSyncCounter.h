#pragma once
// WalSyncCounter — counts the disk flushes (xSync) of SQLite write-ahead logs. While one is alive, every database
// opened is opened through a file system that forwards to the default one. A WAL commit survives a power loss only when
// the log is flushed before the commit returns, which no pragma value read from outside can show.
//
// Not for tests that open databases on other threads meanwhile, and one at a time.

#include <sqlite3.h>

#include <atomic>
#include <new>

namespace smatchet_tests {

class WalSyncCounter {
  public:
    WalSyncCounter() {
        Real() = sqlite3_vfs_find(nullptr);
        Count() = 0;
        shim_ = *Real();
        shim_.zName = "smatchet-wal-sync-counter";
        shim_.pNext = nullptr;
        shim_.szOsFile = static_cast<int>(sizeof(File)) + Real()->szOsFile;
        shim_.xOpen = &Open;
        sqlite3_vfs_register(&shim_, 1);
    }
    /// Every database opened meanwhile must be closed by now.
    ~WalSyncCounter() {
        sqlite3_vfs_unregister(&shim_);
        sqlite3_vfs_register(Real(), 1);
    }
    WalSyncCounter(const WalSyncCounter&) = delete;
    WalSyncCounter& operator=(const WalSyncCounter&) = delete;

    int Flushes() const { return Count().load(); }

  private:
    /// SQLite's handle first; the default file system's own one lies right behind this struct.
    struct File {
        sqlite3_file Base;
        sqlite3_io_methods Methods;
        bool IsLog;
        sqlite3_file* Inner() { return reinterpret_cast<sqlite3_file*>(this + 1); }
    };
    static_assert(sizeof(File) % alignof(sqlite3_int64) == 0, "the inner file handle must be aligned");

    static sqlite3_vfs*& Real() {
        static sqlite3_vfs* real = nullptr;
        return real;
    }
    static std::atomic<int>& Count() {
        static std::atomic<int> count{0};
        return count;
    }
    static File* Of(sqlite3_file* f) { return reinterpret_cast<File*>(f); }
    static const sqlite3_io_methods* Io(sqlite3_file* f) { return Of(f)->Inner()->pMethods; }

    static int Open(sqlite3_vfs*, sqlite3_filename name, sqlite3_file* out, int flags, int* outFlags) {
        File* const file = new (out) File();
        file->Base.pMethods = nullptr;
        file->IsLog = (flags & SQLITE_OPEN_WAL) != 0;
        file->Inner()->pMethods = nullptr;
        const int rc = Real()->xOpen(Real(), name, file->Inner(), flags, outFlags);
        if (file->Inner()->pMethods != nullptr) {
            file->Methods = Forwarding(file->Inner()->pMethods->iVersion);
            file->Base.pMethods = &file->Methods;
        }
        return rc;
    }

    static int Sync(sqlite3_file* f, int flags) {
        if (Of(f)->IsLog) {
            Count().fetch_add(1);
        }
        return Io(f)->xSync(Of(f)->Inner(), flags);
    }

    static sqlite3_io_methods Forwarding(int version) {
        sqlite3_io_methods m = {};
        m.iVersion = version;
        m.xClose = [](sqlite3_file* f) { return Io(f)->xClose(Of(f)->Inner()); };
        m.xRead = [](sqlite3_file* f, void* to, int n, sqlite3_int64 at) {
            return Io(f)->xRead(Of(f)->Inner(), to, n, at);
        };
        m.xWrite = [](sqlite3_file* f, const void* from, int n, sqlite3_int64 at) {
            return Io(f)->xWrite(Of(f)->Inner(), from, n, at);
        };
        m.xTruncate = [](sqlite3_file* f, sqlite3_int64 size) { return Io(f)->xTruncate(Of(f)->Inner(), size); };
        m.xSync = &Sync;
        m.xFileSize = [](sqlite3_file* f, sqlite3_int64* size) { return Io(f)->xFileSize(Of(f)->Inner(), size); };
        m.xLock = [](sqlite3_file* f, int level) { return Io(f)->xLock(Of(f)->Inner(), level); };
        m.xUnlock = [](sqlite3_file* f, int level) { return Io(f)->xUnlock(Of(f)->Inner(), level); };
        m.xCheckReservedLock = [](sqlite3_file* f, int* out) { return Io(f)->xCheckReservedLock(Of(f)->Inner(), out); };
        m.xFileControl = [](sqlite3_file* f, int op, void* arg) {
            return Io(f)->xFileControl(Of(f)->Inner(), op, arg);
        };
        m.xSectorSize = [](sqlite3_file* f) { return Io(f)->xSectorSize(Of(f)->Inner()); };
        m.xDeviceCharacteristics = [](sqlite3_file* f) { return Io(f)->xDeviceCharacteristics(Of(f)->Inner()); };
        m.xShmMap = [](sqlite3_file* f, int page, int size, int extend, void volatile** out) {
            return Io(f)->xShmMap(Of(f)->Inner(), page, size, extend, out);
        };
        m.xShmLock = [](sqlite3_file* f, int offset, int n, int flags) {
            return Io(f)->xShmLock(Of(f)->Inner(), offset, n, flags);
        };
        m.xShmBarrier = [](sqlite3_file* f) { Io(f)->xShmBarrier(Of(f)->Inner()); };
        m.xShmUnmap = [](sqlite3_file* f, int del) { return Io(f)->xShmUnmap(Of(f)->Inner(), del); };
        m.xFetch = [](sqlite3_file* f, sqlite3_int64 at, int n, void** out) {
            return Io(f)->xFetch(Of(f)->Inner(), at, n, out);
        };
        m.xUnfetch = [](sqlite3_file* f, sqlite3_int64 at, void* page) {
            return Io(f)->xUnfetch(Of(f)->Inner(), at, page);
        };
        return m;
    }

    sqlite3_vfs shim_;
};

} // namespace smatchet_tests
