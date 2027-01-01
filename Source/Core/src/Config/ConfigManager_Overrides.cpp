// The settings one run takes from the environment or the command line instead of the settings file. They are laid over
// a loaded config and recorded in it (TrackerConfig::Overrides), so that a save of that config keeps the file's values
// of them. A read for ConfigManager::Update never has them.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "JsonParseUtil.h"
#include "Logger.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using smatchet::config_detail::ConfigOverrides;

void Take(ConfigOverrides& taken, const char* jsonKey) { taken.Settings[jsonKey] = nullptr; }

// Where a tracker keeps its credential and its address.
struct TrackerSlot {
    const char* Type; // lower case
    std::string TrackerConfig::*Token;
    const char* TokenKey;
    std::string TrackerConfig::*Url;
    const char* UrlKey;
};
// Jira comes first: an unknown type uses its slot.
const TrackerSlot kTrackerSlots[] = {
    {"jira", &TrackerConfig::ApiToken, "token_enc", &TrackerConfig::Domain, "domain"},
    {"plane", &TrackerConfig::PlaneApiKey, "plane_api_key_enc", &TrackerConfig::PlaneUrl, "plane_url"},
    {"github", &TrackerConfig::GitHubPat, "github_pat_enc", &TrackerConfig::GitHubBaseUrl, "github_base_url"},
    {"linear", &TrackerConfig::LinearApiKey, "linear_api_key_enc", &TrackerConfig::LinearBaseUrl, "linear_base_url"},
};

// The type is compared without case: the app stores "GitHub", but a hand-edited file or a variable may say "github",
// and the backend factory accepts that too (CPP_CODE_AUDIT.md #2).
const TrackerSlot& ActiveTrackerSlot(const TrackerConfig& cfg) {
    const std::string type = ToLowerAsciiCopy(cfg.TrackerType);
    for (const TrackerSlot& slot : kTrackerSlots) {
        if (type == slot.Type) {
            return slot;
        }
    }
    return kTrackerSlots[0];
}

// "true"/"1" enables, "false"/"0" disables, empty leaves `target` alone, anything else warns and leaves it.
void ApplyBool(const char* envName, const char* value, const char* keepMsg, const char* jsonKey, bool& target,
               ConfigOverrides& taken) {
    const std::string s(value);
    if (s == "true" || s == "1") {
        target = true;
    } else if (s == "false" || s == "0") {
        target = false;
    } else {
        if (!s.empty()) {
            LOG_WARN("ConfigManager: ignoring invalid %s=%s (%s)", envName, s.c_str(), keepMsg);
        }
        return;
    }
    Take(taken, jsonKey);
}

void ApplyTrackerType(const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
    cfg.TrackerType = value;
    Take(taken, "tracker_type");
}

struct EnvOverride {
    const char* Name;
    void (*Apply)(const char* value, TrackerConfig& cfg, ConfigOverrides& taken);
};

// In the order they apply: the tracker type decides where the credential and the address go. A new variable is a new
// row, and tests/Core/ConfigStoredValuesKept.test.cpp fails until it has a value to try the row with.
const EnvOverride kEnvOverrides[] = {
    // Never saved at all: `db_path` is not among the saved keys.
    {"SMATCHET_DB_PATH", [](const char* value, TrackerConfig& cfg, ConfigOverrides&) { cfg.DbPath = value; }},
    // The older name of the next one, which wins over it.
    {"SMATCHET_TRACKER_TYPE", ApplyTrackerType},
    {"SMATCHET_BACKEND_TYPE", ApplyTrackerType},
    {"SMATCHET_MCP_PORT",
     [](const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
         try {
             cfg.McpPort = std::stoi(value);
         } catch (const std::exception&) {
             LOG_WARN("ConfigManager: ignoring invalid SMATCHET_MCP_PORT (keeping configured value)");
             return;
         }
         Take(taken, "mcp_port");
     }},
    {"SMATCHET_MCP_ALLOW_REMOTE",
     [](const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
         const std::string s(value);
         cfg.McpAllowRemote = s == "true" || s == "1";
         Take(taken, "mcp_allow_remote");
     }},
    // Opts out of the 401 for a loopback caller without a token, for a CI runner that starts a short-lived child and
    // drives it over loopback. It gates unauthenticated local access, so it fails closed: only an explicit
    // "false"/"0" disables the check.
    {"SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK",
     [](const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
         ApplyBool("SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", value, "keeping secure default",
                   "mcp_require_token_on_loopback", cfg.McpRequireTokenOnLoopback, taken);
     }},
    // "0" keeps the process from asking GitHub for a newer release at startup. The screenshot driver sets it: the
    // answer comes at a time of its own, and its dialog would cover a capture.
    {"SMATCHET_UPDATE_CHECK",
     [](const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
         ApplyBool("SMATCHET_UPDATE_CHECK", value, "keeping configured value", "update_check_enabled",
                   cfg.UpdateCheckEnabled, taken);
     }},
    {"SMATCHET_TRACKER_TOKEN",
     [](const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
         if (value[0] != '\0') {
             const TrackerSlot& slot = ActiveTrackerSlot(cfg);
             cfg.*slot.Token = value;
             taken.Secrets[slot.TokenKey] = value;
         }
     }},
    {"SMATCHET_TRACKER_BASE_URL",
     [](const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
         if (value[0] != '\0') {
             const TrackerSlot& slot = ActiveTrackerSlot(cfg);
             cfg.*slot.Url = value;
             Take(taken, slot.UrlKey);
         }
     }},
    // trace|debug|info|warn|error
    {"SMATCHET_LOG_LEVEL",
     [](const char* value, TrackerConfig& cfg, ConfigOverrides& taken) {
         if (value[0] != '\0') {
             cfg.LogMinLevel = value;
             Take(taken, "log_min_level");
         }
     }},
};

std::string WithoutTrailingSlashes(const std::string& url) {
    std::string s = TrimCopyAsciiWhitespace(url);
    while (!s.empty() && s.back() == '/') {
        s.pop_back();
    }
    return s;
}

// Whether `now` is still the value the override gave. Preferences and the panes write a tracker type and an address
// back in their own spelling, which is no choice of the user's.
bool SameSetting(const std::string& jsonKey, const nlohmann::json& taken, const nlohmann::json& now) {
    if (taken == now) {
        return true;
    }
    if (!taken.is_string() || !now.is_string()) {
        return false;
    }
    const std::string& a = taken.get_ref<const std::string&>();
    const std::string& b = now.get_ref<const std::string&>();
    if (jsonKey == "tracker_type") {
        return ToLowerAsciiCopy(a) == ToLowerAsciiCopy(b) ||
               ConfigManager::NormalizeViewsBackendKey(a) == ConfigManager::NormalizeViewsBackendKey(b);
    }
    if (jsonKey == "domain") {
        return smatchet::config_detail::SecretSiteOf(a) == smatchet::config_detail::SecretSiteOf(b);
    }
    return jsonKey != "log_min_level" && WithoutTrailingSlashes(a) == WithoutTrailingSlashes(b);
}

} // namespace

namespace smatchet {
namespace config_detail {

std::vector<std::string> EnvOverrideNames() {
    std::vector<std::string> names;
    for (const EnvOverride& row : kEnvOverrides) {
        names.emplace_back(row.Name);
    }
    return names;
}

std::shared_ptr<ConfigOverrides> ApplyOverrides(const ConfigManager::CliOverrides& cli, TrackerConfig& cfg) {
    auto taken = std::make_shared<ConfigOverrides>();
    for (const EnvOverride& row : kEnvOverrides) {
        if (const char* value = std::getenv(row.Name)) {
            row.Apply(value, cfg, *taken);
        }
    }
    // The command line wins over the environment.
    if (cli.HasDbPath) {
        cfg.DbPath = cli.DbPath;
    }
    if (cli.HasBackendType) {
        ApplyTrackerType(cli.BackendType.c_str(), cfg, *taken);
    }
    if (cli.HasMcpPort) {
        cfg.McpPort = cli.McpPort;
        Take(*taken, "mcp_port");
    }
    if (cli.HasMcpAllowRemote) {
        cfg.McpAllowRemote = cli.McpAllowRemote;
        Take(*taken, "mcp_allow_remote");
    }
    return taken;
}

void RecordOverrides(std::shared_ptr<ConfigOverrides> taken, TrackerConfig& cfg) {
    if (!taken || (taken->Settings.empty() && taken->Secrets.empty())) {
        return;
    }
    nlohmann::json saved = nlohmann::json::object();
    SaveScalarFields(saved, cfg);
    for (auto& setting : taken->Settings) {
        setting.second = saved[setting.first];
    }
    cfg.Overrides = std::move(taken);
}

bool IsSettingOverridden(const TrackerConfig& config, const std::string& jsonKey, const nlohmann::json& now) {
    if (!config.Overrides) {
        return false;
    }
    const auto it = config.Overrides->Settings.find(jsonKey);
    return it != config.Overrides->Settings.end() && !config.Overrides->IsChanged(jsonKey) &&
           SameSetting(jsonKey, it->second, now);
}

bool IsSecretOverridden(const TrackerConfig& config, const std::string& encKey, const std::string& now) {
    if (!config.Overrides) {
        return false;
    }
    const auto it = config.Overrides->Secrets.find(encKey);
    return it != config.Overrides->Secrets.end() && !config.Overrides->IsChanged(encKey) &&
           TrimCopyAsciiWhitespace(it->second) == TrimCopyAsciiWhitespace(now);
}

void SaveScalarFieldsKeepingOverridden(nlohmann::json& j, const TrackerConfig& config) {
    if (!config.Overrides) {
        SaveScalarFields(j, config);
        return;
    }
    static const char* const kActiveSiteKey = "active_jira_domain";
    const nlohmann::json file = j;
    SaveScalarFields(j, config);
    // The active Jira site is stored by its address. While the environment replaces the first site's address, "the
    // first site is active" must be written with the address that stays in the file. It may also be the address of an
    // extra site: then the file's choice of that one stays.
    if (IsSettingOverridden(config, "domain", j["domain"]) &&
        SecretSiteOf(config.ActiveJiraDomain) == SecretSiteOf(config.Domain)) {
        const std::string fileActive = JsonStringFieldOr(file, kActiveSiteKey);
        const bool same = fileActive.empty() || SecretSiteOf(fileActive) == SecretSiteOf(config.ActiveJiraDomain);
        j[kActiveSiteKey] = same ? fileActive : JsonStringFieldOr(file, "domain");
    }
    for (const auto& setting : config.Overrides->Settings) {
        if (!IsSettingOverridden(config, setting.first, j[setting.first])) {
            config.Overrides->NoteChanged(setting.first);
            continue;
        }
        const auto stored = file.find(setting.first);
        if (stored == file.end()) {
            j.erase(setting.first);
        } else {
            j[setting.first] = *stored;
        }
    }
}

} // namespace config_detail
} // namespace smatchet
