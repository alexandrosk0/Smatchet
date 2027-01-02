#ifndef SMATCHET_CONFIG_MANAGER_INTERNAL_H
#define SMATCHET_CONFIG_MANAGER_INTERNAL_H

// Implementation-detail header shared by the three ConfigManager TUs
// (`ConfigManager.cpp`, `ConfigManager_PathUtils.cpp`, `ConfigManager_Views.cpp`).
// Not part of the public surface — never include from `Source/Core/include/` headers
// or non-ConfigManager .cpp files.
// All helpers live under `smatchet::config_detail` so the linker symbols stay
// segregated from any other "Utf8ToWide" / "FileExists" that the project may
// grow elsewhere. The defining TU is `ConfigManager_PathUtils.cpp`.

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "ConfigManager.h" // for TrackerConfig (used by GetCachedConfigRef)
#include "FileIo.h"
#include "Logger.h"

#include <nlohmann/json.hpp>

namespace smatchet {
namespace config_detail {

// -------- path / filesystem helpers --------------------------------------------------

#if defined(_WIN32)
std::wstring Utf8ToWide(const std::string& s);
#endif

std::string NormalizeDirectoryPath(const std::string& baseDir);

// Where the user-wide agents.md is by default: in the shared data folder. Always UTF-8, because the loader opens it
// as that and a save writes it as JSON, which refuses anything else. Empty when no such path can be formed.
std::string DefaultAgentsMdPath();

// Defense-in-depth: pure, side-effect-free strip of every CR (\r), LF (\n), and NUL (\0) from a
// config value. Applied at the config PERSIST site (ConfigManager::Save) to the header-bound string
// fields (API keys, base URLs, MCP auth token) so a value that round-trips through disk — e.g. one
// injected via the MCP `config.set` or Lua-config write paths — can never carry the control
// characters used to smuggle extra HTTP headers when the value is later spliced into a request
// (behind the use-site strip in AiAssistantController::BuildClientConfig).
std::string SanitizeConfigStringValue(const std::string& value);

// Defense-in-depth (security backlog 2026-06-15): apply SanitizeConfigStringValue to every present
// header/URL-bound string key of a config JSON object, in place. Called from
// ConfigManager::WriteConfigJson — the single config-write chokepoint every writer funnels through
// (ConfigManager::Save, the MCP `config.set` command, and the Lua layout writer) — so a control
// character injected via the config.set / Lua direct-write paths (which bypass Save's per-field
// sanitize) can never reach disk. Covered keys: domain, plane_url, plane_workspace_slug, ai_base_url,
// ai_ollama_base_url, ai_deepseek_base_url. Absent keys are left absent (never inserted); non-string values are left
// untouched. Idempotent. The use-site strip in the tracker / AI clients stays the primary guard.
void SanitizeHeaderBoundConfigKeys(nlohmann::json& j);

bool EnsureDirectoryExists(const std::string& path);
void CreateDirectories(const std::string& rawPath);
void EnsureParentDirectoryForFile(const std::string& path);
bool FileExists(const std::string& path);

// -------- reading a config-folder JSON file --------------------------------------------

// Why a read gave no usable JSON object. "No file" and "a file that could not be read" must never look the same to a
// writer: the write replaces the whole file, so a base of `{}` for a file that exists loses everything in it (#2646).
enum class ConfigFileState {
    Missing,    // there is no such file
    Loaded,     // Json is its content
    Damaged,    // read in full, but it is not a JSON object; Raw holds its bytes (empty for an empty file)
    Unreadable, // it exists and its content is unknown: open, size or read failed, or it is over the size cap
};

struct ConfigFileRead {
    nlohmann::json Json = nlohmann::json::object(); // always an object; empty unless Loaded
    ConfigFileState State = ConfigFileState::Missing;
    std::string Raw; // Damaged only
};

// A change of one file of the settings folder: holds `mutex` and the file's lock from the read to the write, so neither
// another thread nor another instance can write in between and lose its change (DAT-07, #3076). Reads and writes of
// `path` on this thread use the lock held here; a second one would exclude the first.
// Lock order: `mutex`, then the file lock, then GetIoMutexRef().
class ConfigFileTransaction {
  public:
    // Waits for other threads as long as they work, and for another instance until config_file_wait::WriteDeadline().
    // Throws std::logic_error inside a change with the same mutex on this thread, e.g. a Save from Update's callback.
    ConfigFileTransaction(std::mutex& mutex, const std::string& path);
    ConfigFileTransaction(std::mutex& mutex, const std::string& path, std::chrono::steady_clock::time_point deadline);
    ~ConfigFileTransaction();
    ConfigFileTransaction(const ConfigFileTransaction&) = delete;
    ConfigFileTransaction& operator=(const ConfigFileTransaction&) = delete;

    // False when another instance did not release the file in time (logged): then nothing may be written, and the
    // caller reports that or hands its change on. True where there are no file locks at all.
    bool Owns() const { return file_ != nullptr; }

    static bool HeldByThisThread(const std::string& path);

  private:
    std::string path_; // of the whole change, even if the settings folder moves meanwhile
    std::mutex* mutex_;
    const ConfigFileTransaction* outer_;
    std::unique_lock<std::mutex> lock_;
    std::unique_ptr<fileio::ScopedFileLock> file_; // after lock_, so it is released first
};

// The lock for one read of `path` outside a change, or null when the read needs none. It may not be held: the read then
// goes ahead without it. Take it before GetIoMutexRef().
std::unique_ptr<fileio::ScopedFileLock> LockForRead(const std::string& path);

// Blocking. Takes the file lock (LockForRead), then GetIoMutexRef(). Every state but Missing and Loaded is logged.
// A Damaged user config file also latches the startup warning (ConfigManager::TakeStartupConfigWarning).
ConfigFileRead ReadConfigFile(const std::string& path);

// Keeps the bytes of a damaged file as `<path>.corrupt-<unix time>` (owner only) before a write replaces it; false when
// that failed, and the write must not happen. An empty file holds nothing to keep, and a write that failed after the
// copy was made is retried without making another.
bool KeepDamagedConfigCopy(const std::string& path, const std::string& raw);

// The default-settings layer with `user` laid over it.
nlohmann::json MergeOverDefaultSettings(const nlohmann::json& user);

// The merged config as the base of a read-modify-write; the caller holds a ConfigFileTransaction of the settings file.
// Returns false, with the failure logged and noted for the UI (NoteConfigWriteOutcome), when the write must not happen:
// the user config is Unreadable, or it is Damaged and no copy of it could be kept. A Damaged file is copied beside
// itself
// (`<file>.corrupt-<unix time>`, owner only) before this returns true, so the write that replaces it loses nothing.
bool LoadConfigWriteBase(nlohmann::json& out);

// -------- the layout files: smatchet_views.json and smatchet_panes.json (#2898) -----------

// Tells the user once that `path` is damaged (ConfigManager::TakeLayoutFileWarning); again only after a good read.
void NoteLayoutFileDamaged(const std::string& path);
void NoteLayoutFileGood(const std::string& path);

// Reads a layout file. `parse(json, out)` throws on content it does not accept. A file that is missing gives an empty
// `File`; so does a damaged one, whose damage is noted. One that could not be read gives an empty `File` flagged
// FromUnreadableFile. Blocking.
template <class File, class Parse> File LoadLayoutFile(const std::string& path, Parse parse) {
    File out;
    ConfigFileRead read;
    try {
        read = ReadConfigFile(path);
    } catch (const std::exception& ex) { // e.g. out of memory: the content is as unknown as after a failed read
        LOG_ERROR("ConfigManager: reading '%s' failed: %s", path.c_str(), ex.what());
        read.State = ConfigFileState::Unreadable;
    }
    if (read.State == ConfigFileState::Unreadable) {
        out.FromUnreadableFile = true;
        return out;
    }
    bool damaged = read.State == ConfigFileState::Damaged;
    if (read.State == ConfigFileState::Loaded) {
        try {
            parse(read.Json, out);
        } catch (const std::exception& ex) {
            LOG_ERROR("ConfigManager: '%s' has content this build does not accept: %s", path.c_str(), ex.what());
            damaged = true;
        }
    }
    if (damaged) {
        NoteLayoutFileDamaged(path);
    } else {
        NoteLayoutFileGood(path);
    }
    return out;
}

// Whether `next` may replace the whole layout file. False (logged) in three cases: `next` holds defaults from a load
// that could not read the file; the file cannot be read now; it is damaged and no copy of it could be kept.
// Blocking. The caller holds a ConfigFileTransaction of `path` over this and the write.
template <class File, class Parse> bool MayReplaceLayoutFile(const std::string& path, const File& next, Parse parse) {
    ConfigFileRead onDisk;
    if (next.FromUnreadableFile) {
        onDisk.State = ConfigFileState::Unreadable;
    } else {
        onDisk = ReadConfigFile(path);
    }
    if (onDisk.State == ConfigFileState::Loaded) {
        try {
            File probe;
            parse(onDisk.Json, probe);
        } catch (const std::exception&) {
            onDisk.State = ConfigFileState::Damaged; // logged by the load
            onDisk.Raw = onDisk.Json.dump(4);
        }
    }
    if (onDisk.State == ConfigFileState::Unreadable) {
        LOG_WARN("ConfigManager: '%s' was not saved, to keep a file that could not be read", path.c_str());
        return false;
    }
    return onDisk.State != ConfigFileState::Damaged || KeepDamagedConfigCopy(path, onDisk.Raw);
}

// Atomic whole-file write; a failure is logged and noted for the UI. Blocking. The caller holds a ConfigFileTransaction
// of `path`.
bool WriteLayoutFile(const std::string& path, const nlohmann::json& content);

// -------- identified Linear accounts (ConfigManager_LinearAccounts.cpp) -----------------

// Reads the list. A file without one was written by an older version: it gives one unidentified entry, for the Linear
// key in the file. So call it after the secrets are loaded and before the environment overrides them.
void LoadLinearAccounts(const nlohmann::json& j, TrackerConfig& cfg);
// Adds the accounts identified since the start, whether they could be written or not.
void AddLinearAccountsOfThisRun(TrackerConfig& cfg);
// Gives a file without a list its first one, from the key in the file. Call it before the image's key is written.
void StartLinearAccountList(nlohmann::json& j);

// -------- secret protection (DPAPI on Windows, passthrough elsewhere) -----------------

std::string ProtectSecretForConfig(const std::string& plainText);
std::string UnprotectSecretFromConfig(const std::string& protectedBase64);

// Persist-decision for one config secret, given its plaintext value and the ProtectSecretForConfig
// result (empty == encrypt FAILED, or there was nothing to protect). Pure so the Windows doctest rig
// covers it directly with no DPAPI stub. Fixes GitHub Issue #1770: a failed DPAPI encrypt must fall
// back to the plaintext key rather than drop the only copy of the credential. StorePlaintext is that
// fallback (non-empty value + empty ciphertext); ClearBoth is the no-secret case.
enum class SecretPersistAction { StoreCiphertext, StorePlaintext, ClearBoth };
SecretPersistAction DecideSecretPersist(const std::string& value, const std::string& encrypted);

// Applies DecideSecretPersist to a config json object for one secret: StoreCiphertext writes encKey +
// erases plainKey; StorePlaintext writes plainKey (the fallback) + erases encKey; ClearBoth erases
// both. WriteStoredSecret routes every secret through it on Windows.
void ApplySecretPersist(nlohmann::json& j, const char* plainKey, const char* encKey, const std::string& value,
                        const std::string& encrypted);

// How this platform stores a secret in the settings file. A parameter of the two functions below, so that a test on one
// platform covers all three.
enum class SecretStorage {
    Dpapi,    // encrypted under the encrypted key; the plain key is the fallback when encrypting fails
    Keystore, // Android: encrypted only; plain text never goes to disk
    Plain,    // Linux and macOS: plain text in a file only its owner can read
};
SecretStorage PlatformSecretStorage();

struct SecretCodec {
    std::function<std::string(const std::string& value)> Protect; // empty result: it failed
    // As above; `encKey` names the secret in the log.
    std::function<std::string(const char* encKey, const std::string& ciphertext)> Unprotect;
};

struct LoadedSecret {
    enum class State {
        Absent,        // nothing is stored
        Ok,            // Value is the stored secret
        Undecryptable, // Ciphertext is stored, but this machine cannot read it now; a save must leave it there
    };
    State Status = State::Absent;
    std::string Value;
    std::string Ciphertext;      // Undecryptable only
    bool PlainTextFound = false; // the plain key holds text that a platform which encrypts should replace
};

// Reads one secret of `holder` (the settings, or an extra Jira site). A value of another JSON type counts as absent.
LoadedSecret ReadStoredSecret(const nlohmann::json& holder, const char* plainKey, const char* encKey,
                              SecretStorage storage, const SecretCodec& codec);
// Writes `value` in place of what `holder` has; an empty one removes it. A stored ciphertext of the same value stays as
// it is: encrypting again gives another one each time, and a config that could not decrypt the first one would no
// longer know it as the key to keep.
void WriteStoredSecret(nlohmann::json& holder, const char* plainKey, const char* encKey, const std::string& value,
                       SecretStorage storage, const SecretCodec& codec);

// Leaves a secret that a save keeps as it is, except that plain text is encrypted where the platform does that.
void EncryptKeptSecret(nlohmann::json& holder, const char* plainKey, const char* encKey, SecretStorage storage,
                       const SecretCodec& codec);

// Pure seam for Android Keystore-backed secret-at-rest (audit H2). Routes a config secret through an
// optionally-installed host provider (the Keystore JNI bridge the mobile host wires at boot). All
// three arms are covered by the Windows doctest rig (ConfigSecretFilePerms.test.cpp):
//   * empty input            -> empty output (no secret to transform).
//   * provider NOT installed -> empty output (FAIL CLOSED, audit H21357#1357): a secret we cannot
//                               seal is dropped rather than passed through as cleartext, and on
//                               unseal a stored value is treated as absent. The Android
//                               ProtectSecretForConfig call site emits the loud DROPPED warning.
//   * provider installed     -> provider(input). The provider OWNS fail-safe: it returns an empty
//                               string on any Keystore/JNI failure, and that empty result is
//                               propagated as-is so Core never persists / surfaces a secret in
//                               cleartext after a failed encrypt, nor yields a half-decrypted value.
std::string ApplyConfigSecretProvider(const std::function<std::string(const std::string&)>& provider,
                                      const std::string& value);

// Process-wide host-installed Android secret providers (the Keystore JNI bridge). An empty
// std::function means "not installed" — Core falls back to the loud plaintext passthrough. Installed
// once via ConfigManager::SetAndroidSecretProvider from the mobile host at boot, BEFORE the first
// ConfigManager::Load. GetAndroidSecretProviderMutexRef guards the (boot-time) install against a
// background config Save/Load read; the accessors are copied-then-called under it (never invoked
// while the lock is held), so a slow JNI round-trip cannot stall an unrelated config writer.
std::mutex& GetAndroidSecretProviderMutexRef();
std::function<std::string(const std::string&)>& GetAndroidSecretProtectorRef();
std::function<std::string(const std::string&)>& GetAndroidSecretUnprotectorRef();

// Pure decision helper for the POSIX secret-at-rest guard (audit H2): given a POSIX file mode
// (the permission bits from stat::st_mode), returns true if any group/world bit is set, i.e. the
// file is readable by someone other than the owner. Platform-agnostic and side-effect-free so the
// Windows doctest rig can cover it; the actual chmod/stat plumbing is POSIX-only and lives in
// ConfigManager_PathUtils.cpp. Mask is 0077 (group rwx + other rwx).
bool IsLooseConfigFileMode(unsigned int mode);

// Helper used by Load() to surface a single warning per decrypt failure with the field name.
// Cross-platform (audit H21357#1357): the Win32 DPAPI path and the Android Keystore path both
// route field-name-logged unseals through here; on POSIX desktop UnprotectSecretFromConfig is a
// verbatim passthrough so this never warns.
std::string UnprotectSecretFieldFromConfig(const char* fieldName, const std::string& protectedBase64);

// -------- Meyers-singleton process-wide state -----------------------------------------

std::mutex& GetIoMutexRef();
// Serializes the whole config read-modify-write transaction (LoadMergedConfigJson -> modify ->
// WriteConfigJson) across the smatchet_config.json writers (Save, SaveAnnotateAnalysis), closing the
// lost-update window when those run on different threads (e.g. the coalescing config-save worker).
// DISTINCT from GetIoMutexRef (which WriteConfigJson holds for the atomic file write) so the inner
// WriteConfigJson never re-locks this. Take it through ConfigFileTransaction, which also has the lock order.
std::mutex& GetConfigRmwMutexRef();
std::mutex& GetCacheMutexRef();

// Records the outcome of a write to a config-folder file for the UI's one-per-episode failure notice
// (ConfigManager::TakeConfigWriteFailureNotice, #2641). WriteConfigJson and the views writer call it.
void NoteConfigWriteOutcome(bool ok);

// Lua script consent: an Update that newly set "initialized" for the config file at `path` FAILED. The next
// write of that file that lands with consent keys stores it as initialized, and ends this. Left at "not
// initialized", the next launch would approve every script then present, new or changed ones included.
// Applied in WriteConfigJson, so no image built earlier (a UI snapshot, a retry) can store the old value.
// Not kept once a write landed: the file then holds it, and if that file is lost the approvals are
// lost with it, so the next launch must seed the existing scripts again.
// A write without consent keys (a raw write to a lost file) gets none: "initialized" alone would keep the
// next save from restoring the approvals, and the next launch from seeding the existing scripts.
void NoteLuaConsentInitialized(const std::string& path);
bool IsLuaConsentInitializedNoted(const std::string& path);
bool HasLuaConsentKeys(const nlohmann::json& j);

// The legacy-secret migration re-save of a Load (Win32 / Android): `migrated` is the image that Load
// built from the file content `readFrom`. Under the RMW lock, a queued worker snapshot wins — it is
// newer than the file this Load read, and writing it re-seals every secret — and a file another writer
// changed since the read is left alone (the next Load migrates again if anything is still unsealed).
// Only otherwise is `migrated` written. Never writes a stale image over a newer one (#2191 class).
// Returns true when `migrated` was written. False when the file holds another image, when the write failed
// (#2641), or when nothing could be protected and so nothing was written: the caller must not cache
// `migrated`, so the next load tries again. A queued snapshot whose write fails here goes back to the
// worker (TrackerConfigSaveQueue.h).
bool SaveSecretMigration(const TrackerConfig& migrated, const nlohmann::json& readFrom);
// Put the running value of every key written with ConfigManager::KeyEffect::Restart into `j`, the file content a
// `Load` read. Returns true when there was any. `seq`, when given, gets RunningValuesSeq's count as of that overlay.
bool ApplyRunningValues(nlohmann::json& j, std::uint64_t* seq = nullptr);
// Counts the openings and closings of whole-image writes that change running values; `settling` is true while one
// is open. A read of the file and an overlay that saw the same count, with none open, come from the same side.
std::uint64_t RunningValuesSeq(bool& settling);
// RunningValuesSeq once no such write is open, waiting until `deadline` at most; `settled` false: one still was.
std::uint64_t WaitForSettledRunningValues(std::chrono::steady_clock::time_point deadline, bool& settled);
// Test seam: runs inside such a write, after its file write landed and before the running values it replaces retire.
// Read without a lock: set it only while no save runs.
void SetSettleWindowWrittenHookForTest(std::function<void()> hook);
// Test seam: runs in SetConfigKey after the key's file write landed and before the image for `outWrite` is read. Same
// rule as above.
void SetKeyWrittenHookForTest(std::function<void()> hook);
// Test seam: what a save of `config` puts into a settings file that does not exist yet. Reads and writes no file, so
// a test can call it inside the running app, whose own settings file it must not touch.
nlohmann::json TrackerConfigKeysForTest(const TrackerConfig& config);
// True when ApplyRunningValues would change a load.
bool HasRunningValues();
// For a reload of the file (ConfigManager_Reload.cpp). What a save of `live` stores.
TrackerConfig PersistedImage(const TrackerConfig& live);
// The caller holds GetConfigRmwMutexRef(). True while a value `SetConfigKey` wrote waits for `ApplyKeyWrite` or for the
// restart.
bool IsKeyWritePendingLocked(const std::string& jsonKey);
// `config` now holds the file's value of `jsonKey`: a later save takes it for unchanged.
void SettleKeyInBaseline(const std::string& jsonKey, const TrackerConfig& config);
// Guards the base-directory globals (runtime-asset + user-data dirs) so a background reader
// — e.g. the BackendAuditTrail writer thread re-resolving its path per event, or the config-save
// worker — never observes a torn/realloc'd std::string while a UI/test thread reassigns it via
// SetUserDataDirectory/SetRuntimeAssetDirectory. The Get* accessors return BY VALUE under this
// lock; callers must not hold a reference into the globals across a possible Set.
std::mutex& GetBaseDirMutexRef();
TrackerConfig& GetCachedConfigRef();
bool& GetHasCachedConfigRef();
// Bumped by every InvalidateCache(), under GetCacheMutexRef(). A Load() that started reading before
// an invalidation must not store its older image after it: it would stay until the next write.
std::uint64_t& GetConfigCacheGenerationRef();
std::string& GetRuntimeAssetDirectoryRef();
std::string& GetUserDataDirectoryRef();

// -------- god-file-splits (ConfigManager slice): cross-TU seam between the Save/Load/Secrets TUs --
// SecretMigrationFlags is shared by ConfigManager_Secrets.cpp (LoadSecretFields) and
// ConfigManager_Load.cpp (ConfigManager::Load). The four free functions are the table-driven
// scalar pair (defined in ConfigManager.cpp, which owns the field tables) and the secret
// persistence pair (defined in ConfigManager_Secrets.cpp). Bodies moved verbatim.
// Flags raised when a secret is read from a legacy plaintext key (no `*_enc` present /
// undecryptable). Load() re-Saves once when any flag is set so the next on-disk state holds
// the DPAPI-protected form. Mirrors the prior local `migrateLegacyPlaintext*` bools verbatim.
struct SecretMigrationFlags {
    bool McpAuthToken = false;
    bool AiApiKey = false;
    bool AiAnthropicApiKey = false;
    bool AiDeepSeekApiKey = false;
#if defined(SMATCHET_WITH_WHISPER)
    bool WhisperApiKey = false;
#endif
#if defined(__ANDROID__)
    // Android fail-closed migration (audit H21357#1357): set when ANY secret fell back to a legacy
    // plaintext key — including token/plane/github/bugreport, which have no per-field flag. Forces a
    // one-shot re-Save so the plaintext is re-sealed via Keystore, or dropped fail-closed if no
    // provider is wired. The goal is to get pre-fix plaintext OFF disk on first load after upgrade.
    bool LegacyPlaintext = false;
#endif

    bool Any() const {
        bool any = McpAuthToken || AiApiKey || AiAnthropicApiKey || AiDeepSeekApiKey;
#if defined(SMATCHET_WITH_WHISPER)
        any = any || WhisperApiKey;
#endif
#if defined(__ANDROID__)
        any = any || LegacyPlaintext;
#endif
        return any;
    }
};

// The disk read behind ConfigManager::Update (#2191): the file's values, without the environment and command-line
// overrides (they must not reach the file, #3073), and ConfigManager::Load() minus the two other things
// that are wrong for a read INSIDE the config write lock — the in-process Load cache (which would
// hand back an image older than the file we are about to rewrite) and the legacy-secret migration
// re-Save (which would re-enter the non-recursive RMW mutex and deadlock). Nothing is lost by
// skipping that re-save: Update writes the whole image immediately afterwards, re-sealing exactly
// the secrets the migration would have. Defined in ConfigManager_Load.cpp beside Load itself.
TrackerConfig LoadTrackerConfigForUpdate();
// What the next start loads: the file as it is now with the environment overrides. No cache, no migration.
// `outState`, when given, tells whether that came from the file or is the defaults of a missing or damaged one.
TrackerConfig LoadTrackerConfigOfNextStart(ConfigFileState* outState = nullptr);

// -------- environment and command-line overrides (ConfigManager_Overrides.cpp) ----------

// What one load took from the environment or the command line (TrackerConfig::Overrides).
// Every copy of the config shares it, on any thread; only the set of changed settings moves after the load.
struct ConfigOverrides {
    std::map<std::string, nlohmann::json>
        Settings;                               // by settings key: the value a save of the loaded config would write
    std::map<std::string, std::string> Secrets; // by encrypted key: the plain value

    // What the user has changed since, seen by a save (a settings key or an encrypted key). From then on the value is
    // the user's, also when it is set back to the overriding one.
    void NoteChanged(const std::string& jsonKey) const {
        const std::lock_guard<std::mutex> lock(changedMutex_);
        changed_.insert(jsonKey);
    }
    // `config.set` stored the key: the live config takes the overriding value again.
    void ForgetChanged(const std::string& jsonKey) const {
        const std::lock_guard<std::mutex> lock(changedMutex_);
        changed_.erase(jsonKey);
    }
    bool IsChanged(const std::string& jsonKey) const {
        const std::lock_guard<std::mutex> lock(changedMutex_);
        return changed_.count(jsonKey) != 0;
    }

  private:
    mutable std::mutex changedMutex_; // leaf
    mutable std::set<std::string> changed_;
};
// Lays them over `cfg`. Settings has the keys only until RecordOverrides, which follows the clamps.
std::shared_ptr<ConfigOverrides> ApplyOverrides(const ConfigManager::CliOverrides& cli, TrackerConfig& cfg);
void RecordOverrides(std::shared_ptr<ConfigOverrides> taken, TrackerConfig& cfg);
// Every environment variable ApplyOverrides reads.
std::vector<std::string> EnvOverrideNames();
// Whether the value a save would write is still the one the override gave.
bool IsSettingOverridden(const TrackerConfig& config, const std::string& jsonKey, const nlohmann::json& now);
bool IsSecretOverridden(const TrackerConfig& config, const std::string& encKey, const std::string& now);
// Whether `now` is the same choice as `before`. Preferences and the panes write a tracker type and an address back in
// their own spelling, which is no change of the user's.
bool SameSetting(const std::string& jsonKey, const nlohmann::json& before, const nlohmann::json& now);
// SaveScalarFields over the file content `j`, except that a setting still overridden keeps what `j` has.
void SaveScalarFieldsKeepingOverridden(nlohmann::json& j, const TrackerConfig& config);

void SaveScalarFields(nlohmann::json& j, const TrackerConfig& config);
void LoadScalarFields(const nlohmann::json& j, TrackerConfig& cfg);
// Writes the image's secrets, each as this platform stores it, and drops retired keys. A stored secret stays as it is
// when the load withheld it or could not decrypt it and no new one was entered, or when the image has the
// environment's value in its place.
void SaveSecretsAndPurgeLegacy(nlohmann::json& j, const TrackerConfig& config);
// Call before the image's fields go into `j`, for the stored secrets that the save will leave alone. A token of a
// tracker with a recorded site gets the site `j` still names, when it has none. A GitHub or Linear key has no such
// record, so it is dropped when the save changes its address: kept, it would later go to the new one unseen. A new one
// entered while the environment gives the address is stored together with that address, for the same reason.
void SettleSitesOfKeptSecrets(nlohmann::json& j, const TrackerConfig& config);
void LoadSecretFields(const nlohmann::json& j, TrackerConfig& cfg, SecretMigrationFlags& migrate);

// A stored tracker token belongs to the site it was saved for, recorded beside it (`token_site`,
// `plane_api_key_site`). When `domain` or `plane_url` changes without the token being saved with it (config.set, an
// edited file), the token is not used until the user enters it again. An extra Jira site (`jira_backends`) with its own
// token is not covered; one that inherits the first site's token goes without it too. Nor is a site given by
// SMATCHET_TRACKER_BASE_URL covered.
//
// The part of a tracker URL that decides where and how a request goes: scheme and authority. `defaultScheme` is the one
// a URL without a scheme is recorded with. The clients send every base to https:// unless it is this machine, whatever
// the record says; Plane's stays "http://" because that is what stored records hold.
// Everything up to the first '/' counts (port, user info, any odd character), so two URLs that could reach different
// hosts never compare equal; a harmless difference in spelling only costs entering the token again.
std::string SecretSiteOf(const std::string& url, const char* defaultScheme = "https://");
// Empties each loaded token whose recorded site is not the loaded one, and flags it withheld. A token without a
// record (saved by an older version) is left alone.
void WithholdSecretsOfOtherSites(const nlohmann::json& j, TrackerConfig& cfg);
// Call after the environment and CLI overrides are applied: a token is no longer withheld when the environment supplies
// it, or supplies the site it goes to. `log`: warn about each one still withheld.
void SettleWithheldSecrets(const nlohmann::json& j, TrackerConfig& cfg, bool log);
// Call before `urlKey` is overwritten in `j`: records the present site for a stored token that has no record yet.
void RecordSecretSiteBeforeChange(nlohmann::json& j, const std::string& urlKey);

void LoadJiraBackendExtras(const nlohmann::json& j, TrackerConfig& cfg, SecretMigrationFlags& migrate);
void SaveJiraBackendExtras(nlohmann::json& j, const TrackerConfig& config);

// -------- two instances, one settings file (ConfigManager_OtherInstance.cpp, DAT-07) ----

// What a loaded config held when it was loaded or last saved (TrackerConfig::Baseline), by settings key and without
// secrets. Every copy of the config shares it: read and changed only under GetConfigRmwMutexRef().
struct ConfigBaseline {
    nlohmann::json Settings;
    std::string FileDomain; // the first Jira site the file had at the load, also where the environment overrides it
};
std::shared_ptr<ConfigBaseline> MakeBaseline(const TrackerConfig& loaded, const std::string& fileDomain);

// The settings a save of `persisted` (after jira_backends::PrepareForPersist) writes, whatever the file holds, with a
// fingerprint in place of each secret. Two of them differ where the config does.
nlohmann::json ComparableSettings(const TrackerConfig& persisted);
// `settings` with a fingerprint in place of each stored secret, encrypted or not.
nlohmann::json WithoutSecrets(nlohmann::json settings);
// The name of the settings that are kept or written together with `key`; `key` itself when it stands alone.
std::string SettingGroupOf(const std::string& key);

// The user's settings file each time this process reads it at a load, reads it to change it, and has written it. What
// changed in it otherwise is another instance's. A whole save calls, inside one ConfigFileTransaction:
// NoteSettingsBeforeWrite, FindOtherInstanceChanges, KeepOtherInstanceChanges, MergeJiraSites, and NoteSettingsWritten
// once the file is written. Empty settings before a write mean that the file is missing or damaged.
void NoteSettingsRead(const ConfigFileRead& user);
void NoteSettingsBeforeWrite(const nlohmann::json& userSettings);
void NoteSettingsWritten(const nlohmann::json& written);
// The value of `key` in the file as this process last read it for a write, or wrote it; null when it had none.
nlohmann::json RememberedSetting(const std::string& key);
// What the running window has, in the form of ComparableSettings: all of its first load, then each setting that a save
// of it changed (`then`: its baseline) or that a command gave it.
void NoteWindowLoaded(const nlohmann::json& settings);
void NoteWindowSaves(const nlohmann::json& then, const nlohmann::json& now);
void NoteWindowSetting(const std::string& key, const nlohmann::json& value);
// The keys whose value in `file` (ComparableSettings) the running window does not have, whether `Load` gives it or not.
std::set<std::string> SettingsNotInWindow(const nlohmann::json& file);

struct OtherInstanceChanges {
    std::set<std::string> KeptGroups;    // SettingGroupOf: these stay as they are in the file
    std::set<std::string> UnchangedKeys; // changed by another instance, and the config has the value it was loaded with
    bool HasJiraSites = false;           // another instance changed a Jira site: see MergeJiraSites
};

// What a whole save of `config` has to keep of the file. `now` is ComparableSettings of the config; `chosenKeys` are
// the user's explicit choices in Preferences, which count as changed whatever their value.
OtherInstanceChanges FindOtherInstanceChanges(const TrackerConfig& config, const nlohmann::json& now,
                                              const std::set<std::string>& chosenKeys);
// Puts the kept groups back into `j`, which is what the save is about to write over `file`.
void KeepOtherInstanceChanges(const nlohmann::json& file, const OtherInstanceChanges& changes, nlohmann::json& j);

// Every setting of a whole save but the secrets, the extra Jira sites and the Lua consent (ConfigManager_Save.cpp).
void SavePlainFields(nlohmann::json& j, const TrackerConfig& config);
// The rest in ConfigManager_Secrets.cpp. The plain-text key of a stored secret, by either of its two keys; else empty.
std::string PlainKeyOfSecret(const std::string& key);
// The config's secrets and extra Jira sites, in plain text: for ComparableSettings only, never for a file.
void AddSecretValues(nlohmann::json& j, const TrackerConfig& config);
// EncryptKeptSecret for the stored secrets among `keys`, by either of their keys.
void EncryptKeptSecrets(nlohmann::json& j, const std::set<std::string>& keys);
// The same for the first Jira site's token and the extra sites.
void EncryptKeptJiraTokens(nlohmann::json& j);

// -------- two instances, the Jira sites (ConfigManager_JiraSites.cpp) ----

bool IsJiraSiteKey(const std::string& key);
// The part of `settings` under those keys.
nlohmann::json JiraSiteSettings(const nlohmann::json& settings);

struct JiraSiteMerge {
    const nlohmann::json& File;    // the settings on disk
    const nlohmann::json& Ours;    // what the config alone would write
    const nlohmann::json& Then;    // ConfigBaseline::Settings
    const nlohmann::json& Now;     // ComparableSettings of the config
    bool IsFirstSiteChosen;        // in Preferences, over a command's value
    bool IsDomainOverridden;       // by the environment or the command line
    bool IsDomainChangedElsewhere; // since the config was loaded
};
// Writes the merged sites to `j`: a site the config changed since its baseline as the config has it, any other one as
// the file has it.
void MergeJiraSites(const JiraSiteMerge& merge, nlohmann::json& j);

} // namespace config_detail
} // namespace smatchet

#endif // SMATCHET_CONFIG_MANAGER_INTERNAL_H
