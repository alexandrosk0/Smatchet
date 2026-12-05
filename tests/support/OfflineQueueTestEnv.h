#ifndef SMATCHET_TESTS_OFFLINE_QUEUE_TEST_ENV_H
#define SMATCHET_TESTS_OFFLINE_QUEUE_TEST_ENV_H

// OfflineQueueTestEnvGuard — shared per-test environment guard for TUs that drive
// OfflineQueueService (extracted verbatim from OfflineQueueServiceRuntime.test.cpp for
// multi-grid Slice 1c so the backend-key replay tests reuse it instead of cloning). Each
// instance:
//   * creates a unique temp dir,
//   * points `ConfigManager::SetUserDataDirectory()` at it (so audit + config land there),
//   * writes `smatchet_config.json` with `read_only_mode=false` (when ConfigManager loads
//     against a missing/empty config file it defaults `ReadOnlyMode=true`, blocking every
//     queue mutation under test).
// All state is process-wide; doctest's single-threaded runner prevents races.

#include "BackendAuditTrail.h"
#include "ConfigManager.h"

#include <ghc/filesystem.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#endif

namespace smatchet_tests {

class OfflineQueueTestEnvGuard {
  public:
    OfflineQueueTestEnvGuard() {
        const char* envTmp = nullptr;
#if defined(_WIN32)
        envTmp = std::getenv("TEMP");
        if (!envTmp)
            envTmp = std::getenv("TMP");
        if (!envTmp)
            envTmp = "C:\\Windows\\Temp";
        const char sep = '\\';
        const auto unique =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        dir_ = std::string(envTmp) + sep + "smatchet_offqueue_test_" + std::to_string(unique);
        ::_mkdir(dir_.c_str());
#else
        envTmp = std::getenv("TMPDIR");
        if (!envTmp)
            envTmp = "/tmp";
        const char sep = '/';
        const auto unique =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        dir_ = std::string(envTmp) + sep + "smatchet_offqueue_test_" + std::to_string(unique);
        ::mkdir(dir_.c_str(), 0755);
#endif
        dirWithSep_ = dir_;
        if (dirWithSep_.back() != sep)
            dirWithSep_.push_back(sep);
        ConfigManager::SetUserDataDirectory(dirWithSep_);
        // Drop a minimal config so ConfigManager::Load() sees `read_only_mode=false`.
        const std::string cfgPath = dirWithSep_ + "smatchet_config.json";
        std::ofstream f(cfgPath, std::ios::binary | std::ios::trunc);
        f << "{\"read_only_mode\":false}";
        f.close();
        ConfigManager::InvalidateCache();
    }
    ~OfflineQueueTestEnvGuard() {
        // The audit writer is async. Drain it while the dir is still current so queued lines land here, not
        // in the working directory; reset the dir; drain again for the one line that may have been in flight
        // across the reset. A write during remove_all would recreate the audit file, fail the final rmdir
        // and keep the dir in TMPDIR for good.
        (void)BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5));
        ConfigManager::SetUserDataDirectory("");
        ConfigManager::InvalidateCache();
        (void)BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5));
        // Recursive: a test that runs ConfigManager::Load/Initialize leaves more than the config behind (e.g.
        // smatchet_config.json.lock), and an empty-only remove then kept the whole dir in TMPDIR for good.
        // Errors are ignored so cleanup never masks the test's own failure.
        if (!dir_.empty()) {
            std::error_code ec;
            ghc::filesystem::remove_all(dir_, ec);
        }
    }
    OfflineQueueTestEnvGuard(const OfflineQueueTestEnvGuard&) = delete;
    OfflineQueueTestEnvGuard& operator=(const OfflineQueueTestEnvGuard&) = delete;

  private:
    std::string dir_;
    std::string dirWithSep_;
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_OFFLINE_QUEUE_TEST_ENV_H
