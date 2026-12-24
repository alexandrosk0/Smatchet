// Shared helpers for the per-category Builtin TUs. Declarations in
// BuiltinCommands_Internal.h. No registration logic here.

#include "BuiltinCommands_Internal.h"

#include "Commands/IMainThreadPoster.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Logger.h"
#include "StringUtil.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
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

ParamSpec PInt(std::string name, std::string desc, long long defaultVal) {
    ParamSpec p;
    p.Name = std::move(name);
    p.Description = std::move(desc);
    p.Type = ParamType::Int;
    p.Default = std::make_shared<nlohmann::json>(defaultVal);
    return p;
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

// The part of a key write that needs the disk, on any thread. False when the file could not be written.
bool WriteKeyNow(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value,
                 ConfigManager::KeyEffect effect, const std::uint64_t* choiceMark = nullptr) {
    if (effect != ConfigManager::KeyEffect::Live) {
        return ConfigManager::SetConfigKey(jsonKey, value, effect, nullptr, choiceMark);
    }
    ConfigManager::KeyWrite write;
    if (!ConfigManager::SetConfigKey(jsonKey, value, effect, &write, choiceMark)) {
        return false;
    }
    if (live.Poster.IsOnUiThread()) {
        ApplyLiveKeyWrite(live, write);
    } else {
        live.Poster.PostCompletionToMainThread([live, write]() { ApplyLiveKeyWrite(live, write); });
    }
    return true;
}

KeyWriteResult WriteKey(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value,
                        ConfigManager::KeyEffect effect) {
    // Without a frame loop there is no frame to hold up, and the process exits right after the command.
    if (!live.Poster.IsOnUiThread() || !live.Poster.HasFrameLoop() || !config_save::IsRunning()) {
        return WriteKeyNow(live, jsonKey, value, effect) ? KeyWriteResult::Written : KeyWriteResult::Failed;
    }
    if (effect == ConfigManager::KeyEffect::Live && live.Loaded) {
        // As if the user had set it in Preferences, so it takes its place among their own changes: a later one wins,
        // and a save that fails is retried and reported like any other.
        ConfigManager::SetLiveConfigKey(jsonKey, value, live.Config);
        ConfigManager::ChooseConfigKeys(live.Config, {jsonKey});
        if (jsonKey == "read_only_mode") {
            ConfigManager::PublishReadOnlyMode(live.Config.ReadOnlyMode); // the write guards read the saved value
        }
        if (live.OnKeyApplied) {
            live.OnKeyApplied(jsonKey);
        }
        config_save::EnqueueTrackerConfig(live.Config);
        return KeyWriteResult::Queued;
    }
    const auto written = std::make_shared<bool>(false);     // read below only when the task ran on this thread
    const std::uint64_t mark = ConfigManager::ChoiceMark(); // what the user chooses before the task runs is newer
    const bool queued = config_save::RunTask([live, jsonKey, value, effect, written, mark]() {
        *written = WriteKeyNow(live, jsonKey, value, effect, &mark);
    });
    if (queued) {
        return KeyWriteResult::Queued;
    }
    return *written ? KeyWriteResult::Written : KeyWriteResult::Failed;
}

constexpr int kMaxReloadReads = 10; // a settings change during each of them: give up rather than read for ever

ReloadResult StartReload(const LiveConfig& live, const std::vector<std::string>& liveKeys, int reads);

// UI thread; a busy config lock is retried in the next frame, as in ApplyLiveKeyWrite.
void ApplyReload(const LiveConfig& live, const std::shared_ptr<const ConfigManager::ReloadImage>& image,
                 const std::vector<std::string>& liveKeys, int reads) {
    const auto nextFrame = [&]() {
        live.Poster.PostCompletionToMainThread(
            [live, image, liveKeys, reads]() { ApplyReload(live, image, liveKeys, reads); });
    };
    if (live.HasUnsavedEdits && live.HasUnsavedEdits()) {
        nextFrame(); // they are newer than the file; their save makes this image old, and it is read again below
        return;
    }
    std::vector<std::string> changed;
    const ConfigManager::KeyApply result =
        ConfigManager::AdoptSavedKeys(*image, liveKeys, live.Loaded ? &live.Config : nullptr, changed);
    if (result == ConfigManager::KeyApply::Busy) {
        nextFrame();
        return;
    }
    if (result == ConfigManager::KeyApply::Superseded) {
        if (reads >= kMaxReloadReads) {
            LOG_WARN("config.reload: the settings keep changing; the running settings stay as they are");
        } else {
            StartReload(live, liveKeys, reads + 1);
        }
        return;
    }
    if (live.OnKeyApplied) {
        for (const std::string& jsonKey : changed) {
            live.OnKeyApplied(jsonKey);
        }
    }
}

// Reads the file and hands it to the UI thread. False when it could not be read.
bool ReadAndApply(const LiveConfig& live, const std::vector<std::string>& liveKeys, int reads) {
    const auto image = std::make_shared<ConfigManager::ReloadImage>();
    if (!ConfigManager::ReadForReload(*image)) {
        LOG_WARN("config.reload: the settings file could not be read, or a change made in the app could not be saved "
                 "first; the running settings stay as they are");
        return false;
    }
    if (live.Poster.IsOnUiThread()) {
        ApplyReload(live, image, liveKeys, reads);
    } else {
        live.Poster.PostCompletionToMainThread(
            [live, image, liveKeys, reads]() { ApplyReload(live, image, liveKeys, reads); });
    }
    return true;
}

ReloadResult StartReload(const LiveConfig& live, const std::vector<std::string>& liveKeys, int reads) {
    if (live.Poster.IsOnUiThread() && live.Poster.HasFrameLoop() && config_save::IsRunning() &&
        config_save::RunTask([live, liveKeys, reads]() { ReadAndApply(live, liveKeys, reads); })) {
        return ReloadResult::Queued;
    }
    return ReadAndApply(live, liveKeys, reads) ? ReloadResult::Done : ReloadResult::Failed;
}

} // namespace

KeyWriteResult WriteLiveConfigKey(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value) {
    return WriteKey(live, jsonKey, value, ConfigManager::KeyEffect::Live);
}

KeyWriteResult WriteFileConfigKey(const LiveConfig& live, const std::string& jsonKey, const nlohmann::json& value,
                                  ConfigManager::KeyEffect effect) {
    return WriteKey(live, jsonKey, value, effect);
}

ReloadResult ReloadLiveConfig(const LiveConfig& live, const std::vector<std::string>& liveKeys) {
    return StartReload(live, liveKeys, 1);
}

void ReportKeyWrite(nlohmann::json& out, KeyWriteResult result) {
    out["written"] = result == KeyWriteResult::Written;
    if (result == KeyWriteResult::Queued) {
        out["queued"] = true;
    }
}

} // namespace builtin_detail
} // namespace cmd
} // namespace smatchet
