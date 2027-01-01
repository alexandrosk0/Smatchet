// ConfigManager pure-logic tests — drives the public statics that do not require
// a populated config file: directory normalization, redirect/restore, env-var
// precedence, and fresh-install defaults.
//
// Migration cases that require fixture JSON live in ConfigMigration.test.cpp.

#include "../support/NonAsciiFolder.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"

#include <doctest/doctest.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

TEST_CASE("ConfigManager::SetUserDataDirectory normalizes backslashes and trailing separator") {
    // Backslashes are converted to forward slashes; missing trailing slash is appended.
    ConfigManager::SetUserDataDirectory("C:\\Users\\dev\\AppData\\Smatchet");
    const std::string& dir = ConfigManager::GetUserDataDirectory();
    CHECK(dir == "C:/Users/dev/AppData/Smatchet/");

    // Already-normalized input is idempotent — re-set yields the same shape.
    ConfigManager::SetUserDataDirectory("C:/Users/dev/AppData/Smatchet/");
    CHECK(ConfigManager::GetUserDataDirectory() == "C:/Users/dev/AppData/Smatchet/");

    // POSIX-style path with no separator gets one appended.
    ConfigManager::SetUserDataDirectory("/var/lib/smatchet");
    CHECK(ConfigManager::GetUserDataDirectory() == "/var/lib/smatchet/");

    // Mixed-separator path is normalized to forward slashes throughout.
    ConfigManager::SetUserDataDirectory("/var\\lib/smatchet\\sub");
    CHECK(ConfigManager::GetUserDataDirectory() == "/var/lib/smatchet/sub/");

    // Clear for hermetic teardown.
    ConfigManager::SetUserDataDirectory("");
    CHECK(ConfigManager::GetUserDataDirectory().empty());
    ConfigManager::InvalidateCache();
}

TEST_CASE("ConfigManager path getters compose against the user-data directory") {
    smatchet_tests::TestEnvGuard env;
    // Use the normalized (forward-slash) directory the ConfigManager sees, not the raw temp
    // dir captured by TestEnvGuard (which may contain backslashes on Win32).
    const std::string base = ConfigManager::GetUserDataDirectory();
    REQUIRE_FALSE(base.empty());

    // Config / views / imgui-settings paths all live under the redirected user-data dir.
    const std::string cfgPath = ConfigManager::GetConfigPath();
    CHECK(cfgPath.find(base) == 0);
    CHECK(cfgPath.substr(base.size()) == "smatchet_config.json");

    const std::string viewsPath = ConfigManager::GetViewsPath();
    CHECK(viewsPath.find(base) == 0);
    CHECK(viewsPath.substr(base.size()) == "smatchet_views.json");

    const std::string imguiPath = ConfigManager::GetImGuiSettingsPath();
    CHECK(imguiPath.find(base) == 0);
    CHECK(imguiPath.substr(base.size()) == "imgui.ini");
}

TEST_CASE("ConfigManager::GetFilesBaseDirectory falls back to runtime asset directory when user-data is empty") {
    // Reset both ref strings; then prove that GetFilesBaseDirectory returns runtime-asset when
    // user-data is empty (legacy single-base portable mode).
    ConfigManager::SetUserDataDirectory("");
    ConfigManager::SetRuntimeAssetDirectory("/runtime/asset/dir");

    const std::string& filesBase = ConfigManager::GetFilesBaseDirectory();
    CHECK(filesBase == "/runtime/asset/dir/");

    // Restoring user-data takes precedence.
    ConfigManager::SetUserDataDirectory("/explicit/user/data");
    CHECK(ConfigManager::GetUserDataDirectory() == "/explicit/user/data/");

    // Tidy up.
    ConfigManager::SetUserDataDirectory("");
    ConfigManager::SetRuntimeAssetDirectory("");
}

TEST_CASE("ConfigManager::SetBaseDirectoryForFiles sets both runtime + user-data") {
    // Legacy combined entrypoint: one call points both refs at the same directory.
    ConfigManager::SetBaseDirectoryForFiles("D:\\portable\\smatchet");
    CHECK(ConfigManager::GetUserDataDirectory() == "D:/portable/smatchet/");
    CHECK(ConfigManager::GetRuntimeAssetDirectory() == "D:/portable/smatchet/");

    // Empty input clears both.
    ConfigManager::SetBaseDirectoryForFiles("");
    CHECK(ConfigManager::GetUserDataDirectory().empty());
    CHECK(ConfigManager::GetRuntimeAssetDirectory().empty());
}

TEST_CASE("ConfigManager::SetPlatformSharedUserDataDirectoryOverride wins over OS resolution") {
    // Capture whatever the OS resolver yields on this platform (may be empty on a degraded
    // env). The override must take precedence over this baseline and clearing must restore it,
    // so the assertion is hermetic regardless of which platform the test runs on.
    const std::string baseline = ConfigManager::GetPlatformSharedUserDataDirectory();

    // Inject a host-resolved path (mirrors the Android host supplying its app-private dir).
    // Backslashes are normalized and a trailing separator is appended, like every other setter.
    ConfigManager::SetPlatformSharedUserDataDirectoryOverride("C:\\android\\app\\data");
    CHECK(ConfigManager::GetPlatformSharedUserDataDirectory() == "C:/android/app/data/");

    // Re-injecting an already-normalized path is idempotent.
    ConfigManager::SetPlatformSharedUserDataDirectoryOverride("/data/data/com.smatchet/files/");
    CHECK(ConfigManager::GetPlatformSharedUserDataDirectory() == "/data/data/com.smatchet/files/");

    // Empty string clears the override — OS resolution resumes and we get the baseline back.
    ConfigManager::SetPlatformSharedUserDataDirectoryOverride("");
    CHECK(ConfigManager::GetPlatformSharedUserDataDirectory() == baseline);
}

TEST_CASE("the default agents.md path is UTF-8, else settings cannot be saved (#3129)") {
    smatchet_tests::TestEnvGuard env;
    struct RestoreOverride {
        ~RestoreOverride() { ConfigManager::SetPlatformSharedUserDataDirectoryOverride(""); }
    } const restore;
    SUBCASE("a UTF-8 folder is used") {
        ConfigManager::SetPlatformSharedUserDataDirectoryOverride("/home/b\xC3\xBCro");
        CHECK(ConfigManager::Load().AgentsMdGlobalPath == "/home/b\xC3\xBCro/agents.md");
    }
    SUBCASE("a folder in another encoding gives no default") {
        ConfigManager::SetPlatformSharedUserDataDirectoryOverride("/home/b\xFCro");
        CHECK(ConfigManager::Load().AgentsMdGlobalPath == "");
    }
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "saved.example";
    CHECK_NOTHROW(ConfigManager::Save(cfg));
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().Domain == "saved.example");
}

#if defined(_WIN32)
TEST_CASE("the default agents.md path of a non-ASCII Windows profile is UTF-8 (#3129)") {
    smatchet_tests::TestEnvGuard env;
    wchar_t saved[512] = {};
    const DWORD had = ::GetEnvironmentVariableW(L"LOCALAPPDATA", saved, 512);
    REQUIRE(had < 512);
    ::SetEnvironmentVariableW(L"LOCALAPPDATA", L"C:\\Users\\B\u00FCro\u0416");
    ConfigManager::InvalidateCache();
    const std::string path = ConfigManager::Load().AgentsMdGlobalPath;
    ::SetEnvironmentVariableW(L"LOCALAPPDATA", had > 0 ? saved : nullptr);
    ConfigManager::InvalidateCache();
    CHECK(path == "C:/Users/B\xC3\xBCro\xD0\x96/Smatchet/agents.md");
}
#endif

TEST_CASE("ConfigManager::EnsureDefaultImGuiSettingsFile creates imgui.ini under redirected dir") {
    smatchet_tests::TestEnvGuard env;
    const std::string imguiPath = ConfigManager::GetImGuiSettingsPath();
    // Ensure clean slate.
    std::remove(imguiPath.c_str());

    ConfigManager::EnsureDefaultImGuiSettingsFile(TrackerConfig());
    std::ifstream f(imguiPath, std::ios::binary);
    CHECK(f.good());

    // The embedded default ini contains a DockSpace section header.
    std::string contents((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    CHECK(contents.find("[Docking][Data]") != std::string::npos);

    // Second call is a no-op — file is not overwritten / mtime not bumped — but we just check
    // it still exists.
    ConfigManager::EnsureDefaultImGuiSettingsFile(TrackerConfig());
    std::ifstream f2(imguiPath, std::ios::binary);
    CHECK(f2.good());
    f2.close();
    std::remove(imguiPath.c_str());
}

namespace {

// The lines of the ini's docking section.
std::vector<std::string> DockLines(const std::string& ini) {
    std::vector<std::string> out;
    std::istringstream in(ini.substr(ini.find("[Docking][Data]")));
    std::string line;
    while (std::getline(in, line)) {
        if (line.find("ID=0x") != std::string::npos) {
            out.push_back(line);
        }
    }
    return out;
}

// Where the node `id` is declared in the section, -1 when it is not. A parent's first child in the list is its left
// (or upper) one.
int DockLineOf(const std::vector<std::string>& lines, const std::string& id) {
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string::size_type at = lines[i].find(" ID=" + id + " ");
        if (at != std::string::npos) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

} // namespace

TEST_CASE("the default dock layout follows Panel Position and the primary side bar's side") {
    TrackerConfig cfg;
    const std::string standard = ConfigManager::GetDefaultImGuiDockLayoutIni();
    CHECK(ConfigManager::DefaultImGuiDockLayoutIniFor(cfg) == standard);

    for (const bool panelRight : {false, true}) {
        for (const bool barRight : {false, true}) {
            CAPTURE(panelRight);
            CAPTURE(barRight);
            cfg.PanelDockSide = panelRight ? TrackerConfig::PanelPosition::Right : TrackerConfig::PanelPosition::Bottom;
            cfg.PrimarySideBarOnRight = barRight;
            const std::string ini = ConfigManager::DefaultImGuiDockLayoutIniFor(cfg);
            const std::vector<std::string> lines = DockLines(ini);
            REQUIRE(lines.size() == DockLines(standard).size());
            // Everything but the tree is the standard layout: each window keeps its dock slot.
            CHECK(ini.substr(0, ini.find("[Docking][Data]")) == standard.substr(0, standard.find("[Docking][Data]")));

            CHECK(lines[0].find(panelRight ? "Split=X" : "Split=Y") != std::string::npos);
            // The panel is the far child of the dockspace: below, or on the right.
            CHECK(DockLineOf(lines, "0x0000000A") > DockLineOf(lines, "0x00000009"));
            // Both side bar columns are on the asked side of the grid.
            const int grid = DockLineOf(lines, "0x00000002");
            const int views = DockLineOf(lines, "0x00000008");
            const int bar = DockLineOf(lines, "0x00000004");
            const int centre = DockLineOf(lines, "0x00000001");
            REQUIRE(grid >= 0);
            REQUIRE(views >= 0);
            REQUIRE(bar >= 0);
            CHECK((views > grid) == barRight);
            CHECK((bar > centre) == barRight);
            // The secondary side bar is the last column of the upper area: right of the grid and of both columns above.
            const int secondary = DockLineOf(lines, "0x00000010");
            REQUIRE(secondary >= 0);
            CHECK(lines[static_cast<std::size_t>(secondary)].find("Parent=0x00000009") != std::string::npos);
            CHECK(secondary > grid);
            CHECK(secondary > views);
            CHECK(secondary > bar);
        }
    }
}

TEST_CASE("the default imgui.ini on disk has the configured sides") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetImGuiSettingsPath();
    std::remove(path.c_str());
    TrackerConfig cfg;
    cfg.PanelDockSide = TrackerConfig::PanelPosition::Right;
    ConfigManager::EnsureDefaultImGuiSettingsFile(cfg);
    std::ifstream f(path, std::ios::binary);
    const std::string contents((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    CHECK(contents == ConfigManager::DefaultImGuiDockLayoutIniFor(cfg));
    std::remove(path.c_str());
}

TEST_CASE("PrepareImGuiSettingsForBoot rewrites an older layout with the configured sides and leaves a current one") {
    smatchet_tests::TestEnvGuard env;
    const std::string path = ConfigManager::GetImGuiSettingsPath();
    const int current = ConfigManager::kCurrentLayoutSchemaVersion; // CHECK would odr-use the static member
    const auto writeIni = [&path](const char* text) { std::ofstream(path, std::ios::binary) << text; };
    const auto readIni = [&path] {
        std::ifstream f(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    TrackerConfig cfg;
    cfg.PrimarySideBarOnRight = false;
    cfg.LayoutSchemaVersion = current - 1;
    ConfigManager::Save(cfg);
    writeIni("old");
    ConfigManager::PrepareImGuiSettingsForBoot();
    CHECK(readIni() == ConfigManager::DefaultImGuiDockLayoutIniFor(cfg));
    CHECK(ConfigManager::Load().LayoutSchemaVersion == current);

    writeIni("the user's own layout");
    ConfigManager::PrepareImGuiSettingsForBoot();
    CHECK(readIni() == "the user's own layout");
    std::remove(path.c_str());
    std::remove(ConfigManager::GetConfigPath().c_str());
}

TEST_CASE("the user's window layout survives a start in a folder no code page can name") {
    smatchet_tests::TestEnvGuard env;
    const NonAsciiFolder folder;
    ConfigManager::SetUserDataDirectory(folder.Path().u8string());
    const ghc::filesystem::path ini = folder.Path() / "imgui.ini";
    REQUIRE(ConfigManager::GetImGuiSettingsPath() == ini.generic_u8string());
    ghc::filesystem::ofstream(ini, std::ios::binary) << "the user's own layout";
    ConfigManager::EnsureDefaultImGuiSettingsFile(TrackerConfig());
    ghc::filesystem::ifstream f(ini, std::ios::binary);
    CHECK(std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()) ==
          "the user's own layout");
}

TEST_CASE("ConfigManager::NormalizeUiLanguageCode canonicalizes locale aliases") {
    using N = std::string (*)(const std::string&);
    N norm = &ConfigManager::NormalizeUiLanguageCode;

    CHECK(norm("fr") == "fr-FR");
    CHECK(norm("FR") == "fr-FR");
    CHECK(norm("fr-FR") == "fr-FR");
    CHECK(norm("fr_FR") == "fr-FR");
    CHECK(norm(" fr ") == "fr-FR");

    CHECK(norm("en") == "en-US");
    CHECK(norm("en-US") == "en-US");
    CHECK(norm("") == "en-US");
    CHECK(norm("xx-YY") == "en-US"); // unknown locale falls back to en-US default.
}

TEST_CASE("ConfigManager fresh-install defaults: ReadOnlyMode=true when no config file exists") {
    // Hostile fresh-install scenario — point ConfigManager at an empty directory with no
    // smatchet_config.json, then Load(). The "first-launch protection" should kick in:
    // ReadOnlyMode flips to true even though TrackerConfig's struct default is false.
    // The guard's private dir is removed with its contents when the case ends; its seeded
    // config is deleted first so the directory starts empty.
    smatchet_tests::TestEnvGuard env;
    const std::string cfgPath = env.DirWithSep() + "smatchet_config.json";
    REQUIRE(std::remove(cfgPath.c_str()) == 0);
    ConfigManager::InvalidateCache();

    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.ReadOnlyMode == true);
    // ShowPreferencesWindow also flips on for fresh-install to surface tracker setup.
    CHECK(cfg.ShowPreferencesWindow == true);

    // With a config file present (read_only_mode explicitly false), the override is gone.
    {
        std::ofstream f(cfgPath, std::ios::binary | std::ios::trunc);
        f << "{\"read_only_mode\":false}";
    }
    ConfigManager::InvalidateCache();
    const TrackerConfig cfgWithFile = ConfigManager::Load();
    CHECK(cfgWithFile.ReadOnlyMode == false);
}

TEST_CASE("ConfigManager SMATCHET_DB_PATH env var overrides db_path on Load") {
    smatchet_tests::TestEnvGuard env;

    // Baseline: env var unset → db_path comes from the minimal config (which doesn't set it,
    // so defaults to SmatchetDefaults::kDefaultDbPath).
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_DB_PATH", "");
#else
    ::unsetenv("SMATCHET_DB_PATH");
#endif
    ConfigManager::InvalidateCache();
    const TrackerConfig cfgNoEnv = ConfigManager::Load();
    const std::string baselineDbPath = cfgNoEnv.DbPath;
    CHECK_FALSE(baselineDbPath.empty()); // defaults apply

    // With env set, Load() applies the override (post-disk-read, pre-cache).
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_DB_PATH", "C:/override/path/db.sqlite");
#else
    ::setenv("SMATCHET_DB_PATH", "/override/path/db.sqlite", 1);
#endif
    ConfigManager::InvalidateCache();
    const TrackerConfig cfgWithEnv = ConfigManager::Load();
#if defined(_WIN32)
    CHECK(cfgWithEnv.DbPath == "C:/override/path/db.sqlite");
#else
    CHECK(cfgWithEnv.DbPath == "/override/path/db.sqlite");
#endif

    // Cleanup.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_DB_PATH", "");
#else
    ::unsetenv("SMATCHET_DB_PATH");
#endif
    ConfigManager::InvalidateCache();
}

TEST_CASE("ConfigManager CLI overrides win over env vars on Load") {
    smatchet_tests::TestEnvGuard env;

#if defined(_WIN32)
    ::_putenv_s("SMATCHET_MCP_PORT", "9999");
#else
    ::setenv("SMATCHET_MCP_PORT", "9999", 1);
#endif

    ConfigManager::CliOverrides cli;
    cli.HasMcpPort = true;
    cli.McpPort = 12345;

    // CLI overrides bypass the cache (canUseCache=false when any override is set), so Load()
    // re-reads disk + re-applies overrides every time.
    ConfigManager::InvalidateCache();
    const TrackerConfig cfg = ConfigManager::Load(cli);
    CHECK(cfg.McpPort == 12345); // CLI wins; env var (9999) is overridden.

    // Without CLI, env wins.
    ConfigManager::InvalidateCache();
    const TrackerConfig cfgNoCli = ConfigManager::Load();
    CHECK(cfgNoCli.McpPort == 9999);

    // Cleanup.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_MCP_PORT", "");
#else
    ::unsetenv("SMATCHET_MCP_PORT");
#endif
    ConfigManager::InvalidateCache();
}

TEST_CASE("ConfigManager SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK env override") {
    smatchet_tests::TestEnvGuard env;

    // The CI --spawn workflows USED to export SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK
    // =false at job scope (PR A / #1566 fast-unblock); that opt-out was removed once
    // the spawn token handshake landed (PR B / #1576). Clear the var explicitly
    // anyway before the "default ON" assertion so we test the real compiled default
    // regardless of any ambient (developer-local or re-introduced) override.
    // (TestEnvGuard does NOT touch this env var — the final Cleanup block below is
    // what restores a clean environment for later cases.)
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "");
#else
    ::unsetenv("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK");
#endif

    // Default ON (#1566 security hardening): without the env var the loopback
    // token requirement stays true.
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().McpRequireTokenOnLoopback == true);

    // env "false" disables it — the CI --spawn unblock path. This flag gates
    // UNAUTHENTICATED loopback MCP access, so it parses fail-closed: only an
    // explicit "false"/"0" disables it.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "false");
#else
    ::setenv("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "false", 1);
#endif
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().McpRequireTokenOnLoopback == false);

    // env "true" keeps it on.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "true");
#else
    ::setenv("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "true", 1);
#endif
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().McpRequireTokenOnLoopback == true);

    // Fail-closed: a malformed value is NOT treated as "false" — it preserves
    // the secure default (true). Locks the #1566 hardening against a typo
    // silently dropping the loopback token requirement.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "garbage");
#else
    ::setenv("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "garbage", 1);
#endif
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().McpRequireTokenOnLoopback == true);

    // Cleanup.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "");
#else
    ::unsetenv("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK");
#endif
    ConfigManager::InvalidateCache();
}

TEST_CASE("ConfigManager SMATCHET_UPDATE_CHECK env override") {
    smatchet_tests::TestEnvGuard env;

    // Clear explicitly before the default assertion: the screenshot-diff driver
    // (scripts/dev/test-screenshot-diff.sh) exports SMATCHET_UPDATE_CHECK=0 for
    // every scenario child, so a developer running the test suite from a shell
    // that inherited it would otherwise see a false "default" here.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_UPDATE_CHECK", "");
#else
    ::unsetenv("SMATCHET_UPDATE_CHECK");
#endif

    // Default ON — the startup update check is opt-out, not opt-in.
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().UpdateCheckEnabled == true);

    // "0" disables — the form the screenshot-diff driver uses to keep the async
    // "Update Available" modal off a deterministic capture.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_UPDATE_CHECK", "0");
#else
    ::setenv("SMATCHET_UPDATE_CHECK", "0", 1);
#endif
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().UpdateCheckEnabled == false);

    // "false" is the long spelling of the same thing.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_UPDATE_CHECK", "false");
#else
    ::setenv("SMATCHET_UPDATE_CHECK", "false", 1);
#endif
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().UpdateCheckEnabled == false);

    // "1" / "true" force it back on even when the stored config says otherwise.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_UPDATE_CHECK", "1");
#else
    ::setenv("SMATCHET_UPDATE_CHECK", "1", 1);
#endif
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().UpdateCheckEnabled == true);

    // A malformed value keeps the configured value rather than guessing — this
    // knob is a capture/CI convenience, so an unparsable override must not
    // silently disable a user's update checks.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_UPDATE_CHECK", "garbage");
#else
    ::setenv("SMATCHET_UPDATE_CHECK", "garbage", 1);
#endif
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().UpdateCheckEnabled == true);

    // Cleanup.
#if defined(_WIN32)
    ::_putenv_s("SMATCHET_UPDATE_CHECK", "");
#else
    ::unsetenv("SMATCHET_UPDATE_CHECK");
#endif
    ConfigManager::InvalidateCache();
}

// --- Save/Load round-trip regression net for the field-registration-table refactor. -------
//
// decompose-top-20-monoliths § ConfigManager::Load/Save. These are the
// real safety net: ConfigManager::Save/Load is the config boot path; a dropped or mismapped
// field in the table would silently corrupt user config. Each persisted TrackerConfig field is
// written to a NON-default value, Saved through the real ConfigManager seam, reloaded, and the
// read-back asserted equal. The defaults case proves a missing/empty config yields struct
// defaults; the secret case proves DPAPI-at-rest (Win32) + round-trip.

namespace {

// Hostile-non-default values chosen inside every documented clamp range so the round-trip is
// exact. `summary` is intentionally avoided in inherit lists (Save filters it out).
TrackerConfig MakeNonDefaultConfig() {
    TrackerConfig c;
    c.Domain = "rt.example.atlassian.net";
    c.Email = "rt-user@example.com";
    c.ApiToken = "rt-jira-token-zzz";
    c.TrackerType = "Plane";
    c.PlaneUrl = "https://api.plane.example";
    c.PlaneWorkspaceSlug = "rt-workspace";
    c.PlaneApiKey = "rt-plane-key-zzz";
    c.GitHubPat = "rt-github-pat-zzz";
    c.GitHubBaseUrl = "https://gh.example/api/v3";
    c.GitHubOwner = "rt-owner";
    c.GitHubRepo = "rt-repo";
    c.LinearApiKey = "rt-linear-key-zzz";
    c.LinearBaseUrl = "https://linear.example/graphql";
    c.LinearTeamId = "rt-team-uuid";
    c.LinearTeamKey = "RTK";
    c.LinearWorkspaceUrl = "https://linear.app/rt-workspace";
    c.BugReportRelayUrl = "https://relay.example";
    c.BugReportRelayKey = "rt-relay-key";
    c.BugReportGitHubOwner = "rt-bug-owner";
    c.BugReportGitHubRepo = "rt-bug-repo";
    c.BugReportGitHubBaseUrl = "https://bug.example/api/v3";
    c.BugReportAssetsRepo = "rt-owner/rt-assets";
    c.BugReportPersistPat = true; // must be true for BugReportGitHubPat to persist
    c.BugReportGitHubPat = "rt-bugreport-pat-zzz";
    c.BugReportHotkey = "Ctrl+Alt+J";
    c.BugReportHotkeyEnabled = false;
    c.BugReportScreenshotDefault = false;
    c.JqlQuery = "project = RT";
    c.EnableFieldOverflowTooltips = false;
    c.SingleClickToEditGridCells = false;
    c.BareDurationIsHours = true;
    c.LoadParentIssues = false;
    c.DefaultLongTextEditorPreview = true;
    c.ReadOnlyMode = true;
    c.BackendHasBeenReachable = true;
    c.GridEndWheelSwallowsBeforeHorizontal = 7;
    c.WindowX = 11;
    c.WindowY = 22;
    c.WindowWidth = 1600;
    c.WindowHeight = 900;
    c.WindowMaximized = true;
    c.FieldCatalogCacheMaxProjects = 24;
    c.ShowPreferencesWindow = true;
    c.ShowViewsDashboardWindow = false;
    c.ShowPerformanceWindow = true;
    c.ShowLogWindow = true;
    c.CjkGlyphs = true;     // default false
    c.VsyncEnabled = false; // default true — flip to prove the round-trip
    c.LogMinLevel = "debug";
    c.LogTrackerHttpBodies = true;
    c.LogP4Io = true;
    c.McpEnabled = true;
    c.McpPort = 5599;
    c.McpAllowRemote = true;
    c.McpAuthToken = "rt-mcp-token-zzz";
    c.McpAllowLuaExecution = true;
    c.McpRequireTokenOnLoopback = false; // default true — flip to prove the round-trip
    c.McpExportFields = {"status", "priority"};
    c.ShowMcpServerWindow = true;
    c.McpServerInfoPanelHeightPx = 123.0f;
    c.McpServerActivityPanelHeightPx = 234.0f;
    c.AnnotateAllowCustomCommands = true;
    c.DefaultIssueTypeId = "10042";
    c.DefaultIssueTypeName = "Bug";
    c.ImportMaxConcurrent = 9;
    c.LastImportDirectory = "/rt/import";
    c.LastExportDirectory = "/rt/export";
    c.NewIssueInheritFieldIds = {"issuetype", "labels", "priority"};
    c.NewIssueInheritFieldIdsPlane = {"issuetype", "state"};
    c.NewIssueInheritFieldIdsGitHub = {"issuetype", "assignees"};
    c.NewIssueInheritFieldIdsLinear = {"priority", "labels"};
    c.MigratedInheritIssueTypeV1 = true; // avoid the one-shot issuetype injection on reload
    c.DurationSuggestions = {"5m", "45m"};
    c.WorkLogCommentTemplates = {"rt template one", "rt template two"};
    c.DateFormatOption = "absolute";
    c.DateCompactRelativeThresholdDays = 30;
    c.ViewFieldPickerHeight = 333.0f;
    c.ViewsSidebarWidth = 199.0f;
    c.ViewsFieldsSplitRatio = 0.42f;
    c.ShowPrimarySideBar = false;
    c.ShowSecondarySideBar = true;
    c.ShowPanel = false;
    c.ShowStatusBar = false;
    c.StatusBarAutoHide = true;
    c.TouchInput = TouchInputMode::Off;
    c.TouchLongPressSeconds = 0.8f;
    c.Density = TrackerConfig::UiDensity::Compact;
    c.PanelDockSide = TrackerConfig::PanelPosition::Right;
    c.PrimarySideBarOnRight = false;
    c.AiProviderKind = 1;
    c.AiApiKey = "rt-ai-openai-zzz";
    c.AiAnthropicApiKey = "rt-ai-anthropic-zzz";
    c.AiDeepSeekApiKey = "rt-ai-deepseek-zzz";
    c.AiOllamaBaseUrl = "http://localhost:11999";
    c.AiBaseUrl = "https://ai.example";
    c.AiModelOpenAi = "gpt-rt";
    c.AiModelAnthropic = "claude-rt";
    c.AiModelOllama = "llama-rt";
    c.AiDeepSeekBaseUrl = "https://deepseek.example";
    c.AiModelDeepSeek = "deepseek-rt";
    c.AiReasoningEffort = "high";
    c.AssistantPanelOpen = true;
    c.AssistantPanelWidth = 412.0f;
    c.AssistantPanelOnSecondarySide = true;
    c.AgentsMdGlobalPath = "/rt/agents.md";
    c.ProjectAgentsMdPath = "/rt/project/AGENTS.md";
    c.AgentsMdAutoDiscoverProject = true;
    c.AssistantContextBlockSelection = false;
    c.AssistantContextBlockVisibleRows = false;
    c.AssistantContextBlockActiveTicket = false;
    c.AssistantContextBlockActiveView = false;
    c.AssistantContextBlockAuditTrail = true;
    c.AssistantHistoryMaxRows = 777;
    c.AiPrefsVerifyOnSave = false;
    c.AiAllowCustomEndpointDeepSeek = !TrackerConfig().AiAllowCustomEndpointDeepSeek;
    c.AiAllowCustomEndpointOllama = !TrackerConfig().AiAllowCustomEndpointOllama;
    c.LayoutSchemaVersion = 4;
    c.SelectedFontName = "Consolas";
    c.FontSizePt = 20;
    c.Theme = ThemeId::NortonCommander;
    c.UiLanguage = "fr-FR";
    c.UpdateCheckEnabled = false;
    c.UpdateIncludePrerelease = true;
    c.UpdateSkipVersion = "9.9.9";
    c.UpdateGithubRepo = "rt-owner/rt-fork";
    c.TicketChangeMonitorEnabled = false;   // default true — flip to prove the round-trip
    c.TicketChangeMonitorIntervalSec = 300; // inside the [30, 3600] clamp band
    // Quick-create context toggles default true — flip a spread to prove the round-trip.
    c.QuickCreateCtxEngineVersion = false;
    c.QuickCreateCtxProject = false;
    c.QuickCreateCtxPlatform = false;
    c.QuickCreateCtxLevel = false;
    c.QuickCreateCtxPieState = false;
    c.QuickCreateCtxSelectedActors = false;
    c.QuickCreateCtxLogTail = false;
    c.CreateAnotherIssue = true;    // default false
    c.QuickCreateCtxLogLines = 120; // inside the [1, 300] clamp band
    JiraBackendInstance first;
    first.Domain = c.Domain;
    first.Email = c.Email;
    first.ApiToken = c.ApiToken;
    c.JiraBackends.push_back(first);
    JiraBackendInstance extra;
    extra.Domain = "other.example.atlassian.net";
    extra.Email = "other@example.com";
    extra.ApiToken = "rt-jira-extra-token-zzz";
    c.JiraBackends.push_back(extra);
    c.ActiveJiraDomain = c.Domain;
    return c;
}

} // namespace

TEST_CASE("ConfigManager Save/Load per-field round-trip preserves every persisted field") {
    smatchet_tests::TestEnvGuard env;

    const TrackerConfig in = MakeNonDefaultConfig();
    ConfigManager::Save(in);
    ConfigManager::InvalidateCache();
    const TrackerConfig out = ConfigManager::Load();

    // Strings.
    CHECK(out.Domain == in.Domain);
    CHECK(out.Email == in.Email);
    CHECK(out.ApiToken == in.ApiToken);
    REQUIRE(out.JiraBackends.size() == in.JiraBackends.size());
    CHECK(out.JiraBackends[0].Domain == in.JiraBackends[0].Domain);
    CHECK(out.JiraBackends[1].Domain == in.JiraBackends[1].Domain);
    CHECK(out.JiraBackends[1].Email == in.JiraBackends[1].Email);
    CHECK(out.JiraBackends[1].ApiToken == in.JiraBackends[1].ApiToken);
    CHECK(out.ActiveJiraDomain == in.ActiveJiraDomain);
    CHECK(out.TrackerType == in.TrackerType);
    CHECK(out.PlaneUrl == in.PlaneUrl);
    CHECK(out.PlaneWorkspaceSlug == in.PlaneWorkspaceSlug);
    CHECK(out.PlaneApiKey == in.PlaneApiKey);
    CHECK(out.GitHubPat == in.GitHubPat);
    CHECK(out.GitHubBaseUrl == in.GitHubBaseUrl);
    CHECK(out.GitHubOwner == in.GitHubOwner);
    CHECK(out.GitHubRepo == in.GitHubRepo);
    CHECK(out.LinearApiKey == in.LinearApiKey);
    CHECK(out.LinearBaseUrl == in.LinearBaseUrl);
    CHECK(out.LinearTeamId == in.LinearTeamId);
    CHECK(out.LinearTeamKey == in.LinearTeamKey);
    CHECK(out.LinearWorkspaceUrl == in.LinearWorkspaceUrl);
    CHECK(out.BugReportRelayUrl == in.BugReportRelayUrl);
    CHECK(out.BugReportRelayKey == in.BugReportRelayKey);
    CHECK(out.BugReportGitHubOwner == in.BugReportGitHubOwner);
    CHECK(out.BugReportGitHubRepo == in.BugReportGitHubRepo);
    CHECK(out.BugReportGitHubBaseUrl == in.BugReportGitHubBaseUrl);
    CHECK(out.BugReportAssetsRepo == in.BugReportAssetsRepo);
    CHECK(out.BugReportGitHubPat == in.BugReportGitHubPat);
    CHECK(out.BugReportHotkey == in.BugReportHotkey);
    CHECK(out.JqlQuery == in.JqlQuery);
    CHECK(out.LogMinLevel == in.LogMinLevel);
    CHECK(out.McpAuthToken == in.McpAuthToken);
    CHECK(out.DefaultIssueTypeId == in.DefaultIssueTypeId);
    CHECK(out.DefaultIssueTypeName == in.DefaultIssueTypeName);
    CHECK(out.LastImportDirectory == in.LastImportDirectory);
    CHECK(out.LastExportDirectory == in.LastExportDirectory);
    CHECK(out.DateFormatOption == in.DateFormatOption);
    CHECK(out.AiApiKey == in.AiApiKey);
    CHECK(out.AiAnthropicApiKey == in.AiAnthropicApiKey);
    CHECK(out.AiDeepSeekApiKey == in.AiDeepSeekApiKey);
    CHECK(out.AiOllamaBaseUrl == in.AiOllamaBaseUrl);
    CHECK(out.AiBaseUrl == in.AiBaseUrl);
    CHECK(out.AiModelOpenAi == in.AiModelOpenAi);
    CHECK(out.AiModelAnthropic == in.AiModelAnthropic);
    CHECK(out.AiModelOllama == in.AiModelOllama);
    CHECK(out.AiDeepSeekBaseUrl == in.AiDeepSeekBaseUrl);
    CHECK(out.AiModelDeepSeek == in.AiModelDeepSeek);
    CHECK(out.AiReasoningEffort == in.AiReasoningEffort);
    CHECK(out.AgentsMdGlobalPath == in.AgentsMdGlobalPath);
    CHECK(out.ProjectAgentsMdPath == in.ProjectAgentsMdPath);
    CHECK(out.SelectedFontName == in.SelectedFontName);
    CHECK(out.UiLanguage == in.UiLanguage);
    CHECK(out.UpdateSkipVersion == in.UpdateSkipVersion);
    CHECK(out.UpdateGithubRepo == in.UpdateGithubRepo);

    // Bools.
    CHECK(out.BugReportPersistPat == in.BugReportPersistPat);
    CHECK(out.BugReportHotkeyEnabled == in.BugReportHotkeyEnabled);
    CHECK(out.BugReportScreenshotDefault == in.BugReportScreenshotDefault);
    CHECK(out.EnableFieldOverflowTooltips == in.EnableFieldOverflowTooltips);
    CHECK(out.SingleClickToEditGridCells == in.SingleClickToEditGridCells);
    CHECK(out.BareDurationIsHours == in.BareDurationIsHours);
    CHECK(out.LoadParentIssues == in.LoadParentIssues);
    CHECK(out.DefaultLongTextEditorPreview == in.DefaultLongTextEditorPreview);
    CHECK(out.ReadOnlyMode == in.ReadOnlyMode);
    CHECK(out.BackendHasBeenReachable == in.BackendHasBeenReachable);
    CHECK(out.WindowMaximized == in.WindowMaximized);
    CHECK(out.ShowPreferencesWindow == in.ShowPreferencesWindow);
    CHECK(out.ShowViewsDashboardWindow == in.ShowViewsDashboardWindow);
    CHECK(out.ShowPerformanceWindow == in.ShowPerformanceWindow);
    CHECK(out.ShowLogWindow == in.ShowLogWindow);
    CHECK(out.VsyncEnabled == in.VsyncEnabled);
    CHECK(out.CjkGlyphs == in.CjkGlyphs);
    CHECK(out.LogTrackerHttpBodies == in.LogTrackerHttpBodies);
    CHECK(out.LogP4Io == in.LogP4Io);
    CHECK(out.McpEnabled == in.McpEnabled);
    CHECK(out.McpAllowRemote == in.McpAllowRemote);
    CHECK(out.McpAllowLuaExecution == in.McpAllowLuaExecution);
    CHECK(out.McpRequireTokenOnLoopback == in.McpRequireTokenOnLoopback);
    CHECK(out.ShowMcpServerWindow == in.ShowMcpServerWindow);
    CHECK(out.AnnotateAllowCustomCommands == in.AnnotateAllowCustomCommands);
    CHECK(out.AssistantPanelOpen == in.AssistantPanelOpen);
    CHECK(out.AssistantPanelOnSecondarySide == in.AssistantPanelOnSecondarySide);
    CHECK(out.AgentsMdAutoDiscoverProject == in.AgentsMdAutoDiscoverProject);
    CHECK(out.AssistantContextBlockSelection == in.AssistantContextBlockSelection);
    CHECK(out.AssistantContextBlockVisibleRows == in.AssistantContextBlockVisibleRows);
    CHECK(out.AssistantContextBlockActiveTicket == in.AssistantContextBlockActiveTicket);
    CHECK(out.AssistantContextBlockActiveView == in.AssistantContextBlockActiveView);
    CHECK(out.AssistantContextBlockAuditTrail == in.AssistantContextBlockAuditTrail);
    CHECK(out.AiPrefsVerifyOnSave == in.AiPrefsVerifyOnSave);
    CHECK(out.AiAllowCustomEndpointDeepSeek == in.AiAllowCustomEndpointDeepSeek);
    CHECK(out.AiAllowCustomEndpointOllama == in.AiAllowCustomEndpointOllama);
    CHECK(out.ShowPrimarySideBar == in.ShowPrimarySideBar);
    CHECK(out.ShowSecondarySideBar == in.ShowSecondarySideBar);
    CHECK(out.ShowPanel == in.ShowPanel);
    CHECK(out.ShowStatusBar == in.ShowStatusBar);
    CHECK(out.StatusBarAutoHide == in.StatusBarAutoHide);
    CHECK(out.TouchInput == in.TouchInput);
    CHECK(out.TouchLongPressSeconds == doctest::Approx(in.TouchLongPressSeconds));
    CHECK(out.PrimarySideBarOnRight == in.PrimarySideBarOnRight);
    CHECK(out.UpdateCheckEnabled == in.UpdateCheckEnabled);
    CHECK(out.UpdateIncludePrerelease == in.UpdateIncludePrerelease);
    CHECK(out.TicketChangeMonitorEnabled == in.TicketChangeMonitorEnabled);
    CHECK(out.QuickCreateCtxEngineVersion == in.QuickCreateCtxEngineVersion);
    CHECK(out.QuickCreateCtxProject == in.QuickCreateCtxProject);
    CHECK(out.QuickCreateCtxPlatform == in.QuickCreateCtxPlatform);
    CHECK(out.QuickCreateCtxLevel == in.QuickCreateCtxLevel);
    CHECK(out.QuickCreateCtxPieState == in.QuickCreateCtxPieState);
    CHECK(out.QuickCreateCtxSelectedActors == in.QuickCreateCtxSelectedActors);
    CHECK(out.QuickCreateCtxLogTail == in.QuickCreateCtxLogTail);
    CHECK(out.CreateAnotherIssue == in.CreateAnotherIssue);

    // Ints.
    CHECK(out.GridEndWheelSwallowsBeforeHorizontal == in.GridEndWheelSwallowsBeforeHorizontal);
    CHECK(out.WindowX == in.WindowX);
    CHECK(out.WindowY == in.WindowY);
    CHECK(out.WindowWidth == in.WindowWidth);
    CHECK(out.WindowHeight == in.WindowHeight);
    CHECK(out.FieldCatalogCacheMaxProjects == in.FieldCatalogCacheMaxProjects);
    CHECK(out.McpPort == in.McpPort);
    CHECK(out.DateCompactRelativeThresholdDays == in.DateCompactRelativeThresholdDays);
    CHECK(out.ImportMaxConcurrent == in.ImportMaxConcurrent);
    CHECK(out.AiProviderKind == in.AiProviderKind);
    CHECK(out.AssistantHistoryMaxRows == in.AssistantHistoryMaxRows);
    CHECK(out.LayoutSchemaVersion == in.LayoutSchemaVersion);
    CHECK(out.FontSizePt == in.FontSizePt);
    CHECK(out.TicketChangeMonitorIntervalSec == in.TicketChangeMonitorIntervalSec);
    CHECK(out.QuickCreateCtxLogLines == in.QuickCreateCtxLogLines);

    // Floats.
    CHECK(out.McpServerInfoPanelHeightPx == doctest::Approx(in.McpServerInfoPanelHeightPx));
    CHECK(out.McpServerActivityPanelHeightPx == doctest::Approx(in.McpServerActivityPanelHeightPx));
    CHECK(out.AssistantPanelWidth == doctest::Approx(in.AssistantPanelWidth));
    CHECK(out.ViewFieldPickerHeight == doctest::Approx(in.ViewFieldPickerHeight));
    CHECK(out.ViewsSidebarWidth == doctest::Approx(in.ViewsSidebarWidth));
    CHECK(out.ViewsFieldsSplitRatio == doctest::Approx(in.ViewsFieldsSplitRatio));

    // Enums.
    CHECK(out.Density == in.Density);
    CHECK(out.PanelDockSide == in.PanelDockSide);
    CHECK(out.Theme == in.Theme);

    // Lists.
    CHECK(out.McpExportFields == in.McpExportFields);
    CHECK(out.NewIssueInheritFieldIds == in.NewIssueInheritFieldIds);
    CHECK(out.NewIssueInheritFieldIdsPlane == in.NewIssueInheritFieldIdsPlane);
    CHECK(out.NewIssueInheritFieldIdsGitHub == in.NewIssueInheritFieldIdsGitHub);
    CHECK(out.NewIssueInheritFieldIdsLinear == in.NewIssueInheritFieldIdsLinear);
    CHECK(out.DurationSuggestions == in.DurationSuggestions);
    CHECK(out.WorkLogCommentTemplates == in.WorkLogCommentTemplates);
    CHECK(out.MigratedInheritIssueTypeV1 == in.MigratedInheritIssueTypeV1);
}

TEST_CASE("ConfigManager Load of an empty config yields documented struct defaults") {
    smatchet_tests::TestEnvGuard env; // writes a minimal {"read_only_mode":false} config

    ConfigManager::InvalidateCache();
    const TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig def; // construct-time defaults

    CHECK(cfg.TrackerType == def.TrackerType);
    CHECK(cfg.JqlQuery == def.JqlQuery);
    CHECK(cfg.EnableFieldOverflowTooltips == def.EnableFieldOverflowTooltips);
    CHECK(cfg.SingleClickToEditGridCells == def.SingleClickToEditGridCells);
    CHECK(cfg.BareDurationIsHours == def.BareDurationIsHours);
    CHECK(cfg.LoadParentIssues == def.LoadParentIssues);
    CHECK(def.LoadParentIssues == true);
    CHECK(cfg.WindowWidth == def.WindowWidth);
    CHECK(cfg.WindowHeight == def.WindowHeight);
    CHECK(cfg.FieldCatalogCacheMaxProjects == def.FieldCatalogCacheMaxProjects);
    CHECK(cfg.LogMinLevel == def.LogMinLevel);
    CHECK(cfg.McpPort == def.McpPort);
    CHECK(cfg.ImportMaxConcurrent == def.ImportMaxConcurrent);
    CHECK(cfg.FontSizePt == def.FontSizePt);
    CHECK(cfg.Theme == def.Theme);
    CHECK(cfg.UiLanguage == def.UiLanguage);
    CHECK(cfg.Density == def.Density);
    CHECK(cfg.PanelDockSide == def.PanelDockSide);
    // A config written before the Auto-Hide status-bar mode loads as Always Show.
    CHECK(cfg.ShowStatusBar == def.ShowStatusBar);
    CHECK(cfg.StatusBarAutoHide == false);
    // A config written before touchscreen support loads with gestures on (Auto) and the default hold.
    CHECK(cfg.TouchInput == TouchInputMode::Auto);
    CHECK(cfg.TouchLongPressSeconds == doctest::Approx(def.TouchLongPressSeconds));
    CHECK(cfg.AiModelOpenAi == def.AiModelOpenAi);
    CHECK(cfg.AiModelAnthropic == def.AiModelAnthropic);
    CHECK(cfg.AiReasoningEffort == def.AiReasoningEffort);
    CHECK(cfg.AssistantHistoryMaxRows == def.AssistantHistoryMaxRows);
    CHECK(cfg.UpdateGithubRepo == def.UpdateGithubRepo);
    CHECK(cfg.BugReportHotkey == def.BugReportHotkey);
    // Secrets default to empty when absent.
    CHECK(cfg.ApiToken.empty());
    CHECK(cfg.PlaneApiKey.empty());
    CHECK(cfg.GitHubPat.empty());
    CHECK(cfg.McpAuthToken.empty());
    CHECK(cfg.AiApiKey.empty());
}

TEST_CASE("ConfigManager secret round-trips and is stored encrypted-at-rest on Win32") {
    smatchet_tests::TestEnvGuard env;

    TrackerConfig in;
    const std::string secret = "super-secret-plane-key-RoundTrip-1234567890";
    in.PlaneApiKey = secret;
    in.TrackerType = "Plane";
    ConfigManager::Save(in);

    // Read the raw on-disk config bytes.
    const std::string cfgPath = ConfigManager::GetConfigPath();
    std::ifstream f(cfgPath, std::ios::binary);
    REQUIRE(f.good());
    const std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();

    // Round-trips back to the same plaintext through Load.
    ConfigManager::InvalidateCache();
    const TrackerConfig out = ConfigManager::Load();
    CHECK(out.PlaneApiKey == secret);

#if defined(_WIN32)
    // On Win32 the secret is DPAPI-encrypted: the plaintext must NOT appear in the file, and the
    // encrypted-at-rest key must be present.
    CHECK(raw.find(secret) == std::string::npos);
    CHECK(raw.find("plane_api_key_enc") != std::string::npos);
#else
    // Non-Win32 has no DPAPI: plaintext fallback is expected (documented behavior).
    CHECK(raw.find(secret) != std::string::npos);
#endif
}

TEST_CASE("ConfigManager Load clamps quick_create_ctx_log_lines to [1, 300]") {
    smatchet_tests::TestEnvGuard env;

    SUBCASE("below the floor") {
        TrackerConfig in;
        in.QuickCreateCtxLogLines = -5;
        ConfigManager::Save(in);
        ConfigManager::InvalidateCache();
        CHECK(ConfigManager::Load().QuickCreateCtxLogLines == 1);
    }

    SUBCASE("above the ceiling") {
        TrackerConfig in;
        in.QuickCreateCtxLogLines = 100000;
        ConfigManager::Save(in);
        ConfigManager::InvalidateCache();
        CHECK(ConfigManager::Load().QuickCreateCtxLogLines == 300);
    }
}

TEST_CASE("ConfigManager Load treats a non-string touchInput as Auto and keeps later keys") {
    smatchet_tests::TestEnvGuard env;
    {
        std::ofstream o(ConfigManager::GetConfigPath(), std::ios::trunc);
        o << "{\"read_only_mode\":false,\"touchInput\":null,\"ui_language\":\"fr\"}";
    }

    ConfigManager::InvalidateCache();
    const TrackerConfig out = ConfigManager::Load();
    CHECK(out.TouchInput == TouchInputMode::Auto);
    CHECK(out.UiLanguage == "fr-FR");
}

TEST_CASE("ConfigManager Load keeps a custom DeepSeek or local AI server that predates its consent setting") {
    smatchet_tests::TestEnvGuard env;
    const auto load = [](const char* json) {
        {
            std::ofstream o(ConfigManager::GetConfigPath(), std::ios::trunc);
            o << json;
        }
        ConfigManager::InvalidateCache();
        return ConfigManager::Load();
    };
    TrackerConfig cfg = load(R"({"ai_deepseek_base_url":"https://proxy.example.test",)"
                             R"("ai_ollama_base_url":"http://gpu-box.example.test:11434"})");
    CHECK(cfg.AiAllowCustomEndpointDeepSeek);
    CHECK(cfg.AiAllowCustomEndpointOllama);

    cfg = load(R"({"ai_deepseek_base_url":"https://api.deepseek.com","ai_ollama_base_url":"http://127.0.0.1:11434"})");
    CHECK_FALSE(cfg.AiAllowCustomEndpointDeepSeek);
    CHECK_FALSE(cfg.AiAllowCustomEndpointOllama);

    // The shared base URL counts for a local server only while that provider is the one in use.
    cfg = load(R"({"ai_provider_kind":2,"ai_base_url":"http://gpu-box.example.test:1234"})");
    CHECK(cfg.AiAllowCustomEndpointOllama);
    cfg = load(R"({"ai_provider_kind":0,"ai_base_url":"https://proxy.example.test"})");
    CHECK_FALSE(cfg.AiAllowCustomEndpointOllama);

    // Once the setting is written, it decides.
    cfg = load(R"({"ai_deepseek_base_url":"https://proxy.example.test","ai_allow_custom_endpoint_deepseek":false,)"
               R"("ai_ollama_base_url":"http://gpu-box.example.test","ai_allow_custom_endpoint_ollama":false})");
    CHECK_FALSE(cfg.AiAllowCustomEndpointDeepSeek);
    CHECK_FALSE(cfg.AiAllowCustomEndpointOllama);
}

// ---- description_templates (docs/plans/input-ux-w3-description-templates.md § S3) ----

TEST_CASE("ConfigManager description templates: built-ins by default, round trip with project key") {
    smatchet_tests::TestEnvGuard env;
    SUBCASE("a fresh config carries the two built-ins") {
        const TrackerConfig def;
        REQUIRE(def.DescriptionTemplates.size() == 2);
        CHECK(def.DescriptionTemplates[0].Title == "Bug report");
        CHECK(def.DescriptionTemplates[1].Title == "Task");
        CHECK(def.DescriptionTemplates[0].ProjectKey.empty());
    }
    SUBCASE("saved and loaded: order, text and project key kept") {
        TrackerConfig in;
        in.DescriptionTemplates = {{"a", "Alpha", "## A\n- x", "WEB"}, {"b", "Beta", "body", ""}};
        ConfigManager::Save(in);
        ConfigManager::InvalidateCache();
        const TrackerConfig out = ConfigManager::Load();
        REQUIRE(out.DescriptionTemplates.size() == 2);
        CHECK(out.DescriptionTemplates[0].Id == "a");
        CHECK(out.DescriptionTemplates[0].Text == "## A\n- x");
        CHECK(out.DescriptionTemplates[0].ProjectKey == "WEB");
        CHECK(out.DescriptionTemplates[1].ProjectKey.empty());
    }
    SUBCASE("an emptied list stays empty (no built-ins come back)") {
        TrackerConfig in;
        in.DescriptionTemplates.clear();
        ConfigManager::Save(in);
        ConfigManager::InvalidateCache();
        CHECK(ConfigManager::Load().DescriptionTemplates.empty());
    }
}

TEST_CASE("ConfigManager description templates: a config from before the key gets the built-ins") {
    smatchet_tests::TestEnvGuard env;
    {
        std::ofstream o(ConfigManager::GetConfigPath(), std::ios::trunc);
        o << "{\"read_only_mode\":false,\"ui_language\":\"fr\"}";
    }
    ConfigManager::InvalidateCache();
    const TrackerConfig out = ConfigManager::Load();
    CHECK(out.DescriptionTemplates.size() == 2);
    CHECK(out.UiLanguage == "fr-FR");
}

TEST_CASE("ConfigManager description templates: malformed entries and a non-string project key are skipped") {
    smatchet_tests::TestEnvGuard env;
    {
        std::ofstream o(ConfigManager::GetConfigPath(), std::ios::trunc);
        o << "{\"description_templates\":[42,{\"id\":\"x\",\"title\":\"X\",\"text\":\"t\",\"project_key\":7}]}";
    }
    ConfigManager::InvalidateCache();
    const TrackerConfig out = ConfigManager::Load();
    REQUIRE(out.DescriptionTemplates.size() == 1);
    CHECK(out.DescriptionTemplates[0].Id == "x");
    CHECK(out.DescriptionTemplates[0].ProjectKey.empty());
}

// ---- Limits (Config/TunableLimits.h): tunable caps / timeouts / cache sizes ----

TEST_CASE("Limits table: every default sits inside its own clamp range and matches the struct") {
    const smatchet::limits::LimitsConfig def;
    std::size_t n = 0;
    const smatchet::limits::LimitDescriptor* rows = smatchet::limits::Descriptors(n);
    REQUIRE(n > 0);
    for (std::size_t i = 0; i < n; ++i) {
        INFO("limit key: " << rows[i].key);
        CHECK(rows[i].minValue <= rows[i].maxValue);
        CHECK(rows[i].defaultValue >= rows[i].minValue);
        CHECK(rows[i].defaultValue <= rows[i].maxValue);
        CHECK(def.*(rows[i].member) == rows[i].defaultValue);
        for (std::size_t k = i + 1; k < n; ++k) {
            CHECK(std::string(rows[i].key) != std::string(rows[k].key)); // keys are persisted: no duplicates
        }
    }
}

TEST_CASE("Limits: search result-count defaults are 500 per backend") {
    const smatchet::limits::LimitsConfig def;
    CHECK(def.JiraSearchMaxResults == 500);
    CHECK(def.PlaneSearchMaxResults == 500);
    CHECK(def.GitHubSearchMaxResults == 500);
}

TEST_CASE("ConfigManager Save/Load round-trips limits and publishes them to limits::Get()") {
    smatchet_tests::TestEnvGuard env;

    TrackerConfig in;
    in.Limits.JiraSearchMaxResults = 1234;
    in.Limits.TrackerOverallTimeoutMs = 45000;
    in.Limits.ToastMaxLive = 9;
    ConfigManager::Save(in);
    ConfigManager::InvalidateCache();

    const TrackerConfig out = ConfigManager::Load();
    CHECK(out.Limits.JiraSearchMaxResults == 1234);
    CHECK(out.Limits.TrackerOverallTimeoutMs == 45000);
    CHECK(out.Limits.ToastMaxLive == 9);
    // Untouched keys keep their defaults.
    CHECK(out.Limits.PlaneSearchMaxResults == smatchet::limits::LimitsConfig().PlaneSearchMaxResults);

    const smatchet::limits::LimitsConfig live = smatchet::limits::Get();
    CHECK(live.JiraSearchMaxResults == 1234);
    CHECK(live.TrackerOverallTimeoutMs == 45000);
    CHECK(live.ToastMaxLive == 9);

    smatchet::limits::Set(smatchet::limits::LimitsConfig()); // don't leak into other tests
}

TEST_CASE("ConfigManager Load clamps limits into range and ignores non-integer values") {
    smatchet_tests::TestEnvGuard env;

    SUBCASE("out-of-range values clamp to the table's min/max") {
        TrackerConfig in;
        in.Limits.ToastMaxLive = 100000;       // max 50
        in.Limits.TrackerHttpMaxAttempts = -3; // min 1
        in.Limits.GitHubSearchMaxPages = 9999; // max 10 (REST search API ceiling)
        ConfigManager::Save(in);
        ConfigManager::InvalidateCache();
        const TrackerConfig out = ConfigManager::Load();
        CHECK(out.Limits.ToastMaxLive == 50);
        CHECK(out.Limits.TrackerHttpMaxAttempts == 1);
        CHECK(out.Limits.GitHubSearchMaxPages == 10);
    }

    SUBCASE("hand-edited garbage keeps the default and does not drop sibling keys") {
        // One limit is a string, a sibling stays valid.
        {
            std::ofstream o(ConfigManager::GetConfigPath(), std::ios::trunc);
            o << "{\"read_only_mode\":false,\"limits\":{\"toast_history_max\":\"lots\",\"toast_max_live\":7}}";
        }

        ConfigManager::InvalidateCache();
        const TrackerConfig out = ConfigManager::Load();
        CHECK(out.Limits.ToastHistoryMax == smatchet::limits::LimitsConfig().ToastHistoryMax);
        CHECK(out.Limits.ToastMaxLive == 7);
    }

    smatchet::limits::Set(smatchet::limits::LimitsConfig());
}

TEST_CASE("Limits: attachment_upload_timeout_ms is capped at 15 minutes") {
    smatchet::limits::LimitsConfig cfg;
    cfg.AttachmentUploadTimeoutMs = 900000;
    smatchet::limits::ClampAll(cfg);
    CHECK(cfg.AttachmentUploadTimeoutMs == 900000);
    cfg.AttachmentUploadTimeoutMs = 900001;
    smatchet::limits::ClampAll(cfg);
    CHECK(cfg.AttachmentUploadTimeoutMs == 900000);
}

TEST_CASE("Limits: defaults equal the constants they replaced (pinned to literals)") {
    // The refactor that introduced TunableLimits.h must not move behaviour. Literals here are the
    // pre-refactor constexpr values, except where a comment marks a deliberate change; a default change
    // updates this test on purpose.
    const smatchet::limits::LimitsConfig d;
    // Search / pagination.
    // Deliberately tightened with the 500-row result cap (were 50 pages / 100 MiB, GitHub 50 MiB): the
    // old page and byte ceilings no longer bound anything once the row cap is 500.
    CHECK(d.JiraSearchMaxPages == 10);
    CHECK(d.JiraSearchMaxFetchMiB == 32);
    CHECK(d.PlaneSearchMaxPages == 10);
    CHECK(d.PlaneSearchMaxFetchMiB == 32);
    CHECK(d.GitHubSearchMaxPages == 10);
    CHECK(d.GitHubSearchMaxFetchMiB == 32);
    // New guards (no pre-refactor equivalent).
    CHECK(d.SearchMaxTotalSeconds == 120);
    CHECK(d.MembershipProbeMaxPages == 50);
    CHECK(d.MembershipProbeMaxResults == 5000);
    CHECK(d.MembershipProbeMaxFetchMiB == 100);
    CHECK(d.GitHubCommentsMaxPages == 50);
    CHECK(d.GitHubProjectsV2MaxPages == 5);
    CHECK(d.JiraActivityMaxPages == 20);
    CHECK(d.PlaneActivityMaxPages == 5);
    CHECK(d.LinearMaxPages == 20);
    CHECK(d.FieldCatalogMaxPages == 50);
    // HTTP.
    CHECK(d.TrackerConnectTimeoutMs == 5000);
    CHECK(d.TrackerOverallTimeoutMs == 30000);
    CHECK(d.TrackerProbeConnectTimeoutMs == 2000);
    CHECK(d.TrackerProbeOverallTimeoutMs == 5000);
    CHECK(d.TrackerHttpMaxAttempts == 3);
    CHECK(d.TrackerHttpBaseRetryDelayMs == 250);
    CHECK(d.TrackerHttpMaxRetryDelayMs == 4000);
    CHECK(d.TrackerHttpMaxRetryAfterHonorMs == 30000);
    CHECK(d.P4ProcessTimeoutMs == 120000);
    CHECK(d.P4CaptureMaxMiB == 4);
    CHECK(d.AttachmentDownloadMaxMiB == 50);
    CHECK(d.AttachmentDownloadTimeoutMs == 120000);
    // Caches / history.
    CHECK(d.ImageTextureCacheMaxEntries == 384);
    CHECK(d.ImageTextureCacheMaxMiB == 96);
    CHECK(d.LookupMaxStoredUsers == 50000);
    CHECK(d.LookupMaxStoredProjects == 10000);
    CHECK(d.LookupLiveMaxAgeSec == 1800);
    CHECK(d.TransitionsLiveCacheMax == 512);
    CHECK(d.LearnedWorkflowMaxAgeDays == 180);
    CHECK(d.AiMaxCachedPlans == 256);
    CHECK(d.AiPlanCacheMaxMiB == 4);
    CHECK(d.NavigationHistoryMax == 200);
    CHECK(d.ToastHistoryMax == 200);
    CHECK(d.ToastMaxLive == 6);
    CHECK(d.LogBufferMaxEntries == 1000);
    CHECK(d.CommandRecentsMax == 16);
    CHECK(d.McpActivityLogMax == 100);
    // UI / feature rows.
    CHECK(d.AutocompleteMaxResolved == 200);
    CHECK(d.AutocompleteMaxAsyncRows == 40);
    CHECK(d.AutocompleteMaxMerged == 120);
    CHECK(d.AiContextRowsMax == 50);
    CHECK(d.AiContextAuditMax == 20);
    CHECK(d.LogLinesDrawnMax == 8000);
}
