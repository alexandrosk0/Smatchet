#ifndef SMATCHET_COMMANDS_COMMAND_H
#define SMATCHET_COMMANDS_COMMAND_H

// Unified Command System core types — see docs/plans/shipped/command-system-plan.md.
// One Command struct = one operation. The same struct feeds five frontends:
//   - CLI subcommand (Source/Standalone/CliCommandRunner)
//   - In-app Command Palette (Ctrl+Shift+P)
//   - MCP tools/list + tools/call (Source/Plugins/Mcp/McpPlugin)
//   - Lua commands.invoke (Source/Core/src/AppController_LuaBindings.cpp)
//   - Unreal in-process bridge (Source/UnrealPlugins/SmatchetImGuiPlugin)
// This header is C++14-strict — no string_view / optional / variant / structured
// bindings / if constexpr — because it compiles into both SmatchetStandalone
// (GCC MinGW UCRT) and SmatchetCore_DX12 (MSVC under Unreal).

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// json_fwd, not the full json.hpp: the three by-value json members below are
// boxed behind a shared pointer, so this 42-includer header needs only the
// forward declaration. The complete json type is required at the .cpp sites that
// build or read them (Command.cpp plus the command-registration TUs), which
// include nlohmann/json.hpp directly. See debt json-fwd-swap-by-value-carriers.
#include <nlohmann/json_fwd.hpp>

class IAppScenarioHost;
class IAppThreading;
struct PendingActionTarget;

namespace smatchet {
namespace cmd {

enum class ParamType { String, Int, Bool, Number, Json };

struct ParamSpec {
    std::string Name;
    ParamType Type = ParamType::String;
    bool Required = false;
    std::string Description;
    std::shared_ptr<nlohmann::json> Default; ///< null ptr when no default
    std::vector<std::string> Enum;           ///< empty unless the param is enum-restricted
    /// A ParamType::Json param whose value is a list: the published schema says "array", not "object".
    /// The registry refuses anything else, so a handler never takes an unreadable list for one that was left out. Only
    /// {} counts as left out, because an empty Lua table converts to it.
    bool JsonArray = false;
    /// With JsonArray: the handler also reads a string, so the registry lets one through.
    bool JsonArrayOrString = false;
    /// Optional numeric bounds for Int/Number params (null ptr == unbounded). Enforced
    /// in ValidateAndResolveArgs after coercion; out-of-range yields ValidationError.
    std::shared_ptr<long long> MinInt;
    std::shared_ptr<long long> MaxInt;
    /// Optional max byte-length for String/Json string args (0 == unbounded).
    std::size_t MaxLen = 0;
};

/// Stable enum — kebab-case strings cross the API boundary; renames are breaking.
enum class ErrorCode {
    None,
    UnknownCommand,
    MissingRequiredArg,
    ValidationError,
    HandlerError,
    ConfirmRequired,
    NotConnected,
    AppendOnly,
    NotFound,
    BackendError,
    DryRunUnsupported,
    Timeout,
    /// Refused because of who is asking, not how: no flag or argument changes the answer.
    Forbidden
};

/// Stable kebab-case string for an `ErrorCode`. Never localized.
const char* ErrorCodeString(ErrorCode c);

struct CommandError {
    ErrorCode Code = ErrorCode::None;
    std::string Message;                     ///< human-readable
    std::string Hint;                        ///< actionable next step
    std::vector<std::string> Suggestions;    ///< e.g. fuzzy did-you-mean
    std::shared_ptr<nlohmann::json> Details; ///< optional structured detail (null ptr when none)

    nlohmann::json ToJson() const;
};

struct CommandResult {
    bool Ok = true;
    CommandError Error;
    std::shared_ptr<nlohmann::json> Data;

    static CommandResult Success(nlohmann::json data);
    static CommandResult Failure(ErrorCode code, std::string message, std::string hint = std::string(),
                                 std::vector<std::string> suggestions = std::vector<std::string>());

    /// Canonical wire envelope: `{ok, command, data?}` or `{ok:false, command, error}`.
    /// Caller (CLI / MCP / Lua bridge) supplies `commandName` so this struct stays
    /// independent of the registry's lookup state.
    nlohmann::json ToWireJson(const std::string& commandName, bool dryRun = false) const;
};

/// `wire` as text for a client. A byte sequence that is not UTF-8 (a log line cut inside a character, OS error text)
/// becomes U+FFFD, where the plain `dump()` throws and the whole reply is lost (#3101).
/// `indent` as in nlohmann's dump: -1 is one line.
std::string DumpWireJson(const nlohmann::json& wire, int indent = -1);

/// True when a command that returned Success says in its data that it failed (`ok: false`). `outError` gets the data's
/// `error` text, which may be empty.
bool ReportsFailure(const CommandResult& result, std::string& outError);

/// The data of a result as one short line for a toast: `key: value, key: value`, with "..." after
/// `maxBytes`.
std::string AnswerAsText(const nlohmann::json& data, std::size_t maxBytes);

enum class CommandSource { Cli, Palette, Mcp, Lua, Unreal, Internal };

/// Stable lowercase tag for a `CommandSource` (audit logs / diagnostics). Never localized.
inline const char* CommandSourceString(CommandSource s) {
    switch (s) {
    case CommandSource::Cli:
        return "cli";
    case CommandSource::Palette:
        return "palette";
    case CommandSource::Mcp:
        return "mcp";
    case CommandSource::Lua:
        return "lua";
    case CommandSource::Unreal:
        return "unreal";
    case CommandSource::Internal:
        return "internal";
    }
    return "unknown";
}

/// True when a source is non-interactive automation (no human at a confirm
/// dialog): CLI, MCP, Lua. Palette + Unreal are interactive-UI (the front-end
/// itself gates destructive intent — palette Shift+Enter, Unreal console flag).
/// Internal is trusted system code (scenarios, in-process toolbar) and is NOT
/// automation. Security audit 2026-06-13 #2/#3: a token/handle-holding automation
/// source must not reach destructive commands without an explicit per-call signal.
inline bool IsAutomationSource(CommandSource s) {
    return s == CommandSource::Cli || s == CommandSource::Mcp || s == CommandSource::Lua;
}

/// True when the caller is not the person at this computer: an MCP client (an AI agent, or anything
/// that holds the token) or a Lua script. Both act on text other people wrote (ticket bodies,
/// comments, script files), so a "confirmation" they attach to their own call is not a person's
/// decision. The command line run in-process (`Cli`) is the user at their own terminal and is not
/// in this set. Use IsRemoteControl(ctx) for the decision: it also knows the one MCP caller that is
/// the user's terminal.
inline bool IsRemoteControlSource(CommandSource s) { return s == CommandSource::Mcp || s == CommandSource::Lua; }

/// Pure source-trust decision for the destructive guard. Returns true when the
/// dispatch MUST be blocked with `ErrorCode::ConfirmRequired`. The rule under the
/// "require-confirm destructive on non-UI sources" posture:
///   - non-destructive command            -> never blocked
///   - dry-run                            -> never blocked (no mutation happens)
///   - already-confirmed (explicit signal)-> never blocked
///   - destructive + unconfirmed:
///       * automation source (CLI/MCP/Lua) -> BLOCKED (needs explicit confirm)
///       * interactive-UI / Internal       -> BLOCKED too (registry has always
///         required ConfirmedDestructive; the UI sets it deliberately before
///         dispatch). Source only changes the *audit* posture, not the gate, so
///         the guard stays a single chokepoint with no per-source bypass.
/// The `source` parameter is retained so the predicate is the single place that
/// reasons about trust; callers also use `IsAutomationSource` for audit logging.
inline bool RequiresExplicitConfirm(CommandSource source, bool destructive, bool confirmed, bool dryRun) {
    (void)source; // trust posture is uniform: no source may bypass the confirm gate.
    if (!destructive)
        return false;
    if (dryRun)
        return false;
    return !confirmed;
}

/// True when a command that evaluates Lua passed by the caller must be refused: it came over MCP while the server's
/// "Allow MCP run_lua" setting is off. The MCP `run_lua` tool obeys the same setting. No other source is affected: the
/// CLI's own process, the palette and Lua itself are not the surface the setting closes. A CLI command that attaches
/// to a running instance arrives over MCP and is refused.
inline bool RefusesLuaOverMcp(CommandSource source, bool evaluatesLua, bool mcpLuaAllowed) {
    return evaluatesLua && source == CommandSource::Mcp && !mcpLuaAllowed;
}

struct CommandContext {
    /// Scenario drive path: the runner reads this facet when a scenario command
    /// starts and passes it to the scenario lifecycle hooks. Writers that hold
    /// the full app assign it to this field and to Threading below; contexts
    /// built inside scenario hooks carry ScenarioHost only, because a hook
    /// receives the host facet and never a concrete controller.
    IAppScenarioHost* ScenarioHost = nullptr;
    /// Worker-launch escape hatch for handlers that spawn a background task and
    /// post results back to the UI thread (today: the whisper model download).
    IAppThreading* Threading = nullptr;
    CommandSource Source = CommandSource::Internal;
    /// Set by `--yes` (CLI), `__confirm:true` (MCP/Unreal), or palette Shift+Enter.
    bool ConfirmedDestructive = false;
    /// Set by `--dry-run` / `__dry_run:true`. Handler must NOT mutate; returns a `wouldDo` payload.
    bool DryRun = false;
    /// Spawn-mode async wait ceiling. 0 = no cap. Surfaced as `__timeout_ms` over MCP.
    int TimeoutMs = 0;
    /// Set by the MCP server from the `mcpAllowLuaExecution` value it runs with; no other source needs it. Off by
    /// default, so an MCP context that does not say is refused (RefusesLuaOverMcp).
    bool McpLuaAllowed = false;
    /// False when a successful run must not be listed in the registry's recents: the palette's view switcher
    /// runs view.activate with an id, and a recent "View Activate" row would ask for a raw id (it records
    /// view.switcher instead).
    bool RecordRecent = true;
    /// True for a command the local command line sent to the instance it started for that command
    /// (`cmd <name> --spawn`; LocalCommandLineSession.h). It still arrives over MCP, so Source stays
    /// Mcp and everything keyed on that is unchanged; this only says the caller is the person at the
    /// terminal, not a client of the user's open window.
    bool FromLocalCommandLine = false;
    /// The pane that had the focus when the user said Run to a question, for a command that then runs on a worker. A
    /// tracker write goes there or is refused, never to a pane focused since. Null: the pane focused when it runs.
    std::shared_ptr<const PendingActionTarget> ConfirmedTarget;
};

/// True when the caller is an MCP client or a Lua script and not the user's own terminal: the callers
/// that may not run a LocalUserOnly command or make a change that widens what they can reach.
inline bool IsRemoteControl(const CommandContext& ctx) {
    return IsRemoteControlSource(ctx.Source) && !ctx.FromLocalCommandLine;
}

struct Command {
    std::string Name;        ///< dotted, e.g. "tickets.search_active"
    std::string Category;    ///< first dotted segment, e.g. "tickets"
    std::string Summary;     ///< one-line, verb-first
    std::string Title;       ///< optional short display label for UI surfaces (menus, palette
                             ///< rows) — e.g. "Views Dashboard". Raw command names must never
                             ///< reach a widget; when empty, callers derive a label from Name.
    std::string Description; ///< multi-line; must include returns shape + examples
    std::vector<ParamSpec> Params;

    bool Destructive = false; ///< requires ConfirmedDestructive (unless DryRun)
    bool Idempotent = true;
    bool AsyncSafe = true;        ///< false => spawn-mode driver must wait on PendingAsyncResult()
    bool DryRunSupported = false; ///< honors ctx.DryRun by computing diff without mutating
    /// Never runs for an MCP client or a Lua script (IsRemoteControl), with or without
    /// `__confirm`: the command would let that caller widen what it may do (run code on the main
    /// Lua state, approve a script for auto-run, take the app down). The person at the keyboard
    /// still runs it from the palette, the menus or the command line (`cmd <name> --spawn`).
    bool LocalUserOnly = false;
    /// A diagnostics or test command: the palette leaves it out of its list and its recents until the typed text
    /// is the start of its dotted id ("debug."). Every other surface (CLI, MCP, Lua, scenarios, keybindings) is
    /// unaffected.
    bool DeveloperOnly = false;
    bool ResultIsAnswer = false; ///< asked for its result, so the palette shows that in a toast (#3109)
    bool EvaluatesLua = false;   ///< runs Lua code given in its arguments; see RefusesLuaOverMcp

    /// Back-compat names. e.g. "list_active_tickets" -> "tickets.list_active".
    std::vector<std::string> Aliases;

    /// Handler takes ctx by const reference: no built-in command mutates ctx, and the
    /// const signature lets handlers be declared `(const json&, const CommandContext&)`
    /// to satisfy cppcheck's constParameterReference rule without per-handler suppressions.
    std::function<CommandResult(const nlohmann::json&, const CommandContext&)> Handler;

    /// Build a JSON Schema object suitable for MCP `inputSchema`.
    nlohmann::json BuildJsonSchema() const;

    /// Build a human-readable help block. Format documented in COMMAND_SYSTEM_PLAN.md.
    std::string BuildHelpText() const;
};

/// Human display label for `cmdId` when no registered Title exists: strips a
/// "view.toggle." prefix and title-cases the remaining dotted/dashed slug
/// ("view.toggle.log" -> "Log", "tickets.search_active" -> "Tickets Search Active").
/// UI surfaces must never render a raw dotted command id (Command::Title contract).
std::string TitleCasedSlugFromCommandId(const std::string& cmdId);

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_COMMANDS_COMMAND_H
