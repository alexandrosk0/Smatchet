// The settings folder's file locks when a second Smatchet uses the same folder: what a save holds while it changes a
// file (DAT-07), and what happens while the other one does not let go (COR-09). The second instance is played by
// ScopedFileLock: two of them exclude each other within one process as two processes do.

#include "../../Source/Core/src/Config/ConfigManager_Internal.h" // SaveSecretMigration
#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "FileIo.h"
#include "TestEnvGuard.h"
#include "UiThreadAffinity.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

using smatchet::fileio::ScopedFileLock;

namespace {

// Far above the time any save waits, so that a slow machine does not fail a case.
constexpr std::chrono::seconds kPatience{20};

std::string ReadText(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

// Reads without the lock, so that it also works while a test holds it. On Windows the file cannot be opened for the
// moment in which a write replaces it: that is "not yet", so it asks again. What stays unreadable is returned as it is,
// and fails the case: a discarded value has no `value()`.
nlohmann::json StoredSettings() {
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    for (;;) {
        nlohmann::json j = nlohmann::json::parse(ReadText(ConfigManager::GetConfigPath()), nullptr, false);
        if (j.is_object() || std::chrono::steady_clock::now() >= deadline) {
            return j;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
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

namespace {

using smatchet::config_detail::ConfigFileState;
using Clock = std::chrono::steady_clock;

long long MsSince(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

struct SaveWorker {
    SaveWorker() {
        smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(20));
        smatchet::config_save::Start();
    }
    ~SaveWorker() {
        smatchet::config_save::Stop();
        smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(0));
    }
};

std::vector<ToolbarButton> Buttons(const char* commandId) {
    ToolbarButton button;
    button.CommandId = commandId;
    return std::vector<ToolbarButton>(1, button);
}

PersistentViewsFile OneView(const char* id) {
    PersistentViewsFile file;
    ViewDefinition view;
    view.Id = id;
    view.Name = id;
    file.Backends["Jira"].ActiveViewId = id;
    file.Backends["Jira"].Views.push_back(view);
    return file;
}

template <class Probe> bool Eventually(Probe probe) {
    const Clock::time_point deadline = Clock::now() + kPatience;
    while (!probe()) {
        if (Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

} // namespace

TEST_CASE("ScopedFileLock tells a lock in use from one that cannot be had") {
    const smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetUserDataDirectory() + "some.json";
    auto first = std::make_unique<ScopedFileLock>(path);
    REQUIRE(first->Held());
    CHECK_FALSE(first->TimedOut());
    {
        const ScopedFileLock second(path, std::chrono::milliseconds(0));
        CHECK_FALSE(second.Held());
        CHECK(second.TimedOut());
    }
    const Clock::time_point start = Clock::now();
    CHECK(ScopedFileLock(path, std::chrono::milliseconds(50)).TimedOut());
    CHECK(MsSince(start) >= 50);
    first.reset();
    CHECK(ScopedFileLock(path, std::chrono::milliseconds(0)).Held());

    const ScopedFileLock nowhere(ConfigManager::GetUserDataDirectory() + "no-such-folder/some.json");
    CHECK_FALSE(nowhere.Held());
    CHECK_FALSE(nowhere.TimedOut());
}

TEST_CASE("the UI thread hands a save to the worker instead of waiting for another instance") {
    const smatchet_tests::TestEnvGuard env;
    UiThreadAffinity::SetUiThread(); // this thread stands for the UI thread
    TrackerConfig cfg;
    ConfigManager::Save(cfg);
    (void)ConfigManager::TakeConfigWriteFailureNotice();
    const std::string path = ConfigManager::GetConfigPath();
    const SaveWorker worker;
    auto other = std::make_unique<ScopedFileLock>(path);
    REQUIRE(other->Held());
    ConfigManager::InvalidateCache();
    Clock::time_point start = Clock::now();
    (void)ConfigManager::Load();
    CHECK(MsSince(start) < 200); // no wait at all; a worker thread's read waits 250 ms
    cfg.MaxUserChanges = 77;
    start = Clock::now();
    ConfigManager::Save(cfg);
    CHECK(MsSince(start) < 1500);                               // 100 ms, against 2 s off the UI thread
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice()); // it is not lost, so nothing is reported yet
    other.reset();
    CHECK(Eventually([] { return StoredSettings().value("max_user_changes", 0) == 77; }));
}

TEST_CASE("a change the settings file could not take does not undo the other instance's change later") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    const std::string path = ConfigManager::GetConfigPath();
    const SaveWorker worker;
    CHECK(ReturnsWhileLocked(path, [&] {
        bool stored = true;
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.MaxUserChanges = 77; }, &stored);
        CHECK_FALSE(stored);
        nlohmann::json theirs = StoredSettings(); // the other instance, which holds the lock, writes
        theirs["user_activity_day_window"] = 9;
        std::ofstream(path, std::ios::binary | std::ios::trunc) << theirs.dump();
    }));
    smatchet::config_save::EnqueueConfigJsonKey("selftest_key", 1);
    CHECK(Eventually([] { return StoredSettings().value("selftest_key", 0) == 1; }));
    CHECK(StoredSettings().value("user_activity_day_window", 0) == 9);
}

TEST_CASE("stopping the save worker waits for another instance, but not for ever") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    REQUIRE(ConfigManager::UpdatePersistentViews([](PersistentViewsFile& file) {
                file = OneView("old");
                return true;
            }) == ConfigManager::ViewsUpdate::Stored);
    auto settings = std::make_unique<ScopedFileLock>(ConfigManager::GetConfigPath());
    auto views = std::make_unique<ScopedFileLock>(ConfigManager::GetViewsPath());
    REQUIRE(settings->Held());
    REQUIRE(views->Held());
    smatchet::config_save::Start();
    TrackerConfig cfg;
    cfg.MaxUserChanges = 77;
    smatchet::config_save::EnqueueTrackerConfig(cfg);
    smatchet::config_save::EnqueueConfigJsonKey("selftest_key", 1);
    smatchet::config_save::EnqueuePersistentViews(OneView("new"));
    smatchet::config_save::EnqueueToolbarAppend("Jira", Buttons("view.refresh"));
    const Clock::time_point start = Clock::now();
    std::future<void> stopping = std::async(std::launch::async, [] { smatchet::config_save::Stop(); });
    SUBCASE("released in time: everything is written") {
        std::this_thread::sleep_for(std::chrono::milliseconds(2500)); // longer than one pass waits
        settings.reset();
        views.reset();
        stopping.get();
        CHECK(StoredSettings().value("max_user_changes", 0) == 77);
        CHECK(StoredSettings().value("selftest_key", 0) == 1);
        const PersistentViewsFile stored = ConfigManager::LoadPersistentViewsFromDisk();
        REQUIRE(stored.Backends.count("Jira") == 1);
        CHECK(stored.Backends.at("Jira").ActiveViewId == "new");
        CHECK(stored.Backends.at("Jira").ToolbarAppend.size() == 1);
    }
    SUBCASE("never released: the exit goes on") {
        stopping.get();
        CHECK(MsSince(start) < 15000); // 2 s for a pass under way and 5 s for the last one, not that per file
    }
}

TEST_CASE("a views change keeps other instances out and refuses a second one inside it") {
    const smatchet_tests::TestEnvGuard env;
    LockProbe other;
    CHECK(ConfigManager::UpdatePersistentViews([](PersistentViewsFile&) { return false; }) ==
          ConfigManager::ViewsUpdate::Unchanged);
    CHECK(ConfigManager::UpdatePersistentViews([&](PersistentViewsFile& file) {
              file = OneView("mine");
              return other.IsLockedOut(ConfigManager::GetViewsPath());
          }) == ConfigManager::ViewsUpdate::Stored);
    const auto nested = [](PersistentViewsFile&) {
        ConfigManager::UpdatePersistentViews([](PersistentViewsFile&) { return true; });
        return true;
    };
    CHECK_THROWS_AS(ConfigManager::UpdatePersistentViews(nested), std::logic_error);
    CHECK_THROWS_AS(ConfigManager::Update([](TrackerConfig& cfg) { ConfigManager::Save(cfg); }), std::logic_error);
    // Both locks are free again after the throw.
    CHECK(ScopedFileLock(ConfigManager::GetViewsPath(), std::chrono::milliseconds(0)).Held());
    CHECK(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["selftest_key"] = 1; }));
    CHECK(ConfigManager::LoadPersistentViewsFromDisk().Backends.at("Jira").ActiveViewId == "mine");
}

TEST_CASE("toolbar buttons and views saved at the same time are both kept (UIB-14)") {
    const smatchet_tests::TestEnvGuard env;
    const SaveWorker worker;
    auto other = std::make_unique<ScopedFileLock>(ConfigManager::GetViewsPath());
    smatchet::config_save::EnqueueToolbarAppend("Jira", Buttons("first"));
    smatchet::config_save::EnqueuePersistentViews(OneView("new"));
    smatchet::config_save::EnqueueToolbarAppend("Jira", Buttons("second"));
    std::vector<ToolbarButton> waiting;
    REQUIRE(smatchet::config_save::PendingToolbarAppend("Jira", waiting)); // what the editor shows until then
    REQUIRE(waiting.size() == 1);
    CHECK(waiting[0].CommandId == "second");
    other.reset();
    REQUIRE(Eventually([] {
        std::vector<ToolbarButton> pending;
        return !smatchet::config_save::PendingToolbarAppend("Jira", pending) &&
               ConfigManager::LoadPersistentViewsFromDisk().Backends["Jira"].ActiveViewId == "new";
    }));
    const ViewWorkspaceState jira = ConfigManager::LoadPersistentViewsFromDisk().Backends["Jira"];
    REQUIRE(jira.ToolbarAppend.size() == 1);
    CHECK(jira.ToolbarAppend[0].CommandId == "second");
}

TEST_CASE("a queue of audit events waits once for another instance, not once per event") {
    const smatchet_tests::TestEnvGuard env;
    const std::string path = BackendAuditTrail::GetAuditFilePath();
    const ScopedFileLock other(path);
    REQUIRE(other.Held());
    std::string last;
    for (int i = 0; i < 300; ++i) {
        last = BackendAuditTrail::MakeOperationId("queued");
        BackendAuditTrail::AppendResult("update", "test", "SMAT-1", last, true, "");
    }
    const Clock::time_point start = Clock::now();
    CHECK(Eventually([&] { return ReadText(path).find(last) != std::string::npos; }));
    CHECK(MsSince(start) < 8000); // 3 s of waits in all; 30 ms for each event would be 9 s
}

TEST_CASE("Update while another instance uses the file changes the save that is waiting") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    const SaveWorker worker;
    auto other = std::make_unique<ScopedFileLock>(ConfigManager::GetConfigPath());
    REQUIRE(other->Held());
    TrackerConfig cfg;
    cfg.MaxUserChanges = 77;
    smatchet::config_save::EnqueueTrackerConfig(cfg);
    UiThreadAffinity::SetUiThread(); // so that Update gives up while the worker still waits with the save queued
    bool stored = true;
    const TrackerConfig result = ConfigManager::Update([](TrackerConfig& c) { c.UserActivityDayWindow = 9; }, &stored);
    CHECK_FALSE(stored);
    CHECK(result.MaxUserChanges == 77);
    CHECK(result.UserActivityDayWindow == 9);
    other.reset();
    CHECK(Eventually([] {
        const nlohmann::json j = StoredSettings();
        return j.value("max_user_changes", 0) == 77 && j.value("user_activity_day_window", 0) == 9;
    }));
}

TEST_CASE("a save that another instance keeps out and no worker takes over is reported") {
    const smatchet_tests::TestEnvGuard env;
    UiThreadAffinity::SetUiThread(); // the short wait
    TrackerConfig cfg;
    ConfigManager::Save(cfg); // also ends a failure episode an earlier case left open
    (void)ConfigManager::TakeConfigWriteFailureNotice();
    const ScopedFileLock other(ConfigManager::GetConfigPath());
    REQUIRE(other.Held());
    cfg.MaxUserChanges = 77;
    ConfigManager::Save(cfg);
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
    CHECK(StoredSettings().value("max_user_changes", 0) != 77);
}

TEST_CASE("the panes file is not written while another instance uses it") {
    const smatchet_tests::TestEnvGuard env;
    UiThreadAffinity::SetUiThread(); // the short wait
    PersistentPanesFile panes;
    GridPaneDescriptor pane;
    pane.Id = "first";
    panes.Panes.push_back(pane);
    REQUIRE(ConfigManager::SavePanesToDisk(panes));
    const std::string before = ReadText(ConfigManager::GetPanesPath());
    panes.Panes[0].Id = "second";
    {
        const ScopedFileLock other(ConfigManager::GetPanesPath());
        REQUIRE(other.Held());
        CHECK_FALSE(ConfigManager::SavePanesToDisk(panes));
        CHECK(ReadText(ConfigManager::GetPanesPath()) == before);
    }
    CHECK(ConfigManager::SavePanesToDisk(panes));
    CHECK(ReadText(ConfigManager::GetPanesPath()) != before);
}

TEST_CASE("a file that another instance is replacing is never taken for a missing or damaged one") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    const std::string path = ConfigManager::GetConfigPath();
    const std::string text = ReadText(path);
    UiThreadAffinity::SetUiThread(); // a UI thread reads without the lock when a writer has it
    // A save of this process would keep its own reads out. This write shares nothing with them but the file.
    std::future<void> other = std::async(std::launch::async, [&path, &text] {
        for (int i = 0; i < 200; ++i) {
            const ScopedFileLock lock(path);
            ConfigManager::AtomicWriteTextFile(path, text);
        }
    });
    int loaded = 0;
    int wrong = 0;
    do {
        const ConfigFileState state = smatchet::config_detail::ReadConfigFile(path).State;
        loaded += state == ConfigFileState::Loaded ? 1 : 0;
        // "Unreadable" is an honest answer: nothing is written over such a file.
        wrong += state == ConfigFileState::Missing || state == ConfigFileState::Damaged ? 1 : 0;
    } while (other.wait_for(std::chrono::seconds(0)) != std::future_status::ready);
    other.get();
    CHECK(loaded > 0);
    CHECK(wrong == 0);
}

#if defined(_WIN32)
struct HandleCloser {
    using pointer = HANDLE;
    void operator()(HANDLE handle) const { ::CloseHandle(handle); }
};
using HeldFile = std::unique_ptr<HANDLE, HandleCloser>;

// A program, such as a virus scanner, that lets nobody else open the file.
HeldFile OpenExclusively(const std::string& path) {
    const HANDLE handle = ::CreateFileW(smatchet::fileio::Utf8ToWide(path).c_str(), GENERIC_READ, 0, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    return HeldFile(handle);
}

// Whether `use` succeeds while another program has the file for the first 15 ms. The retries go on for 50 ms or more; a
// round can fail on a machine so busy that the other program keeps the file longer, hence more than one.
bool SucceedsOnceReleased(const std::string& path, const std::function<bool()>& use) {
    for (int round = 0; round < 10; ++round) {
        HeldFile file = OpenExclusively(path);
        std::future<void> released = std::async(std::launch::async, [&file] {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            file.reset();
        });
        const bool ok = use();
        released.get();
        if (ok) {
            return true;
        }
    }
    return false;
}

TEST_CASE("the settings are read and written although another program has the file open for a moment") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    const std::string path = ConfigManager::GetConfigPath();
    {
        const HeldFile file = OpenExclusively(path);
        CHECK(smatchet::config_detail::ReadConfigFile(path).State == ConfigFileState::Unreadable);
    }
    CHECK(SucceedsOnceReleased(
        path, [&] { return smatchet::config_detail::ReadConfigFile(path).State == ConfigFileState::Loaded; }));
    CHECK(SucceedsOnceReleased(path, [&] {
        std::string error;
        return smatchet::fileio::WriteFileAtomically(path, "{}", 2, smatchet::fileio::AtomicWriteOptions(), error);
    }));
}
#endif

TEST_CASE("encrypting old plain-text keys waits for a reader of the file") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Save(TrackerConfig());
    TrackerConfig migrated = ConfigManager::Load();
    migrated.MaxUserChanges = 77; // stands for the keys, which this platform does not encrypt
    const nlohmann::json readFrom = ConfigManager::LoadMergedConfigJson();
    // One attempt per round. A round can fail when the machine is so busy that the reader keeps the lock over 50 ms.
    bool isStored = false;
    for (int round = 0; round < 10 && !isStored; ++round) {
        auto reader = std::make_unique<ScopedFileLock>(ConfigManager::GetConfigPath());
        REQUIRE(reader->Held());
        std::future<void> done = std::async(std::launch::async, [&reader] {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            reader.reset();
        });
        CHECK(smatchet::config_detail::SaveSecretMigration(migrated, readFrom));
        done.get();
        isStored = StoredSettings().value("max_user_changes", 0) == 77;
    }
    CHECK(isStored);
}
