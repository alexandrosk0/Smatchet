// ChildProcessSpawn — a detached child inherits only the handles it is given.
//
// Regression for infra 2026-12-11-bucket-e-timeout-520-does-not-bound-spawn-child:
// the --spawn child inherited the write end of the pipe capturing the parent CLI's
// output, so a `$(...)` capture never saw EOF while the child lived and the
// bucket-E job ran out its 50-minute cap. The core case below models that pipe
// with an inheritable pipe (Windows) / a non-close-on-exec pipe (POSIX) held by
// this test process, spawns a long-sleeping child, drops the parent's copy of the
// write end and requires EOF while the child is still alive. Before the fix
// (CreateProcess bInheritHandles=TRUE with no handle list / fork+exec with no
// descriptor sweep) the child kept the write end and EOF came only at its exit.

#include "ChildProcessSpawn.h"
#include "NonAsciiFolder.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef SMATCHET_TEST_HELPER_DIR
#error "SMATCHET_TEST_HELPER_DIR must be defined via target_compile_definitions"
#endif

namespace {

std::string HelperPath(const char* basename) {
    std::string p = SMATCHET_TEST_HELPER_DIR;
    p.push_back('/');
    p.append(basename);
#ifdef _WIN32
    p.append(".exe");
#endif
    return p;
}

std::string UniqueTempLogPath(const char* tag) {
    static int counter = 0;
    ++counter;
#ifdef _WIN32
    char dir[MAX_PATH + 1] = {};
    const DWORD n = GetTempPathA(static_cast<DWORD>(sizeof(dir)), dir);
    std::string base = (n > 0 && n < sizeof(dir)) ? std::string(dir) : std::string(".\\");
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    std::string base = "/tmp/";
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    const long long now = static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count());
    return base + "smatchet-cps-" + tag + "-" + std::to_string(pid) + "-" + std::to_string(counter) + "-" +
           std::to_string(now) + ".log";
}

/// Owns the spawned child: kills it if still running, reaps it, releases the handle.
class ChildGuard {
  public:
    explicit ChildGuard(const ChildProcessSpawn::DetachedSpawnResult& r) : r_(r) {}
    ~ChildGuard() { KillAndReap(); }
    ChildGuard(const ChildGuard&) = delete;
    ChildGuard& operator=(const ChildGuard&) = delete;

    bool Running() const {
#ifdef _WIN32
        return r_.processHandle && WaitForSingleObject(static_cast<HANDLE>(r_.processHandle), 0) == WAIT_TIMEOUT;
#else
        return r_.pid > 0 && !ReapNoHang();
#endif
    }

    /// Waits for a normal exit, up to `ms`. True when the child exited.
    bool WaitExit(int ms) {
#ifdef _WIN32
        return r_.processHandle &&
               WaitForSingleObject(static_cast<HANDLE>(r_.processHandle), static_cast<DWORD>(ms)) == WAIT_OBJECT_0;
#else
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (!reaped_ && std::chrono::steady_clock::now() < deadline) {
            if (ReapNoHang())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return reaped_;
#endif
    }

    void KillAndReap() {
#ifdef _WIN32
        if (r_.processHandle) {
            TerminateProcess(static_cast<HANDLE>(r_.processHandle), 1);
            WaitForSingleObject(static_cast<HANDLE>(r_.processHandle), 5000);
            CloseHandle(static_cast<HANDLE>(r_.processHandle)); // C-ABI handle
            r_.processHandle = nullptr;
        }
#else
        if (r_.pid > 0 && !reaped_) {
            kill(static_cast<pid_t>(r_.pid), SIGKILL);
            int status = 0;
            waitpid(static_cast<pid_t>(r_.pid), &status, 0);
            reaped_ = true;
        }
#endif
    }

  private:
#ifndef _WIN32
    bool ReapNoHang() const {
        if (reaped_)
            return true;
        int status = 0;
        if (waitpid(static_cast<pid_t>(r_.pid), &status, WNOHANG) == static_cast<pid_t>(r_.pid)) {
            reaped_ = true;
        }
        return reaped_;
    }
    mutable bool reaped_ = false;
#endif
    ChildProcessSpawn::DetachedSpawnResult r_;
};

/// A pipe whose write end the spawned child COULD inherit: inheritable on
/// Windows, not close-on-exec on POSIX — the shape of a shell's `$(...)` capture
/// pipe sitting on the parent's stdout.
class LeakablePipe {
  public:
    LeakablePipe() {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa = {};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE r = nullptr;
        HANDLE w = nullptr;
        if (CreatePipe(&r, &w, &sa, 0)) {
            read_ = r;
            write_ = w;
        }
#else
        int fds[2] = {-1, -1};
        if (pipe(fds) == 0) {
            read_ = fds[0];
            write_ = fds[1];
        }
#endif
    }
    ~LeakablePipe() {
        CloseWrite();
#ifdef _WIN32
        if (read_)
            CloseHandle(read_); // C-ABI handle
#else
        if (read_ >= 0)
            close(read_);
#endif
    }
    LeakablePipe(const LeakablePipe&) = delete;
    LeakablePipe& operator=(const LeakablePipe&) = delete;

    bool Ok() const {
#ifdef _WIN32
        return read_ != nullptr && write_ != nullptr;
#else
        return read_ >= 0 && write_ >= 0;
#endif
    }

    void CloseWrite() {
#ifdef _WIN32
        if (write_) {
            CloseHandle(write_); // C-ABI handle
            write_ = nullptr;
        }
#else
        if (write_ >= 0) {
            close(write_);
            write_ = -1;
        }
#endif
    }

    /// True once every writer has closed (EOF), polling up to `ms`.
    bool WaitEof(int ms) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
#ifdef _WIN32
            DWORD avail = 0;
            if (!PeekNamedPipe(read_, nullptr, 0, nullptr, &avail, nullptr)) {
                return GetLastError() == ERROR_BROKEN_PIPE;
            }
            if (avail > 0) {
                char buf[256];
                DWORD n = 0;
                ReadFile(read_, buf, sizeof(buf), &n, nullptr); // discard: only EOF matters
            }
#else
            struct pollfd pfd = {read_, POLLIN, 0};
            const int rc = poll(&pfd, 1, 10);
            if (rc > 0) {
                char buf[256];
                const ssize_t n = read(read_, buf, sizeof(buf));
                if (n == 0)
                    return true;
            }
#endif
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
#ifdef _WIN32
            Sleep(10);
#endif
        }
    }

  private:
#ifdef _WIN32
    HANDLE read_ = nullptr;  // C-ABI handle
    HANDLE write_ = nullptr; // C-ABI handle
#else
    int read_ = -1;  // C-ABI handle
    int write_ = -1; // C-ABI handle
#endif
};

std::string ReadWholeFile(const std::string& path) {
    std::ifstream in(path.c_str(), std::ios::binary);
    std::string s;
    char buf[4096];
    while (in.read(buf, sizeof(buf)) || in.gcount() > 0) {
        s.append(buf, static_cast<size_t>(in.gcount()));
        if (s.size() > (1u << 20))
            break; // bounded: the helpers write a few KiB at most
    }
    return s;
}

/// A copy of a test helper in a folder no single Windows code page can name.
class NonAsciiInstall {
  public:
    explicit NonAsciiInstall(const char* helper) {
        const ghc::filesystem::path source(HelperPath(helper));
        exe_ = folder_.Path() / source.filename();
        ghc::filesystem::copy_file(source, exe_);
#ifdef _WIN32
        // A sanitizer build of the helper needs the runtime DLL that lies beside it.
        for (const ghc::filesystem::directory_entry& entry :
             ghc::filesystem::directory_iterator(source.parent_path())) {
            if (entry.path().filename().u8string().find("clang_rt.") == 0 && entry.path().extension() == ".dll") {
                ghc::filesystem::copy_file(entry.path(), folder_.Path() / entry.path().filename());
            }
        }
#endif
    }

    std::string Exe() const { return exe_.u8string(); }
    std::string File(const char* name) const { return (folder_.Path() / name).u8string(); }

  private:
    NonAsciiFolder folder_;
    ghc::filesystem::path exe_;
};

std::string ReadUtf8NamedFile(const std::string& path) {
    ghc::filesystem::ifstream in(ghc::filesystem::path(path), std::ios::binary);
    char buf[8192];
    in.read(buf, sizeof(buf)); // the helpers write less
    return std::string(buf, static_cast<size_t>(in.gcount()));
}

} // namespace

TEST_SUITE("ChildProcessSpawn::SpawnDetached") {

    TEST_CASE("a program and a log in a folder with non-ASCII letters: the child starts and its output is kept") {
        const NonAsciiInstall install("subproc_helper_flood");
        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = install.Exe();
        req.args.push_back("4096");
        req.logPath = install.File("\xD0\xBB\xD0\xBE\xD0\xB3.log");
        ChildProcessSpawn::DetachedSpawnResult spawned;
        REQUIRE(ChildProcessSpawn::SpawnDetached(req, spawned));
        ChildGuard child(spawned);
        CHECK(spawned.logCaptured);
        REQUIRE(child.WaitExit(10000));
        CHECK(ReadUtf8NamedFile(req.logPath) == std::string(4096, 'A'));
    }

#ifdef _WIN32 // elsewhere a program that is missing shows only as the exit code of the child
    TEST_CASE("a log in a non-ASCII folder is deleted again when no child starts") {
        const NonAsciiInstall install("subproc_helper_exit");
        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = install.File("missing.exe");
        req.logPath = install.File("unused.log");
        ChildProcessSpawn::DetachedSpawnResult spawned;
        CHECK_FALSE(ChildProcessSpawn::SpawnDetached(req, spawned));
        CHECK_FALSE(ghc::filesystem::exists(ghc::filesystem::path(req.logPath)));
    }
#endif

#ifdef _WIN32
    TEST_CASE("a program path that is not valid UTF-8 is refused before a log is made") {
        const NonAsciiFolder folder;
        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = "C:\\J\xF6rg\\tool.exe"; // o-umlaut in the Windows code page
        req.logPath = (folder.Path() / "unused.log").u8string();
        ChildProcessSpawn::DetachedSpawnResult spawned;
        CHECK_FALSE(ChildProcessSpawn::SpawnDetached(req, spawned));
        CHECK_FALSE(ghc::filesystem::exists(ghc::filesystem::path(req.logPath)));
    }

    TEST_CASE("a log path that is not valid UTF-8 gives no log, and the child still starts") {
        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = HelperPath("subproc_helper_exit");
        req.logPath = "C:\\J\xF6rg.log";
        ChildProcessSpawn::DetachedSpawnResult spawned;
        REQUIRE(ChildProcessSpawn::SpawnDetached(req, spawned));
        ChildGuard child(spawned);
        CHECK_FALSE(spawned.logCaptured);
        CHECK(child.WaitExit(10000));
    }
#endif

    TEST_CASE("a lingering child does not hold the parent's capture pipe open") {
        LeakablePipe capture;
        REQUIRE(capture.Ok());

        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = HelperPath("subproc_helper_sleep");
        req.args.push_back("8000"); // outlives every bound below by a wide margin
        req.logPath = UniqueTempLogPath("linger");
        ChildProcessSpawn::DetachedSpawnResult spawned;
        REQUIRE(ChildProcessSpawn::SpawnDetached(req, spawned));
        ChildGuard child(spawned);
        CHECK(spawned.logCaptured);

        // The parent "exits": its copy of the write end goes. The only other
        // possible holder is the child, which sleeps for 8 s.
        capture.CloseWrite();
        const bool eof = capture.WaitEof(3000);
        CHECK_MESSAGE(eof, "the detached child inherited the parent's pipe write end (EOF waited on the child)");
        CHECK(child.Running()); // EOF came from isolation, not from the child exiting

        child.KillAndReap();
        std::remove(req.logPath.c_str());
    }

    TEST_CASE("child stdout and stderr go to the exclusive log file") {
        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = HelperPath("subproc_helper_flood");
        req.args.push_back("4096");
        req.logPath = UniqueTempLogPath("flood");
        ChildProcessSpawn::DetachedSpawnResult spawned;
        REQUIRE(ChildProcessSpawn::SpawnDetached(req, spawned));
        ChildGuard child(spawned);
        CHECK(spawned.logCaptured);
        CHECK(spawned.pid > 0);
        REQUIRE(child.WaitExit(10000));
        CHECK(ReadWholeFile(req.logPath) == std::string(4096, 'A'));
        std::remove(req.logPath.c_str());
    }

    TEST_CASE("extra environment entries leave the inherited ones as they are, non-ASCII ones too (#2908)") {
        // o-umlaut and Cyrillic: no single Windows code page has both.
        const std::string expected = "J\xC3\xB6rg \xD0\x96";
#if defined(_WIN32)
        REQUIRE(SetEnvironmentVariableW(L"SMATCHET_TEST_INHERITED", L"J\x00F6rg \x0416") != 0);
#else
        REQUIRE(::setenv("SMATCHET_TEST_INHERITED", expected.c_str(), 1) == 0);
#endif
        const auto seenByChild = [](const char* name) {
            ChildProcessSpawn::DetachedSpawnRequest req;
            req.exePath = HelperPath("subproc_helper_env");
            req.args.push_back(name);
            req.logPath = UniqueTempLogPath("env");
            req.extraEnv.emplace_back("SMATCHET_TEST_EXTRA", "added");
            ChildProcessSpawn::DetachedSpawnResult spawned;
            REQUIRE(ChildProcessSpawn::SpawnDetached(req, spawned));
            ChildGuard child(spawned);
            REQUIRE(child.WaitExit(10000));
            const std::string seen = ReadWholeFile(req.logPath);
            std::remove(req.logPath.c_str());
            return seen;
        };
        CHECK(seenByChild("SMATCHET_TEST_INHERITED") == expected);
        CHECK(seenByChild("SMATCHET_TEST_EXTRA") == "added");
#if defined(_WIN32)
        SetEnvironmentVariableW(L"SMATCHET_TEST_INHERITED", nullptr);
#else
        ::unsetenv("SMATCHET_TEST_INHERITED");
#endif
    }

    TEST_CASE("a pre-existing log path is refused, never written through") {
        const std::string planted = UniqueTempLogPath("planted");
        {
            std::ofstream f(planted.c_str(), std::ios::binary);
            f << "planted";
        }
        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = HelperPath("subproc_helper_flood");
        req.args.push_back("64");
        req.logPath = planted;
        ChildProcessSpawn::DetachedSpawnResult spawned;
        REQUIRE(ChildProcessSpawn::SpawnDetached(req, spawned)); // spawn still works, output -> null device
        ChildGuard child(spawned);
        CHECK_FALSE(spawned.logCaptured);
        REQUIRE(child.WaitExit(10000));
        CHECK(ReadWholeFile(planted) == "planted");
        std::remove(planted.c_str());
    }

    TEST_CASE("malformed extra env names are refused before any spawn") {
        ChildProcessSpawn::DetachedSpawnRequest req;
        req.exePath = HelperPath("subproc_helper_exit");
        ChildProcessSpawn::DetachedSpawnResult spawned;
        req.extraEnv.emplace_back("BAD=NAME", "v");
        CHECK_FALSE(ChildProcessSpawn::SpawnDetached(req, spawned));
        req.extraEnv.clear();
        req.extraEnv.emplace_back("", "v");
        CHECK_FALSE(ChildProcessSpawn::SpawnDetached(req, spawned));
        CHECK(spawned.pid == -1);
        CHECK(spawned.processHandle == nullptr);
    }

    TEST_CASE("an empty exe path is refused") {
        ChildProcessSpawn::DetachedSpawnRequest req;
        ChildProcessSpawn::DetachedSpawnResult spawned;
        CHECK_FALSE(ChildProcessSpawn::SpawnDetached(req, spawned));
    }
}

#ifdef _WIN32
TEST_CASE("InheritOnlyHandleList skips null / invalid handles and duplicates") {
    ChildProcessSpawn::InheritOnlyHandleList none;
    CHECK(none.Init({nullptr, INVALID_HANDLE_VALUE}));
    CHECK_FALSE(none.HasHandles());
    CHECK(none.AttributeList() == nullptr);

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE nul = CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(nul != INVALID_HANDLE_VALUE);
    ChildProcessSpawn::InheritOnlyHandleList dup;
    CHECK(dup.Init({nul, nul, nullptr})); // a duplicate would make CreateProcess fail
    CHECK(dup.HasHandles());
    CHECK(dup.AttributeList() != nullptr);
    CloseHandle(nul); // C-ABI handle
}
#else
TEST_CASE("CloseDescriptorsFromInChild closes every descriptor at or above the floor") {
    const int sweep = ChildProcessSpawn::DescriptorSweepLimit();
    CHECK(sweep > 2);
    int fds[2] = {-1, -1};
    REQUIRE(pipe(fds) == 0);
    const pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        ChildProcessSpawn::CloseDescriptorsFromInChild(3, sweep);
        // Both pipe ends were >= 3: fcntl on either must now fail with EBADF.
        const bool closed = fcntl(fds[0], F_GETFD) == -1 && fcntl(fds[1], F_GETFD) == -1;
        _exit(closed ? 0 : 1);
    }
    int status = 0;
    REQUIRE(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
    close(fds[0]);
    close(fds[1]);
}
#endif

TEST_SUITE("ChildProcessSpawn::LaunchDetachedProgram") {

    TEST_CASE("an unknown program path starts nothing") {
        CHECK_FALSE(ChildProcessSpawn::LaunchDetachedProgram(""));
#ifdef _WIN32
        const NonAsciiFolder folder;
        CHECK_FALSE(ChildProcessSpawn::LaunchDetachedProgram((folder.Path() / "missing.exe").u8string()));
        CHECK_FALSE(ChildProcessSpawn::LaunchDetachedProgram("C:\\J\xF6rg\\tool.exe"));
#endif
    }

    TEST_CASE("the app starts again from a folder with non-ASCII letters") {
#ifdef _WIN32
        const NonAsciiInstall install("subproc_helper_exit");
        CHECK(ChildProcessSpawn::LaunchDetachedProgram(install.Exe()));
#else
        const NonAsciiFolder folder;
        const ghc::filesystem::path program = folder.Path() / "app";
        const ghc::filesystem::path started = folder.Path() / "app.started";
        {
            ghc::filesystem::ofstream script(program);
            script << "#!/bin/sh\n: > \"$0.started\"\n";
        }
        ghc::filesystem::permissions(program, ghc::filesystem::perms::owner_all);
        CHECK(ChildProcessSpawn::LaunchDetachedProgram(program.u8string()));
        for (int i = 0; i < 500 && !ghc::filesystem::exists(started); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(ghc::filesystem::exists(started));
#endif
    }
}
