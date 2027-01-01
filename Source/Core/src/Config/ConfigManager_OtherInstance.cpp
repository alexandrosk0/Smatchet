// What another instance changed in the settings file, and how a save of this one keeps it (DAT-07).
//
// A whole save writes every setting as this process has it. So this process remembers the file as it last read or wrote
// it; what differs at its next write came from elsewhere. From then on a save replaces such a setting only where the
// config being saved changed it since it was loaded or last saved: then the later save wins. Settings that belong
// together (a key and its address) are kept or written together.
// The Jira sites are merged one by one (ConfigManager_JiraSites.cpp). With one instance nothing ever differs, and a
// save writes what it always did.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "JiraBackendInstancesPure.h"
#include "Logger.h"
#include "SecureRandom.h"
#include "Sha256.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace {

// The settings file as this process last read or wrote it, without secrets, and the keys another instance has changed
// in it since. A key stays marked: to forget it after a save would need a guess at whose value the file then has, and a
// marked key only means that a config which did not change it has nothing to say about it.
// Its own leaf mutex: a load reads the file outside the write lock.
struct FileWatch {
    std::mutex Mutex;
    std::string Path; // the file the rest belongs to
    bool Known = false;
    nlohmann::json Last;
    std::set<std::string> Foreign;
    // The settings of the running window as of its load, its own saves and what a command gave it since, in the form of
    // ComparableSettings. Null before the first load.
    nlohmann::json Window;
};

FileWatch& WatchRef() {
    static FileWatch watch;
    return watch;
}

// Caller holds `watch.Mutex`. What is known of another settings folder's file is dropped.
void UsePathLocked(FileWatch& watch, const std::string& path) {
    if (watch.Path != path) {
        watch.Path = path;
        watch.Known = false;
        watch.Last = nullptr;
        watch.Foreign.clear();
        watch.Window = nullptr;
    }
}

const nlohmann::json& ValueOrNull(const nlohmann::json& settings, const std::string& key) {
    static const nlohmann::json null;
    const auto it = settings.find(key);
    return it != settings.end() ? *it : null;
}

// Tells two secrets apart without keeping them. It means nothing outside this process.
std::string Fingerprint(const std::string& secret) {
    static const std::string salt = smatchet::SecureRandomHex(32);
    return secret.empty() ? std::string() : smatchet::hashing::Sha256Hex(salt + secret);
}

void HideSecret(nlohmann::json& holder, const std::string& key) {
    const auto it = holder.find(key);
    if (it != holder.end()) {
        *it = it->is_string() ? Fingerprint(it->get_ref<const std::string&>()) : std::string();
    }
}

// Every key of the file that holds a secret, also one that this build has no field for.
bool IsSecretKey(const std::string& key) {
    return !smatchet::config_detail::PlainKeyOfSecret(key).empty() || key == "bugreport_relay_key" ||
           key == "whisper_api_key" || key == "whisper_api_key_enc";
}

bool StartsWith(const std::string& text, const char* prefix) { return text.rfind(prefix, 0) == 0; }

// Keys that only make sense together, by the group's name. A stored secret is with its address here; those without one
// pair up in SettingGroupOf.
const std::map<std::string, std::string>& GroupsByKey() {
    static const std::map<std::string, std::string> groups = {
        {"plane_url", "plane_api_key"},
        {"plane_api_key_site", "plane_api_key"},
        {"github_base_url", "github_pat"},
        {"linear_base_url", "linear_api_key"},
        {"bugreport_github_base_url", "bugreport_github_pat"},
        {"bugreport_persist_pat", "bugreport_github_pat"},
        {"bugreport_relay_url", "bugreport_relay_key"},
        // A key goes to the address of the provider, and a consent is for the address the user saw with it. Providers
        // share addresses, keys and consents (the local one uses ai_base_url with the OpenAI key), so this is one.
        {"ai_provider_kind", "ai"},
        {"ai_base_url", "ai"},
        {"ai_deepseek_base_url", "ai"},
        {"ai_ollama_base_url", "ai"},
        {"ai_allow_custom_endpoint_openai", "ai"},
        {"ai_allow_custom_endpoint_anthropic", "ai"},
        {"ai_allow_custom_endpoint_deepseek", "ai"},
        {"ai_allow_custom_endpoint_ollama", "ai"},
        {"ai_api_key", "ai"},
        {"ai_anthropic_api_key", "ai"},
        {"ai_deepseek_api_key", "ai"},
        // A load adds keybindings once and marks that with a flag: a flag without its binding would lose the binding.
        {"bugreport_hotkey", "keybindings"},
        {"bugreport_hotkey_enabled", "keybindings"},
        {"repaired_migrated_chord_collisions_v1", "keybindings"},
        {"new_issue_inherit_field_ids", "migrated_inherit_issuetype_v1"},
        {"new_issue_inherit_field_ids_plane", "migrated_inherit_issuetype_v1"},
        {"new_issue_inherit_field_ids_github", "migrated_inherit_issuetype_v1"},
        {"new_issue_inherit_field_ids_linear", "migrated_inherit_issuetype_v1"},
    };
    return groups;
}

// Keys a whole save never takes from the config, so there is nothing to keep.
bool IsWrittenByOtherMeans(const std::string& key) {
    return key == "annotate_analysis" || key == "linear_accounts" || key == "approved_lua_scripts" ||
           StartsWith(key, "lua_script_consent_");
}

std::string Joined(const std::set<std::string>& names) {
    std::string out;
    for (const std::string& name : names) {
        out += out.empty() ? name : ", " + name;
    }
    return out;
}

std::set<std::string> ChangedKeys(const nlohmann::json& before, const nlohmann::json& now) {
    std::set<std::string> changed;
    for (const nlohmann::json* const side : {&before, &now}) {
        for (auto it = side->begin(); it != side->end(); ++it) {
            if (ValueOrNull(before, it.key()) != ValueOrNull(now, it.key())) {
                changed.insert(it.key());
            }
        }
    }
    return changed;
}

// Whether `now` is what is left of a lost file rather than another instance's choice: every whole save writes this key,
// and none removes it. Another instance's `config.set` recreates a deleted file with little else in it.
bool IsRemnant(const nlohmann::json& last, const nlohmann::json& now) {
    static const char* const kInEveryWholeSave = "layout_schema_version";
    return now.empty() || (last.is_object() && last.contains(kInEveryWholeSave) && !now.contains(kInEveryWholeSave));
}

std::set<std::string> ForeignKeys() {
    FileWatch& watch = WatchRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(watch.Mutex);
    UsePathLocked(watch, path);
    return watch.Foreign;
}

} // namespace

namespace smatchet {
namespace config_detail {

std::string SettingGroupOf(const std::string& key) {
    const std::map<std::string, std::string>& groups = GroupsByKey();
    const auto named = groups.find(key);
    if (named != groups.end()) {
        return named->second;
    }
    const std::string secret = PlainKeyOfSecret(key);
    if (!secret.empty()) {
        const auto ofSecret = groups.find(secret);
        return ofSecret != groups.end() ? ofSecret->second : secret;
    }
    return StartsWith(key, "migrated_") && key != "migrated_inherit_issuetype_v1" ? "keybindings" : key;
}

nlohmann::json WithoutSecrets(nlohmann::json settings) {
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        if (IsSecretKey(it.key())) {
            HideSecret(settings, it.key());
        }
    }
    const auto sites = settings.find("jira_backends");
    if (sites != settings.end() && sites->is_array()) {
        for (nlohmann::json& site : *sites) {
            if (!site.is_object()) {
                continue;
            }
            HideSecret(site, "token");
            HideSecret(site, "token_enc");
        }
    }
    return settings;
}

nlohmann::json ComparableSettings(const TrackerConfig& persisted) {
    nlohmann::json j = nlohmann::json::object();
    SavePlainFields(j, persisted);
    AddSecretValues(j, persisted);
    return WithoutSecrets(std::move(j));
}

std::shared_ptr<ConfigBaseline> MakeBaseline(const TrackerConfig& loaded, const std::string& fileDomain) {
    TrackerConfig persisted = loaded;
    jira_backends::PrepareForPersist(persisted);
    auto baseline = std::make_shared<ConfigBaseline>();
    baseline->Settings = ComparableSettings(persisted);
    baseline->FileDomain = fileDomain;
    return baseline;
}

void NoteSettingsRead(const ConfigFileRead& user) {
    FileWatch& watch = WatchRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(watch.Mutex);
    UsePathLocked(watch, path);
    // Only the first read is older than every write here. No file is known too: one that is there later is another's.
    if (!watch.Known && user.State != ConfigFileState::Unreadable) {
        watch.Last = WithoutSecrets(user.Json);
        watch.Known = true;
    }
}

void NoteSettingsBeforeWrite(const nlohmann::json& userSettings) {
    FileWatch& watch = WatchRef();
    const std::string path = ConfigManager::GetConfigPath();
    nlohmann::json now = WithoutSecrets(userSettings);
    std::set<std::string> changed;
    {
        std::lock_guard<std::mutex> lock(watch.Mutex);
        UsePathLocked(watch, path);
        if (IsRemnant(watch.Last, now)) { // nobody chose that, so the save restores every setting
            watch.Foreign.clear();
        } else if (watch.Known) {
            changed = ChangedKeys(watch.Last, now);
            watch.Foreign.insert(changed.begin(), changed.end());
        }
        watch.Last = std::move(now);
        watch.Known = true;
    }
    if (!changed.empty()) {
        LOG_INFO("ConfigManager: another instance changed in the settings file: %s", Joined(changed).c_str());
    }
}

nlohmann::json RememberedSetting(const std::string& key) {
    FileWatch& watch = WatchRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(watch.Mutex);
    UsePathLocked(watch, path);
    return ValueOrNull(watch.Last, key);
}

void NoteSettingsWritten(const nlohmann::json& written) {
    FileWatch& watch = WatchRef();
    try {
        const std::string path = ConfigManager::GetConfigPath();
        nlohmann::json now = WithoutSecrets(written);
        std::lock_guard<std::mutex> lock(watch.Mutex);
        UsePathLocked(watch, path);
        watch.Last = std::move(now);
        watch.Known = true;
    } catch (const std::exception& ex) { // the file is written all the same, and must be reported so
        LOG_ERROR("ConfigManager: the settings written are not remembered: %s", ex.what());
        std::lock_guard<std::mutex> lock(watch.Mutex);
        watch.Known = false; // else this write would look like another instance's
    }
}

void NoteWindowLoaded(const nlohmann::json& settings) {
    FileWatch& watch = WatchRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(watch.Mutex);
    UsePathLocked(watch, path);
    if (watch.Window.is_null()) { // later loads are for one request each, and the window keeps its own copy
        watch.Window = settings;
    }
}

void NoteWindowSetting(const std::string& key, const nlohmann::json& value) {
    FileWatch& watch = WatchRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(watch.Mutex);
    UsePathLocked(watch, path);
    if (watch.Window.is_object()) {
        watch.Window[key] = value;
    }
}

void NoteWindowSaves(const nlohmann::json& then, const nlohmann::json& now) {
    for (const std::string& key : ChangedKeys(then, now)) {
        NoteWindowSetting(key, ValueOrNull(now, key));
    }
}

std::set<std::string> SettingsNotInWindow(const nlohmann::json& file) {
    FileWatch& watch = WatchRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::set<std::string> found;
    std::lock_guard<std::mutex> lock(watch.Mutex);
    UsePathLocked(watch, path);
    if (watch.Window.is_object()) {
        for (const std::string& key : ChangedKeys(watch.Window, file)) {
            if (!IsWrittenByOtherMeans(key) &&
                !SameSetting(key, ValueOrNull(watch.Window, key), ValueOrNull(file, key))) {
                found.insert(key);
            }
        }
    }
    return found;
}

OtherInstanceChanges FindOtherInstanceChanges(const TrackerConfig& config, const nlohmann::json& now,
                                              const std::set<std::string>& chosenKeys) {
    OtherInstanceChanges found;
    if (!config.Baseline) {
        return found; // not from a load: what its owner changed is unknown, and the whole config is meant
    }
    const std::set<std::string> foreign = ForeignKeys();
    if (foreign.empty()) {
        return found;
    }
    const nlohmann::json& then = config.Baseline->Settings;
    std::set<std::string> ours;
    for (const std::string& key : chosenKeys) {
        ours.insert(SettingGroupOf(key));
    }
    for (const std::string& key : ChangedKeys(then, now)) {
        if (!SameSetting(key, ValueOrNull(then, key), ValueOrNull(now, key))) {
            ours.insert(SettingGroupOf(key));
        }
    }
    std::set<std::string> replaced;
    for (const std::string& key : foreign) {
        const std::string group = SettingGroupOf(key);
        if (IsWrittenByOtherMeans(key)) {
            continue;
        }
        if (IsJiraSiteKey(key)) {
            found.HasJiraSites = true;
        } else if (ours.count(group) == 0) {
            found.KeptGroups.insert(group);
        } else {
            replaced.insert(key);
        }
        if (chosenKeys.count(key) == 0 && SameSetting(key, ValueOrNull(then, key), ValueOrNull(now, key))) {
            found.UnchangedKeys.insert(key);
        }
    }
    if (!replaced.empty()) {
        LOG_INFO("ConfigManager: this save replaces settings that another instance has changed before: %s",
                 Joined(replaced).c_str());
    }
    return found;
}

void KeepOtherInstanceChanges(const nlohmann::json& file, const OtherInstanceChanges& changes, nlohmann::json& j) {
    if (changes.KeptGroups.empty()) {
        return;
    }
    std::set<std::string> keys;
    for (const nlohmann::json* const side : {&file, static_cast<const nlohmann::json*>(&j)}) {
        for (auto it = side->begin(); it != side->end(); ++it) {
            if (changes.KeptGroups.count(SettingGroupOf(it.key())) != 0) {
                keys.insert(it.key());
            }
        }
    }
    for (const std::string& key : keys) {
        const auto stored = file.find(key);
        if (stored == file.end()) {
            j.erase(key);
        } else {
            j[key] = *stored;
        }
    }
    EncryptKeptSecrets(j, keys);
}

} // namespace config_detail
} // namespace smatchet
