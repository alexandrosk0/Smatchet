// contract_app_profile.test.cpp - frozen contract surfaces (release gate R6) of the full application.
//
// commands.snap, mcp-tools.snap and config-keys.snap come from SmatchetCommandsTests, which is built with MCP, AI,
// Whisper and Lua off. This group reads the same three surfaces from the running app, where they are on, and compares
// what the app adds or changes with commands-app.snap, mcp-tools-app.snap and config-keys-app.snap. The rule for a
// change is tests/contracts/README.md.
//
// Run: bash scripts/dev/test-ui-contract-app-profile.sh. It names the directory of the files in SMATCHET_CONTRACTS_DIR;
// without that the cases skip.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "Config/ConfigManager_Internal.h"     // TrackerConfigKeysForTest
#include "ConfigManager.h"

#include "ConfigContractEntries.h"
#include "ContractSnapshot.h"
#if defined(SMATCHET_WITH_MCP)
#include "CommandContractEntries.h"
#endif

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdlib>
#include <string>
#include <vector>

namespace contract = smatchet_tests::contract;

namespace {

const char* const kProfile = "the full application (MCP, AI, Whisper and Lua on); only what it adds to or changes in ";

const char* const kAppUpdateCommand = "bash scripts/dev/update-contract-snapshots.sh --only app";

std::string ContractsDirectory() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform, _dupenv_s is MSVC-only
#endif
    const char* const directory = std::getenv("SMATCHET_CONTRACTS_DIR");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return directory != nullptr ? directory : "";
}

// Reads the light build's snapshot, which the app's entries are compared with first.
bool ReadLightSnapshot(const std::string& directory, const std::string& fileName, contract::Entries& entries,
                       std::string& error) {
    std::string text;
    const std::string path = directory + "/" + fileName;
    if (!contract::ReadFileBounded(path, contract::kMaxSnapshotBytes, text)) {
        error = "cannot read " + path;
        return false;
    }
    return contract::Parse(text, entries, error);
}

void CheckAppProfile(ImGuiTestContext* ctx, const contract::Surface& surface, const std::string& lightFile,
                     const contract::Entries& light, const contract::Entries& app, const std::string& directory) {
    const contract::Outcome outcome = contract::CheckSnapshotIn(
        directory, surface, contract::DifferenceFrom(light, app), contract::PolicyFromEnvironment());
    if (outcome.Ok) {
        ctx->LogInfo("%s", outcome.Message.c_str());
    } else {
        ctx->LogError("%s\n(The difference is taken from %s.)", outcome.Message.c_str(), lightFile.c_str());
    }
    IM_CHECK(outcome.Ok);
}

#if defined(SMATCHET_WITH_MCP)
void RunCommandSurfaces(ImGuiTestContext* ctx) {
    const std::string directory = ContractsDirectory();
    AppController* const app = SmatchetActiveUiTestAppController();
    if (directory.empty() || app == nullptr) {
        ctx->LogInfo("SKIP: SMATCHET_CONTRACTS_DIR is not set, or the app has not booted");
        return;
    }
    const std::vector<smatchet::cmd::Command> commands = app->Commands().All();

    std::string error;
    contract::Entries light;
    if (!ReadLightSnapshot(directory, "commands.snap", light, error)) {
        IM_ERRORF("%s", error.c_str());
        return;
    }
    contract::Surface surface;
    surface.Name = "commands-app";
    surface.FileName = "commands-app.snap";
    surface.Profile = std::string(kProfile) + "commands.snap";
    surface.UpdateCommand = kAppUpdateCommand;
    surface.MinEntries = 5;
    surface.AddedIsBreaking = contract::JudgedWithBase(light, contract::AddedCommandEntryBreaks);
    CheckAppProfile(ctx, surface, "commands.snap", light, contract::CommandEntries(commands), directory);

    contract::Entries lightTools;
    if (!ReadLightSnapshot(directory, "mcp-tools.snap", lightTools, error)) {
        IM_ERRORF("%s", error.c_str());
        return;
    }
    contract::Surface tools;
    tools.Name = "mcp-tools-app";
    tools.FileName = "mcp-tools-app.snap";
    tools.Profile = std::string(kProfile) + "mcp-tools.snap";
    tools.UpdateCommand = kAppUpdateCommand;
    tools.MinEntries = 5;
    tools.AddedIsBreaking = contract::JudgedWithBase(lightTools, contract::AddedToolEntryBreaks);
    CheckAppProfile(ctx, tools, "mcp-tools.snap", lightTools, contract::McpToolEntries(commands), directory);
}
#endif

// A secret has another key name per platform, and none at all on Windows while it is empty. Those names are covered by
// tests/Core/ConfigManager.test.cpp, so they are left out of both sides here.
void EraseSecretKeys(contract::Entries& entries) {
    const char* const secrets[] = {"token",          "plane_api_key", "github_pat",           "linear_api_key",
                                   "mcp_auth_token", "ai_api_key",    "ai_anthropic_api_key", "ai_deepseek_api_key",
                                   "whisper_api_key"};
    for (const char* secret : secrets) {
        entries.erase(std::string("key ") + secret);
        entries.erase(std::string("key ") + secret + "_enc");
    }
}

void RunConfigSurface(ImGuiTestContext* ctx) {
    const std::string directory = ContractsDirectory();
    if (directory.empty()) {
        ctx->LogInfo("SKIP: SMATCHET_CONTRACTS_DIR is not set");
        return;
    }
    std::string error;
    contract::Entries light;
    if (!ReadLightSnapshot(directory, "config-keys.snap", light, error)) {
        IM_ERRORF("%s", error.c_str());
        return;
    }
    contract::Entries entries;
    contract::AppendConfigKeys(std::string(), smatchet::config_detail::TrackerConfigKeysForTest(TrackerConfig()), 0,
                               entries);
    EraseSecretKeys(light);
    EraseSecretKeys(entries);

    contract::Surface surface;
    surface.Name = "config-keys-app";
    surface.FileName = "config-keys-app.snap";
    surface.Profile = std::string(kProfile) + "config-keys.snap; secret keys left out";
    surface.UpdateCommand = kAppUpdateCommand;
    surface.MinEntries = 5;
    CheckAppProfile(ctx, surface, "config-keys.snap", light, entries, directory);
}

} // namespace

extern "C" void SmatchetRegisterContractAppProfileTests(ImGuiTestEngine* engine) {
#if defined(SMATCHET_WITH_MCP)
    IM_REGISTER_TEST(engine, "ContractAppProfile", "CommandsAndMcpTools")->TestFunc = RunCommandSurfaces;
#endif
    IM_REGISTER_TEST(engine, "ContractAppProfile", "ConfigKeys")->TestFunc = RunConfigSurface;
}

#endif // SMATCHET_BUILD_UI_TESTS
