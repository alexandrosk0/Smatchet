// config.* — read/write/reload the persisted Smatchet config.

#include "BuiltinCommands_Internal.h"

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IMainThreadPoster.h"
#include "Commands/TicketsMonitorCommandPure.h"

#include "ConfigManager.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "VsyncControl.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "Json/BoundedJsonParse.h"
#include <cstdint>

namespace smatchet {
namespace cmd {

using builtin_detail::BlockingCommand;
using builtin_detail::LiveConfig;
using builtin_detail::MakeCommand;
using builtin_detail::ObservedSmatchetEnv;
using builtin_detail::PString;
using builtin_detail::ReadOutcomeToast;
using builtin_detail::RunOffUiThread;
using builtin_detail::WriteLiveConfigKey;

namespace {

void RegisterConfigPathCommand(CommandRegistry& reg) {
    {
        Command c = MakeCommand("config.path", "Paths + observed SMATCHET_* env vars (tokens redacted).",
                                [](const nlohmann::json&, const CommandContext&) {
                                    nlohmann::json out;
                                    out["userData"] = ConfigManager::GetUserDataDirectory();
                                    out["runtimeAssets"] = ConfigManager::GetRuntimeAssetDirectory();
                                    out["imGuiSettings"] = ConfigManager::GetImGuiSettingsPath();
                                    nlohmann::json envObj;
                                    envObj["observed"] = ObservedSmatchetEnv();
                                    out["env"] = std::move(envObj);
                                    return CommandResult::Success(std::move(out));
                                });
        reg.Register(std::move(c));
    }
}

// config.set — bidirectional key table: cmd key name maps to JSON file key name.
// Precedence contract: env vars beat the JSON file. config.set writes to the JSON
// file, so it is overridden by SMATCHET_* env vars if both are set simultaneously.
// Keys marked KeyEffect::Restart wait for the next start. The running app keeps their old value
// everywhere: it would otherwise act on half the change, e.g. send an edit of a ticket shown from the
// old site to the new one, or show an MCP port the server does not listen on.
// KeyEffect::Live keys also change the UI's live config, so the running app uses them at once.
// KeyEffect::FileOnly is jqlQuery: in a running UI the active view sets the query.
// Credentials (ApiToken, PlaneApiKey, McpAuthToken) are NOT in this table — use
// SMATCHET_TRACKER_TOKEN / SMATCHET_MCP_AUTH_TOKEN env vars for secrets.
struct CfgKey {
    const char* cmd;
    const char* json;
    const char* hint;
    ConfigManager::KeyEffect effect;
};

const CfgKey* ConfigSetKeyTable() {
    constexpr ConfigManager::KeyEffect kLive = ConfigManager::KeyEffect::Live;
    constexpr ConfigManager::KeyEffect kFileOnly = ConfigManager::KeyEffect::FileOnly;
    constexpr ConfigManager::KeyEffect kRestart = ConfigManager::KeyEffect::Restart;
    static const char* const kSiteHint = "restart required to reconnect; a stored token is not sent to a changed site "
                                         "until it is entered again; from the command line requires --yes; "
                                         "not settable from MCP or Lua";
    static const CfgKey kKeys[] = {
        {"readOnlyMode", "read_only_mode",
         "from the command line requires --yes, like app.set_readonly; MCP and Lua can turn it on, never off", kLive},
        {"logMinLevel", "log_min_level", "from CLI, MCP or Lua requires --yes", kLive},
        {"logTrackerHttpBodies", "log_tracker_http_bodies",
         "from the command line requires --yes; MCP and Lua can turn it off, never on", kLive},
        {"showPerformance", "show_performance_window", "", kLive},
        {"showLogWindow", "show_log_window", "", kLive},
        {"enableFieldOverflowTooltips", "field_overflow_tooltips", "", kLive},
        {"vsync", "vsync_enabled", "applies immediately", kLive},
        {"singleClickToEditGridCells", "single_click_to_edit_grid_cells", "", kLive},
        {"bareDurationIsHours", "bare_duration_is_hours", "", kLive},
        {"loadParentIssues", "load_parent_issues", "takes effect on next sync", kLive},
        {"defaultLongTextEditorPreview", "default_long_text_editor_preview", "", kLive},
        {"jqlQuery", "jql", "a running window syncs its active view's query instead", kFileOnly},
        // The five connection keys decide where the saved credentials go: not settable from MCP or Lua.
        {"domain", "domain", kSiteHint, kRestart},
        {"email", "email", "restart required to reconnect; not settable from MCP or Lua", kRestart},
        // projectKey / planeProjectId writable keys no longer exist. Project is now
        // per-operation. Pass it on ticket.create (required) or pick via the in-app picker.
        {"trackerType", "tracker_type",
         "restart required; from the command line requires --yes; not settable from MCP or Lua", kRestart},
        {"planeUrl", "plane_url", kSiteHint, kRestart},
        {"planeWorkspaceSlug", "plane_workspace_slug", "restart required to reconnect; not settable from MCP or Lua",
         kRestart},
        // User Info window keys — previously UI-only-settable; this closes the
        // CLI/MCP/Lua parity gap. String + int fields read back through ConfigManager's
        // kStringFields / kIntFields tables; values take effect on the next config load / sync.
        {"gitCommitRepos", "git_commit_repos", "comma-separated owner/repo list; next sync", kLive},
        {"productionGroupKeyword", "production_group_keyword", "next sync", kLive},
        {"userActivityDayWindow", "user_activity_day_window", "integer; next sync", kLive},
        {"maxUserChanges", "max_user_changes", "integer; next sync", kLive},
        {"vcsFeedLayout", "vcs_feed_layout", "unified|separate; applies immediately", kLive},
        {"mcpEnabled", "mcp_enabled", "restart required; MCP and Lua can turn it off, never on", kRestart},
        {"mcpPort", "mcp_port", "restart required; not settable from MCP or Lua", kRestart},
        {"mcpAllowRemote", "mcp_allow_remote",
         "restart required; turning it on requires --yes from the command line and is refused from MCP and Lua",
         kRestart},
        {"mcpAllowLuaExecution", "mcp_allow_lua_execution",
         "restart required; turning it on requires --yes from the command line and is refused from MCP and Lua",
         kRestart},
        // Ticket-change monitor (docs/plans/ticket-change-monitor.md). The enabled flag
        // is also flippable via the ergonomic `tickets.monitor on|off`; the interval is set
        // here. Both take effect on the next monitor tick (no restart).
        {"ticketChangeMonitorEnabled", "ticket_change_monitor_enabled", "applies on next poll", kLive},
        {"ticketChangeMonitorIntervalSec", "ticket_change_monitor_interval_sec",
         "integer 30..3600; clamped on load; applies on next poll", kLive},
        // Delta reload (docs/plans/active/delta-sync.md): the kill switch and the row-age bound.
        {"deltaSyncEnabled", "delta_sync_enabled", "applies on next sync", kLive},
        {"deltaSyncMaxRowAgeSec", "delta_sync_max_row_age_sec",
         "integer 300..604800; clamped on load; applies on next sync", kLive},
        // Lookup lifetimes (docs/plans/active/delta-sync.md § Phase 7).
        {"fieldCatalogRefreshTtlSec", "field_catalog_refresh_ttl_sec",
         "integer 300..2592000; clamped on load; applies on next start", kRestart},
        {"lookupCacheTtlSec", "lookup_cache_ttl_sec",
         "integer 0 (off, default) or 60..2592000; clamped on load; applies on next load", kLive},
        {nullptr, nullptr, nullptr, kLive},
    };
    return kKeys;
}

void RegisterConfigGetCommand(CommandRegistry& reg) {
    {
        Command c = MakeCommand("config.get", "Get one or all keys from the loaded config.",
                                [](const nlohmann::json& args, const CommandContext&) {
                                    // What config.set wrote, also for a key that waits for a restart.
                                    const TrackerConfig cfg = ConfigManager::LoadSaved();
                                    const std::string key = args.value("key", std::string());
                                    nlohmann::json all;
                                    for (const CfgKey* k = ConfigSetKeyTable(); k->cmd != nullptr; ++k) {
                                        all[k->cmd] = ConfigManager::ConfigKeyValue(k->json, cfg);
                                    }
                                    all["dbPath"] = cfg.DbPath;
                                    // Never expose token/password in output.
                                    if (!key.empty()) {
                                        if (all.contains(key)) {
                                            return CommandResult::Success({{key, all[key]}});
                                        }
                                        return CommandResult::Failure(
                                            ErrorCode::NotFound, "Config key '" + key + "' not found or not exposed.");
                                    }
                                    return CommandResult::Success(std::move(all));
                                });
        c.Params = {PString("key", "Config key name (omit for all safe keys).")};
        c.ResultIsAnswer = true;
        reg.Register(std::move(c));
    }
}

// A boolean setting takes a boolean (on/off/1/0 spellings accepted) and a string setting takes text: a value of
// another type written here would make every later load of the key fall back to its default. A string key keeps the
// text as typed (123, true), not the JSON the parse above made of it. Integer keys are checked by the caller.
CommandResult NormalizeNonIntegerValue(const CfgKey& found, const std::string& key, const std::string& rawVal,
                                       nlohmann::json& val) {
    if (ConfigManager::IsStringConfigKey(found.json)) {
        if (!val.is_string()) {
            val = rawVal;
        }
    } else if (ConfigManager::IsBoolConfigKey(found.json)) {
        if (val.is_string()) {
            const std::string& s = val.get_ref<const std::string&>();
            if (s == "on" || s == "true" || s == "1") {
                val = true;
            } else if (s == "off" || s == "false" || s == "0") {
                val = false;
            }
        } else if (val.is_number_integer() && (val.get<long long>() == 0 || val.get<long long>() == 1)) {
            val = val.get<long long>() == 1;
        }
        if (!val.is_boolean()) {
            return CommandResult::Failure(ErrorCode::ValidationError, "Value for '" + key + "' must be a boolean.",
                                          "Use: true, false, on, off, 1, 0");
        }
    }
    return CommandResult::Success(nlohmann::json::object());
}

// True for a value that widens what the MCP server exposes from the next start (the LAN bind, the run_lua tool).
// `val` is the normalized value: a real boolean for a boolean key.
bool WidensMcpExposure(const std::string& key, const nlohmann::json& val) {
    return (key == "mcpAllowRemote" || key == "mcpAllowLuaExecution") && val != nlohmann::json(false);
}

// Changes an MCP client or a Lua script may never make, whatever it passes as confirmation
// (IsRemoteControl): each one lets that caller widen what it can reach, so its own "yes" decides
// nothing. The person at the keyboard makes them in Preferences, the palette or the command line
// (`cmd config.set ... --spawn`).
//  - the connection keys: where, and as whom, the saved tracker credentials are sent from the next start.
//    A script that repoints `domain` receives the API token.
//  - turning the MCP server on, moving its port, binding it to the LAN, turning on run_lua.
//  - turning read-only mode off, which is the guard that keeps automation from changing tickets.
//  - turning on request/response body logging, which copies ticket content into a file.
// Turning any of these off, or back to the narrower setting, stays open to every caller.
// `val` is the normalized value: a real boolean for a boolean key.
bool IsLocalUserOnlyConfigChange(const std::string& key, const nlohmann::json& val) {
    static const char* const kConnectionKeys[] = {"domain", "email", "trackerType", "planeUrl", "planeWorkspaceSlug"};
    for (const char* connectionKey : kConnectionKeys) {
        if (key == connectionKey) {
            return true;
        }
    }
    if (key == "mcpPort") {
        return true;
    }
    const bool turnsOn = val != nlohmann::json(false);
    if (key == "mcpEnabled" || key == "logTrackerHttpBodies" || WidensMcpExposure(key, val)) {
        return turnsOn;
    }
    return key == "readOnlyMode" && !turnsOn;
}

CommandResult RefuseLocalUserOnlyChange(const std::string& key, const nlohmann::json& val, const CommandContext& ctx) {
    if (!IsRemoteControl(ctx) || !IsLocalUserOnlyConfigChange(key, val)) {
        return CommandResult::Success(nlohmann::json::object());
    }
    LOG_WARN("config.set: refused '%s' from source=%s (a change only the local user makes)", key.c_str(),
             CommandSourceString(ctx.Source));
    return CommandResult::Failure(
        ErrorCode::Forbidden, "Setting '" + key + "' to this value can only be done by the person using this computer.",
        "Change it in Preferences, or from the command line with --spawn. It is not available to MCP "
        "clients (a command line attached to an open window included) or to Lua scripts, and no flag "
        "changes that.");
}

// True for a key that decides where the next start sends the tracker token. For trackerType that is the
// SMATCHET_TRACKER_TOKEN one, which goes to whichever tracker is selected.
bool RedirectsTrackerToken(const std::string& key) {
    return key == "domain" || key == "planeUrl" || key == "trackerType";
}

// Keys automation must confirm. The palette is the user at the keyboard. readOnlyMode is the read-only guard (as
// app.set_readonly); the log keys decide what the log records, request and response bodies included, and a script must
// not widen that unseen. Those apply to the open window at once. Turning on mcpAllowRemote or mcpAllowLuaExecution
// widens what the next start exposes (the LAN bind, the MCP run_lua tool), so an MCP client or a script must ask for it
// explicitly and the log records who did (#2801). The caller supplies the confirmation itself, as for every destructive
// command: this stops an unnoticed change, not a hostile caller, which is why the changes that widen what a caller can
// reach are refused outright for an MCP client or a script before this runs (RefuseLocalUserOnlyChange); what is left
// here is the command line. Turning either off only narrows it: no confirmation.
// The tracker's site and type decide where the next start sends the tracker token, so they are confirmed too.
// `val` is the normalized value: a real boolean for a boolean key.
CommandResult RequireConfirmFromAutomation(const std::string& key, const nlohmann::json& val,
                                           const CommandContext& ctx) {
    if (!IsAutomationSource(ctx.Source) || ctx.ConfirmedDestructive) {
        return CommandResult::Success(nlohmann::json::object());
    }
    if (key == "readOnlyMode") {
        return CommandResult::Failure(ErrorCode::ConfirmRequired,
                                      "Setting 'readOnlyMode' changes the open window's read-only guard and "
                                      "requires explicit confirmation.",
                                      "Re-run with --yes (or use app.set_readonly).");
    }
    if (key == "logMinLevel" || key == "logTrackerHttpBodies") {
        return CommandResult::Failure(ErrorCode::ConfirmRequired,
                                      "Setting '" + key +
                                          "' changes what the open window logs and requires explicit confirmation.",
                                      "Re-run with --yes.");
    }
    if (WidensMcpExposure(key, val)) {
        return CommandResult::Failure(
            ErrorCode::ConfirmRequired,
            "Turning on '" + key +
                "' widens what the MCP server exposes from the next start and requires explicit "
                "confirmation.",
            "Re-run with --yes.");
    }
    if (RedirectsTrackerToken(key)) {
        return CommandResult::Failure(
            ErrorCode::ConfirmRequired,
            "Setting '" + key +
                "' changes where the tracker token is sent from the next start and requires explicit confirmation.",
            "Re-run with --yes.");
    }
    return CommandResult::Success(nlohmann::json::object());
}

CommandResult RunConfigSet(const LiveConfig& live, const nlohmann::json& args, const CommandContext& ctx) {
    const CfgKey* kKeys = ConfigSetKeyTable();
    const std::string key = args.value("key", std::string());
    // Parse the string value as JSON first (handles true/false/integers).
    // Fall back to a plain JSON string so bare values like debug work.
    const std::string rawVal = args.value("value", std::string());
    // Bounded parse: a config value is untrusted (CLI/MCP/Lua); a deeply-nested string
    // must not stack-overflow the recursive parser. ParseBounded never throws — an
    // oversized/too-deep or non-JSON value falls back to a plain string.
    std::string parseErr;
    nlohmann::json val = json_safe::ParseBounded(rawVal, parseErr);
    if (!parseErr.empty()) {
        val = rawVal; // not valid (or too large/deep) JSON — treat as a plain string
    }
    const CfgKey* found = nullptr;
    for (int i = 0; kKeys[i].cmd; ++i) {
        if (key == kKeys[i].cmd) {
            found = &kKeys[i];
            break;
        }
    }
    if (!found) {
        std::string allowed;
        for (int i = 0; kKeys[i].cmd; ++i) {
            if (i)
                allowed += ", ";
            allowed += kKeys[i].cmd;
        }
        return CommandResult::Failure(ErrorCode::ValidationError,
                                      "Key '" + key + "' is not in the config.set allowlist.", "Allowed: " + allowed);
    }
    // vsync takes on/off/true/false/1/0 like every boolean key: NormalizeNonIntegerValue below turns them into a real
    // boolean, so the kBoolFields round-trip and the live hub (applied after the write) both see one.
    // An integer setting takes an integer: a string or fraction written here would make every later load of
    // that key fall back to its default (and, before the load was guarded, abort the fields after it).
    if (ConfigManager::IsIntConfigKey(found->json)) {
        // The same rule the load applies: an integral float such as 60.0 is accepted (stored as the integer 60),
        // a fraction such as 3.5 or an out-of-range value is refused.
        int intValue = 0;
        if (!ConfigManager::JsonToInt(val, intValue)) {
            return CommandResult::Failure(ErrorCode::ValidationError, "Value for '" + key + "' must be an integer.",
                                          found->hint && found->hint[0] ? std::string(found->hint)
                                                                        : std::string("Use a whole number."));
        }
        val = intValue;
    }
    const CommandResult typed = NormalizeNonIntegerValue(*found, key, rawVal, val);
    if (!typed.Ok) {
        return typed;
    }
    // Before the dry-run answer: a preview must not promise a change this caller can never make.
    const CommandResult allowedHere = RefuseLocalUserOnlyChange(key, val, ctx);
    if (!allowedHere.Ok) {
        return allowedHere;
    }
    if (ctx.DryRun) {
        return CommandResult::Success({{"wouldDo", {{"cmdKey", key}, {"jsonKey", found->json}, {"value", val}}}});
    }
    const CommandResult confirmed = RequireConfirmFromAutomation(key, val, ctx);
    if (!confirmed.Ok) {
        return confirmed;
    }
    const bool written = found->effect == ConfigManager::KeyEffect::Live
                             ? WriteLiveConfigKey(live, found->json, val)
                             : ConfigManager::SetConfigKey(found->json, val, found->effect);
    // Live apply: a running instance flips its swapchain on the next frame —
    // the file write above covers the next launch. Applied even when the write failed, as before #2641:
    // the failure below is about persistence only.
    if (key == "vsync") {
        smatchet::vsync::SetEnabled(val.get<bool>());
        LOG_DEBUG("config.set vsync — live hub set to %s", val.get<bool>() ? "enabled" : "disabled");
    }
    if (!written) {
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      key == "vsync"
                                          ? "config.set: applied live, but the settings file could not be "
                                            "written (see the log)"
                                          : "config.set: the settings file could not be written (see the log)");
    }
    if (WidensMcpExposure(key, val)) {
        LOG_WARN("config.set: '%s' turned on for the next start (source=%s)", found->cmd,
                 CommandSourceString(ctx.Source));
    }
    if (RedirectsTrackerToken(key)) {
        LOG_WARN("config.set: '%s' changed for the next start (source=%s)", found->cmd,
                 CommandSourceString(ctx.Source));
    }
    if (found->effect == ConfigManager::KeyEffect::Restart) {
        LOG_INFO("config.set: '%s' is saved and takes effect at the next start", found->cmd);
    }
    nlohmann::json out;
    out["key"] = key;
    out["jsonKey"] = found->json;
    out["value"] = val;
    out["written"] = true;
    if (found->hint && found->hint[0]) {
        out["hint"] = std::string(found->hint);
    }
    return CommandResult::Success(std::move(out));
}

// What a reload may give the running window, seen by the caller who asked for it.
struct ReloadCaller {
    CommandContext Context;

    // The same rules as config.set: a reload must not make effective what the caller may not set.
    CommandResult Check(const CfgKey& key, const nlohmann::json& value) const {
        const CommandResult allowed = RefuseLocalUserOnlyChange(key.cmd, value, Context);
        return allowed.Ok ? RequireConfirmFromAutomation(key.cmd, value, Context) : allowed;
    }
};

const CfgKey* FindKeyByJson(const std::string& jsonKey) {
    for (const CfgKey* k = ConfigSetKeyTable(); k->cmd != nullptr; ++k) {
        if (jsonKey == k->json) {
            return k;
        }
    }
    return nullptr;
}

using SharedReload = std::shared_ptr<const ConfigManager::FileReload>;

// UI thread. Gives the live config the file's values; see ConfigManager::ApplyReload.
void ApplyReloadToLiveConfig(const LiveConfig& live, const SharedReload& reload, const ReloadCaller& caller) {
    if (!live.Loaded) {
        return; // its first load reads the file
    }
    std::vector<std::string> keys;
    for (const CfgKey* k = ConfigSetKeyTable(); k->cmd != nullptr; ++k) {
        if (k->effect == ConfigManager::KeyEffect::Live) {
            keys.push_back(k->json);
        }
    }
    const auto isAllowed = [&caller](const std::string& jsonKey, const nlohmann::json& value) {
        const CfgKey* key = FindKeyByJson(jsonKey);
        return key != nullptr && caller.Check(*key, value).Ok;
    };
    std::vector<std::string> applied;
    const ConfigManager::KeyApply result = ConfigManager::ApplyReload(*reload, keys, isAllowed, live.Config, applied);
    if (result == ConfigManager::KeyApply::Busy) {
        live.Poster.PostCompletionToMainThread(
            [live, reload, caller]() { ApplyReloadToLiveConfig(live, reload, caller); });
        return;
    }
    for (const std::string& jsonKey : applied) {
        LOG_INFO("config.reload: '%s' taken from the settings file", jsonKey.c_str());
        if (jsonKey == "vsync_enabled") {
            smatchet::vsync::SetEnabled(live.Config.VsyncEnabled);
        }
        if (live.OnKeyApplied) {
            live.OnKeyApplied(jsonKey);
        }
    }
}

std::string JoinNames(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) {
        out += (out.empty() ? "" : ", ") + name;
    }
    return out;
}

// What changed in the file, by what a reload can do with it.
struct ReloadPlan {
    std::vector<std::string> Live;       // the running application takes them
    std::vector<std::string> LiveJson;   // the same in the file's names
    std::vector<std::string> Restart;    // where and as whom it talks to a tracker, and the like: none is applied
    std::vector<std::string> NotApplied; // they keep their running value
};

CommandResult PlanReload(const ConfigManager::FileReload& reload, const ReloadCaller& caller, ReloadPlan& plan) {
    CommandResult refused = CommandResult::Success(nlohmann::json::object());
    for (const std::string& jsonKey : reload.Changed) {
        const CfgKey* key = FindKeyByJson(jsonKey);
        if (ConfigManager::IsConnectionKey(jsonKey) ||
            (key != nullptr && key->effect == ConfigManager::KeyEffect::Restart)) {
            plan.Restart.push_back(key != nullptr ? key->cmd : jsonKey);
        } else if (key == nullptr || key->effect == ConfigManager::KeyEffect::FileOnly) {
            plan.NotApplied.push_back(key != nullptr ? key->cmd : jsonKey);
        } else {
            plan.Live.push_back(key->cmd);
            plan.LiveJson.push_back(jsonKey);
            const CommandResult allowed = caller.Check(*key, ConfigManager::ConfigKeyValue(jsonKey, reload.Image));
            if (!allowed.Ok && refused.Ok) {
                refused = allowed;
            }
        }
    }
    if (!plan.Restart.empty()) {
        // `Load` would give tracker calls the new site while the window still shows the old one.
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      "config.reload: nothing was applied. These changed settings need a restart: " +
                                          JoinNames(plan.Restart) + ".",
                                      "Restart Smatchet to use the edited file.");
    }
    return refused;
}

// Any thread but one that draws: it reads the file and may wait for a save in progress.
CommandResult ReloadConfigFile(const LiveConfig& live, const ReloadCaller& caller) {
    constexpr int kMaxReads = 5;
    for (int i = 0; i < kMaxReads; ++i) {
        const auto reload = std::make_shared<ConfigManager::FileReload>();
        if (!ConfigManager::ReadForReload(*reload)) {
            return CommandResult::Failure(ErrorCode::HandlerError,
                                          "config.reload: nothing was applied. The settings file is missing or is not "
                                          "valid JSON (see the log).");
        }
        ReloadPlan plan;
        const CommandResult planned = PlanReload(*reload, caller, plan);
        if (!planned.Ok) {
            return planned;
        }
        if (!ConfigManager::PublishReload(*reload, plan.LiveJson)) {
            continue; // settings were saved meanwhile
        }
        if (live.Poster.IsOnUiThread()) {
            ApplyReloadToLiveConfig(live, reload, caller);
        } else {
            live.Poster.PostCompletionToMainThread(
                [live, reload, caller]() { ApplyReloadToLiveConfig(live, reload, caller); });
        }
        nlohmann::json out;
        out["triggered"] = true;
        out["changed"] = plan.Live;
        if (!plan.NotApplied.empty()) {
            out["notApplied"] = plan.NotApplied;
        }
        return CommandResult::Success(std::move(out));
    }
    return CommandResult::Failure(ErrorCode::HandlerError,
                                  "config.reload: nothing was applied. The settings are being saved; try again.");
}

CommandResult RunConfigReload(const LiveConfig& live, const CommandContext& ctx) {
    const ReloadCaller caller{ctx};
    BlockingCommand command;
    command.Name = "config.reload";
    command.Title = SmatchetLocalization::T("toast.settings", "Settings");
    command.Work = [live, caller]() { return ReloadConfigFile(live, caller); };
    command.Describe = [title = command.Title](const nlohmann::json& data) {
        const auto waiting = data.find("notApplied");
        const std::string message =
            waiting == data.end()
                ? SmatchetLocalization::Format("cmdpalette.run_done", "Done: %s", "config.reload")
                : SmatchetLocalization::Format("cmdpalette.reload_waiting", "Restart Smatchet to use the changed: %s",
                                               JoinNames(waiting->get<std::vector<std::string>>()).c_str());
        return ReadOutcomeToast(title, data, message);
    };
    return RunOffUiThread(ctx, std::move(command));
}

void RegisterConfigReloadCommand(CommandRegistry& reg, const LiveConfig& live) {
    Command c =
        MakeCommand("config.reload", "Reload config from disk (picks up manual edits to smatchet_config.json).",
                    [live](const nlohmann::json&, const CommandContext& ctx) { return RunConfigReload(live, ctx); });
    reg.Register(std::move(c));
}

void RegisterConfigSetCommand(CommandRegistry& reg, const LiveConfig& live) {
    {
        Command c = MakeCommand(
            "config.set", "Persist one config key to smatchet_config.json (allowlisted; env vars override).",
            [live](const nlohmann::json& args, const CommandContext& ctx) { return RunConfigSet(live, args, ctx); });
        c.Destructive = false; // Config edits are easily undone; --yes would be friction.
        c.Idempotent = false;
        c.DryRunSupported = true;
        c.Description = "cmd-key → JSON-key mapping is bidirectional with config.get. "
                        "Credentials (token, apiKey) are not settable via this command; "
                        "use SMATCHET_TRACKER_TOKEN env var instead.";
        c.Params = {
            PString("key", "Config key name (camelCase, from config.get).", true),
            // String type: bare values like `debug` and `true` both work.
            // The handler parses JSON (for bools/ints) then falls back to treating
            // the input as a plain string so users don't need to escape quotes.
            PString("value",
                    "New value — plain string, bool (true/false), or integer. readOnlyMode, logMinLevel and "
                    "logTrackerHttpBodies need confirmation (--yes / __confirm). An MCP client or a Lua script can "
                    "never change domain, email, trackerType, planeUrl, planeWorkspaceSlug or mcpPort, turn on "
                    "mcpEnabled, mcpAllowRemote, mcpAllowLuaExecution or logTrackerHttpBodies, or turn off "
                    "readOnlyMode; from the command line domain, planeUrl, trackerType and turning on mcpAllowRemote "
                    "or mcpAllowLuaExecution need --yes.",
                    true),
        };
        reg.Register(std::move(c));
    }
}

// tickets.monitor on|off|status — ergonomic toggle/read for the ticket-change monitor pref
// (ticket-change-monitor plan, S1c). The on and off verbs persist the enabled flag, while
// status (or no action) reports the current enabled flag plus the poll interval. The verb is
// resolved by the pure DecideTicketsMonitor; the write is the same as config.set's.
CommandResult RunTicketsMonitor(const LiveConfig& live, const nlohmann::json& args, const CommandContext& ctx) {
    const std::string action = args.value("action", std::string());
    const TicketsMonitorDecision decision = DecideTicketsMonitor(action);
    if (decision.Action == TicketsMonitorAction::Invalid) {
        return CommandResult::Failure(ErrorCode::ValidationError, decision.Error);
    }

    const TrackerConfig cfg = ConfigManager::Load();
    const bool currentEnabled = cfg.TicketChangeMonitorEnabled;
    const int intervalSec = cfg.TicketChangeMonitorIntervalSec;

    if (!decision.WriteEnabled) {
        // status / no-arg — read-only projection.
        nlohmann::json out;
        out["action"] = "status";
        out["enabled"] = currentEnabled;
        out["intervalSec"] = intervalSec;
        return CommandResult::Success(std::move(out));
    }

    if (ctx.DryRun) {
        return CommandResult::Success(
            {{"wouldDo", {{"key", "ticket_change_monitor_enabled"}, {"value", decision.EnabledValue}}}});
    }

    if (!WriteLiveConfigKey(live, "ticket_change_monitor_enabled", decision.EnabledValue)) {
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      "tickets.monitor: the settings file could not be written (see the log)");
    }
    LOG_DEBUG("tickets.monitor — change monitor %s", decision.EnabledValue ? "enabled" : "disabled");

    nlohmann::json out;
    out["action"] = decision.EnabledValue ? "on" : "off";
    out["enabled"] = decision.EnabledValue;
    out["intervalSec"] = intervalSec;
    out["written"] = true;
    return CommandResult::Success(std::move(out));
}

void RegisterTicketsMonitorCommand(CommandRegistry& reg, const LiveConfig& live) {
    {
        Command c = MakeCommand("tickets.monitor",
                                "Toggle or query the ticket-change monitor (on|off|status). Persists the enabled pref.",
                                [live](const nlohmann::json& args, const CommandContext& ctx) {
                                    return RunTicketsMonitor(live, args, ctx);
                                });
        c.Destructive = false;
        c.Idempotent = false;
        c.DryRunSupported = true;
        c.Params = {PString("action", "on, off, or status (default: status).")};
        reg.Register(std::move(c));
    }
}

} // namespace

void RegisterConfigCommands(CommandRegistry& reg, const LiveConfig& live) {
    RegisterConfigPathCommand(reg);
    RegisterConfigGetCommand(reg);
    RegisterConfigReloadCommand(reg, live);
    RegisterConfigSetCommand(reg, live);
    RegisterTicketsMonitorCommand(reg, live);
}

} // namespace cmd
} // namespace smatchet
