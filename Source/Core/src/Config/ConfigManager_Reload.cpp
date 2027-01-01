// config.reload: what a person, or another program, changed in the settings file reaches the running application.

#include "ConfigManager.h"

#include "Config/TrackerConfigSaveQueue.h"
#include "ConfigManager_Internal.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace detail = smatchet::config_detail;

namespace {

// The environment or the command line sets the key: the file's value is not the one in use.
bool IsOverridden(const ConfigManager::FileReload& reload, const std::string& key) {
    return reload.Image.Overrides && reload.Image.Overrides->Settings.count(key) != 0;
}

// `waiting` holds the running values of the keys that wait for a restart. The secret that goes with a waiting address
// waits with it: the next start drops or changes it because of the address.
bool IsWaiting(const nlohmann::json& waiting, const std::string& key) {
    if (waiting.count(key) != 0) {
        return true;
    }
    if (detail::PlainKeyOfSecret(key).empty()) {
        return false;
    }
    for (auto it = waiting.begin(); it != waiting.end(); ++it) {
        if (detail::SettingGroupOf(it.key()) == detail::SettingGroupOf(key) ||
            (detail::IsJiraSiteKey(it.key()) && detail::IsJiraSiteKey(key))) {
            return true;
        }
    }
    return false;
}

} // namespace

bool ConfigManager::ReadForReload(FileReload& out) {
    FileReload read;
    // Before both reads: a write that lands between them makes the result outdated, never mixed unseen.
    read.ReadAt = ChangeCount();
    read.Running = Load();
    detail::ConfigFileState state = detail::ConfigFileState::Missing;
    read.Image = detail::LoadTrackerConfigOfNextStart(&state);
    if (state != detail::ConfigFileState::Loaded || read.Running.FromUnreadableFile) {
        return false; // one of the two holds defaults
    }
    nlohmann::json waiting = nlohmann::json::object();
    detail::ApplyRunningValues(waiting);
    const nlohmann::json file = detail::ComparableSettings(detail::PersistedImage(read.Image));
    for (const std::string& key : detail::SettingsNotInWindow(file)) {
        if (!IsWaiting(waiting, key) && !IsOverridden(read, key)) {
            read.Changed.push_back(key);
        }
    }
    out = std::move(read);
    return true;
}

bool ConfigManager::IsConnectionKey(const std::string& jsonKey) {
    for (const char* prefix : {"plane_", "github_", "linear_"}) {
        if (jsonKey.compare(0, std::char_traits<char>::length(prefix), prefix) == 0) {
            return true;
        }
    }
    // `active_jira_domain` chooses the site and login that `Load` gives.
    return jsonKey == "tracker_type" || jsonKey == "active_jira_domain" || detail::IsJiraSiteKey(jsonKey) ||
           !detail::PlainKeyOfSecret(jsonKey).empty();
}

bool ConfigManager::PublishReload(FileReload& reload, const std::vector<std::string>& keys) {
    std::lock_guard<std::mutex> rmwLock(detail::GetConfigRmwMutexRef()); // for the baseline
    // Not the file's image: a later `Load` would give out the keys that the caller was told wait for a restart.
    TrackerConfig next = reload.Running;
    if (next.Baseline) { // the settings in use share the old one and do not have these values yet
        next.Baseline = std::make_shared<detail::ConfigBaseline>(*next.Baseline);
    }
    for (const std::string& key : keys) {
        if (!IsOverridden(reload, key)) {
            CopyConfigKey(key, reload.Image, next);
            detail::SettleKeyInBaseline(key, next);
        }
    }
    std::lock_guard<std::mutex> lock(detail::GetCacheMutexRef());
    std::uint64_t& generation = detail::GetConfigCacheGenerationRef();
    if (generation != reload.ReadAt) {
        return false;
    }
    detail::GetCachedConfigRef() = std::move(next);
    detail::GetHasCachedConfigRef() = true;
    reload.ReadAt = ++generation;
    return true;
}

ConfigManager::KeyApply
ConfigManager::ApplyReload(const FileReload& reload, const std::vector<std::string>& keys,
                           const std::function<bool(const std::string&, const nlohmann::json&)>& isAllowed,
                           TrackerConfig& live, std::vector<std::string>& applied) {
    // `try_lock`, because the holder may be writing the file and this is the UI thread.
    std::unique_lock<std::mutex> rmwLock(detail::GetConfigRmwMutexRef(), std::try_to_lock);
    if (!rmwLock.owns_lock()) {
        return KeyApply::Busy;
    }
    // A write since then knows the file: a key it found or left with another value has a newer one.
    const bool isOlderThanFile = ChangeCount() != reload.ReadAt;
    if (!live.Baseline || reload.Image.FromUnreadableFile) {
        return KeyApply::Applied; // defaults on one side: nothing to compare with, and nothing that may be stored
    }
    nlohmann::json now = nlohmann::json::object();
    detail::SavePlainFields(now, detail::PersistedImage(live));
    nlohmann::json file = nlohmann::json::object();
    detail::SavePlainFields(file, detail::PersistedImage(reload.Image));
    for (const std::string& key : keys) {
        const nlohmann::json& value = file[key];
        const nlohmann::json& mine = now[key];
        const bool isUnsaved = live.Baseline->Settings[key] != mine;
        const bool isReplaced = isOlderThanFile && detail::RememberedSetting(key) != value;
        if (value == mine && !isUnsaved) {
            detail::NoteWindowSetting(key, value);
        }
        if (value == mine || isUnsaved || isReplaced || IsOverridden(reload, key) ||
            detail::IsKeyWritePendingLocked(key) || !isAllowed(key, value)) {
            continue;
        }
        const TrackerConfig& image = reload.Image;
        smatchet::config_save_queue::PatchPending([&](TrackerConfig& queued) {
            if (ConfigKeyValue(key, queued) == ConfigKeyValue(key, live)) {
                CopyConfigKey(key, image, queued);
                detail::SettleKeyInBaseline(key, queued);
            }
        });
        CopyConfigKey(key, image, live);
        detail::SettleKeyInBaseline(key, live);
        detail::NoteWindowSetting(key, value);
        applied.push_back(key);
    }
    return KeyApply::Applied;
}
