// A config file that exists but cannot be read, or holds no JSON object (#2646): the session is
// warned at startup, no write replaces a file whose content is unknown, and a damaged file is copied aside before it is
// replaced.
//
// The unreadable case uses a file over the 64 MiB read cap: it takes the same path as a failed open or read, and works
// on every platform and as root (which ignores file modes). An exclusive handle (Windows) and a mode-0 file (POSIX,
// skipped for root) cover the failed open itself.

#include "../support/DataSyncFaultScope.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"
#include "ConfigSaveWorker.h"
#include "UiThreadAffinity.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

namespace fs = ghc::filesystem;

const char* const kUserConfig =
    R"({"tracker_type":"Jira","domain":"mine.example","read_only_mode":false,"saved_by_user":"keep me"})";
constexpr std::uintmax_t kOverCap = 64u * 1024u * 1024u + 1u;

void WriteConfigFile(const std::string& content) {
    {
        std::ofstream f(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc);
        f << content;
        REQUIRE(f.good());
    }
    ConfigManager::InvalidateCache();
}

std::string ReadConfigFileBytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

nlohmann::json ConfigOnDisk() {
    return nlohmann::json::parse(ReadConfigFileBytes(ConfigManager::GetConfigPath()), nullptr, false);
}

// The user's config grown past the read cap with trailing NUL bytes, and back.
void MakeUnreadable() {
    WriteConfigFile(kUserConfig);
    fs::resize_file(ConfigManager::GetConfigPath(), kOverCap);
}
void MakeReadable() { fs::resize_file(ConfigManager::GetConfigPath(), std::string(kUserConfig).size()); }

bool StillTheUsersFile() {
    if (fs::file_size(ConfigManager::GetConfigPath()) != kOverCap) {
        return false;
    }
    std::ifstream f(ConfigManager::GetConfigPath(), std::ios::binary);
    std::string head(std::string(kUserConfig).size(), '\0');
    f.read(&head[0], static_cast<std::streamsize>(head.size()));
    return head == kUserConfig;
}

std::vector<std::string> DamagedCopies(const smatchet_tests::TestEnvGuard& env) {
    std::vector<std::string> copies;
    for (const auto& entry : fs::directory_iterator(env.Dir())) {
        if (entry.path().filename().string().find("smatchet_config.json.corrupt-") == 0) {
            copies.push_back(entry.path().string());
        }
    }
    return copies;
}

void ClearNotices() {
    smatchet::config_detail::NoteConfigWriteOutcome(true); // ends a failure episode an earlier case left open
    (void)ConfigManager::TakeStartupConfigWarning(TrackerConfig());
    (void)ConfigManager::TakeConfigWriteFailureNotice();
}

struct StopWorkerOnExit {
    StopWorkerOnExit() = default;
    StopWorkerOnExit(const StopWorkerOnExit&) = delete;
    StopWorkerOnExit& operator=(const StopWorkerOnExit&) = delete;
    ~StopWorkerOnExit() { smatchet::config_save::Stop(); }
};

struct RetryBaseDelayScope {
    explicit RetryBaseDelayScope(std::chrono::milliseconds base) {
        smatchet::config_save::SetRetryBaseDelayForTest(base);
    }
    RetryBaseDelayScope(const RetryBaseDelayScope&) = delete;
    RetryBaseDelayScope& operator=(const RetryBaseDelayScope&) = delete;
    ~RetryBaseDelayScope() { smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(0)); }
};

template <class Condition> bool WaitFor(Condition condition) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

} // namespace

TEST_CASE("an unreadable config latches the startup warning and is not taken for a first run (#2646)") {
    smatchet_tests::TestEnvGuard env;
    MakeUnreadable();
    ClearNotices();

    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.FromUnreadableFile);
    CHECK(cfg.Domain.empty());
    CHECK(cfg.ReadOnlyMode);                // unknown settings: stay on the safe side
    CHECK_FALSE(cfg.ShowPreferencesWindow); // but it is not a fresh profile
    const ConfigManager::StartupConfigWarning warning = ConfigManager::TakeStartupConfigWarning(cfg);
    CHECK(warning.FileName == "smatchet_config.json");
    CHECK(warning.Unreadable);
    // A read that failed for someone else while the live config loaded well is no reason to warn.
    CHECK(ConfigManager::TakeStartupConfigWarning(TrackerConfig()).FileName.empty());

    // The boot-time layout migration must not reset imgui.ini for a version that is only unknown.
    const int currentLayout = ConfigManager::kCurrentLayoutSchemaVersion; // CHECK would odr-use the static member
    CHECK(cfg.LayoutSchemaVersion == currentLayout);
}

TEST_CASE("defaults for an unreadable config are cached; only a worker reads the file again (#2646)") {
    smatchet_tests::TestEnvGuard env;
    UiThreadAffinity::SetUiThread(); // this thread stands for the UI thread
    const auto loadOnWorker = [] {
        TrackerConfig cfg;
        std::thread([&cfg] { cfg = ConfigManager::Load(); }).join();
        return cfg;
    };
    MakeUnreadable();
    REQUIRE(ConfigManager::Load().FromUnreadableFile);
    MakeReadable();
    CHECK(
        loadOnWorker().FromUnreadableFile); // kept for a moment, so a load per request does not read the disk each time
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    CHECK(ConfigManager::Load().FromUnreadableFile); // the UI thread never retries by itself
    CHECK(loadOnWorker().Domain == "mine.example");
    CHECK(ConfigManager::Load().Domain == "mine.example"); // and it gets what the worker read
}

TEST_CASE("the saved image of an unreadable config is cached until a load reads the file (#2646)") {
    smatchet_tests::TestEnvGuard env;
    UiThreadAffinity::SetUiThread();
    WriteConfigFile(kUserConfig);
    // A key that waits for a restart: LoadSaved keeps its own image, apart from Load's.
    REQUIRE(ConfigManager::SetConfigKey("domain", "next.example", ConfigManager::KeyEffect::Restart));
    REQUIRE(ConfigManager::LoadSaved().Domain == "next.example");
    MakeUnreadable();
    REQUIRE(ConfigManager::Load().FromUnreadableFile);
    REQUIRE(ConfigManager::LoadSaved().FromUnreadableFile);
    MakeReadable();
    CHECK(ConfigManager::LoadSaved().FromUnreadableFile); // not read again on the UI thread
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    std::thread([] { (void)ConfigManager::Load(); }).join();
    CHECK_FALSE(ConfigManager::LoadSaved().FromUnreadableFile);
    CHECK(ConfigManager::LoadSaved().Domain == "mine.example");
}

TEST_CASE("a refused update of an unreadable config leaves the Lua consent unsettled (#2646)") {
    smatchet_tests::TestEnvGuard env;
    MakeUnreadable();
    bool stored = true;
    const auto settle = [](TrackerConfig& cfg) { cfg.LuaScriptConsentInitialized = true; };
    ConfigManager::Update(settle, &stored);
    CHECK_FALSE(stored);
    CHECK_FALSE(smatchet::config_detail::IsLuaConsentInitializedNoted(ConfigManager::GetConfigPath()));
}

TEST_CASE("no write replaces a config that cannot be read (#2646)") {
    smatchet_tests::TestEnvGuard env;
    MakeUnreadable();
    ClearNotices();

    SUBCASE("Save") {
        TrackerConfig edited;
        edited.Domain = "other.example";
        ConfigManager::Save(edited);
    }
    SUBCASE("Update") {
        bool stored = true;
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.Domain = "other.example"; }, &stored);
        CHECK_FALSE(stored);
    }
    SUBCASE("UpdateConfigJson") {
        bool mutated = false;
        CHECK_FALSE(ConfigManager::UpdateConfigJson([&mutated](nlohmann::json& j) {
            mutated = true;
            j["one_key"] = 1;
        }));
        CHECK_FALSE(mutated);
    }
    SUBCASE("SetConfigKey") {
        CHECK_FALSE(ConfigManager::SetConfigKey("domain", "other.example", ConfigManager::KeyEffect::Live));
    }
    SUBCASE("SaveAnnotateAnalysis") { CHECK_FALSE(ConfigManager::SaveAnnotateAnalysis(AnnotateAnalysisConfig())); }

    CHECK(StillTheUsersFile());
    CHECK(ConfigManager::TakeConfigWriteFailureNotice()); // the user is told
}

TEST_CASE("defaults loaded from an unreadable config never reach the file once it is readable again (#2646)") {
    smatchet_tests::TestEnvGuard env;
    MakeUnreadable();
    TrackerConfig live = ConfigManager::Load(); // the UI's live config for the rest of the session
    MakeReadable();
    ConfigManager::InvalidateCache();
    ClearNotices();
    live.ShowPerformanceWindow = true;

    SUBCASE("a synchronous save") {
        ConfigManager::Save(live);
        CHECK(ConfigManager::TakeConfigWriteFailureNotice());
        CHECK(ReadConfigFileBytes(ConfigManager::GetConfigPath()) == kUserConfig);
    }
    SUBCASE("a queued save, and the raw key that would have carried it") {
        const StopWorkerOnExit stopWorker{};
        smatchet::config_save::Start();
        smatchet::config_save::EnqueueTrackerConfig(live);
        CHECK(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["one_key"] = 1; }));
        smatchet::config_save::Stop();
        const nlohmann::json disk = ConfigOnDisk();
        CHECK(disk.value("domain", "") == "mine.example");
        CHECK(disk.value("saved_by_user", "") == "keep me");
        CHECK(disk.value("one_key", 0) == 1);
    }
    SUBCASE("an update reads the file itself, so it is stored") {
        bool stored = false;
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; }, &stored);
        CHECK(stored);
        const nlohmann::json disk = ConfigOnDisk();
        CHECK(disk.value("domain", "") == "mine.example");
        CHECK(disk.value("read_only_mode", false));
    }
}

TEST_CASE("a good live config is saved once an unreadable file is readable again (#2646)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile(kUserConfig);
    TrackerConfig live = ConfigManager::Load();
    REQUIRE_FALSE(live.FromUnreadableFile);
    live.Domain = "edited.example";
    const StopWorkerOnExit stopWorker{};
    smatchet::config_save::Start();
    MakeUnreadable();
    ConfigManager::Save(live); // refused, and handed to the worker
    CHECK(StillTheUsersFile());
    MakeReadable();
    smatchet::config_save::Stop(); // the last pass writes what is still queued
    const nlohmann::json disk = ConfigOnDisk();
    CHECK(disk.value("domain", "") == "edited.example");
    CHECK(disk.value("saved_by_user", "") == "keep me");
}

TEST_CASE("a damaged config latches the warning and is copied before a save replaces it (#2646)") {
    smatchet_tests::TestEnvGuard env;
    std::string damaged;
    SUBCASE("not JSON") { damaged = R"({"domain":"mine.example", "api_tok)"; }
    SUBCASE("a root that is not an object") { damaged = R"(["mine.example"])"; }
    WriteConfigFile(damaged);
    ClearNotices();

    TrackerConfig cfg = ConfigManager::Load();
    CHECK_FALSE(cfg.FromUnreadableFile); // its content is known, so the user may rewrite it from Preferences
    const ConfigManager::StartupConfigWarning warning = ConfigManager::TakeStartupConfigWarning(cfg);
    CHECK(warning.FileName == "smatchet_config.json");
    CHECK_FALSE(warning.Unreadable);
    CHECK(DamagedCopies(env).empty()); // a load alone writes nothing

    cfg.Domain = "new.example";
    ConfigManager::Save(cfg);
    CHECK(ConfigOnDisk().value("domain", "") == "new.example");
    const std::vector<std::string> copies = DamagedCopies(env);
    REQUIRE(copies.size() == 1u);
    CHECK(ReadConfigFileBytes(copies[0]) == damaged);
#if !defined(_WIN32)
    struct stat st {};
    REQUIRE(::stat(copies[0].c_str(), &st) == 0);
    CHECK((static_cast<unsigned int>(st.st_mode) & 0077u) == 0u); // it can hold secrets
#endif

    ConfigManager::Save(cfg); // the file is good now: no second copy
    CHECK(DamagedCopies(env).size() == 1u);
}

TEST_CASE("an empty config file warns, and a save fills it without keeping a copy (#2646)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile("");
    ClearNotices();
    TrackerConfig cfg = ConfigManager::Load();
    CHECK_FALSE(cfg.FromUnreadableFile);
    CHECK(ConfigManager::TakeStartupConfigWarning(cfg).FileName == "smatchet_config.json");
    cfg.Domain = "new.example";
    ConfigManager::Save(cfg);
    CHECK(ConfigOnDisk().value("domain", "") == "new.example");
    CHECK(DamagedCopies(env).empty());
}

TEST_CASE("a missing config is a first run: no warning, and a save creates it (#2646)") {
    smatchet_tests::TestEnvGuard env;
    fs::remove(ConfigManager::GetConfigPath());
    ConfigManager::InvalidateCache();
    ClearNotices();
    TrackerConfig cfg = ConfigManager::Load();
    CHECK_FALSE(cfg.FromUnreadableFile);
    CHECK(cfg.ShowPreferencesWindow);
    CHECK(ConfigManager::TakeStartupConfigWarning(cfg).FileName.empty());
    cfg.Domain = "new.example";
    ConfigManager::Save(cfg);
    CHECK(ConfigOnDisk().value("domain", "") == "new.example");
}

TEST_CASE("a config that cannot be opened is left alone by a save (#2646)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile(kUserConfig);
#if defined(_WIN32)
    const std::string path = ConfigManager::GetConfigPath();
    const HANDLE exclusive = ::CreateFileA(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(exclusive != INVALID_HANDLE_VALUE);
#else
    if (::geteuid() == 0) {
        MESSAGE("running as root, which ignores file modes: the failed open is not exercised");
        return;
    }
    REQUIRE(::chmod(ConfigManager::GetConfigPath().c_str(), 0) == 0);
#endif
    ClearNotices();
    TrackerConfig cfg = ConfigManager::Load();
    const ConfigManager::StartupConfigWarning warning = ConfigManager::TakeStartupConfigWarning(cfg);
    TrackerConfig edited;
    edited.Domain = "other.example";
    ConfigManager::Save(edited);
#if defined(_WIN32)
    ::CloseHandle(exclusive);
#else
    REQUIRE(::chmod(ConfigManager::GetConfigPath().c_str(), 0600) == 0);
#endif
    CHECK(cfg.FromUnreadableFile);
    CHECK(warning.Unreadable);
    CHECK(ReadConfigFileBytes(ConfigManager::GetConfigPath()) == kUserConfig);
}

TEST_CASE("annotate settings loaded from an unreadable config are never saved over it (#2646)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile(R"({"domain":"mine.example","annotate_analysis":{"p4_exe":"my-p4"}})");
    const std::string saved = ReadConfigFileBytes(ConfigManager::GetConfigPath());
    fs::resize_file(ConfigManager::GetConfigPath(), kOverCap);
    AnnotateAnalysisConfig live = ConfigManager::LoadAnnotateAnalysis();
    CHECK(live.FromUnreadableFile);
    fs::resize_file(ConfigManager::GetConfigPath(), saved.size());

    live.ShowRawCallstack = true;
    ClearNotices();
    CHECK_FALSE(ConfigManager::SaveAnnotateAnalysis(live));
    CHECK(ReadConfigFileBytes(ConfigManager::GetConfigPath()) == saved);
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
    CHECK(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["one_key"] = 1; })); // ends the failure episode
    CHECK_FALSE(ConfigManager::SaveAnnotateAnalysis(live));
    CHECK(ConfigManager::TakeConfigWriteFailureNotice()); // the next dropped edit is announced too

    AnnotateAnalysisConfig good = ConfigManager::LoadAnnotateAnalysis();
    CHECK_FALSE(good.FromUnreadableFile);
    CHECK(good.P4Executable == "my-p4");
    good.ShowRawCallstack = true;
    CHECK(ConfigManager::SaveAnnotateAnalysis(good));
    CHECK(ConfigManager::LoadAnnotateAnalysis().ShowRawCallstack);
}

TEST_CASE("a queued annotate save: defaults from an unreadable config are not retried, a real change is (#2646)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile(R"({"domain":"mine.example","annotate_analysis":{"p4_exe":"my-p4"}})");
    const std::uintmax_t savedSize = fs::file_size(ConfigManager::GetConfigPath());
    AnnotateAnalysisConfig good = ConfigManager::LoadAnnotateAnalysis();
    good.ShowRawCallstack = true;
    fs::resize_file(ConfigManager::GetConfigPath(), kOverCap);
    const AnnotateAnalysisConfig defaults = ConfigManager::LoadAnnotateAnalysis();
    REQUIRE(defaults.FromUnreadableFile);
    ClearNotices();
    const RetryBaseDelayScope retryDelay(std::chrono::milliseconds(200));
    const StopWorkerOnExit stopWorker{};
    smatchet::config_save::Start();

    SUBCASE("defaults") {
        fs::resize_file(ConfigManager::GetConfigPath(), savedSize);
        smatchet::config_save::EnqueueAnnotateConfig(defaults);
        REQUIRE(WaitFor([] { return ConfigManager::TakeConfigWriteFailureNotice(); }));
        // A good write ends the failure episode, so a retry of the refused image would raise a second notice.
        REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["one_key"] = 1; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(700)); // past the first retry
        CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice());
        smatchet::config_save::Stop();
        CHECK(ConfigManager::LoadAnnotateAnalysis().P4Executable == "my-p4");
    }
    SUBCASE("a change made to settings that did load") {
        smatchet::config_save::EnqueueAnnotateConfig(good);
        REQUIRE(WaitFor([] { return ConfigManager::TakeConfigWriteFailureNotice(); }));
        CHECK(fs::file_size(ConfigManager::GetConfigPath()) == kOverCap);
        fs::resize_file(ConfigManager::GetConfigPath(), savedSize); // no further enqueue: only the retry can write it
        CHECK(WaitFor([] { return ConfigManager::LoadAnnotateAnalysis().ShowRawCallstack; }));
        CHECK(ConfigOnDisk().value("domain", "") == "mine.example");
    }
}

TEST_CASE("a damaged config that cannot be copied is not replaced, and retries make one copy (#2646)") {
    smatchet_tests::TestEnvGuard env;
    const std::string damaged = R"({"domain":"mine.example", "api_tok)";
    WriteConfigFile(damaged);
    ClearNotices();
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "new.example";

    // Directories in the way of every copy name the next half minute can produce.
    std::vector<std::string> blockers;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    for (std::int64_t t = now - 1; t < now + 30; ++t) {
        blockers.push_back(ConfigManager::GetConfigPath() + ".corrupt-" + std::to_string(t));
        fs::create_directory(blockers.back());
    }
    ConfigManager::Save(cfg);
    CHECK(ReadConfigFileBytes(ConfigManager::GetConfigPath()) == damaged);
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
    for (const std::string& dir : blockers) {
        fs::remove_all(dir);
    }

    // The copy succeeds, the write is what fails: the caller's change throws. The retry reuses the copy.
    CHECK_THROWS(ConfigManager::UpdateConfigJson([](nlohmann::json&) { throw std::runtime_error("no write"); }));
    REQUIRE(DamagedCopies(env).size() == 1u);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100)); // a new copy would get a new name
    ConfigManager::Save(cfg);
    CHECK(ConfigOnDisk().value("domain", "") == "new.example");
    const std::vector<std::string> copies = DamagedCopies(env);
    REQUIRE(copies.size() == 1u);
    CHECK(ReadConfigFileBytes(copies[0]) == damaged);
}

TEST_CASE("saving defaults from an unreadable config keeps the good settings still queued (#2646)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile(kUserConfig);
    TrackerConfig good = ConfigManager::Load();
    good.Domain = "edited.example";
    MakeUnreadable();
    const TrackerConfig defaults = ConfigManager::Load();
    REQUIRE(defaults.FromUnreadableFile);

    const StopWorkerOnExit stopWorker{};
    smatchet::config_save::Start();
    smatchet::config_save::EnqueueTrackerConfig(good);
    ConfigManager::Save(defaults); // takes the queued snapshot, cannot write it, and hands it back
    CHECK(StillTheUsersFile());
    MakeReadable();
    smatchet::config_save::Stop();
    CHECK(ConfigOnDisk().value("domain", "") == "edited.example");
}

TEST_CASE("a secret migration that cannot write still drops cached defaults, once") {
    smatchet_tests::TestEnvGuard env;
    MakeUnreadable();
    REQUIRE(ConfigManager::Load().FromUnreadableFile); // the defaults are cached
    MakeReadable();
    const nlohmann::json onDisk = ConfigManager::LoadMergedConfigJson();
    const TrackerConfig migrated = smatchet::config_detail::LoadTrackerConfigForUpdate();
    REQUIRE(migrated.Domain == "mine.example");

    const std::uint64_t count = ConfigManager::ChangeCount();
    {
        smatchet_tests::DataSyncFaultScope fault;
        CHECK_FALSE(smatchet::config_detail::SaveSecretMigration(migrated, onDisk));
        CHECK(ConfigManager::ChangeCount() == count + 1);
        CHECK_FALSE(smatchet::config_detail::SaveSecretMigration(migrated, onDisk));
        CHECK(ConfigManager::ChangeCount() == count + 1);
    }
    CHECK(ConfigManager::Load().Domain == "mine.example");
    ConfigManager::Save(migrated); // a write that works ends the failure episode
    (void)ConfigManager::TakeConfigWriteFailureNotice();
}

TEST_CASE("a key write never hands out defaults when its re-read fails (#2646)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile(kUserConfig);
    struct HookReset {
        HookReset() = default;
        HookReset(const HookReset&) = delete;
        HookReset& operator=(const HookReset&) = delete;
        ~HookReset() { smatchet::config_detail::SetKeyWrittenHookForTest(nullptr); }
    } const hookReset{};
    std::uintmax_t written = 0;
    smatchet::config_detail::SetKeyWrittenHookForTest([&written] {
        written = fs::file_size(ConfigManager::GetConfigPath());
        fs::resize_file(ConfigManager::GetConfigPath(), kOverCap);
    });
    ConfigManager::KeyWrite write;
    CHECK(ConfigManager::SetConfigKey("domain", "other.example", ConfigManager::KeyEffect::Live, &write));
    REQUIRE(written > 0u);
    TrackerConfig live;
    live.Domain = "mine.example";
    CHECK(ConfigManager::ApplyKeyWrite(write, &live) == ConfigManager::KeyApply::Superseded);
    CHECK(live.Domain == "mine.example");

    // The write itself landed, and a later save of the live config, which still has the old value, keeps it.
    fs::resize_file(ConfigManager::GetConfigPath(), written);
    ConfigManager::InvalidateCache();
    CHECK(ConfigOnDisk().value("domain", "") == "other.example");
    TrackerConfig session = ConfigManager::Load();
    session.Domain = "mine.example";
    ConfigManager::Save(session);
    CHECK(ConfigOnDisk().value("domain", "") == "other.example");
}

TEST_CASE("the refusal of defaults is announced once per config file (#2646)") {
    smatchet_tests::TestEnvGuard env;
    MakeUnreadable();
    const TrackerConfig defaults = ConfigManager::Load();
    MakeReadable();
    ConfigManager::InvalidateCache();
    ClearNotices();
    ConfigManager::Save(defaults);
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
    // A write that works ends the failure episode; the next refused save must not announce it again.
    CHECK(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["one_key"] = 1; }));
    ConfigManager::Save(defaults);
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice());
}
