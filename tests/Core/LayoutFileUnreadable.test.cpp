// smatchet_views.json and smatchet_panes.json when they exist but cannot be read, or are damaged (#2898): neither a
// load nor a save replaces a file whose content is unknown, and a damaged one is copied aside before it is replaced.
// "Unreadable" is a file over the 64 MiB read cap, which works on every platform and as root.
//
// Listed in SmatchetTests (all platforms' full suite) and SmatchetCommandsTests (the one that runs on Linux).

#include "../support/SavedViews.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "../../Source/Core/src/Config/ConfigManager_Internal.h" // ends a write-failure episode between cases
#include "ConfigSaveWorker.h"
#include "Ui/StartupConfigWarningText.h"
#include "Views.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = ghc::filesystem;

constexpr std::uintmax_t kOverCap = 64u * 1024u * 1024u + 1u;

const char* const kViews =
    R"({"version":2,"backends":{"Jira":{"active_view_id":"mine","views":[{"id":"mine","name":"Mine","jql":"project = X"}],)"
    R"("toolbar_append":[{"command_id":"view.refresh"}]}}})";
const char* const kPanes =
    R"({"version":1,"focused_pane_id":"p2","panes":[{"id":"p1","title":"A","backend_key":"Jira","view_id":"mine"},)"
    R"({"id":"p2","title":"B","backend_key":"Jira","view_id":"mine"}]})";

void WriteFile(const std::string& path, const std::string& content) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << content;
    REQUIRE(f.good());
}

std::string ReadBytes(const std::string& path, std::size_t count) {
    std::ifstream f(path, std::ios::binary);
    std::string head(count, '\0');
    f.read(&head[0], static_cast<std::streamsize>(count));
    head.resize(static_cast<std::size_t>(f.gcount()));
    return head;
}

void MakeUnreadable(const std::string& path, const std::string& content) {
    WriteFile(path, content);
    fs::resize_file(path, kOverCap);
}

bool Untouched(const std::string& path, const std::string& content) {
    return fs::file_size(path) == kOverCap && ReadBytes(path, content.size()) == content;
}

std::vector<std::string> DamagedCopies(const smatchet_tests::TestEnvGuard& env) {
    std::vector<std::string> copies;
    for (const auto& entry : fs::directory_iterator(env.Dir())) {
        if (entry.path().filename().string().find(".corrupt-") != std::string::npos) {
            copies.push_back(entry.path().string());
        }
    }
    return copies;
}

std::vector<ConfigManager::StartupConfigWarning> TakeWarnings() {
    std::vector<ConfigManager::StartupConfigWarning> out;
    ConfigManager::StartupConfigWarning warning;
    while (ConfigManager::TakeLayoutFileWarning(warning)) {
        out.push_back(warning);
    }
    return out;
}

void ClearNotices() {
    smatchet::config_detail::NoteConfigWriteOutcome(true); // ends a failure episode an earlier case left open
    (void)ConfigManager::TakeConfigWriteFailureNotice();
    (void)TakeWarnings();
}

TrackerConfig JiraConfig() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    return cfg;
}

ViewDefinition NamedView(const char* id) {
    ViewDefinition view;
    view.Id = id;
    view.Name = id;
    return view;
}

bool HasView(const PersistentViewsFile& file, const std::string& id) {
    const auto it = file.Backends.find("Jira");
    if (it == file.Backends.end()) {
        return false;
    }
    for (const ViewDefinition& view : it->second.Views) {
        if (view.Id == id) {
            return true;
        }
    }
    return false;
}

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

struct WorkerScope {
    explicit WorkerScope(std::chrono::milliseconds retryDelay) {
        smatchet::config_save::SetRetryBaseDelayForTest(retryDelay);
        smatchet::config_save::Start();
    }
    WorkerScope(const WorkerScope&) = delete;
    WorkerScope& operator=(const WorkerScope&) = delete;
    ~WorkerScope() {
        smatchet::config_save::Stop();
        smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(0));
    }
};

} // namespace

TEST_CASE("an unreadable views file is replaced neither by a load nor by a save of its defaults (#2898)") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetViewsPath();
    MakeUnreadable(path, kViews);
    ClearNotices();

    const ViewsStore store = ConfigManager::LoadViewsOrBootstrap(JiraConfig());
    CHECK(store.Views.size() == 1u); // the session still has a view to show
    CHECK(Untouched(path, kViews));
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice()); // the user changed nothing
    CHECK(TakeWarnings().empty());                              // a background read is not the session's views

    const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
    REQUIRE(disk.FromUnreadableFile);
    fs::resize_file(path, std::string(kViews).size()); // readable again: these are still only defaults
    CHECK_FALSE(smatchet_tests::StoreViewsFile(disk));
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
    CHECK(ReadBytes(path, 4096) == kViews);
    CHECK_FALSE(ConfigManager::LoadPersistentViewsFromDisk().FromUnreadableFile);
}

TEST_CASE("the session's views from an unreadable file: one warning, and no edit reaches the file (#2898)") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetViewsPath();
    MakeUnreadable(path, kViews);
    ClearNotices();

    Views views;
    views.EnsureLoaded(JiraConfig());
    views.EnsureLoaded(JiraConfig());
    CHECK(views.IsFromUnreadableFile());
    const std::vector<ConfigManager::StartupConfigWarning> warnings = TakeWarnings();
    REQUIRE(warnings.size() == 1u);
    CHECK(warnings[0].FileName == "smatchet_views.json");
    CHECK(warnings[0].Unreadable);
    TrackerConfig plane = JiraConfig();
    plane.TrackerType = "Plane";
    views.EnsureLoaded(plane);                                  // bootstraps another bucket
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice()); // still nothing the user did

    fs::resize_file(path, std::string(kViews).size());
    CHECK(views.Create(NamedView("new")));
    CHECK(ConfigManager::TakeConfigWriteFailureNotice()); // the edit is not saved, and the user is told
    CHECK(ReadBytes(path, 4096) == kViews);
    smatchet::config_detail::NoteConfigWriteOutcome(true); // e.g. the settings save of a view switch succeeds
    CHECK(views.Create(NamedView("newer")));
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice()); // told once, not for every view switch
}

TEST_CASE("an unreadable panes file is replaced neither by a load nor by a save of its defaults (#2898)") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetPanesPath();
    WriteFile(ConfigManager::GetViewsPath(), kViews);
    MakeUnreadable(path, kPanes);
    ClearNotices();

    bool bootstrapped = true;
    const PersistentPanesFile panes = ConfigManager::LoadPanesOrBootstrap(JiraConfig(), &bootstrapped);
    CHECK_FALSE(bootstrapped); // nothing to save
    REQUIRE(panes.Panes.size() == 1u);
    CHECK(panes.Panes[0].ViewId == "mine");
    CHECK(panes.FromUnreadableFile);
    CHECK(Untouched(path, kPanes));

    fs::resize_file(path, std::string(kPanes).size());
    CHECK_FALSE(ConfigManager::SavePanesToDisk(panes));
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice()); // an automatic save: the startup warning covers it
    CHECK(ReadBytes(path, 4096) == kPanes);
    CHECK(ConfigManager::LoadPanesOrBootstrap(JiraConfig()).Panes.size() == 2u);
}

TEST_CASE("layout loaded well is not saved over a file that has become unreadable (#2898)") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(ConfigManager::GetViewsPath(), kViews);
    WriteFile(ConfigManager::GetPanesPath(), kPanes);
    const PersistentViewsFile views = ConfigManager::LoadPersistentViewsFromDisk();
    const PersistentPanesFile panes = ConfigManager::LoadPanesFromDisk();
    fs::resize_file(ConfigManager::GetViewsPath(), kOverCap);
    fs::resize_file(ConfigManager::GetPanesPath(), kOverCap);
    ClearNotices();

    SUBCASE("views") { CHECK_FALSE(smatchet_tests::StoreViewsFile(views)); }
    SUBCASE("panes") { CHECK_FALSE(ConfigManager::SavePanesToDisk(panes)); }
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
    CHECK(Untouched(ConfigManager::GetViewsPath(), kViews));
    CHECK(Untouched(ConfigManager::GetPanesPath(), kPanes));
}

TEST_CASE("a queued views save waits for a readable file and keeps its toolbar buttons (#2898)") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetViewsPath();
    WriteFile(path, kViews);
    PersistentViewsFile edited = ConfigManager::LoadPersistentViewsFromDisk();
    edited.Backends["Jira"].Views.push_back(NamedView("added"));
    edited.Backends["Jira"].ToolbarAppend.clear(); // the toolbar editor owns them: they come from the file
    MakeUnreadable(path, kViews);
    const PersistentViewsFile defaults = ConfigManager::LoadPersistentViewsFromDisk();
    ClearNotices();
    const WorkerScope worker(std::chrono::milliseconds(200));

    SUBCASE("a real change is retried") {
        smatchet::config_save::EnqueuePersistentViews(edited);
        REQUIRE(WaitFor([] { return ConfigManager::TakeConfigWriteFailureNotice(); }));
        CHECK(Untouched(path, kViews));
        fs::resize_file(path, std::string(kViews).size()); // no further enqueue: only the retry can write it
        REQUIRE(WaitFor([] { return HasView(ConfigManager::LoadPersistentViewsFromDisk(), "added"); }));
        const PersistentViewsFile saved = ConfigManager::LoadPersistentViewsFromDisk();
        CHECK(HasView(saved, "mine"));
        REQUIRE(saved.Backends.at("Jira").ToolbarAppend.size() == 1u);
        CHECK(saved.Backends.at("Jira").ToolbarAppend[0].CommandId == "view.refresh");
    }
    SUBCASE("defaults never reach the file") {
        fs::resize_file(path, std::string(kViews).size());
        smatchet::config_save::EnqueuePersistentViews(defaults);
        smatchet::config_save::Stop(); // writes everything still queued
        CHECK(ConfigManager::TakeConfigWriteFailureNotice());
        CHECK(ReadBytes(path, 4096) == kViews);
    }
}

TEST_CASE("a queued panes save is retried until the file can be read, and defaults never are (#2898)") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetPanesPath();
    WriteFile(path, kPanes);
    PersistentPanesFile edited = ConfigManager::LoadPanesFromDisk();
    edited.Panes.pop_back();
    MakeUnreadable(path, kPanes);
    const PersistentPanesFile defaults = ConfigManager::LoadPanesFromDisk();
    REQUIRE(defaults.FromUnreadableFile);
    ClearNotices();
    const WorkerScope worker(std::chrono::milliseconds(200));

    SUBCASE("a real change") {
        smatchet::config_save::EnqueuePersistentPanes(edited);
        REQUIRE(WaitFor([] { return ConfigManager::TakeConfigWriteFailureNotice(); }));
        CHECK(Untouched(path, kPanes));
        fs::resize_file(path, std::string(kPanes).size()); // no further enqueue: only the retry can write it
        CHECK(WaitFor([] { return ConfigManager::LoadPanesFromDisk().Panes.size() == 1u; }));
    }
    SUBCASE("defaults") {
        fs::resize_file(path, std::string(kPanes).size());
        smatchet::config_save::EnqueuePersistentPanes(defaults);
        smatchet::config_save::Stop(); // writes everything still queued
        CHECK(ReadBytes(path, 4096) == kPanes);
        CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice());
    }
}

TEST_CASE("a damaged layout file is reported once and copied before it is replaced (#2898)") {
    smatchet_tests::TestEnvGuard env;
    std::string path = ConfigManager::GetPanesPath();
    std::string damaged;
    bool views = false;
    SUBCASE("views, not JSON") {
        path = ConfigManager::GetViewsPath();
        damaged = R"({"version":2,"backends":{"Jira":{"views":[{"id":"mi)";
        views = true;
    }
    SUBCASE("panes, not JSON") { damaged = R"({"panes":[{"id":"p1")"; }
    SUBCASE("panes, a value of the wrong type") {
        damaged = "{\n    \"panes\": [\n        {\n            \"id\": 7\n        }\n    ]\n}";
    }
    if (!views) {
        WriteFile(ConfigManager::GetViewsPath(), kViews);
    }
    WriteFile(path, damaged);
    ClearNotices();

    (void)ConfigManager::LoadPersistentViewsFromDisk();
    (void)ConfigManager::LoadPanesFromDisk();
    (void)ConfigManager::LoadPersistentViewsFromDisk();
    (void)ConfigManager::LoadPanesFromDisk();
    CHECK(DamagedCopies(env).empty()); // a plain load writes nothing
    const std::vector<ConfigManager::StartupConfigWarning> warnings = TakeWarnings();
    REQUIRE(warnings.size() == 1u);
    CHECK(path.find(warnings[0].FileName) != std::string::npos);
    CHECK_FALSE(warnings[0].Unreadable);

    CHECK(ConfigManager::SavePanesToDisk(ConfigManager::LoadPanesOrBootstrap(JiraConfig())));
    (void)ConfigManager::LoadViewsOrBootstrap(JiraConfig());
    const std::vector<std::string> copies = DamagedCopies(env);
    REQUIRE(copies.size() == 1u);
    // As paths, not text: on Windows the two spell their separators differently.
    CHECK(fs::path(copies[0]).generic_string().find(fs::path(path).generic_string()) == 0u);
    CHECK(ReadBytes(copies[0], 4096) == damaged);
    CHECK_FALSE(ConfigManager::LoadPersistentViewsFromDisk().Backends.empty());
    CHECK_FALSE(ConfigManager::LoadPanesFromDisk().Panes.empty());
    CHECK(TakeWarnings().empty());
}

TEST_CASE("a damaged layout file that cannot be copied is not replaced (#2898)") {
    smatchet_tests::TestEnvGuard env;
    const std::string damaged = R"({"panes":[{"id":"p1")";
    const std::string path = ConfigManager::GetPanesPath();
    WriteFile(path, damaged);
    ClearNotices();
    // Directories in the way of every name the copy could take while this case runs.
    const std::int64_t now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    for (std::int64_t t = now; t < now + 30; ++t) {
        const fs::path blocker(path + ".corrupt-" + std::to_string(t));
        fs::create_directories(blocker / "in_the_way");
    }
    const PersistentPanesFile panes = ConfigManager::LoadPanesOrBootstrap(JiraConfig());
    CHECK(panes.Panes.size() == 1u);
    CHECK_FALSE(ConfigManager::SavePanesToDisk(panes));
    CHECK(ReadBytes(path, 4096) == damaged);
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
}

TEST_CASE("missing layout files are a first run: bootstrapped and saved without a warning (#2898)") {
    smatchet_tests::TestEnvGuard env;
    ClearNotices();
    (void)ConfigManager::LoadViewsOrBootstrap(JiraConfig());
    bool bootstrapped = false;
    const PersistentPanesFile panes = ConfigManager::LoadPanesOrBootstrap(JiraConfig(), &bootstrapped);
    CHECK_FALSE(panes.FromUnreadableFile);
    CHECK(bootstrapped);
    CHECK(ConfigManager::SavePanesToDisk(panes));
    CHECK(fs::exists(ConfigManager::GetViewsPath()));
    CHECK(fs::exists(ConfigManager::GetPanesPath()));
    CHECK(TakeWarnings().empty());
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice());
    CHECK(DamagedCopies(env).empty());
}

TEST_CASE("the layout warning text names the file and gives the advice that fits (#2898)") {
    ConfigManager::StartupConfigWarning warning;
    warning.FileName = "smatchet_panes.json";
    const std::string damaged = smatchet::ui::LayoutFileWarningText(warning);
    warning.Unreadable = true;
    const std::string unreadable = smatchet::ui::LayoutFileWarningText(warning);
    CHECK(damaged.find("smatchet_panes.json") != std::string::npos);
    CHECK(damaged.find("a copy is kept") != std::string::npos);
    CHECK(unreadable.find("smatchet_panes.json") != std::string::npos);
    CHECK(unreadable.find("not saved in this session") != std::string::npos);
}
