// A settings file that cannot be read at startup (#2646), through the real AppController::Initialize: the recent picks
// saved in it are not replaced by the session's first pick, and the startup toast gives the advice that fits. Linked
// into SmatchetCommandsTests, which has the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/TestEnvGuard.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "ITrackerBackendFactory.h"
#include "RecentSelections.h"
#include "Ui/StartupConfigWarningText.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>

namespace {

namespace fs = ghc::filesystem;

const char* const kSavedPicks =
    R"({"read_only_mode":false,"tracker_type":"Jira","recent_selections":[{"scope":"t|field","ids":["saved"]}]})";
constexpr std::uintmax_t kOverReadCap = 64u * 1024u * 1024u + 1u; // unreadable on every platform, also as root

class FakeJiraFactory : public ITrackerBackendFactory {
  public:
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        return std::unique_ptr<ITrackerBackend>(new smatchet_tests::FakeTrackerClient("Jira"));
    }
};

struct ResetRecentsOnExit {
    ResetRecentsOnExit() { smatchet::recents::ResetSharedForTests(); }
    ResetRecentsOnExit(const ResetRecentsOnExit&) = delete;
    ResetRecentsOnExit& operator=(const ResetRecentsOnExit&) = delete;
    ~ResetRecentsOnExit() { smatchet::recents::ResetSharedForTests(); }
};

} // namespace

TEST_CASE("startup with an unreadable config: the first pick does not replace the saved recent picks (#2646)") {
    smatchet_tests::TestEnvGuard env;
    const ResetRecentsOnExit resetRecents;
    const std::string path = ConfigManager::GetConfigPath();
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << kSavedPicks;
        REQUIRE(f.good());
    }
    const std::uintmax_t savedSize = fs::file_size(path);
    nlohmann::json expected = nlohmann::json::array({"saved"});
    SUBCASE("readable: the pick is added to the saved ones") { expected = nlohmann::json::array({"new", "saved"}); }
    SUBCASE("unreadable: the saved picks stay as they are") { fs::resize_file(path, kOverReadCap); }
    ConfigManager::InvalidateCache();

    AppController app;
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new FakeJiraFactory()));
    app.SetLegacyCacheImportEnabled(false);
    app.Initialize(":memory:", "Jira");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));

    fs::resize_file(path, savedSize); // readable again: only the session's own rule protects the file now
    smatchet::recents::RecordAndPersist("t|field", "new");
    smatchet::config_save::Stop(); // writes what is queued

    const nlohmann::json disk = ConfigManager::LoadMergedConfigJson();
    REQUIRE(disk.contains(smatchet::recents::kConfigJsonKey));
    REQUIRE(disk[smatchet::recents::kConfigJsonKey].size() == 1u);
    CHECK(disk[smatchet::recents::kConfigJsonKey][0]["ids"] == expected);
}

TEST_CASE("the startup settings warning gives the advice that fits the file's state (#2646)") {
    ConfigManager::StartupConfigWarning warning;
    CHECK(smatchet::ui::StartupConfigWarningText(warning).empty());

    warning.FileName = "smatchet_config.json";
    const std::string damaged = smatchet::ui::StartupConfigWarningText(warning);
    CHECK(damaged.find("smatchet_config.json") != std::string::npos);
    CHECK(damaged.find("Save to rewrite it") != std::string::npos);

    warning.Unreadable = true;
    const std::string unreadable = smatchet::ui::StartupConfigWarningText(warning);
    CHECK(unreadable.find("smatchet_config.json") != std::string::npos);
    CHECK(unreadable.find("not saved in this session") != std::string::npos);
    CHECK(unreadable.find("then restart Smatchet.") != std::string::npos); // not cut short
}
