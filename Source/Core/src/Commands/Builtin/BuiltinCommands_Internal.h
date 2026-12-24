#ifndef SMATCHET_SRC_COMMANDS_BUILTIN_INTERNAL_H
#define SMATCHET_SRC_COMMANDS_BUILTIN_INTERNAL_H

// Internal helpers shared across the per-category Builtin TUs. Definitions
// live in BuiltinCommands_Helpers.cpp. Public surface (RegisterBuiltinCommands)
// is unchanged — see Commands/BuiltinCommands.h.
// This header lives next to its only consumers (BuiltinCommands_*.cpp) rather
// than in Source/Core/include because it is an implementation detail of the
// builtin-command registration and must not leak into other modules.

#include "Commands/Command.h"
#include "ConfigManager.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

class AppController;
class IMainThreadPoster; // fan-in Phase 5: a migrated registrar that marshals to the UI thread takes this alongside its
                         // domain facet
// fan-in Phase 5: the migrated per-category registrars take a narrow IApp* facet, not AppController.
class IAppOfflineQueue;
class IAppMeta;
class IAppAttachments;
class IAppScenarios;
class IAppUsers;
class IAppDebug;
class IAppAutomation;
class IAppTicketData;
class IAppTicketMutations;
class IAppSync;
class IAppFields;

namespace smatchet {
namespace cmd {

class CommandRegistry;

namespace builtin_detail {

// --- Pagination helpers ----------------------------------------------------

nlohmann::json PaginateString(const std::vector<std::string>& items, int limit, int offset);
nlohmann::json PaginateJsonArray(const nlohmann::json& items, int limit, int offset);

// --- String helpers --------------------------------------------------------

std::string ToLowerAscii(std::string s);
std::string CategoryFromName(const std::string& name);
bool IsSensitiveEnvName(const std::string& name);
nlohmann::json ObservedSmatchetEnv();

// --- Duration helpers ------------------------------------------------------

/// Render a POSITIVE duration as the tracker's `timeSpent` string: "1h", "1m 30s", "1h 1m 30s".
/// Every non-zero component is emitted, including the sub-minute tail. The previous inline
/// formatter had an if/else-if chain that stopped after hours+minutes, so 3630s submitted as "1h"
/// and 3690s as "1h 1m" — the tracker recorded 30 s less time than the caller logged, silently
/// (#2054). `ticket.add_worklog` rejects seconds <= 0 before calling this; a non-positive argument
/// here is a programming error and returns "0s" rather than an empty or negative timeSpent.
std::string FormatWorklogTimeSpent(int seconds);

// --- Command builders ------------------------------------------------------

Command MakeCommand(std::string name, std::string summary,
                    std::function<CommandResult(const nlohmann::json&, const CommandContext&)> handler);

ParamSpec PInt(std::string name, std::string desc, long long defaultVal);
ParamSpec PString(std::string name, std::string desc, bool required = false);

// --- Keeping the UI's live config in step with a command's file write --------

/// The UI's long-lived config copy, as a command reaches it. `Config` is `g_ui.cfg` and `Loaded` says whether the UI
/// has loaded it yet (`g_ui.cfgInitialized`). Both are touched only on the UI thread. The references must outlive the
/// registry.
struct LiveConfig {
    IMainThreadPoster& Poster;
    TrackerConfig& Config;
    const bool& Loaded;
    /// Optional. Runs on the UI thread after `Config` took the new value of the given smatchet_config.json key.
    std::function<void(const std::string&)> OnKeyApplied;
    /// Optional, UI thread. True while `Config` holds an edit that no queued save carries yet.
    std::function<bool()> HasUnsavedEdits;
};

/// Change one config key that the running app uses at once: in the file AND in the UI's live config. The UI writes its
/// whole live copy on the next unrelated settings change, so a file-only write would be undone by that save.
/// Off the UI thread the file is written on the calling thread, before success is reported, because the write guards
/// and the workers read it. On the UI thread the live copy changes at once, as for a change made in Preferences, and
/// the config-save worker writes it, so the frame never waits for the disk (#2891): the result is then `Queued`, and a
/// write that fails raises the UI's write-failure notice. Off the UI thread the live copy follows in a posted task that
/// nobody waits for: a host with a hidden overlay dispatches commands while nothing drains the posts, so a wait there
/// would never end. Until that task runs, UI saves keep the new value in the file, and a newer write of the same key
/// cancels it. On `Failed` nothing changed.
enum class KeyWriteResult { Failed, Written, Queued };
KeyWriteResult WriteLiveConfigKey(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value);

/// The same for a key the UI's live config does not take over (KeyEffect::Restart and KeyEffect::FileOnly).
KeyWriteResult WriteFileConfigKey(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value,
                                  ConfigManager::KeyEffect effect);

/// Read the config file again and give the UI's live config the file's value of each of `liveKeys`, so that its next
/// save keeps an edit made by hand (#3070). On the UI thread the config-save worker reads the file: the result is then
/// `Queued`. `Failed`: the file could not be read, and nothing changed.
enum class ReloadResult { Failed, Done, Queued };
ReloadResult ReloadLiveConfig(const LiveConfig& live, const std::vector<std::string>& liveKeys);

/// Fill the result fields every key write reports: `written`, and `queued` when the write is still to come.
void ReportKeyWrite(nlohmann::json& out, KeyWriteResult result);

} // namespace builtin_detail

// --- Per-category registration functions ----------------------------------
// Each bucket TU defines one of these; the thin dispatcher in
// BuiltinCommands.cpp calls them in order.

// commands.* / config.* need no app facet — commands.* introspects the registry, config.*
// goes through the ConfigManager singleton and the UI's live config. Taking no app object makes
// both harness-testable against a bare CommandRegistry and keeps them off the AppController fan-in.
void RegisterMetaCommands(CommandRegistry& reg);
/// `liveConfig` and `liveConfigLoaded`: see `builtin_detail::LiveConfig`.
void RegisterAppCommands(CommandRegistry& reg, IAppMeta& app, IMainThreadPoster& poster, TrackerConfig& liveConfig,
                         const bool& liveConfigLoaded, std::function<void(const std::string&)> onKeyApplied = nullptr);
void RegisterConfigCommands(CommandRegistry& reg, const builtin_detail::LiveConfig& live);
void RegisterPerfCommands(CommandRegistry& reg, AppController& app);
void RegisterTicketsCommands(CommandRegistry& reg, IAppTicketData& app);
void RegisterTicketMutationCommands(CommandRegistry& reg, IAppTicketMutations& app);
void RegisterDebugCommands(CommandRegistry& reg, IAppDebug& app, IMainThreadPoster& poster);
void RegisterSyncCommands(CommandRegistry& reg, IAppSync& app, IMainThreadPoster& poster);
void RegisterFieldsCommands(CommandRegistry& reg, IAppFields& app);
void RegisterUsersCommands(CommandRegistry& reg, IAppUsers& app);
void RegisterOfflineCommands(CommandRegistry& reg, IAppOfflineQueue& app);
void RegisterScenarioCommands(CommandRegistry& reg, IAppScenarios& app, IMainThreadPoster& poster);
void RegisterUiTestCommands(CommandRegistry& reg, IAppScenarios& app, IMainThreadPoster& poster);
void RegisterAttachCommands(CommandRegistry& reg, IAppAttachments& app);
void RegisterAiCommands(CommandRegistry& reg, AppController& app);
void RegisterAutomationCommands(CommandRegistry& reg, IAppAutomation& app, IMainThreadPoster& poster);
void RegisterBugReportCommands(CommandRegistry& reg, IAppMeta& app, IMainThreadPoster& poster);
void RegisterUiInteractionCommands(CommandRegistry& reg, IMainThreadPoster& poster);

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_SRC_COMMANDS_BUILTIN_INTERNAL_H
