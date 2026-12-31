// The settings folder's file locks when a second Smatchet uses the same folder: what a save holds while it changes a
// file (DAT-07), and what happens while the other one does not let go (COR-09). The second instance is played by
// ScopedFileLock: two of them exclude each other within one process as two processes do.

#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "FileIo.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>

using smatchet::fileio::ScopedFileLock;

namespace {

// Far above the time any save waits, so that a slow machine does not fail a case.
constexpr std::chrono::seconds kPatience{20};

std::string ReadText(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

nlohmann::json StoredSettings() {
    return nlohmann::json::parse(ReadText(ConfigManager::GetConfigPath()), nullptr, false);
}

// Another instance that asks for the lock of a path once. Declare it after the TestEnvGuard: it may still wait for the
// lock when the case is done with it, and must be gone before the folder is removed.
class LockProbe {
  public:
    // True when the other instance did not get the lock while the caller goes on holding what it holds.
    bool IsLockedOut(const std::string& path) {
        std::promise<void> asks;
        std::future<void> asking = asks.get_future();
        got_ = std::async(
            std::launch::async,
            [path](std::promise<void> started) {
                started.set_value();
                const ScopedFileLock lock(path);
                return lock.Held();
            },
            std::move(asks));
        asking.wait();
        return got_.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout || !got_.get();
    }

  private:
    std::future<bool> got_; // of std::async: its destructor waits
};

// Runs `save` while another instance holds the lock of `path`. False when it did not return until the lock was free.
bool ReturnsWhileLocked(const std::string& path, const std::function<void()>& save) {
    auto other = std::make_unique<ScopedFileLock>(path);
    REQUIRE(other->Held());
    std::future<void> saving = std::async(std::launch::async, save);
    const bool returned = saving.wait_for(kPatience) == std::future_status::ready;
    other.reset();
    saving.get();
    return returned;
}

} // namespace

TEST_CASE("a settings change keeps other instances out from its read to its write") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    const std::string path = ConfigManager::GetConfigPath();
    LockProbe other;
    bool locked = false;
    SUBCASE("UpdateConfigJson") {
        REQUIRE(ConfigManager::UpdateConfigJson([&](nlohmann::json& j) {
            locked = other.IsLockedOut(path);
            j["selftest_key"] = 1;
        }));
        CHECK(StoredSettings().value("selftest_key", 0) == 1);
    }
    SUBCASE("Update") {
        bool stored = false;
        ConfigManager::Update(
            [&](TrackerConfig& cfg) {
                locked = other.IsLockedOut(path);
                cfg.MaxUserChanges = 77;
            },
            &stored);
        CHECK(stored);
        CHECK(StoredSettings().value("max_user_changes", 0) == 77);
    }
    CHECK(locked);
}

TEST_CASE("a settings change does not wait for ever for another instance, and then changes nothing") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    const std::string path = ConfigManager::GetConfigPath();
    const std::string before = ReadText(path);
    (void)ConfigManager::TakeConfigWriteFailureNotice(); // one an earlier case left
    bool stored = true;
    std::function<void()> save;
    SUBCASE("UpdateConfigJson") {
        save = [&] { stored = ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["max_user_changes"] = 77; }); };
    }
    SUBCASE("Update") {
        save = [&] { ConfigManager::Update([](TrackerConfig& cfg) { cfg.MaxUserChanges = 77; }, &stored); };
    }
    CHECK(ReturnsWhileLocked(path, save));
    CHECK_FALSE(stored);
    CHECK((ReadText(path) == before));                    // in parentheses: a failure does not print the whole file
    CHECK(ConfigManager::TakeConfigWriteFailureNotice()); // the user is told
    save();
    CHECK(stored);
    CHECK(StoredSettings().value("max_user_changes", 0) == 77);
}

TEST_CASE("the settings can be read while another instance does not release its lock") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    cfg.MaxUserChanges = 77;
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    int loaded = 0;
    CHECK(ReturnsWhileLocked(ConfigManager::GetConfigPath(), [&] { loaded = ConfigManager::Load().MaxUserChanges; }));
    CHECK(loaded == 77);
}

TEST_CASE("the audit trail keeps an event while another instance does not release its lock") {
    const smatchet_tests::TestEnvGuard env;
    const std::string path = BackendAuditTrail::GetAuditFilePath();
    const std::string id = BackendAuditTrail::MakeOperationId("locked");
    const auto other = std::make_unique<ScopedFileLock>(path);
    REQUIRE(other->Held());
    BackendAuditTrail::AppendResult("update", "test", "SMAT-1", id, true, "");
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    bool written = false;
    while (!written && std::chrono::steady_clock::now() < deadline) {
        written = ReadText(path).find(id) != std::string::npos;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(written);
}
