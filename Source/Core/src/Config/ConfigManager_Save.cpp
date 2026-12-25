// ConfigManager::Save(TrackerConfig) + its enum/inherit field helpers and the annotate-analysis
// save. Split out of ConfigManager.cpp for the god-file-splits partition; behavior-identical body
// move. Scalar-field and secret entry points come from config_detail (ConfigManager_Internal.h).

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "Config/TrackerConfigSaveQueue.h"
#include "TextMatchPure.h"
#include "Config/TrackerConfigSaveRepair.h"
#include "JiraBackendInstancesPure.h"
#include "Logger.h"
#include "NewIssueInheritDefaults.h"
#include "SmatchetDefaults.h"

// Full nlohmann::json is needed here because we (a) define CommentTemplate's friend serializers
// and (b) construct json values in the view-disk helpers and the per-method bodies below. The
// public header (ConfigManager.h) only pulls <nlohmann/json_fwd.hpp> — every consumer pays the
// 75-LOC fwd-decl parse cost instead of the full 30k-LOC json.hpp.
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using smatchet::config_detail::GetCachedConfigRef;
using smatchet::config_detail::GetConfigRmwMutexRef;
using smatchet::config_detail::SanitizeConfigStringValue;

#if defined(_WIN32) || defined(__ANDROID__)
using smatchet::config_detail::ProtectSecretForConfig;
using smatchet::config_detail::UnprotectSecretFieldFromConfig;
#endif

using smatchet::config_detail::SaveJiraBackendExtras;
using smatchet::config_detail::SaveScalarFields;
using smatchet::config_detail::SaveSecretsAndPurgeLegacy;

namespace {

// Enum -> string writes (density / panel position / theme) + ui_language normalization. Inverse
// of LoadEnumAndClampedFields's string<->enum mapping.
void SaveEnumFields(nlohmann::json& j, const TrackerConfig& config) {
    {
        const char* densityStr = "Normal";
        switch (config.Density) {
        case TrackerConfig::UiDensity::Compact:
            densityStr = "Compact";
            break;
        case TrackerConfig::UiDensity::Comfortable:
            densityStr = "Comfortable";
            break;
        default:
            break;
        }
        j["ui_density"] = densityStr;
    }
    j["panel_position"] = (config.PanelDockSide == TrackerConfig::PanelPosition::Right) ? "Right" : "Bottom";
    const char* themeStr = "ImGuiDefaultDark";
    switch (config.Theme) {
    case ThemeId::ModernDark:
        themeStr = "ModernDark";
        break;
    case ThemeId::Vs2022Dark:
        themeStr = "Vs2022Dark";
        break;
    case ThemeId::Vs2022Light:
        themeStr = "Vs2022Light";
        break;
    case ThemeId::HighContrast:
        themeStr = "HighContrast";
        break;
    case ThemeId::NortonCommander:
        themeStr = "NortonCommander";
        break;
    case ThemeId::SmatchetDark:
        themeStr = "SmatchetDark";
        break;
    case ThemeId::ImGuiDefaultDark:
    default:
        themeStr = "ImGuiDefaultDark";
        break;
    }
    j["theme"] = themeStr;
    j["uiMode"] = uiModeToString(config.UiMode);
    j["mobileNav"] = config.MobileNavPages;
    j["mobileHome"] = config.MobileHomePage;
    j["mobileDensity"] = mobileTouchDensityToString(config.MobileTouchDensity);
    j["touchInput"] = touchInputModeToString(config.TouchInput);
    j["ui_language"] = ConfigManager::NormalizeUiLanguageCode(config.UiLanguage);
}

// The three inherit-id lists (each filtered to drop the implicit "summary" entry) + the
// one-shot migration marker. Inverse of LoadInheritFieldIds / LoadListFields.
void SaveInheritFieldIds(nlohmann::json& j, const TrackerConfig& config) {
    const std::vector<std::string>* lists[4] = {&config.NewIssueInheritFieldIds, &config.NewIssueInheritFieldIdsPlane,
                                                &config.NewIssueInheritFieldIdsGitHub,
                                                &config.NewIssueInheritFieldIdsLinear};
    const char* keys[4] = {"new_issue_inherit_field_ids", "new_issue_inherit_field_ids_plane",
                           "new_issue_inherit_field_ids_github", "new_issue_inherit_field_ids_linear"};
    for (int i = 0; i < 4; ++i) {
        nlohmann::json inheritIds = nlohmann::json::array();
        std::copy_if(lists[i]->begin(), lists[i]->end(), std::back_inserter(inheritIds),
                     [](const std::string& id) { return id != "summary"; });
        j[keys[i]] = std::move(inheritIds);
    }
    j["migrated_inherit_issuetype_v1"] = config.MigratedInheritIssueTypeV1;
}

} // namespace

// --- Persisted-field repair hooks (#2047) -------------------------------------------------------
// Contract + rationale: Source/Core/include/Config/TrackerConfigSaveRepair.h.

namespace smatchet {
namespace config_repair {
namespace {

// Own mutex, deliberately NOT the config RMW mutex: a hook is registered/dropped from the UI thread
// while a save can be issued from any thread, and Save() already holds the RMW lock when it applies
// the hooks — reusing that lock here would deadlock. A vector rather than a single slot because two
// independent actors (a User Info capture scenario and the shared capture-quiesce) pin disjoint
// fields over overlapping windows.
struct RepairRegistry {
    std::mutex mtx;
    int nextToken = 1;
    std::vector<std::pair<int, std::function<void(TrackerConfig&)>>> hooks;
};

RepairRegistry& Repairs() {
    static RepairRegistry r;
    return r;
}

} // namespace

int RegisterTrackerConfigRepair(std::function<void(TrackerConfig&)> fn) {
    if (!fn) {
        return 0;
    }
    RepairRegistry& r = Repairs();
    std::lock_guard<std::mutex> lk(r.mtx);
    const int token = r.nextToken++;
    r.hooks.push_back(std::make_pair(token, std::move(fn)));
    return token;
}

void UnregisterTrackerConfigRepair(int token) {
    if (token == 0) {
        return;
    }
    RepairRegistry& r = Repairs();
    std::lock_guard<std::mutex> lk(r.mtx);
    for (std::size_t i = 0; i < r.hooks.size(); ++i) {
        if (r.hooks[i].first == token) {
            r.hooks.erase(r.hooks.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void ApplyTrackerConfigRepairs(TrackerConfig& cfg) {
    // Copy the hooks out before running them, and run them with the registry lock RELEASED: a hook
    // is free to unregister itself (a capture unwind racing a save does exactly that), which would
    // both invalidate the iteration and self-deadlock on a non-recursive mutex.
    std::vector<std::function<void(TrackerConfig&)>> hooks;
    {
        RepairRegistry& r = Repairs();
        std::lock_guard<std::mutex> lk(r.mtx);
        if (r.hooks.empty()) {
            return;
        }
        hooks.reserve(r.hooks.size());
        for (std::size_t i = 0; i < r.hooks.size(); ++i) {
            hooks.push_back(r.hooks[i].second);
        }
    }
    for (std::size_t i = 0; i < hooks.size(); ++i) {
        hooks[i](cfg);
    }
}

} // namespace config_repair
} // namespace smatchet

// The coalescing worker's pending-snapshot slot, seen from the Config layer (#2191). Defined in
// this TU because the only consumer is the drain below, inside `ConfigManager::Save`'s
// read-modify-write critical section. See Config/TrackerConfigSaveQueue.h for why the queued
// snapshot may only ever be written from there.
namespace smatchet {
namespace config_save_queue {
namespace {

// A plain atomic function pointer, not a std::function: the hook is installed once per worker
// lifetime and read under the RMW lock on every save, so a lock-free load is both sufficient and
// the cheapest correct thing. Relaxed would do; acquire/release costs nothing here and keeps the
// installing thread's writes ordered before the first call.
std::atomic<TakePendingFn>& HookRef() {
    static std::atomic<TakePendingFn> hook{nullptr};
    return hook;
}

std::atomic<RequeueFailedFn>& RequeueHookRef() {
    static std::atomic<RequeueFailedFn> hook{nullptr};
    return hook;
}

std::atomic<PatchPendingFn>& PatchHookRef() {
    static std::atomic<PatchPendingFn> hook{nullptr};
    return hook;
}

} // namespace

void SetTakePendingHook(TakePendingFn fn) { HookRef().store(fn, std::memory_order_release); }

bool TakePending(TrackerConfig& out) {
    const TakePendingFn fn = HookRef().load(std::memory_order_acquire);
    return fn != nullptr && fn(out);
}

void SetRequeueFailedHook(RequeueFailedFn fn) { RequeueHookRef().store(fn, std::memory_order_release); }

void RequeueFailed(const TrackerConfig& failed, bool newChange) {
    const RequeueFailedFn fn = RequeueHookRef().load(std::memory_order_acquire);
    if (fn != nullptr) {
        fn(failed, newChange);
    }
}

void SetPatchPendingHook(PatchPendingFn fn) { PatchHookRef().store(fn, std::memory_order_release); }

void PatchPending(const std::function<void(TrackerConfig&)>& patch) {
    const PatchPendingFn fn = PatchHookRef().load(std::memory_order_acquire);
    if (fn != nullptr) {
        fn(patch);
    }
}

} // namespace config_save_queue
} // namespace smatchet

namespace {

// THE chokepoint for persisted-field repairs (#2047). Every TrackerConfig write in the process
// funnels through ConfigManager::Save — the coalescing worker's drain and several dozen direct
// `ConfigManager::Save(g_ui.cfg)` call sites across the UI alike — so applying the hooks here is
// what makes persisting a screenshot scenario's CLEARED GitHub PAT unissuable rather than merely
// unlikely. Repairing only at the worker's enqueue seam would leave every direct caller (the update
// modal's "Skip This Version", the layout-schema migration, the preferences debounce, ...) writing
// the cleared credential. The copy is unconditional: gating it on "are any hooks registered?" would
// reintroduce a window where a hook armed concurrently is missed, and a struct copy is free next to
// the JSON merge + atomic file write it precedes.
TrackerConfig RepairedForSave(const TrackerConfig& configIn) {
    TrackerConfig repaired = configIn;
    smatchet::config_repair::ApplyTrackerConfigRepairs(repaired);
    return repaired;
}

const char* const kReadOnlyKey = "read_only_mode";

// Who decides the Lua consent fields of an image being written.
enum class ConsentSource {
    Disk,  // whole-image saves: keep what the file holds
    Image, // ConfigManager::Update: its image was read inside this same write lock
};

// Lua script consent gate. Serialized by hand (path + sha-256 objects) so the pure
// LuaScriptConsent.h stays nlohmann-free.
//
// A whole image (the UI's live config, or its queued snapshot) was loaded earlier and never learns
// of an approve or a revoke, which go through Update. Writing its copy would put a revoked script's
// approval back, or drop one just given, on the next unrelated settings change. So it keeps the
// file's values, and supplies its own only when the file has none (new or lost file).
void SaveLuaConsentFields(nlohmann::json& j, const TrackerConfig& config, ConsentSource consent) {
    if (consent == ConsentSource::Disk && smatchet::config_detail::HasLuaConsentKeys(j)) {
        return;
    }
    nlohmann::json approvals = nlohmann::json::array();
    for (const auto& a : config.ApprovedLuaScripts) {
        approvals.push_back(nlohmann::json{{"path", a.Path}, {"sha256", a.Sha256}});
    }
    j["approved_lua_scripts"] = std::move(approvals);
    j["lua_script_consent_initialized"] = config.LuaScriptConsentInitialized;
    j["lua_script_consent_enforced"] = config.LuaScriptConsentEnforced;
}

void CopyLuaConsentFields(const TrackerConfig& from, TrackerConfig& to) {
    to.ApprovedLuaScripts = from.ApprovedLuaScripts;
    to.LuaScriptConsentInitialized = from.LuaScriptConsentInitialized;
    to.LuaScriptConsentEnforced = from.LuaScriptConsentEnforced;
}

// Keys `SetConfigKey` wrote that the UI's live config still holds at `stale`: the live ones until `ApplyKeyWrite`,
// the restart ones until the next start. Guarded by GetConfigRmwMutexRef(), like every function below that touches
// it. Belongs to one config file: the table is dropped when the user-data directory changes.
struct PendingKey {
    nlohmann::json stale;  // what a save of the live config writes for the key
    nlohmann::json target; // what the file must keep
    std::uint64_t number;  // ConfigManager::KeyWrite::Number
    bool sticky;           // KeyEffect::FileOnly: the live config's value says nothing about the file's, so a whole
                           // image never settles the key; only another SetConfigKey does
};

std::map<std::string, PendingKey>& PendingKeysLocked() {
    static std::map<std::string, PendingKey> keys;
    static std::string path;
    const std::string current = ConfigManager::GetConfigPath();
    if (path != current) {
        keys.clear();
        path = current;
    }
    return keys;
}

// The restart keys' running values, as this process's `Load` sees them, and the values the user chose for them in
// Preferences that no save has written yet. `Load` sees only the running values: a choice reaches it with the save
// that writes it, together with the rest of that save (new credentials for a new site). A choice decides only what
// that save keeps. It has its own leaf mutex, because `Load` runs on any thread, with and without the write lock, and
// a choice is made on the UI thread.
struct RunningValues {
    std::mutex Mutex;
    std::condition_variable Settled; // notified when the last open SettleWindow closes
    std::string Path;                // the config file they belong to
    std::map<std::string, nlohmann::json> ByKey;
    std::map<std::string, nlohmann::json> Chosen;
    std::map<std::string, std::uint64_t> ChosenAt; // the number of each key's last choice, also after its save
    std::uint64_t Choices = 0;
    unsigned Settling = 0; // open SettleWindows
    std::uint64_t Seq = 0; // counts SettleWindow opens and closes
};

RunningValues& RunningValuesRef() {
    static RunningValues values;
    return values;
}

// Caller holds `values.Mutex`. Values of another config file are dropped.
void UsePathLocked(RunningValues& values, const std::string& path) {
    if (values.Path != path) {
        values.ByKey.clear();
        values.Chosen.clear();
        values.ChosenAt.clear();
        values.Path = path;
    }
}

bool IsChosenAfter(const std::string& jsonKey, std::uint64_t mark) {
    const std::string path = ConfigManager::GetConfigPath();
    RunningValues& values = RunningValuesRef();
    std::lock_guard<std::mutex> lock(values.Mutex);
    const auto it = values.ChosenAt.find(jsonKey);
    return values.Path == path && it != values.ChosenAt.end() && it->second > mark;
}

void DropChoice(const std::string& jsonKey) {
    RunningValues& values = RunningValuesRef();
    std::lock_guard<std::mutex> lock(values.Mutex);
    values.Chosen.erase(jsonKey);
}

// The running value of a restart key, when it has one.
bool RunningValueOf(const std::string& jsonKey, nlohmann::json& out) {
    RunningValues& values = RunningValuesRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(values.Mutex);
    const auto it = values.ByKey.find(jsonKey);
    if (values.Path != path || it == values.ByKey.end()) {
        return false;
    }
    out = it->second;
    return true;
}

void ClearRunningValue(const std::string& jsonKey) {
    RunningValues& values = RunningValuesRef();
    std::lock_guard<std::mutex> lock(values.Mutex);
    values.ByKey.erase(jsonKey);
}

// Publishes a running value for a write that is about to start, and takes it back unless the write is kept.
class RunningValueForWrite {
  public:
    RunningValueForWrite(const std::string& jsonKey, const nlohmann::json& value) : jsonKey_(jsonKey) {
        RunningValues& values = RunningValuesRef();
        const std::string path = ConfigManager::GetConfigPath();
        std::lock_guard<std::mutex> lock(values.Mutex);
        UsePathLocked(values, path);
        values.ByKey[jsonKey] = value;
    }
    ~RunningValueForWrite() {
        if (!kept_) {
            ClearRunningValue(jsonKey_);
        }
    }
    RunningValueForWrite(const RunningValueForWrite&) = delete;
    RunningValueForWrite& operator=(const RunningValueForWrite&) = delete;
    void Keep() { kept_ = true; }

  private:
    std::string jsonKey_;
    bool kept_ = false;
};

std::map<std::string, nlohmann::json> ChosenValues() {
    RunningValues& values = RunningValuesRef();
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(values.Mutex);
    return values.Path == path ? values.Chosen : std::map<std::string, nlohmann::json>();
}

// What a whole image settles once it is on disk: the pending keys it replaces, the running values of the keys it keeps,
// and the Preferences choices made before it. A whole image of the live config ends a choice whatever value it
// carries: the live key may have moved on since (a pane switch sets the tracker type), and the file then holds the
// newer value.
struct Settled {
    std::vector<std::string> Keys;
    std::map<std::string, nlohmann::json> Running; // a kept key's value in the image: what this process runs
    std::map<std::string, nlohmann::json> Choices;
};

// `j` was built from a whole image. Where it still carries the stale value, the image never learned of the new
// one: keep the new one. Any other value, or a value the user chose in Preferences, came after the command: it wins
// and the key is settled, but only by `CommitSettledLocked` once `j` is on disk.
void KeepPendingKeysLocked(nlohmann::json& j, Settled& settled) {
    const std::map<std::string, nlohmann::json> chosen = ChosenValues();
    for (const auto& kv : PendingKeysLocked()) {
        nlohmann::json& value = j[kv.first];
        if (chosen.count(kv.first) == 0 && (kv.second.sticky || value == kv.second.stale)) {
            if (!kv.second.sticky) { // the image's value is what runs; it differs only for a choice taken as stale
                settled.Running[kv.first] = value;
            }
            value = kv.second.target;
        } else {
            settled.Keys.push_back(kv.first);
        }
    }
    settled.Choices = chosen;
}

// The image `settled` came from is on disk. A failed write leaves the file as it was, so the table, the running
// values and the choices stay too.
void CommitSettledLocked(const Settled& settled) {
    std::map<std::string, PendingKey>& keys = PendingKeysLocked();
    for (const std::string& key : settled.Keys) {
        keys.erase(key);
        ClearRunningValue(key);
    }
    if (settled.Running.empty() && settled.Choices.empty()) {
        return;
    }
    RunningValues& values = RunningValuesRef();
    std::lock_guard<std::mutex> lock(values.Mutex);
    for (const auto& kv : settled.Running) {
        const auto it = values.ByKey.find(kv.first);
        if (it != values.ByKey.end()) {
            it->second = kv.second;
        }
    }
    for (const auto& kv : settled.Choices) {
        const auto it = values.Chosen.find(kv.first);
        if (it != values.Chosen.end() && it->second == kv.second) { // a choice made meanwhile waits for its own save
            values.Chosen.erase(it);
        }
    }
}

void BumpSettling(bool open) {
    RunningValues& values = RunningValuesRef();
    bool closed = false;
    {
        std::lock_guard<std::mutex> lock(values.Mutex);
        values.Settling = open ? values.Settling + 1 : values.Settling - 1;
        ++values.Seq;
        closed = values.Settling == 0;
    }
    if (closed) {
        values.Settled.notify_all();
    }
}

// Open from just before a whole-image write that changes running values (`settled`) until `CommitSettledLocked` has
// changed them. `Load` lays the running values over the file it read; inside this window it cannot tell which side
// of the write it read, and could pair a site with the other side's token, so it waits for the window to close
// (ReadWithRunningValues in ConfigManager_Load.cpp).
std::function<void()>& WrittenHookRef() {
    static std::function<void()> s_hook;
    return s_hook;
}

std::function<void()>& KeyWrittenHookRef() {
    static std::function<void()> s_hook;
    return s_hook;
}

class SettleWindow {
  public:
    explicit SettleWindow(const Settled& settled) : open_(!settled.Keys.empty() || !settled.Running.empty()) {
        if (open_) {
            BumpSettling(true);
        }
    }
    ~SettleWindow() {
        if (open_) {
            BumpSettling(false);
        }
    }
    SettleWindow(const SettleWindow&) = delete;
    SettleWindow& operator=(const SettleWindow&) = delete;

    // After the file write landed: retire what it replaces.
    void Commit(const Settled& settled) const {
        if (open_ && WrittenHookRef()) {
            WrittenHookRef()();
        }
        CommitSettledLocked(settled);
    }

  private:
    bool open_;
};

// An image loaded while the config file could not be read was refused. An `Image` write read the file just now, so its
// failure is a new one and always noted; so is a refused annotate edit. The live config is saved again and again, and
// raw-key writes that work in between end the failure episode, so for it the notice is raised once per config file: the
// startup warning already said that this session saves no settings. The caller holds GetConfigRmwMutexRef().
void NoteUnreadableImageRefused(ConsentSource source) {
    static std::string notedPath;
    const std::string path = ConfigManager::GetConfigPath();
    if (source == ConsentSource::Disk && notedPath == path) {
        return;
    }
    if (source == ConsentSource::Disk) {
        notedPath = path;
    }
    LOG_ERROR("ConfigManager: '%s' could not be read when these settings were loaded, so they are defaults and are "
              "not saved over it",
              path.c_str());
    smatchet::config_detail::NoteConfigWriteOutcome(false);
}

// The queued snapshot, when there is one that may be written. One loaded while the config file could not be read is
// dropped: it holds defaults, and kept it would fail every later write that has to carry it (#2646).
bool TakeWritablePendingLocked(TrackerConfig& out) {
    if (!smatchet::config_save_queue::TakePending(out)) {
        return false;
    }
    if (out.FromUnreadableFile) {
        NoteUnreadableImageRefused(ConsentSource::Disk);
        return false;
    }
    return true;
}

// Bytes that are not UTF-8 become U+FFFD, as in the views file.
std::string ReplaceInvalidUtf8(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        std::size_t len = 1;
        const char32_t cp = smatchet::textmatch::DecodeUtf8(s.data() + i, s.size() - i, len);
        if (cp >= smatchet::textmatch::kInvalidByteBase) {
            out += "\xEF\xBF\xBD";
        } else {
            out.append(s, i, len);
        }
        i += (std::max)(len, static_cast<std::size_t>(1));
    }
    return out;
}

// Whole-image tracker write. The caller must already hold GetConfigRmwMutexRef(): every entry
// point below takes it once and then sequences its writes inside that one critical section, which
// is what totally orders a queued snapshot against the caller's own image (#2191).
// Builds the merged config JSON with `configIn`'s tracker image laid over it; writes nothing. Split
// from the write so UpdateConfigJson can fold a queued snapshot and its own keys into ONE file image
// (#2641): two writes let a failed snapshot retry land after the raw write and revert it.
// Returns false, leaving `j` alone, when nothing may be written (#2646): the file exists but cannot be read, or
// `configIn` holds defaults because it could not be read when that image was loaded.
bool ImageToJsonLocked(const TrackerConfig& configIn, ConsentSource consent, nlohmann::json& j) {
    if (configIn.FromUnreadableFile) {
        NoteUnreadableImageRefused(consent);
        return false;
    }
    if (!smatchet::config_detail::LoadConfigWriteBase(j)) {
        return false;
    }
    // Put back any field a capture scenario has temporarily pinned — see RepairedForSave (#2047).
    TrackerConfig config = RepairedForSave(configIn);
    smatchet::jira_backends::PrepareForPersist(config);
    smatchet::config_detail::RestoreSavedOverrides(config);
    if (!smatchet::textmatch::IsValidUtf8(config.JqlQuery)) {
        // Copied from the active view, whose file takes such bytes. Here they would fail every settings save.
        config.JqlQuery = ReplaceInvalidUtf8(config.JqlQuery);
    }
    // While `j` still holds the sites its secrets were saved for.
    smatchet::config_detail::RecordSitesOfKeptSecrets(j, config);

    // Table-driven plain scalar fields (string / bool / int / float). One source-of-truth row
    // per field in kStringFields / kBoolFields / kIntFields / kFloatFields — see LoadScalarFields.
    SaveScalarFields(j, config);

    // The legacy global project scope is no longer persisted. Erase explicitly so any legacy keys
    // carried in from disk via LoadMergedConfigJson() are dropped.
    j.erase("project_key");
    j.erase("plane_project_id");
    // Dual-key on load (`log_tracker_http_bodies` / legacy `log_jira_http_bodies`); on save only
    // the current key is written. Not table-driven for that reason.
    j["log_tracker_http_bodies"] = config.LogTrackerHttpBodies;
    // Smatchet AI assistant, Phase A prime. The legacy exploratory keys ai_model and
    // show_ai_assistant_window pre-date the provider-pluggable schema and are erased here; the
    // new provider-aware keys are written below.
    j.erase("ai_model");
    j.erase("show_ai_assistant_window");
    j["ai_provider_kind"] = config.AiProviderKind;
    j["assistant_history_max_rows"] = config.AssistantHistoryMaxRows;
    {
        // Tunable caps / timeouts (Config/TunableLimits.h). Written in full so every key is discoverable
        // in config.json; unknown keys already on disk are dropped by the rebuild.
        nlohmann::json limits = nlohmann::json::object();
        std::size_t n = 0;
        const smatchet::limits::LimitDescriptor* rows = smatchet::limits::Descriptors(n);
        for (std::size_t i = 0; i < n; ++i) {
            limits[rows[i].key] = config.Limits.*(rows[i].member);
        }
        j["limits"] = std::move(limits);
    }
#if defined(SMATCHET_WITH_WHISPER)
    // Whisper dictation — Phase A schema (additive). Non-secret fields write here; WhisperApiKey
    // is DPAPI-encrypted in SaveSecretsAndPurgeLegacy.
    j["whisper_enabled"] = config.WhisperEnabled;
    j["whisper_setup_completed"] = config.WhisperSetupCompleted;
    j["whisper_setup_choice"] = config.WhisperSetupChoice;
    j["whisper_mode"] = config.WhisperMode;
    j["whisper_model"] = config.WhisperModel;
    j["whisper_hotkey"] = config.WhisperHotkey;
    j["whisper_consent_timestamp_sec"] = config.WhisperConsentTimestampSec;
    // Phase F — language / trim / max-clip / auto-send. All additive; no schema bump.
    j["whisper_language"] = config.WhisperLanguage;
    j["whisper_trim"] = config.WhisperTrim;
    j["whisper_max_clip_sec"] = config.WhisperMaxClipSec;
    j["whisper_auto_send_on_punctuation"] = config.WhisperAutoSendOnPunctuation;
#endif
    j["mcp_export_fields"] = config.McpExportFields;
    j["quick_comment_templates"] = config.QuickCommentTemplates;
    SaveLuaConsentFields(j, config, consent);
    j["toolbar"] = config.Toolbar;
    j["keybindings"] = config.Keybindings;
    j["migrated_bugreport_hotkey_v1"] = config.MigratedBugReportHotkeyV1;
    j["migrated_menu_shortcuts_v1"] = config.MigratedMenuShortcutsV1;
    j["migrated_menu_shortcuts_v2"] = config.MigratedMenuShortcutsV2;
    j["migrated_quick_create_hotkey_v1"] = config.MigratedQuickCreateHotkeyV1;
    j["migrated_gesture_keys_v1"] = config.MigratedGestureKeysV1;
    j["migrated_action_keys_v1"] = config.MigratedActionKeysV1;
    j["migrated_tab_keys_v1"] = config.MigratedTabKeysV1;
    j["migrated_grid_column_keys_v1"] = config.MigratedGridColumnKeysV1;
    j["migrated_table_column_keys_v1"] = config.MigratedTableColumnKeysV1;
    j["migrated_global_keys_v1"] = config.MigratedGlobalKeysV1;
    j["migrated_shortcuts_help_v1"] = config.MigratedShortcutsHelpV1;
    j["migrated_grid_search_focus_hotkey_v1"] = config.MigratedGridSearchFocusHotkeyV1;
    j["migrated_multi_hotkey_zoom_v1"] = config.MigratedMultiHotkeyZoomV1;
    j["migrated_multi_hotkey_zoom_v2"] = config.MigratedMultiHotkeyZoomV2;
    j["migrated_multi_hotkey_zoom_v3"] = config.MigratedMultiHotkeyZoomV3;
    j["repaired_migrated_chord_collisions_v1"] = config.RepairedMigratedChordCollisionsV1;
    j["annotate_comment_templates"] = config.AnnotateCommentTemplates;
    j["description_templates"] = config.DescriptionTemplates;
    j["duration_suggestions"] = config.DurationSuggestions;
    j["worklog_comment_templates"] = config.WorkLogCommentTemplates;
    j["layout_schema_version"] = config.LayoutSchemaVersion;
    j["font_size_pt"] = config.FontSizePt;

    SaveEnumFields(j, config);

    j.erase("mcp_server_window_layout_valid");
    j.erase("mcp_server_window_x");
    j.erase("mcp_server_window_y");
    j.erase("mcp_server_window_w");
    j.erase("mcp_server_window_h");

    SaveInheritFieldIds(j, config);
    SaveSecretsAndPurgeLegacy(j, config);
    SaveJiraBackendExtras(j, config);
    return true;
}

bool BuildTrackerConfigJsonLocked(const TrackerConfig& configIn, ConsentSource consent, Settled& settled,
                                  nlohmann::json& j) {
    if (!ImageToJsonLocked(configIn, consent, j)) {
        return false;
    }
    // An Update image was read from the file, so it has the new values; its retry too.
    if (consent == ConsentSource::Disk && !configIn.FromFileUpdate) {
        KeepPendingKeysLocked(j, settled);
    }
    return true;
}

bool WriteTrackerConfigLocked(const TrackerConfig& configIn, ConsentSource consent = ConsentSource::Disk) {
    Settled settled;
    nlohmann::json j;
    bool ok = false;
    if (BuildTrackerConfigJsonLocked(configIn, consent, settled, j)) {
        const SettleWindow window(settled);
        ok = ConfigManager::WriteConfigJson(j);
        if (ok) {
            window.Commit(settled);
        }
    }

    // Invalidate the cache only after the new file has been written, still under the
    // read-modify-write lock. Clearing the flag before the write left a window in which a racing
    // Load could re-populate the cache from the pre-save file and leave that stale entry marked
    // valid after the new file landed, so every later Load returned old data.
    ConfigManager::InvalidateCache();
    if (ok) {
        smatchet::config_detail::ForgetPublishedReadOnlyIfSaved(j); // after the line above: `Load` has it from the file
    }
    return ok;
}

// Write the worker's queued snapshot, if one is waiting, as the FIRST write of the enclosing RMW
// critical section. Exactly one take per drain, never a loop: a snapshot enqueued after this point
// is by definition newer than the caller's image, so leaving it for the worker is correct — and a
// loop could be starved indefinitely by a busy enqueuer while holding the write lock.
// Returns true when a snapshot was taken and its write FAILED, leaving it in `failed`: the caller
// decides, still under the lock, whether it goes back to the worker (#2641, TrackerConfigSaveQueue.h).
bool DrainPendingTrackerLocked(TrackerConfig& failed) {
    TrackerConfig pending;
    if (TakeWritablePendingLocked(pending) && !WriteTrackerConfigLocked(pending)) {
        failed = std::move(pending);
        return true;
    }
    return false;
}

} // namespace

void ConfigManager::Save(const TrackerConfig& configIn) {
    // Serialize the whole read-modify-write so a concurrent writer (the config-save worker, or
    // SaveAnnotateAnalysis on another thread) can't lose-update. Distinct from GetIoMutexRef that
    // WriteConfigJson holds internally — no recursive-lock deadlock.
    std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
    TrackerConfig failedPending;
    const bool pendingFailed = DrainPendingTrackerLocked(failedPending);
    // A failed queued snapshot needs no hand-back on either non-throwing branch: `configIn` is the newer whole
    // image of the same live object (see the header), so it supersedes the snapshot when it lands,
    // and it is what goes back to the worker when it does not.
    bool ok = false;
    try {
        ok = WriteTrackerConfigLocked(configIn);
    } catch (...) { // catch-all-ok: rethrown; only keeps the failed queued snapshot on the way out.
        // `configIn` itself cannot be serialized, so it is no retry candidate; the snapshot it would
        // have superseded is (#2641).
        if (pendingFailed) {
            smatchet::config_save_queue::RequeueFailed(failedPending, /*newChange=*/false);
        }
        throw;
    }
    if (!ok && !configIn.FromUnreadableFile) {
        // Repaired now: the owner of a pinned field may be gone by the time of the retry (#3078).
        smatchet::config_save_queue::RequeueFailed(RepairedForSave(configIn), /*newChange=*/true);
    } else if (!ok && pendingFailed) {
        // `configIn` holds defaults and is never written (#2646), so it supersedes nothing: keep the snapshot.
        smatchet::config_save_queue::RequeueFailed(failedPending, /*newChange=*/false);
    }
}

namespace smatchet {
namespace config_detail {

bool SaveSecretMigration(const TrackerConfig& migrated, const nlohmann::json& readFrom) {
    std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
    TrackerConfig pending;
    if (TakeWritablePendingLocked(pending)) {
        if (!WriteTrackerConfigLocked(pending)) {
            smatchet::config_save_queue::RequeueFailed(pending,
                                                       /*newChange=*/false); // #2641: keep the user's change queued
        }
        return false;
    }
    if (ConfigManager::LoadMergedConfigJson() != readFrom) {
        LOG_INFO("ConfigManager: the config file changed since it was read; the secret migration waits for the "
                 "next load");
        return false;
    }
    // `migrated` was read from the file, so it says nothing about what the live config holds: the pending keys stay.
    // A failed write leaves the file as it was, so the migration is not done: it runs again next load.
    nlohmann::json j;
    const bool ok = ImageToJsonLocked(migrated, ConsentSource::Disk, j) && ConfigManager::WriteConfigJson(j);
    ConfigManager::InvalidateCache();
    return ok;
}

bool ApplyRunningValues(nlohmann::json& j, std::uint64_t* seq) {
    const std::string path = ConfigManager::GetConfigPath();
    RunningValues& values = RunningValuesRef();
    std::lock_guard<std::mutex> lock(values.Mutex);
    if (seq != nullptr) {
        *seq = values.Seq;
    }
    if (values.ByKey.empty() || values.Path != path) {
        return false;
    }
    for (const auto& kv : values.ByKey) {
        j[kv.first] = kv.second;
    }
    return true;
}

void SetSettleWindowWrittenHookForTest(std::function<void()> hook) { WrittenHookRef() = std::move(hook); }

void SetKeyWrittenHookForTest(std::function<void()> hook) { KeyWrittenHookRef() = std::move(hook); }

std::uint64_t RunningValuesSeq(bool& settling) {
    RunningValues& values = RunningValuesRef();
    std::lock_guard<std::mutex> lock(values.Mutex);
    settling = values.Settling != 0;
    return values.Seq;
}

std::uint64_t WaitForSettledRunningValues(std::chrono::steady_clock::time_point deadline, bool& settled) {
    RunningValues& values = RunningValuesRef();
    std::unique_lock<std::mutex> lock(values.Mutex);
    settled = values.Settled.wait_until(lock, deadline, [&values] { return values.Settling == 0; });
    return values.Seq;
}

bool HasRunningValues() {
    nlohmann::json probe = nlohmann::json::object();
    return ApplyRunningValues(probe);
}

} // namespace config_detail
} // namespace smatchet

namespace {

// The body of UpdateConfigJson; the caller holds GetConfigRmwMutexRef(). `takePending` false: the caller already
// wrote the queued snapshot in this critical section, and one queued since is newer than its own write.
bool UpdateConfigJsonLocked(const std::function<void(nlohmann::json&)>& mutate, bool takePending = true) {
    bool ok = false;
    nlohmann::json j;
    // A queued snapshot and this call's keys go to disk as ONE image, snapshot first then
    // `mutate`, the same result as draining then writing. Never two writes: if the snapshot's
    // write failed and were handed back while this call's write landed, its retry (a whole
    // tracker image) would revert any tracker key `mutate` set, e.g. config.set (#2191, #2641).
    TrackerConfig pending;
    const bool hasPending = takePending && TakeWritablePendingLocked(pending);
    Settled settled;
    std::unique_ptr<SettleWindow> window;
    try {
        const bool haveBase = hasPending ? BuildTrackerConfigJsonLocked(pending, ConsentSource::Disk, settled, j)
                                         : smatchet::config_detail::LoadConfigWriteBase(j);
        if (haveBase) {
            if (mutate) {
                mutate(j);
            }
            window = std::make_unique<SettleWindow>(settled);
            ok = ConfigManager::WriteConfigJson(j);
        }
    } catch (...) { // catch-all-ok: rethrown below; only puts the taken snapshot back on the way out.
        // The throw (e.g. a raw value that is not valid UTF-8 failing the dump) belongs to this call,
        // not to the snapshot taken above: write the snapshot on its own, so a bad key never costs
        // the user's queued settings change (#2641).
        if (hasPending) {
            try {
                if (!WriteTrackerConfigLocked(pending)) {
                    smatchet::config_save_queue::RequeueFailed(pending, /*newChange=*/false);
                }
            } catch (const std::exception& ex) {
                LOG_ERROR("ConfigManager: a queued settings snapshot could not be serialized and is dropped: %s",
                          ex.what());
            } catch (...) { // catch-all-ok: logged; the original exception is what propagates.
                LOG_ERROR("ConfigManager: a queued settings snapshot could not be serialized and is dropped");
            }
        }
        throw;
    }
    if (ok) {
        window->Commit(settled);
    }
    window.reset();
    if (!ok && hasPending) {
        // Nothing landed, so the snapshot's later write reverts nothing; this call reports false.
        smatchet::config_save_queue::RequeueFailed(pending, /*newChange=*/false);
    }
    ConfigManager::InvalidateCache();
    if (ok && hasPending) {
        smatchet::config_detail::ForgetPublishedReadOnlyIfSaved(j); // the live config's own value landed
    }
    return ok;
}

} // namespace

bool ConfigManager::UpdateConfigJson(const std::function<void(nlohmann::json&)>& mutate) {
    std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
    return UpdateConfigJsonLocked(mutate);
}

bool ConfigManager::SetConfigKey(const std::string& jsonKey, const nlohmann::json& value, KeyEffect effect,
                                 KeyWrite* outWrite, const std::uint64_t* choiceMark) {
    static std::uint64_t lastNumber = 0; // guarded by the write lock, so numbers follow the order of the file writes
    std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
    if (jsonKey == kReadOnlyKey) {
        smatchet::config_detail::NoteReadOnlyChosen(); // before the write: the first connection may come meanwhile
    }
    // A queued snapshot is a copy of the live config newer than the file. Write it first, so the value read below is
    // the one the live config holds.
    TrackerConfig failedPending;
    if (DrainPendingTrackerLocked(failedPending)) {
        smatchet::config_save_queue::RequeueFailed(failedPending, /*newChange=*/false);
        return false; // the disk refuses writes; the worker retries the snapshot
    }
    // A key set twice keeps its first stale value: the live config still holds that one. Otherwise take it from a
    // loaded image, not the raw file, which may lack the key or be overridden by the environment.
    std::map<std::string, PendingKey>& keys = PendingKeysLocked();
    const auto known = keys.find(jsonKey);
    const bool isKnown = known != keys.end();
    nlohmann::json stale;
    if (isKnown) {
        stale = known->second.stale;
    } else {
        nlohmann::json image;
        if (!ImageToJsonLocked(smatchet::config_detail::LoadTrackerConfigForUpdate(), ConsentSource::Disk, image)) {
            return false; // the file cannot be read, so neither the old value nor a safe write base is known
        }
        stale = image[jsonKey];
    }
    // What the process runs. Not `stale` once an earlier command took a choice not saved yet as its stale value.
    nlohmann::json runs = stale;
    if (effect == KeyEffect::Restart && isKnown) {
        RunningValueOf(jsonKey, runs);
    }
    { // a Preferences choice not saved yet is what the live config holds, so a snapshot carries it
        const std::map<std::string, nlohmann::json> chosen = ChosenValues();
        const auto choice = chosen.find(jsonKey);
        if (choice != chosen.end()) {
            stale = choice->second;
        }
    }
    if (choiceMark != nullptr && IsChosenAfter(jsonKey, *choiceMark)) {
        LOG_INFO("ConfigManager: '%s' was changed in Preferences after the command, so the command's value is not used",
                 jsonKey.c_str());
        return true;
    }
    // Before the write, so no `Load` in between takes the new value. `Load` keeps the saved value until the choice's
    // own save lands (CommitSettledLocked), as it would without this command.
    std::unique_ptr<RunningValueForWrite> running;
    if (effect == KeyEffect::Restart && !isKnown) {
        running = std::make_unique<RunningValueForWrite>(jsonKey, runs);
    }
    // A snapshot queued since the drain above is newer than `stale`; taking it here would let it settle the key
    // before this write, so it waits for the worker.
    if (!UpdateConfigJsonLocked(
            [&](nlohmann::json& j) {
                smatchet::config_detail::RecordSecretSiteBeforeChange(j, jsonKey);
                j[jsonKey] = value;
                if (jsonKey == kReadOnlyKey) {
                    j["read_only_mode_first_run"] = false; // the user's own choice from now on (#2952)
                }
            },
            /*takePending=*/false)) {
        return false;
    }
    if (running) {
        running->Keep();
    }
    if (jsonKey == kReadOnlyKey) {
        smatchet::config_detail::ForgetPublishedReadOnly(); // this choice is newer
    }
    // This write is newer than a Preferences choice still waiting for its save, but not than one made after the command
    // was queued: that one's save finds another value than `stale` and wins.
    if (choiceMark == nullptr || !IsChosenAfter(jsonKey, *choiceMark)) {
        DropChoice(jsonKey);
    }
    const std::uint64_t number = ++lastNumber;
    // A file-only key is kept even when the value matches the old one: the live config's copy (the active view's query)
    // may differ, and a whole save would write that. A restart key written to the value the process runs is done, but
    // not one written to a choice not saved yet: `Load` gets that with the rest of its save.
    if (effect == KeyEffect::Restart && stale == value && runs == value) {
        ClearRunningValue(jsonKey);
        keys.erase(jsonKey);
        InvalidateCache(); // a load since the write's own invalidation may have cached the running value
    } else {
        PendingKey& entry = keys[jsonKey];
        entry.stale = std::move(stale);
        entry.target = value;
        entry.number = number;
        entry.sticky = effect == KeyEffect::FileOnly;
    }
    if (outWrite != nullptr) {
        if (KeyWrittenHookRef()) {
            KeyWrittenHookRef()();
        }
        outWrite->Image = smatchet::config_detail::LoadTrackerConfigForUpdate();
        // An image of defaults must not reach the live config. Without its key and number, ApplyKeyWrite changes
        // nothing and the entry above keeps the written value in the file.
        if (!outWrite->Image.FromUnreadableFile) {
            outWrite->JsonKey = jsonKey;
            outWrite->Number = number;
        }
    }
    return true;
}

namespace {

// The file's values while `Load` holds values back, kept until the next invalidation like `Load`'s own cache.
struct SavedImageCache {
    std::mutex Mutex; // leaf, taken under the config cache mutex
    std::uint64_t Generation = 0;
    bool Valid = false;
    TrackerConfig Config;
};

SavedImageCache& SavedImageCacheRef() {
    static SavedImageCache cache;
    return cache;
}

} // namespace

namespace {

bool CacheBehindFile() {
    std::lock_guard<std::mutex> lock(smatchet::config_detail::GetCacheMutexRef());
    return smatchet::config_detail::GetCacheBehindFileRef();
}

} // namespace

TrackerConfig ConfigManager::LoadSaved() {
    // `config.get` runs on the UI thread, so this reads the file only when a write has changed it since the last read,
    // as `Load` does, and never under the write lock. With nothing held back, `Load` gives the file's values; a cold
    // `Load` that migrates a legacy secret is the one case that still takes the write lock, once.
    if (!smatchet::config_detail::HasRunningValues() && !CacheBehindFile()) {
        return Load();
    }
    SavedImageCache& cache = SavedImageCacheRef();
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(smatchet::config_detail::GetCacheMutexRef());
        generation = smatchet::config_detail::GetConfigCacheGenerationRef();
        std::lock_guard<std::mutex> cacheLock(cache.Mutex);
        if (cache.Valid && cache.Generation == generation) {
            TrackerConfig kept = cache.Config;
            smatchet::config_detail::ApplyPublishedReadOnly(kept); // its save is on the way
            return kept;
        }
    }
    TrackerConfig saved = smatchet::config_detail::LoadTrackerConfigForUpdate();
    std::lock_guard<std::mutex> lock(smatchet::config_detail::GetCacheMutexRef());
    // Kept only when no write came since the read began. Defaults for an unreadable file are kept too, so this never
    // reads a file that does not answer again and again; a `Load` that reads it after all moves the generation on.
    if (smatchet::config_detail::GetConfigCacheGenerationRef() == generation) {
        std::lock_guard<std::mutex> cacheLock(cache.Mutex);
        cache.Generation = generation;
        cache.Valid = true;
        cache.Config = saved;
    }
    smatchet::config_detail::ApplyPublishedReadOnly(saved);
    return saved;
}

std::uint64_t ConfigManager::ChoiceMark() {
    RunningValues& values = RunningValuesRef();
    std::lock_guard<std::mutex> lock(values.Mutex);
    return values.Choices;
}

void ConfigManager::ChooseConfigKeys(const TrackerConfig& live, const std::vector<std::string>& jsonKeys) {
    if (jsonKeys.empty()) {
        return;
    }
    TrackerConfig persisted = RepairedForSave(live); // the values a save of `live` writes, sanitized as it does
    smatchet::jira_backends::PrepareForPersist(persisted);
    smatchet::config_detail::RestoreSavedOverrides(persisted);
    nlohmann::json saved = nlohmann::json::object();
    smatchet::config_detail::SaveScalarFields(saved, persisted);
    saved["log_tracker_http_bodies"] = persisted.LogTrackerHttpBodies; // in no field table, see ImageToJsonLocked
    RunningValues& values = RunningValuesRef();
    const std::string path = GetConfigPath();
    {
        std::lock_guard<std::mutex> lock(values.Mutex);
        UsePathLocked(values, path);
        for (const std::string& key : jsonKeys) {
            const auto it = saved.find(key);
            if (it == saved.end()) {
                LOG_ERROR("ConfigManager: ChooseConfigKeys does not know the key '%s'", key.c_str());
                continue;
            }
            values.Chosen[key] = *it;
            values.ChosenAt[key] = ++values.Choices;
        }
    }
}

namespace {

void CopyWrittenKey(const ConfigManager::KeyWrite& write, TrackerConfig& to) {
    ConfigManager::CopyConfigKey(write.JsonKey, write.Image, to);
    if (write.JsonKey == kReadOnlyKey) {
        to.ReadOnlyModeFirstRun = write.Image.ReadOnlyModeFirstRun;
    }
    smatchet::config_detail::NoteKeySaved(write.JsonKey, write.Image, to);
}

} // namespace

ConfigManager::KeyApply ConfigManager::ApplyKeyWrite(const KeyWrite& write, TrackerConfig* live) {
    // One critical section for the live copy, the queued snapshot and the table: a key written in between would
    // otherwise record a stale value that the live config no longer has.
    // `try_lock`, because the holder may be writing the file and this is the UI thread.
    std::unique_lock<std::mutex> rmwLock(GetConfigRmwMutexRef(), std::try_to_lock);
    if (!rmwLock.owns_lock()) {
        return KeyApply::Busy;
    }
    std::map<std::string, PendingKey>& keys = PendingKeysLocked();
    const auto it = keys.find(write.JsonKey);
    if (it == keys.end() || it->second.number != write.Number) {
        return KeyApply::Superseded;
    }
    if (live != nullptr && ChosenValues().count(write.JsonKey) != 0) {
        return KeyApply::Superseded; // chosen since; the save that carries the choice settles the entry
    }
    keys.erase(it);
    if (live != nullptr) {
        CopyWrittenKey(write, *live);
        smatchet::config_save_queue::PatchPending([&write](TrackerConfig& queued) { CopyWrittenKey(write, queued); });
    }
    return KeyApply::Applied;
}

bool ConfigManager::ReadForReload(ReloadImage& out) {
    {
        // What the user changed a moment ago is newer than the file. When it cannot be written, adopting the file's
        // values would undo it.
        std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
        TrackerConfig failedPending;
        if (DrainPendingTrackerLocked(failedPending)) {
            smatchet::config_save_queue::RequeueFailed(failedPending, /*newChange=*/false);
            return false;
        }
    }
    {
        // The cached image stays: a tracker call must not reach a hand-edited site, or send a hand-edited token to the
        // old one, while the window still shows the old settings. LoadSaved reads the file again.
        std::lock_guard<std::mutex> lock(smatchet::config_detail::GetCacheMutexRef());
        out.Generation = ++smatchet::config_detail::GetConfigCacheGenerationRef();
        smatchet::config_detail::GetCacheBehindFileRef() = smatchet::config_detail::GetHasCachedConfigRef();
    }
    out.Saved = smatchet::config_detail::LoadTrackerConfigForUpdate();
    if (out.Saved.FromUnreadableFile) {
        return false;
    }
    // A file with a typing error loads as defaults; those must not replace the running settings.
    return smatchet::config_detail::ReadConfigFile(GetConfigPath()).State !=
           smatchet::config_detail::ConfigFileState::Damaged;
}

namespace {

// Copies the file's value of each key. Read-only mode is only ever turned on here: turning it off needs the
// confirmation config.set asks for. True when `to` keeps a read-only mode the file does not have.
bool AdoptKeys(const TrackerConfig& saved, const std::vector<std::string>& jsonKeys, TrackerConfig& to,
               std::vector<std::string>* outChanged) {
    bool keptReadOnly = false;
    for (const std::string& key : jsonKeys) {
        if (key == kReadOnlyKey) {
            if (to.ReadOnlyMode && !saved.ReadOnlyMode) {
                keptReadOnly = true;
                continue;
            }
            to.ReadOnlyModeFirstRun = to.ReadOnlyModeFirstRun && saved.ReadOnlyModeFirstRun;
        }
        const bool changed = ConfigManager::CopyConfigKey(key, saved, to);
        smatchet::config_detail::NoteKeySaved(key, saved, to); // after the copy: it records the value in use
        if (changed && outChanged != nullptr) {
            outChanged->push_back(key);
        }
    }
    return keptReadOnly;
}

} // namespace

ConfigManager::KeyApply ConfigManager::AdoptSavedKeys(const ReloadImage& image,
                                                      const std::vector<std::string>& jsonKeys, TrackerConfig* live,
                                                      std::vector<std::string>& outChanged) {
    std::unique_lock<std::mutex> rmwLock(GetConfigRmwMutexRef(), std::try_to_lock);
    if (!rmwLock.owns_lock()) {
        return KeyApply::Busy;
    }
    bool queued = false;
    smatchet::config_save_queue::PatchPending([&queued](TrackerConfig&) { queued = true; });
    if (queued) {
        return KeyApply::Superseded;
    }
    bool keptReadOnly = false;
    {
        std::lock_guard<std::mutex> lock(smatchet::config_detail::GetCacheMutexRef());
        if (smatchet::config_detail::GetConfigCacheGenerationRef() != image.Generation) {
            return KeyApply::Superseded;
        }
        if (smatchet::config_detail::GetHasCachedConfigRef() &&
            !smatchet::config_detail::GetCachedConfigRef().FromUnreadableFile) {
            keptReadOnly = AdoptKeys(image.Saved, jsonKeys, smatchet::config_detail::GetCachedConfigRef(), nullptr);
        }
    }
    const bool wasReadOnly = live != nullptr && live->ReadOnlyMode;
    if (live != nullptr) {
        keptReadOnly = AdoptKeys(image.Saved, jsonKeys, *live, &outChanged) || keptReadOnly;
    }
    if (keptReadOnly) {
        LOG_WARN("config.reload: the file turns read-only mode off, which a reload does not do. Use config.set "
                 "readOnlyMode off.");
    }
    if (keptReadOnly || (live != nullptr && live->ReadOnlyMode && !wasReadOnly)) {
        // Over an older unsaved "off" as well. Keeping the mode on is not the user's choice of it (#2952).
        smatchet::config_detail::PublishReadOnly(true, /*chosen=*/!keptReadOnly);
    }
    return KeyApply::Applied;
}

void ConfigManager::FlushPendingTrackerSave() {
    std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
    TrackerConfig failedPending;
    if (DrainPendingTrackerLocked(failedPending)) {
        smatchet::config_save_queue::RequeueFailed(failedPending, /*newChange=*/false); // #2641: the worker retries it
    }
}

namespace {

// After a failed Update: `cfg` settled Lua consent and the file does not hold that yet. A file that
// already does owes nothing, and if it is lost its approvals are lost too (NoteLuaConsentInitialized).
void NoteConsentIfNewlySettled(const TrackerConfig& cfg, const TrackerConfig& consentOnDisk) {
    if (cfg.FromUnreadableFile) {
        return; // what the file holds is unknown, so nothing is known to be newly settled (#2646)
    }
    if (cfg.LuaScriptConsentInitialized && !consentOnDisk.LuaScriptConsentInitialized) {
        smatchet::config_detail::NoteLuaConsentInitialized(ConfigManager::GetConfigPath());
    }
}

} // namespace

TrackerConfig ConfigManager::Update(const std::function<void(TrackerConfig&)>& mutate, bool* outStored) {
    if (outStored != nullptr) {
        *outStored = false;
    }
    if (!mutate) {
        return Load();
    }
    std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
    // Order matters: flush the queued snapshot FIRST, then read, so the image we mutate already
    // contains it. Reading before the flush would mutate a pre-snapshot image and write it back on
    // top — the same revert #2191 is about, with the two writers swapped.
    TrackerConfig failedPending;
    const bool pendingFailed = DrainPendingTrackerLocked(failedPending);
    TrackerConfig cfg;
    TrackerConfig consentOnDisk; // only its Lua consent fields are used
    bool ok = false;
    try {
        cfg = smatchet::config_detail::LoadTrackerConfigForUpdate();
        // While a failed write still owes "initialized", this write stores it whatever the file or `mutate` says.
        const bool owesInitialized = smatchet::config_detail::IsLuaConsentInitializedNoted(GetConfigPath());
        cfg.LuaScriptConsentInitialized = cfg.LuaScriptConsentInitialized || owesInitialized;
        CopyLuaConsentFields(cfg, consentOnDisk);
        mutate(cfg);
        cfg.LuaScriptConsentInitialized = cfg.LuaScriptConsentInitialized || owesInitialized;
        ok = WriteTrackerConfigLocked(cfg, ConsentSource::Image);
    } catch (...) { // catch-all-ok: rethrown; keeps settled consent and the failed queued snapshot on the way out.
        NoteConsentIfNewlySettled(cfg, consentOnDisk);
        // This call failed on its own; the user's queued change must not go with it (#2641).
        if (pendingFailed) {
            smatchet::config_save_queue::RequeueFailed(failedPending, /*newChange=*/false);
        }
        throw;
    }
    if (outStored != nullptr) {
        *outStored = ok;
    }
    if (!ok) {
        // A consent change is never retried: the caller was told it was not stored (`outStored`), and
        // a file without the consent keys takes them from the retried image (SaveLuaConsentFields).
        // "Initialized" is the exception: WriteConfigJson stores it with the next consent keys written.
        NoteConsentIfNewlySettled(cfg, consentOnDisk);
        CopyLuaConsentFields(consentOnDisk, cfg);
    }
    if (pendingFailed) {
        // The snapshot never landed, so `cfg` (read from disk) lacks it. Queue it back with this
        // mutation applied (`mutate` is plain field assignment, see the header), so its later write
        // is the same image a successful drain-then-update would have left (#2641).
        // Consent fields: what this call stored, else the snapshot's own. Never the disk image's when
        // the write failed: a lost config file reads as defaults, which hold no approvals.
        TrackerConfig consentToKeep;
        CopyLuaConsentFields(ok ? cfg : failedPending, consentToKeep);
        mutate(failedPending);
        CopyLuaConsentFields(consentToKeep, failedPending);
        smatchet::config_save_queue::RequeueFailed(failedPending, /*newChange=*/true);
        failedPending.FromFileUpdate = false; // the caller's copy is an ordinary image
        return failedPending; // the image the config converges to, not the disk image that lacks the snapshot
    }
    if (!ok && !cfg.FromUnreadableFile) { // such an image holds defaults: never retry it over the user's file (#2646)
        // Nothing was queued and this write failed: hand the mutated image to the worker to retry.
        TrackerConfig retry = RepairedForSave(cfg);
        retry.FromFileUpdate = true;
        smatchet::config_save_queue::RequeueFailed(retry, /*newChange=*/true);
    }
    return cfg;
}

bool ConfigManager::SaveAnnotateAnalysis(const AnnotateAnalysisConfig& b) {
    // Serialize the read-modify-write (see ConfigManager::Save for rationale + lock-order note).
    std::lock_guard<std::mutex> rmwLock(GetConfigRmwMutexRef());
    if (b.FromUnreadableFile) { // defaults, not the user's annotate settings (#2646)
        // Always noted: an annotate save carries a change that is now lost, and the startup warning speaks for the main
        // config.
        NoteUnreadableImageRefused(ConsentSource::Image);
        return false;
    }
    nlohmann::json j;
    if (!smatchet::config_detail::LoadConfigWriteBase(j)) {
        return false; // the file exists but cannot be read: a write would replace everything in it (#2646)
    }
    nlohmann::json ba = nlohmann::json::object();
    ba["p4_exe"] = b.P4Executable;
    ba["p4vc_exe"] = b.P4VcExecutable;
    ba["timelapse_cmd"] = b.TimelapseCommandTemplate;
    ba["change_cmd"] = b.ChangeCommandTemplate;
    ba["ai_chat_url"] = b.AiChatUrl;
    ba["default_max_frames"] = b.DefaultMaxFrames;
    ba["cl_cache_max"] = b.ChangelistCacheMaxEntries;
    ba["show_raw_callstack"] = b.ShowRawCallstack;
    ba["callstack_jira_field_id"] = b.CallstackTrackerFieldId;
    ba["last_found_cl_jira_field_id"] = b.LastFoundClTrackerFieldId;
    ba["last_occurrences_jira_field_id"] = b.LastOccurrencesTrackerFieldId;
    ba["default_ignore_keywords"] = nlohmann::json::array();
    for (const auto& kw : b.DefaultIgnoreKeywords) {
        ba["default_ignore_keywords"].push_back(kw);
    }
    ba["path_remaps"] = nlohmann::json::array();
    for (const auto& r : b.PathRemaps) {
        ba["path_remaps"].push_back(nlohmann::json{{"from", r.FromPrefix}, {"to", r.ToPrefix}});
    }
    nlohmann::json uc = nlohmann::json::object();
    auto putRgba = [&uc](const char* key, const float* v) {
        uc[key] = nlohmann::json::array({v[0], v[1], v[2], v[3]});
    };
    putRgba("status_info", b.UiColors.StatusInfo);
    putRgba("status_error", b.UiColors.StatusError);
    putRgba("status_warning", b.UiColors.StatusWarning);
    putRgba("find_highlight", b.UiColors.FindHighlight);
    putRgba("text_disabled", b.UiColors.TextDisabled);
    putRgba("import_existing", b.UiColors.ImportExisting);
    putRgba("cl_tooltip_title", b.UiColors.ClTooltipTitle);
    ba["ui_colors"] = std::move(uc);
    j["annotate_analysis"] = std::move(ba);
    return WriteConfigJson(j);
}
