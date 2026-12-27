// TestEnvGuard — RAII helper that gives each doctest TEST_CASE a private user-data
// directory and a minimal `smatchet_config.json` (with `read_only_mode=false`).
//
// Why: `ConfigManager` is a process-wide singleton; runtime callers (audit writer,
// offline queue, sync service, annotate analysis, etc.) all read paths through it.
// Without redirection, parallel test runs would share the user's real config /
// audit files. Doctest is single-threaded by default so per-TEST_CASE state still
// works, but we must isolate dirs so adjacent cases never poison each other.
//
// Also: when no on-disk `smatchet_config.json` exists, `ConfigManager::Load()`
// defaults `ReadOnlyMode=true` to protect first-launch users from accidental
// writes. Tests that exercise queue mutations or sync writes need that flipped —
// the guard writes a minimal config with `read_only_mode=false` so callers see
// the same "configured user" state they would in production.
//
// Per-case usage:
//
//     TEST_CASE("something") {
//         smatchet_tests::TestEnvGuard env;     // dir created + ConfigManager redirected
//         // ... exercise code that calls ConfigManager::GetConfigPath() etc.
//     }                                          // dir and everything in it removed on ~TestEnvGuard
//
// Header-only so the test target picks it up via `target_include_directories(...
// tests/support)`. C++14-compliant; needs ConfigManager, BackendAuditTrail and ghc::filesystem, which every
// test binary that includes it links.

#ifndef SMATCHET_TESTS_SUPPORT_TEST_ENV_GUARD_H
#define SMATCHET_TESTS_SUPPORT_TEST_ENV_GUARD_H

#include "BackendAuditTrail.h"
#include "ConfigManager.h"

// ghc/filesystem.hpp includes <windows.h> on Windows; without NOMINMAX its min/max macros break every later
// `std::numeric_limits<T>::max()` / `time_point::max()` in the including TU (MSVC C2589).
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <ghc/filesystem.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <direct.h>
#include <process.h> // ::_getpid
#else
#include <sys/stat.h> // ::mkdir
#include <unistd.h>   // ::getpid
#endif

namespace smatchet_tests {

class TestEnvGuard {
  public:
    TestEnvGuard() {
        const char* envTmp = nullptr;
#if defined(_WIN32)
        envTmp = std::getenv("TEMP");
        if (!envTmp)
            envTmp = std::getenv("TMP");
        if (!envTmp)
            envTmp = "C:\\Windows\\Temp";
        const char sep = '\\';
#else
        envTmp = std::getenv("TMPDIR");
        if (!envTmp)
            envTmp = "/tmp";
        const char sep = '/';
#endif
        // Unique per guard, not only per clock tick: two guards built back to back (or by parallel test processes)
        // can read the same clock value, and a shared directory would void the isolation the guard exists for. The
        // name carries the process id plus a process-wide sequence number, and an existing directory is never
        // adopted: creation must succeed, or the next name is tried.
        const auto stamp =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        const std::string prefix = std::string(envTmp) + sep + "smatchet_env_test_" + std::to_string(CurrentPid()) +
                                   "_" + std::to_string(stamp) + "_";
        bool created = false;
        for (int attempt = 0; attempt < 64 && !created; ++attempt) {
            dir_ = prefix + std::to_string(NextSequence());
            if (MakeDir(dir_) == 0) {
                created = true;
            } else if (errno != EEXIST) {
                break; // not a name clash: another name would fail the same way
            }
        }
        if (!created) {
            throw std::runtime_error("TestEnvGuard: could not create a private test directory under " +
                                     std::string(envTmp));
        }
        dirWithSep_ = dir_;
        if (dirWithSep_.back() != sep)
            dirWithSep_.push_back(sep);

        ConfigManager::SetUserDataDirectory(dirWithSep_);
        // Minimal config so ConfigManager::Load() sees `read_only_mode=false`. The default
        // when no config file exists is `true` (first-launch protection), which blocks
        // queue mutations and other state changes that most tests want to exercise.
        const std::string cfgPath = dirWithSep_ + "smatchet_config.json";
        std::ofstream f(cfgPath, std::ios::binary | std::ios::trunc);
        f << "{\"read_only_mode\":false}";
        f.close();
        ConfigManager::InvalidateCache();
    }

    ~TestEnvGuard() {
        // The audit writer is async. Drain it while the dir is still current so queued lines land here, not in the
        // working directory; reset the dir and the config cache so the next case re-reads from disk; drain again
        // for a line that was in flight across the reset. A write during remove_all would recreate a file and fail
        // the final directory removal.
        (void)BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5));
        ConfigManager::SetUserDataDirectory("");
        ConfigManager::InvalidateCache();
        (void)BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5));
        // Recursive: a case that runs the real persistence paths leaves more than the config behind (the
        // never-deleted `<file>.lock` sidecars, audit, views, panes, attachment caches), and an empty-only rmdir
        // then kept the whole dir in TMPDIR for good. Errors are ignored so cleanup never masks the test's own
        // result and a destructor never throws.
        if (!dir_.empty()) {
            std::error_code ec;
            errno = 0; // ghc 1.5.14 repeats a successful opendir while errno still says EINTR from an earlier call
            ghc::filesystem::remove_all(dir_, ec);
        }
    }

    TestEnvGuard(const TestEnvGuard&) = delete;
    TestEnvGuard& operator=(const TestEnvGuard&) = delete;

    const std::string& Dir() const { return dir_; }
    const std::string& DirWithSep() const { return dirWithSep_; }

  private:
    static unsigned long NextSequence() {
        static std::atomic<unsigned long> sequence{0}; // one per process: in-class definitions are inline
        return sequence.fetch_add(1, std::memory_order_relaxed);
    }
    static long long CurrentPid() {
#if defined(_WIN32)
        return static_cast<long long>(::_getpid());
#else
        return static_cast<long long>(::getpid());
#endif
    }
    static int MakeDir(const std::string& path) {
#if defined(_WIN32)
        return ::_mkdir(path.c_str());
#else
        return ::mkdir(path.c_str(), 0755);
#endif
    }

    std::string dir_;
    std::string dirWithSep_;
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_SUPPORT_TEST_ENV_GUARD_H
