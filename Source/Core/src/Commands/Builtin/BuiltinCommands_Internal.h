#ifndef SMATCHET_SRC_COMMANDS_BUILTIN_INTERNAL_H
#define SMATCHET_SRC_COMMANDS_BUILTIN_INTERNAL_H

// Internal helpers shared across the per-category Builtin TUs. Definitions
// live in BuiltinCommands_Helpers.cpp. Public surface (RegisterBuiltinCommands)
// is unchanged — see Commands/BuiltinCommands.h.
// This header lives next to its only consumers (BuiltinCommands_*.cpp) rather
// than in Source/Core/include because it is an implementation detail of the
// builtin-command registration and must not leak into other modules.

#include "Commands/Command.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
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
struct TrackerConfig;
enum class ToastType; // Ui/ToastHistoryPure.h

namespace smatchet {
namespace cmd {

class CommandRegistry;
class SerialWorkLane;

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

/// Its handler reads the value as `int`, so it accepts int's range; set MinInt / MaxInt for tighter bounds.
ParamSpec PInt(std::string name, std::string desc, long long defaultVal);
ParamSpec PString(std::string name, std::string desc, bool required = false);

// --- Blocking work started from the UI thread --------------------------------

/// How the outcome of a command that ran in the background reaches the user.
struct OutcomeToast {
    std::string Title;
    std::string Message;
    ToastType Type;
};

/// A command body that waits: a network request, a database write, a large file. See `RunOffUiThread`.
struct BlockingCommand {
    std::string Name;  ///< the command id, for the log and the failure text
    std::string Title; ///< the toast's title, already localized
    /// The work. Runs on the calling thread or on a worker, so it holds everything by value except the facet it calls
    /// and touches no UI-thread state.
    std::function<CommandResult()> Work;
    /// The toast for a successful result's data. Empty: `Title` and "Done".
    std::function<OutcomeToast(const nlohmann::json& data)> Describe;
    /// Runs when a quit destroys the task before its body ran: hand the user's write to the shutdown. Under the rules
    /// of LaunchClaim's release (leaf locks only, launch nothing). Empty for work that writes nothing.
    std::function<void()> OnUnrun;
    /// Commands that share a lane run one after another in dispatch order. Set for writes to one ticket: a script's
    /// second edit must not overtake its first. Null: the command gets a worker of its own.
    std::shared_ptr<SerialWorkLane> Lane;
    /// Extra fields of the immediate answer, next to `started`.
    nlohmann::json Started = nlohmann::json::object();
};

/// The one path for a command that waits (Quality Pillar 2). Decided by the calling THREAD, not by the command source:
/// on the UI thread with a frame loop (the palette, a menu, a shortcut, a toolbar button, a Lua ticket action) the work
/// runs on a tracked worker, `{started: true}` is returned at once and the outcome comes back as a toast. Anywhere else
/// the work runs here and its result is returned: MCP and the automation worker already wait on their own thread, and
/// the one-shot in-process CLI has no frame loop to show a toast and exits as soon as the command returns.
/// Check arguments and latch the target pane BEFORE the call, so a refusal is still shown inline and a later focus
/// change cannot redirect the write.
CommandResult RunOffUiThread(const CommandContext& ctx, BlockingCommand command);

/// The toast for a read whose data carries its own `ok` / `error`: `message` on success, else the error.
OutcomeToast ReadOutcomeToast(const std::string& title, const nlohmann::json& data, const std::string& message);

/// Whether `RunOffUiThread` would hand work to a worker in this context.
bool LeavesUiThread(const CommandContext& ctx);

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
};

/// Change one config key that the running app uses at once: in the file AND in the UI's live config. The UI writes its
/// whole live copy on the next unrelated settings change, so a file-only write would be undone by that save.
/// The file is written on the calling thread, before success is reported, because the write guards and the workers
/// read it. Off the UI thread the live copy follows in a posted task that nobody waits for: a host with a hidden
/// overlay dispatches commands while nothing drains the posts, so a wait there would never end. Until that task runs,
/// UI saves keep the new value in the file, and a newer write of the same key cancels it.
/// Returns false when the file could not be written; nothing changed then.
bool WriteLiveConfigKey(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value);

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
                         const bool& liveConfigLoaded);
void RegisterConfigCommands(CommandRegistry& reg, const builtin_detail::LiveConfig& live);
void RegisterPerfCommands(CommandRegistry& reg, AppController& app);
/// Test seam for debug.grid.edit-burst: how long one UI-thread pass may spend on edits, in microseconds (0: one edit
/// a pass). It only shortens: a value above a built-in budget leaves that budget as it is. Negative restores them.
void SetGridEditBurstPassBudgetForTests(std::int64_t microseconds);
void RegisterTicketsCommands(CommandRegistry& reg, IAppTicketData& app);
void RegisterTicketMutationCommands(CommandRegistry& reg, IAppTicketMutations& app);
void RegisterDebugCommands(CommandRegistry& reg, IAppDebug& app, IMainThreadPoster& poster);
void RegisterSyncCommands(CommandRegistry& reg, IAppSync& app, IMainThreadPoster& poster);
void RegisterFieldsCommands(CommandRegistry& reg, IAppFields& app);
void RegisterUsersCommands(CommandRegistry& reg, IAppUsers& app);
void RegisterOfflineCommands(CommandRegistry& reg, IAppOfflineQueue& app);
void RegisterDraftCommands(CommandRegistry& reg);
void RegisterScenarioCommands(CommandRegistry& reg, IAppScenarios& app, IMainThreadPoster& poster);
void RegisterUiTestCommands(CommandRegistry& reg, IAppScenarios& app, IMainThreadPoster& poster);
void RegisterAttachCommands(CommandRegistry& reg, IAppAttachments& app);
void RegisterAiCommands(CommandRegistry& reg, AppController& app);
void RegisterAutomationCommands(CommandRegistry& reg, IAppAutomation& app, IMainThreadPoster& poster);
void RegisterBugReportCommands(CommandRegistry& reg, IAppMeta& app, IMainThreadPoster& poster);
void RegisterUiInteractionCommands(CommandRegistry& reg, const builtin_detail::LiveConfig& live);

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_SRC_COMMANDS_BUILTIN_INTERNAL_H
