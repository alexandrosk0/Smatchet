#include "ChildProcessSpawn.h"

#include "Logger.h"
#include "SubprocessCapture.h"     // BuildInheritedEnvBlock
#include "SubprocessCapturePure.h" // BuildCommandLineWindows

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "Platform/Win32Text.h"
#else
#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h> // _NSGetEnviron — macOS does not declare `environ` in <unistd.h>
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0 // POSIX.1-2008; the rare host without it still gets O_EXCL
#endif
#endif

namespace ChildProcessSpawn {

namespace {

/// An env-var name the child may receive: non-empty and free of '=' (the
/// NAME=VALUE separator) and NUL (the block / C-string terminator).
bool IsValidEnvName(const std::string& name) {
    return !name.empty() && name.find('=') == std::string::npos && name.find('\0') == std::string::npos;
}

/// Deletes the log this call created when no child was started to write it.
void RemoveUnusedLog(const std::string& logPath, bool logCreated) {
    if (logCreated) {
#ifdef _WIN32
        DeleteFileW(smatchet::win32::Utf8ToWide(logPath).c_str());
#else
        std::remove(logPath.c_str());
#endif
    }
}

bool AllExtraEnvNamesValid(const DetachedSpawnRequest& req) {
    for (size_t i = 0; i < req.extraEnv.size(); ++i) {
        if (!IsValidEnvName(req.extraEnv[i].first) || req.extraEnv[i].second.find('\0') != std::string::npos) {
            LOG_ERROR("ChildProcessSpawn: refusing malformed child env entry #%u", static_cast<unsigned>(i));
            return false;
        }
    }
    return true;
}

} // namespace

#ifdef _WIN32

void InheritOnlyHandleList::AttributeListDeleter::operator()(void* list) const {
    if (list) {
        DeleteProcThreadAttributeList(static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list));
    }
}

bool InheritOnlyHandleList::Init(const std::vector<void*>& handles) {
    list_.reset();
    storage_.clear();
    handles_.clear();
    for (size_t i = 0; i < handles.size(); ++i) {
        void* h = handles[i];
        if (h == nullptr || h == INVALID_HANDLE_VALUE) {
            continue;
        }
        bool seen = false;
        for (size_t j = 0; j < handles_.size(); ++j) {
            seen = seen || handles_[j] == h;
        }
        if (!seen) {
            handles_.push_back(h);
        }
    }
    if (handles_.empty()) {
        return true; // nothing to pass: the caller spawns with bInheritHandles = FALSE
    }
    SIZE_T size = 0;
    // Size query: fails by design with ERROR_INSUFFICIENT_BUFFER and reports the size.
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (size == 0) {
        handles_.clear();
        return false;
    }
    storage_.assign(static_cast<size_t>(size), 0);
    LPPROC_THREAD_ATTRIBUTE_LIST raw = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
    if (!InitializeProcThreadAttributeList(raw, 1, 0, &size)) {
        storage_.clear();
        handles_.clear();
        return false;
    }
    list_.reset(raw); // from here on the deleter runs DeleteProcThreadAttributeList
    if (!UpdateProcThreadAttribute(raw, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles_.data(),
                                   handles_.size() * sizeof(HANDLE), nullptr, nullptr)) {
        const DWORD err = GetLastError();
        list_.reset();
        storage_.clear();
        handles_.clear();
        SetLastError(err);
        return false;
    }
    return true;
}

namespace {

struct HandleCloser {
    void operator()(void* h) const { // custom-deleter: CloseHandle
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            CloseHandle(static_cast<HANDLE>(h));
        }
    }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>; // custom-deleter

/// Adopts a CreateFile result, normalizing INVALID_HANDLE_VALUE to empty.
UniqueHandle AdoptHandle(HANDLE h) { return UniqueHandle(h == INVALID_HANDLE_VALUE ? nullptr : h); }

/// Opens the null device for the child, inheritable so it can go in the handle list.
UniqueHandle OpenNullDevice(DWORD access, SECURITY_ATTRIBUTES& sa) {
    return AdoptHandle(CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
}

} // namespace

bool SpawnDetached(const DetachedSpawnRequest& req, DetachedSpawnResult& outResult) {
    if (req.exePath.empty() || !AllExtraEnvNamesValid(req)) {
        return false;
    }
    const std::wstring exe = smatchet::win32::Utf8ToWide(req.exePath);
    std::wstring cmdLine =
        smatchet::win32::Utf8ToWide(SubprocessCapturePure::BuildCommandLineWindows(req.exePath, req.args));
    if (exe.empty() || cmdLine.empty()) {
        LOG_ERROR("ChildProcessSpawn: refusing a program path or an argument that is not valid UTF-8");
        return false;
    }
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE; // required for a handle-list entry; the list, not this flag, bounds inheritance

    // CREATE_NEW fails if the path already exists, so a pre-planted file or link
    // at the (random) path cannot be hijacked (audit #19).
    UniqueHandle out;
    const std::wstring logPath = smatchet::win32::Utf8ToWide(req.logPath);
    if (!logPath.empty()) {
        out = AdoptHandle(CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr));
    }
    const bool logCaptured = out != nullptr;
    if (!logCaptured) {
        if (!req.logPath.empty()) {
            const unsigned long err = logPath.empty() ? ERROR_NO_UNICODE_TRANSLATION : GetLastError();
            LOG_WARN("ChildProcessSpawn: could not create the child log (GetLastError=%lu); child output is discarded",
                     err);
        }
        // Never fall back to the parent's own stdout: that is the handle whose
        // inheritance kept a `$(...)` capture open past the parent's exit.
        out = OpenNullDevice(GENERIC_WRITE, sa);
    }
    UniqueHandle in = OpenNullDevice(GENERIC_READ, sa);

    InheritOnlyHandleList inherit;
    if (!inherit.Init({out.get(), in.get()})) {
        LOG_ERROR("ChildProcessSpawn: building the inherit-only handle list failed (GetLastError=%lu)",
                  static_cast<unsigned long>(GetLastError()));
        out.reset();
        RemoveUnusedLog(req.logPath, logCaptured);
        return false;
    }

    STARTUPINFOEXW si = {};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdInput = static_cast<HANDLE>(in.get());
    si.StartupInfo.hStdOutput = static_cast<HANDLE>(out.get());
    si.StartupInfo.hStdError = static_cast<HANDLE>(out.get());
    si.lpAttributeList = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(inherit.AttributeList());
    const BOOL inheritHandles = inherit.HasHandles() ? TRUE : FALSE;
    const DWORD flags =
        CREATE_UNICODE_ENVIRONMENT | (inherit.HasHandles() ? static_cast<DWORD>(EXTENDED_STARTUPINFO_PRESENT) : 0u);

    // UTF-16, with the flag for it above: an ANSI block damages names and values outside the system code page, and one
    // over 32,767 characters is refused. Without extra entries the child simply inherits ours.
    std::wstring envBlock =
        req.extraEnv.empty() ? std::wstring() : SubprocessCapture::BuildInheritedEnvBlock(req.extraEnv);
    LPVOID env = envBlock.empty() ? nullptr : static_cast<LPVOID>(&envBlock[0]);

    PROCESS_INFORMATION pi = {};
    // lpApplicationName = the absolute exe path, so the loader never re-parses the
    // command line to find the image (audit #16 — no search-path ambiguity).
    const BOOL ok = CreateProcessW(exe.c_str(), &cmdLine[0], nullptr, nullptr, inheritHandles, flags, env, nullptr,
                                   &si.StartupInfo, &pi);
    if (!ok) {
        LOG_ERROR("ChildProcessSpawn: CreateProcessW failed (GetLastError=%lu)",
                  static_cast<unsigned long>(GetLastError()));
        out.reset(); // close our handle so the file can be deleted
        RemoveUnusedLog(req.logPath, logCaptured);
        return false;
    }
    CloseHandle(pi.hThread);
    outResult.processHandle = pi.hProcess;
    outResult.pid = static_cast<long long>(pi.dwProcessId);
    outResult.logCaptured = logCaptured;
    return true; // `out` / `in` close here: the child holds its own copies
}

bool LaunchDetachedProgram(const std::string& exePath) {
    const std::wstring exe = smatchet::win32::Utf8ToWide(exePath);
    if (exe.empty()) {
        return false;
    }
    std::wstring cmdLine = L"\"" + exe + L"\""; // a path has no quote in it
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), &cmdLine[0], nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &si,
                        &pi)) {
        LOG_ERROR("ChildProcessSpawn: could not start the program again (GetLastError=%lu)",
                  static_cast<unsigned long>(GetLastError()));
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

#else // !_WIN32

int DescriptorSweepLimit() {
    const long limit = sysconf(_SC_OPEN_MAX);
    // Unknown -> the historical default; huge (RLIMIT_NOFILE = infinity) -> a cap
    // that still covers any descriptor a real process holds, so the close() loop
    // fallback stays bounded where close_range(2) is unavailable.
    const long kFallback = 1024;
    const long kCap = 1L << 20;
    if (limit <= 0) {
        return static_cast<int>(kFallback);
    }
    return static_cast<int>(limit < kCap ? limit : kCap);
}

void CloseDescriptorsFromInChild(int lowFd, int sweepLimit) {
// Not on Android: an older seccomp filter there kills the process (SIGSYS) for a
// syscall it does not allow instead of returning ENOSYS.
#if defined(__linux__) && !defined(__ANDROID__) && defined(SYS_close_range)
    if (syscall(SYS_close_range, static_cast<unsigned int>(lowFd), static_cast<unsigned int>(UINT_MAX), 0u) == 0) {
        return;
    }
#endif
    for (int fd = lowFd; fd < sweepLimit; ++fd) {
        close(fd);
    }
}

namespace {

/// Move-only owner of a POSIX descriptor; -1 means "none".
class UniqueFd {
  public:
    explicit UniqueFd(int fd) : fd_(fd) {}
    ~UniqueFd() { Reset(-1); }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            Reset(other.fd_);
            other.fd_ = -1;
        }
        return *this;
    }
    int get() const { return fd_; }

  private:
    void Reset(int fd) {
        if (fd_ >= 0) {
            close(fd_);
        }
        fd_ = fd;
    }
    int fd_; // C-ABI handle
};

char** ParentEnviron() {
#if defined(__APPLE__)
    return *_NSGetEnviron();
#else
    return ::environ;
#endif
}

/// open() with O_CLOEXEC, then lifted to a descriptor >= 3 (still close-on-exec)
/// so the child's dup2 onto 0/1/2 can never clobber a source it has yet to copy,
/// nor leave a dup2(fd, fd) no-op that keeps close-on-exec set. -1 on failure.
int OpenAboveStdio(const char* path, int flags, mode_t mode) {
    int fd = -1;
    do {
        fd = open(path, flags | O_CLOEXEC, mode);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0 || fd > STDERR_FILENO) {
        return fd;
    }
    const int lifted = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    const int err = errno;
    close(fd);
    errno = err;
    return lifted;
}

/// "NAME=..." entries of the parent's environment minus any named in extraEnv,
/// then the extraEnv entries. Built in the parent: the child may not allocate.
std::vector<std::string> BuildChildEnv(const std::vector<std::pair<std::string, std::string>>& extraEnv) {
    std::vector<std::string> env;
    for (char** e = ParentEnviron(); e && *e; ++e) {
        const char* eq = std::strchr(*e, '=');
        const size_t nameLen = eq ? static_cast<size_t>(eq - *e) : std::strlen(*e);
        bool shadowed = false;
        for (size_t i = 0; i < extraEnv.size() && !shadowed; ++i) {
            shadowed = extraEnv[i].first.size() == nameLen && std::strncmp(*e, extraEnv[i].first.c_str(), nameLen) == 0;
        }
        if (!shadowed) {
            env.emplace_back(*e);
        }
    }
    for (size_t i = 0; i < extraEnv.size(); ++i) {
        env.push_back(extraEnv[i].first + "=" + extraEnv[i].second);
    }
    return env;
}

std::vector<char*> CStringPointers(std::vector<std::string>& strings) {
    std::vector<char*> ptrs;
    ptrs.reserve(strings.size() + 1);
    for (size_t i = 0; i < strings.size(); ++i) {
        ptrs.push_back(&strings[i][0]);
    }
    ptrs.push_back(nullptr);
    return ptrs;
}

/// Forked-child side. Async-signal-safe calls only (setsid, dup2, close,
/// close_range, execve, _exit): the parent may be multithreaded, so a lock held
/// by another thread at fork() (the allocator's included) is never released here.
void ExecDetachedChild(const char* exe, char* const* argv, char* const* envp, int inFd, int outFd, int sweepLimit,
                       bool newSession) {
    if (newSession) {
        setsid();
    }
    // dup2 onto 0/1/2 clears close-on-exec on the copies; the sources (>= 3,
    // close-on-exec) then go with the sweep below. A failed redirect exits rather
    // than run with the parent's stdout still attached.
    if (dup2(inFd, STDIN_FILENO) < 0 || dup2(outFd, STDOUT_FILENO) < 0 || dup2(outFd, STDERR_FILENO) < 0) {
        _exit(126);
    }
    CloseDescriptorsFromInChild(STDERR_FILENO + 1, sweepLimit);
    execve(exe, argv, envp);
    _exit(127);
}

} // namespace

bool SpawnDetached(const DetachedSpawnRequest& req, DetachedSpawnResult& outResult) {
    if (req.exePath.empty() || !AllExtraEnvNamesValid(req)) {
        return false;
    }
    // O_EXCL|O_CREAT refuses an existing path and O_NOFOLLOW a symlink at the final
    // component, so a pre-planted file or link at the (random) path cannot redirect
    // the write (audit #19).
    UniqueFd out(
        req.logPath.empty() ? -1 : OpenAboveStdio(req.logPath.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600));
    const bool logCaptured = out.get() >= 0;
    if (!logCaptured) {
        if (!req.logPath.empty()) {
            const int err = errno;
            LOG_WARN("ChildProcessSpawn: could not create the child log (errno=%d); child output is discarded", err);
        }
        // Never fall back to the parent's own stdout (see the header).
        out = UniqueFd(OpenAboveStdio("/dev/null", O_WRONLY, 0));
        if (out.get() < 0) {
            const int err = errno;
            LOG_ERROR("ChildProcessSpawn: could not open /dev/null for the child's output (errno=%d)", err);
            return false;
        }
    }
    UniqueFd in(OpenAboveStdio("/dev/null", O_RDONLY, 0));
    if (in.get() < 0) {
        const int err = errno;
        LOG_ERROR("ChildProcessSpawn: could not open /dev/null for the child's stdin (errno=%d)", err);
        RemoveUnusedLog(req.logPath, logCaptured);
        return false;
    }

    std::vector<std::string> argStore;
    argStore.reserve(req.args.size() + 1);
    argStore.push_back(req.exePath);
    argStore.insert(argStore.end(), req.args.begin(), req.args.end());
    std::vector<char*> argv = CStringPointers(argStore);
    std::vector<std::string> envStore = BuildChildEnv(req.extraEnv);
    std::vector<char*> envp = CStringPointers(envStore);
    const int sweepLimit = DescriptorSweepLimit();

    const pid_t pid = fork();
    if (pid < 0) {
        const int err = errno;
        LOG_ERROR("ChildProcessSpawn: fork failed (errno=%d)", err);
        RemoveUnusedLog(req.logPath, logCaptured);
        return false;
    }
    if (pid == 0) {
        ExecDetachedChild(req.exePath.c_str(), argv.data(), envp.data(), in.get(), out.get(), sweepLimit,
                          req.newSession);
    }
    outResult.processHandle = nullptr;
    outResult.pid = static_cast<long long>(pid);
    outResult.logCaptured = logCaptured;
    return true; // `out` / `in` close here: the child holds its own copies
}

bool LaunchDetachedProgram(const std::string& exePath) {
    if (exePath.empty()) {
        return false;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        setsid();
        const pid_t program = fork(); // init adopts it, so it leaves no zombie here
        if (program == 0) {
            execl(exePath.c_str(), exePath.c_str(), static_cast<char*>(nullptr));
        }
        _exit(program > 0 ? 0 : 127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return true;
}

#endif // _WIN32

} // namespace ChildProcessSpawn
