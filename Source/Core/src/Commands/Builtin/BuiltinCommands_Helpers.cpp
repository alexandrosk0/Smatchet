// Shared helpers for the per-category Builtin TUs. Declarations in
// BuiltinCommands_Internal.h. No registration logic here.

#include "BuiltinCommands_Internal.h"

#include "Commands/IAppThreading.h"
#include "Commands/ParamBoundsPure.h"
#include "Commands/SerialWorkLane.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"
#include "Ui/SmatchetToast.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace smatchet {
namespace cmd {
namespace builtin_detail {

nlohmann::json PaginateString(const std::vector<std::string>& items, int limit, int offset) {
    if (limit <= 0)
        limit = 50;
    if (limit > 500)
        limit = 500;
    if (offset < 0)
        offset = 0;
    const int total = static_cast<int>(items.size());
    nlohmann::json arr = nlohmann::json::array();
    for (int i = offset; i < total && static_cast<int>(arr.size()) < limit; ++i) {
        arr.push_back(items[i]);
    }
    nlohmann::json out;
    out["items"] = std::move(arr);
    out["total"] = total;
    out["limit"] = limit;
    out["offset"] = offset;
    out["hasMore"] = (offset + static_cast<int>(out["items"].size())) < total;
    return out;
}

nlohmann::json PaginateJsonArray(const nlohmann::json& items, int limit, int offset) {
    if (limit <= 0)
        limit = 50;
    if (limit > 500)
        limit = 500;
    if (offset < 0)
        offset = 0;
    const int total = static_cast<int>(items.size());
    nlohmann::json arr = nlohmann::json::array();
    for (int i = offset; i < total && static_cast<int>(arr.size()) < limit; ++i) {
        arr.push_back(items[i]);
    }
    nlohmann::json out;
    out["items"] = std::move(arr);
    out["total"] = total;
    out["limit"] = limit;
    out["offset"] = offset;
    out["hasMore"] = (offset + static_cast<int>(out["items"].size())) < total;
    return out;
}

// Forwards to the shared Core helper (gate-blind-spot-sweep Slice 2). The NAME stays: it is
// declared in BuiltinCommands_Internal.h and pulled in by BuiltinCommands_{Debug,Tickets}.cpp
// via `using builtin_detail::ToLowerAscii;`.
//
// Behaviour note — this body was the odd one out: an explicit `'A'..'Z'` branch rather than
// std::tolower. The two agree exactly under the "C" locale, which is the only locale this
// process ever has (nothing in the tree calls std::setlocale), so the substitution is
// behaviour-identical for every input. Should that ever change, this forwarder is the single
// place to reinstate the locale-independent branch.
std::string ToLowerAscii(std::string s) { return ToLowerAsciiCopy(std::move(s)); }

std::string CategoryFromName(const std::string& name) {
    const auto dot = name.find('.');
    return (dot == std::string::npos) ? name : name.substr(0, dot);
}

// Light-touch redaction for `config.path` env dump — token-bearing names lose
// their value. Add to this list as new secrets are introduced.
bool IsSensitiveEnvName(const std::string& name) {
    const std::string n = ToLowerAscii(name);
    return n.find("token") != std::string::npos || n.find("secret") != std::string::npos ||
           n.find("password") != std::string::npos || n.find("api_key") != std::string::npos;
}

// Iterate known SMATCHET_* env vars (stable contract from the plan's
// "Environment contract" table). Returns observed names + redacted values.
nlohmann::json ObservedSmatchetEnv() {
    static const char* const kEnvNames[] = {
        "SMATCHET_MCP_PORT",
        "SMATCHET_MCP_HOST",
        "SMATCHET_MCP_ALLOW_REMOTE",
        "SMATCHET_USER_DATA",
        "SMATCHET_LOG_LEVEL",
        "SMATCHET_NO_COLOR",
        "NO_COLOR",
        "SMATCHET_DEFAULT_FORMAT",
        "SMATCHET_TRACKER_TOKEN",    // → cfg.ApiToken (Jira) or cfg.PlaneApiKey (Plane)
        "SMATCHET_TRACKER_BASE_URL", // → cfg.Domain (Jira) or cfg.PlaneUrl (Plane)
        "SMATCHET_BACKEND_TYPE",
        "SMATCHET_TRACKER_TYPE",
        "SMATCHET_DB_PATH",
        "SMATCHET_SPAWN_TIMEOUT_MS",
    };
    nlohmann::json out = nlohmann::json::array();
    for (const char* n : kEnvNames) {
        const char* v = std::getenv(n);
        if (!v || !*v)
            continue;
        nlohmann::json one;
        one["name"] = n;
        one["value"] = IsSensitiveEnvName(n) ? std::string("***") : std::string(v);
        out.push_back(std::move(one));
    }
    return out;
}

// See BuiltinCommands_Internal.h for why every non-zero component is emitted (#2054).
std::string FormatWorklogTimeSpent(int seconds) {
    if (seconds <= 0) {
        return std::string("0s");
    }
    const int h = seconds / 3600;
    const int m = (seconds % 3600) / 60;
    const int s = seconds % 60;
    std::string out;
    char part[24] = {};
    if (h > 0) {
        std::snprintf(part, sizeof(part), "%dh", h);
        out += part;
    }
    if (m > 0) {
        if (!out.empty())
            out += ' ';
        std::snprintf(part, sizeof(part), "%dm", m);
        out += part;
    }
    if (s > 0) {
        if (!out.empty())
            out += ' ';
        std::snprintf(part, sizeof(part), "%ds", s);
        out += part;
    }
    return out;
}

Command MakeCommand(std::string name, std::string summary,
                    std::function<CommandResult(const nlohmann::json&, const CommandContext&)> handler) {
    Command c;
    c.Name = std::move(name);
    c.Category = CategoryFromName(c.Name);
    c.Summary = std::move(summary);
    c.Handler = std::move(handler);
    return c;
}

bool LeavesUiThread(const CommandContext& ctx) {
    return ctx.Threading != nullptr && ctx.Threading->IsOnUiThread() && ctx.Threading->HasFrameLoop();
}

OutcomeToast ReadOutcomeToast(const std::string& title, const nlohmann::json& data, const std::string& message) {
    if (data.value("ok", true)) {
        return {title, message, ToastType::Success};
    }
    return {title,
            SmatchetLocalization::Format("cmdpalette.run_failed", "Could not run: %s",
                                         data.value("error", std::string()).c_str()),
            ToastType::Error};
}

namespace {

OutcomeToast ToastForResult(const BlockingCommand& command, const CommandResult& result) {
    if (!result.Ok) {
        std::string why = command.Name + ": " + result.Error.Message;
        if (!result.Error.Hint.empty()) {
            why += " " + result.Error.Hint;
        }
        return {command.Title, SmatchetLocalization::Format("cmdpalette.run_failed", "Could not run: %s", why.c_str()),
                ToastType::Error};
    }
    if (command.Describe) {
        return command.Describe(result.Data ? *result.Data : nlohmann::json::object());
    }
    return {command.Title, SmatchetLocalization::Format("cmdpalette.run_done", "Done: %s", command.Name.c_str()),
            ToastType::Success};
}

// Worker. Nothing escapes: a throw would only reach the task firewall's log, and the user would wait for a toast that
// never comes.
void RunAndReport(const BlockingCommand& command, IMainThreadPoster& poster) {
    CommandResult result;
    try {
        result = command.Work();
    } catch (const std::exception& ex) {
        result = CommandResult::Failure(ErrorCode::HandlerError, ex.what());
    } catch (...) { // catch-all-ok: reported to the user as a failed command
        result = CommandResult::Failure(ErrorCode::HandlerError, "unknown error");
    }
    if (!result.Ok) {
        LOG_WARN("%s: the background run failed: %s", command.Name.c_str(), result.Error.Message.c_str());
    }
    OutcomeToast toast{command.Title, result.Ok ? std::string() : result.Error.Message,
                       result.Ok ? ToastType::Info : ToastType::Error};
    try {
        toast = ToastForResult(command, result);
    } catch (const std::exception& ex) {
        LOG_WARN("%s: its outcome could not be described: %s", command.Name.c_str(), ex.what());
    }
    // A completion post, so a droppable-task overflow cannot lose the outcome. The toast manager is UI-thread state.
    poster.PostCompletionToMainThread(
        [toast]() { SmatchetToastManager::Instance().Push(toast.Title, toast.Message, toast.Type, 6000); });
}

} // namespace

CommandResult RunOffUiThread(const CommandContext& ctx, BlockingCommand command) {
    if (!LeavesUiThread(ctx)) {
        return command.Work();
    }
    nlohmann::json started = command.Started;
    started["started"] = true;
    const std::string name = command.Name;
    IAppThreading* const threading = ctx.Threading;
    const std::shared_ptr<SerialWorkLane> lane = command.Lane ? command.Lane : std::make_shared<SerialWorkLane>();
    SerialWorkLane::Job job;
    job.OnUnrun = command.OnUnrun;
    const auto shared = std::make_shared<const BlockingCommand>(std::move(command));
    job.Run = [threading, shared]() { RunAndReport(*shared, *threading); };
    std::string why;
    try {
        lane->Submit(*threading, std::move(job));
        return CommandResult::Success(std::move(started));
    } catch (const std::exception& ex) {
        why = ex.what();
    } catch (...) { // catch-all-ok: returned as the command's failure below
        why = "unknown error";
    }
    // Nothing ran and the user is told so here: the write is not the shutdown's to queue.
    return CommandResult::Failure(ErrorCode::HandlerError, name + " could not start: " + why);
}

ParamSpec PInt(std::string name, std::string desc, long long defaultVal) {
    ParamSpec p;
    p.Name = std::move(name);
    p.Description = std::move(desc);
    p.Type = ParamType::Int;
    p.Default = std::make_shared<nlohmann::json>(defaultVal);
    return BoundedToInt(std::move(p));
}

ParamSpec PString(std::string name, std::string desc, bool required) {
    ParamSpec p;
    p.Name = std::move(name);
    p.Description = std::move(desc);
    p.Type = ParamType::String;
    p.Required = required;
    return p;
}

namespace {

// UI thread. A busy config lock means another command's file write: try again in the next frame, so that the frame
// never waits for a disk. The pending entry keeps UI saves right until then.
void ApplyLiveKeyWrite(const LiveConfig& live, const ConfigManager::KeyWrite& write) {
    // An unloaded copy still holds the defaults; its first load reads the file.
    const ConfigManager::KeyApply result = ConfigManager::ApplyKeyWrite(write, live.Loaded ? &live.Config : nullptr);
    if (result == ConfigManager::KeyApply::Busy) {
        live.Poster.PostCompletionToMainThread([live, write]() { ApplyLiveKeyWrite(live, write); });
    } else if (result == ConfigManager::KeyApply::Applied && live.Loaded && live.OnKeyApplied) {
        live.OnKeyApplied(write.JsonKey);
    }
}

} // namespace

bool WriteLiveConfigKey(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value) {
    ConfigManager::KeyWrite write;
    if (!ConfigManager::SetConfigKey(jsonKey, value, ConfigManager::KeyEffect::Live, &write)) {
        return false;
    }
    if (live.Poster.IsOnUiThread()) {
        ApplyLiveKeyWrite(live, write);
    } else {
        live.Poster.PostCompletionToMainThread([live, write]() { ApplyLiveKeyWrite(live, write); });
    }
    return true;
}

} // namespace builtin_detail
} // namespace cmd
} // namespace smatchet
