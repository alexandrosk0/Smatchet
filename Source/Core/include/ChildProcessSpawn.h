#ifndef SMATCHET_CORE_CHILD_PROCESS_SPAWN_H
#define SMATCHET_CORE_CHILD_PROCESS_SPAWN_H

// Child-process handle isolation: a spawned child inherits ONLY the handles the
// spawner names, never the rest of what the parent holds open. An inherited
// write end of the parent's stdout pipe kept a `$(...)` capture waiting for EOF
// as long as the child lived (infra 2026-12-11-bucket-e-timeout-520-does-not-
// bound-spawn-child). HANDLEs cross this API as void* to keep <windows.h> out.

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ChildProcessSpawn {

#ifdef _WIN32

/// RAII PROC_THREAD_ATTRIBUTE_LIST holding one PROC_THREAD_ATTRIBUTE_HANDLE_LIST.
/// Use as STARTUPINFOEX::lpAttributeList with EXTENDED_STARTUPINFO_PRESENT and
/// bInheritHandles = TRUE. The listed handles are not owned and must stay open
/// and inheritable until CreateProcess returns.
class InheritOnlyHandleList {
  public:
    InheritOnlyHandleList() = default;
    ~InheritOnlyHandleList() = default;
    InheritOnlyHandleList(const InheritOnlyHandleList&) = delete;
    InheritOnlyHandleList& operator=(const InheritOnlyHandleList&) = delete;

    /// Skips null / INVALID_HANDLE_VALUE entries and duplicates (CreateProcess
    /// rejects a handle listed twice). False (GetLastError() set) when the list
    /// could not be built: fail the spawn, never fall back to inheriting all.
    bool Init(const std::vector<void*>& handles);

    /// LPPROC_THREAD_ATTRIBUTE_LIST; nullptr until Init succeeds.
    void* AttributeList() const { return list_.get(); }

    /// False when Init listed nothing: spawn with bInheritHandles = FALSE.
    bool HasHandles() const { return !handles_.empty(); }

  private:
    struct AttributeListDeleter {
        void operator()(void* list) const; // custom-deleter: DeleteProcThreadAttributeList (storage_ owns the bytes)
    };
    std::vector<void*> handles_; // the list points INTO this array: it must outlive the list
    // Backing bytes; declared before list_ so they outlive DeleteProcThreadAttributeList.
    std::vector<unsigned char> storage_;
    std::unique_ptr<void, AttributeListDeleter> list_; // custom-deleter
};

#else // !_WIN32

/// Sweep bound for CloseDescriptorsFromInChild; call in the PARENT (sysconf is not async-signal-safe).
int DescriptorSweepLimit();

/// Closes every descriptor >= lowFd between fork() and exec() (close_range(2),
/// else a close() loop up to sweepLimit). Async-signal-safe.
void CloseDescriptorsFromInChild(int lowFd, int sweepLimit);

#endif // _WIN32

/// A detached child: stdout + stderr to a log file, stdin from the null device, nothing else inherited.
struct DetachedSpawnRequest {
    /// Absolute path. This and every other string here is UTF-8 on Windows; a path or an argument that is not valid
    /// UTF-8 is refused there, never sent on with other characters in it.
    std::string exePath;
    std::vector<std::string> args; ///< argv[1..]
    /// Created exclusively (a pre-planted file or symlink is refused); empty or a
    /// failed create sends output to the null device, NEVER the parent's stdout.
    std::string logPath;
    /// Set in the child's env only; replaces a same-name inherited entry
    /// (case-insensitively on Windows). The parent's env is never mutated.
    std::vector<std::pair<std::string, std::string>> extraEnv;
    /// POSIX: setsid() so terminal signals to the parent's group miss the child.
    bool newSession = true;
};

struct DetachedSpawnResult {
    void* processHandle = nullptr; ///< Windows process HANDLE; the caller owns it (CloseHandle). // C-ABI handle
    long long pid = -1;            ///< Child pid (both platforms).
    bool logCaptured = false;      ///< False when output went to the null device.
};

/// False when no child was started (outResult untouched).
bool SpawnDetached(const DetachedSpawnRequest& req, DetachedSpawnResult& outResult);

/// Starts the program at the absolute path `exePath` (UTF-8 on Windows) without arguments, with its windows shown,
/// free of this process: the app restarting itself. False when it did not start; POSIX cannot tell once it forked.
bool LaunchDetachedProgram(const std::string& exePath);

} // namespace ChildProcessSpawn

#endif // SMATCHET_CORE_CHILD_PROCESS_SPAWN_H
