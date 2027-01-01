// ConfigManager_PathUtils — filesystem / secret / singleton helpers and the path-and-IO
// half of the public `ConfigManager::*` surface (paths, storage preference, JSON read/write,
// ImGui default-layout management, NormalizeUiLanguageCode, atomic file replace).
// Split off `ConfigManager.cpp` per `docs/plans/shipped/large-files-and-phase-2.md` § A3 so the
// remaining file can focus on `Save(TrackerConfig)` / `Load(CliOverrides)` / annotate-analysis
// persistence. The helper namespace is `smatchet::config_detail` — declarations in
// `ConfigManager_Internal.h`.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"
#include "Config/ConfigFileWait.h"
#include "FileIo.h"
#include "UiThreadAffinity.h"

#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <chrono>
#include <cstdint>
#include <memory>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace smatchet {
namespace config_detail {

// Platform-specific helpers (Win32 / POSIX) and small string utilities.

#if defined(_WIN32)
// Thin alias over the layer-0 FileIo definition. Kept as a config_detail symbol because the
// declaration in ConfigManager_Internal.h has many callers across the ConfigManager TUs, but
// the conversion itself has exactly one definition (Source/Core/src/FileIo.cpp).
std::wstring Utf8ToWide(const std::string& s) { return smatchet::fileio::Utf8ToWide(s); }
#endif

std::string NormalizeDirectoryPath(const std::string& baseDir) {
    if (baseDir.empty()) {
        return std::string();
    }
    std::string normalized = baseDir;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    if (normalized.back() != '/') {
        normalized.push_back('/');
    }
    return normalized;
}

// Defense-in-depth (security backlog 2026-05-17): strip CR/LF/NUL from a header-bound config value
// before it is persisted, so a value that round-trips through disk can never carry the control
// characters used for HTTP header smuggling. Pure + platform-agnostic so the doctest rig can cover
// it on every platform; declared in ConfigManager_Internal.h.
std::string SanitizeConfigStringValue(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (char c : value) {
        if (c != '\r' && c != '\n' && c != '\0') {
            out.push_back(c);
        }
    }
    return out;
}

void SanitizeHeaderBoundConfigKeys(nlohmann::json& j) {
    if (!j.is_object()) {
        return;
    }
    // The persisted JSON keys whose value is spliced into an outbound HTTP request URL or header. This is the
    // single list: ConfigManager::SaveScalarFields (persist time) and WriteConfigJson (every writer) both
    // call this function, so adding a provider's URL key here covers both.
    // Keep in sync with the URL/header sinks: domain + plane_url -> tracker request URLs
    // (NormalizeBaseUrl in JiraClient / PlaneClient); plane_workspace_slug -> concatenated raw into
    // every Plane workspace request path (".../api/v1/workspaces/<slug>/projects/..." across
    // PlaneClient / PlaneFieldCatalog / PlaneIssueSearch / PlaneIssueMutation / PlaneActivityFeed) with
    // NO use-site normalization — so it is strictly LESS guarded than the base URL and must be stripped
    // here; ai_*_base_url -> AI endpoint URLs. Secret keys are intentionally absent — their on-disk form
    // is DPAPI ciphertext (no CR/LF) or POSIX plaintext already sanitized in Save before encryption.
    static const char* const kHeaderBoundKeys[] = {
        "domain", "plane_url", "plane_workspace_slug", "ai_base_url", "ai_ollama_base_url", "ai_deepseek_base_url",
    };
    for (const char* key : kHeaderBoundKeys) {
        nlohmann::json::iterator it = j.find(key);
        if (it != j.end() && it->is_string()) {
            *it = SanitizeConfigStringValue(it->get<std::string>());
        }
    }
    if (j.contains("jira_backends") && j["jira_backends"].is_array()) {
        for (auto& item : j["jira_backends"]) {
            if (!item.is_object()) {
                continue;
            }
            nlohmann::json::iterator it = item.find("domain");
            if (it != item.end() && it->is_string()) {
                *it = SanitizeConfigStringValue(it->get<std::string>());
            }
        }
    }
}

bool EnsureDirectoryExists(const std::string& path) {
#if defined(_WIN32)
    // Use the wide-char APIs so non-ASCII paths (é/ñ/CJK) survive on systems where the
    // active code page is not UTF-8.
    const std::wstring wPath = Utf8ToWide(path);
    if (wPath.empty()) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(wPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    if (CreateDirectoryW(wPath.c_str(), nullptr) != 0) {
        return true;
    }
    return GetLastError() == ERROR_ALREADY_EXISTS;
#else
    struct stat st {};
    if (::stat(path.c_str(), &st) == 0) {
        return S_ISDIR(st.st_mode) != 0;
    }
    if (::mkdir(path.c_str(), 0755) == 0) {
        return true;
    }
    return errno == EEXIST;
#endif
}

void CreateDirectories(const std::string& rawPath) {
    const std::string normalized = NormalizeDirectoryPath(rawPath);
    if (normalized.empty()) {
        return;
    }

    std::string current;
    std::string::size_type pos = 0;
    if (normalized.size() >= 2 && normalized[1] == ':') {
        current = normalized.substr(0, 2);
        pos = 2;
    }
    if (pos < normalized.size() && normalized[pos] == '/') {
        current.push_back('/');
        ++pos;
    }
    while (pos < normalized.size()) {
        const std::string::size_type next = normalized.find('/', pos);
        const std::string part = normalized.substr(pos, next - pos);
        if (!part.empty()) {
            if (!current.empty() && current.back() != '/') {
                current.push_back('/');
            }
            current += part;
            if (!EnsureDirectoryExists(current)) {
                LOG_WARN("ConfigManager: failed to create directory '%s'", current.c_str());
                return;
            }
        }
        if (next == std::string::npos) {
            break;
        }
        pos = next + 1;
    }
}

void EnsureParentDirectoryForFile(const std::string& path) {
    std::string normalizedPath = path;
    std::replace(normalizedPath.begin(), normalizedPath.end(), '\\', '/');
    const std::string::size_type slash = normalizedPath.find_last_of('/');
    if (slash == std::string::npos) {
        return;
    }
    std::string parent = normalizedPath.substr(0, slash);
    if (parent.empty()) {
        return;
    }
    CreateDirectories(parent);
}

bool FileExists(const std::string& path) {
#if defined(_WIN32)
    const std::wstring wPath = Utf8ToWide(path);
    if (wPath.empty()) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(wPath.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) != 0;
#endif
}

// DPAPI-based secret protection (Windows). Other platforms passthrough.

#if defined(_WIN32)
namespace {

std::string BinaryToBase64(const BYTE* data, DWORD dataSize) {
    if (!data || dataSize == 0) {
        return std::string();
    }
    DWORD outLen = 0;
    if (!CryptBinaryToStringA(data, dataSize, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &outLen) ||
        outLen == 0) {
        return std::string();
    }
    std::string out(static_cast<size_t>(outLen), '\0');
    if (!CryptBinaryToStringA(data, dataSize, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &out[0], &outLen)) {
        return std::string();
    }
    // outLen > 0 was checked above, so `out` is non-empty here. Strip the trailing null
    // terminator that CryptBinaryToStringA includes in its byte count.
    if (out.back() == '\0') {
        out.pop_back();
    }
    return out;
}

std::vector<BYTE> Base64ToBinary(const std::string& base64) {
    std::vector<BYTE> out;
    if (base64.empty()) {
        return out;
    }
    DWORD outLen = 0;
    if (!CryptStringToBinaryA(base64.c_str(), static_cast<DWORD>(base64.size()), CRYPT_STRING_BASE64, nullptr, &outLen,
                              nullptr, nullptr)) {
        return out;
    }
    out.resize(static_cast<size_t>(outLen));
    if (!CryptStringToBinaryA(base64.c_str(), static_cast<DWORD>(base64.size()), CRYPT_STRING_BASE64, out.data(),
                              &outLen, nullptr, nullptr)) {
        out.clear();
        return out;
    }
    out.resize(static_cast<size_t>(outLen));
    return out;
}

} // namespace

std::string ProtectSecretForConfig(const std::string& plainText) {
    if (plainText.empty()) {
        return std::string();
    }
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plainText.data()));
    in.cbData = static_cast<DWORD>(plainText.size());
    DATA_BLOB out{};
    constexpr DWORD kFlags = CRYPTPROTECT_UI_FORBIDDEN;
    if (!CryptProtectData(&in, L"SmatchetConfigSecret", nullptr, nullptr, nullptr, kFlags, &out)) {
        LOG_WARN("ConfigManager: CryptProtectData failed; protected config secret value will not be persisted.");
        return std::string();
    }
    std::string encoded = BinaryToBase64(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return encoded;
}

std::string UnprotectSecretFromConfig(const std::string& protectedBase64) {
    if (protectedBase64.empty()) {
        return std::string();
    }
    std::vector<BYTE> cipher = Base64ToBinary(protectedBase64);
    if (cipher.empty()) {
        return std::string();
    }
    DATA_BLOB in{};
    in.pbData = cipher.data();
    in.cbData = static_cast<DWORD>(cipher.size());
    DATA_BLOB out{};
    constexpr DWORD kFlags = CRYPTPROTECT_UI_FORBIDDEN;
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, kFlags, &out)) {
        return std::string();
    }
    std::string plain(reinterpret_cast<const char*>(out.pbData), static_cast<size_t>(out.cbData));
    LocalFree(out.pbData);
    return plain;
}
#else
// SECURITY (audit H2): no DPAPI off Windows. On Windows the CryptProtectData path above binds the
// ciphertext to the user/machine; the two non-Windows families are covered differently:
//   * POSIX desktop (Linux/macOS): no OS-backed encryption — the secret value is returned verbatim
//     (passthrough below) and lands as cleartext JSON. Mitigation: AtomicWriteTextFile opens the
//     temp file O_NOFOLLOW and fchmods it 0600 (owner-only) before the atomic rename, and
//     LoadJsonFile LOG_WARNs on a group/world-readable file. That bounds exposure to the file
//     owner; it is NOT encryption.
//   * Android (audit H2 / CR #1357): secret-at-rest IS sealed — ProtectSecretForConfig /
//     UnprotectSecretFromConfig below route every secret through the host-installed AndroidKeyStore
//     AES-GCM provider, FAIL CLOSED (drop rather than persist cleartext) when no provider is wired.
//     Filesystem perms are not a reliable owner-isolation boundary on Android, so the Keystore seal
//     — not file mode — is the at-rest protection. SecretStorage::Keystore (WriteStoredSecret)
//     persists only the sealed `_enc` keys.
std::string ProtectSecretForConfig(const std::string& plainText) {
#if defined(__ANDROID__)
    // Route through the host-installed Keystore provider when present (audit H2). Copy the
    // std::function out under the lock, then call it UNLOCKED so a slow JNI round-trip never
    // stalls an unrelated config writer holding the same mutex.
    std::function<std::string(const std::string&)> provider;
    {
        std::lock_guard<std::mutex> lk(GetAndroidSecretProviderMutexRef());
        provider = GetAndroidSecretProtectorRef();
    }
    if (!provider && !plainText.empty()) {
        // No Keystore provider wired (host init failed, or a pre-Keystore build). FAIL CLOSED: the
        // secret is dropped rather than persisted as cleartext (ApplyConfigSecretProvider returns
        // empty below). Loud so the dropped secret is diagnosable; the user re-enters it once a
        // Keystore provider is available.
        LOG_WARN("ConfigManager: Android config secret DROPPED — no Keystore provider installed "
                 "(audit H2 fail-closed). Re-enter the secret once Keystore is wired.");
    }
    return ApplyConfigSecretProvider(provider, plainText);
#else
    return plainText;
#endif
}
std::string UnprotectSecretFromConfig(const std::string& protectedBase64) {
#if defined(__ANDROID__)
    std::function<std::string(const std::string&)> provider;
    {
        std::lock_guard<std::mutex> lk(GetAndroidSecretProviderMutexRef());
        provider = GetAndroidSecretUnprotectorRef();
    }
    // Fail-safe to empty (treat as no secret) on either arm: a missing provider (fail closed — see
    // ApplyConfigSecretProvider) or an installed-provider decrypt failure. The latter also covers a
    // legacy plaintext value written before Keystore landed, or ciphertext minted by a different
    // keystore/device — the user re-enters the secret rather than us surfacing garbage.
    return ApplyConfigSecretProvider(provider, protectedBase64);
#else
    return protectedBase64;
#endif
}
#endif

// Field-name-logged wrapper around UnprotectSecretFromConfig, used by Load() to emit a single
// warning per decrypt failure (audit H2 / CR #1357). Cross-platform: on Win32 it wraps the DPAPI
// unprotect, on Android the Keystore unseal, on POSIX desktop a verbatim passthrough (so a
// non-empty input always yields a non-empty result and never warns).
std::string UnprotectSecretFieldFromConfig(const char* fieldName, const std::string& protectedBase64) {
    const std::string plainText = UnprotectSecretFromConfig(protectedBase64);
    if (!protectedBase64.empty() && plainText.empty()) {
        LOG_WARN("ConfigManager: failed to decrypt protected config secret '%s'.", fieldName);
    }
    return plainText;
}

// Pure, platform-agnostic decision helper (audit H2). Declared in ConfigManager_Internal.h so the
// Windows doctest rig can exercise the loose-permission decision without POSIX stat/chmod.
bool IsLooseConfigFileMode(unsigned int mode) {
    // 0077 = group rwx | other rwx. Any of those bits set means the file is reachable by a
    // principal other than the owner — too loose for a secret-bearing config.
    return (mode & 0077u) != 0u;
}

// Pure seam for Android Keystore-backed secret-at-rest (audit H2). Declared in
// ConfigManager_Internal.h so the Windows doctest rig can exercise all three arms without JNI.
std::string ApplyConfigSecretProvider(const std::function<std::string(const std::string&)>& provider,
                                      const std::string& value) {
    if (value.empty()) {
        return std::string(); // protect("") and unprotect("") are both empty — nothing to do.
    }
    if (!provider) {
        // FAIL CLOSED (audit H2): no host Keystore provider wired means we cannot seal a secret at
        // rest. Return empty rather than passing the raw value through — on protect the secret is
        // dropped (never written cleartext to an Android profile whose file perms are not a reliable
        // owner boundary); on unprotect a stored value is treated as absent. The caller re-prompts.
        return std::string();
    }
    return provider(value); // provider owns fail-safe (returns empty on Keystore/JNI failure).
}

// Meyers singletons for cross-call state (process-wide IO + cache mutexes,
// cached config, base directories). Previously private static methods of
// ConfigManager; semantically unchanged.

std::mutex& GetIoMutexRef() {
    static std::mutex s_mutex;
    return s_mutex;
}

std::mutex& GetConfigRmwMutexRef() {
    static std::mutex s_mutex;
    return s_mutex;
}

std::mutex& GetCacheMutexRef() {
    static std::mutex s_mutex;
    return s_mutex;
}

std::mutex& GetBaseDirMutexRef() {
    static std::mutex s_mutex;
    return s_mutex;
}

TrackerConfig& GetCachedConfigRef() {
    static TrackerConfig s_config;
    return s_config;
}

bool& GetHasCachedConfigRef() {
    static bool s_has = false;
    return s_has;
}

std::uint64_t& GetConfigCacheGenerationRef() {
    static std::uint64_t s_generation = 0;
    return s_generation;
}

std::string& GetRuntimeAssetDirectoryRef() {
    static std::string s;
    return s;
}

std::string& GetUserDataDirectoryRef() {
    static std::string s;
    return s;
}

// Host-injected override for the platform shared-data dir. Lets a host (Android)
// supply a resolved path Core can't compute itself (no <android/...> headers in
// Core) without an #ifdef branch — empty means "fall through to the OS resolver".
std::string& GetPlatformSharedOverrideRef() {
    static std::string s;
    return s;
}

// Host-installed Android Keystore secret providers (audit H2). See ConfigManager_Internal.h for the
// install contract (set once at boot, before the first Load). An unset target means not installed.
std::mutex& GetAndroidSecretProviderMutexRef() {
    static std::mutex s_mutex;
    return s_mutex;
}
std::function<std::string(const std::string&)>& GetAndroidSecretProtectorRef() {
    static std::function<std::string(const std::string&)> s_protector;
    return s_protector;
}
std::function<std::string(const std::string&)>& GetAndroidSecretUnprotectorRef() {
    static std::function<std::string(const std::string&)> s_unprotector;
    return s_unprotector;
}

} // namespace config_detail
} // namespace smatchet

// ConfigManager — path / IO / preference / ImGui-settings public methods.
// Save(TrackerConfig) / Load(CliOverrides) / annotate-analysis live in
// ConfigManager.cpp; Views statics in ConfigManager_Views.cpp.

using smatchet::config_detail::EnsureParentDirectoryForFile;
using smatchet::config_detail::FileExists;
using smatchet::config_detail::GetAndroidSecretProtectorRef;
using smatchet::config_detail::GetAndroidSecretProviderMutexRef;
using smatchet::config_detail::GetAndroidSecretUnprotectorRef;
using smatchet::config_detail::GetBaseDirMutexRef;
using smatchet::config_detail::GetCacheMutexRef;
using smatchet::config_detail::GetHasCachedConfigRef;
using smatchet::config_detail::GetIoMutexRef;
using smatchet::config_detail::GetPlatformSharedOverrideRef;
using smatchet::config_detail::GetRuntimeAssetDirectoryRef;
using smatchet::config_detail::GetUserDataDirectoryRef;
using smatchet::config_detail::NormalizeDirectoryPath;
using smatchet::fileio::ScopedFileLock;

void ConfigManager::SetBaseDirectoryForFiles(const std::string& baseDir) {
    const std::string normalized = NormalizeDirectoryPath(baseDir);
    std::lock_guard<std::mutex> lk(GetBaseDirMutexRef());
    GetRuntimeAssetDirectoryRef() = normalized;
    GetUserDataDirectoryRef() = normalized;
}

void ConfigManager::SetRuntimeAssetDirectory(const std::string& baseDir) {
    const std::string normalized = NormalizeDirectoryPath(baseDir);
    std::lock_guard<std::mutex> lk(GetBaseDirMutexRef());
    GetRuntimeAssetDirectoryRef() = normalized;
}

void ConfigManager::SetUserDataDirectory(const std::string& baseDir) {
    const std::string normalized = NormalizeDirectoryPath(baseDir);
    std::lock_guard<std::mutex> lk(GetBaseDirMutexRef());
    GetUserDataDirectoryRef() = normalized;
}

void ConfigManager::SetPlatformSharedUserDataDirectoryOverride(const std::string& dir) {
    GetPlatformSharedOverrideRef() = dir.empty() ? std::string() : NormalizeDirectoryPath(dir);
}

void ConfigManager::SetAndroidSecretProvider(std::function<std::string(const std::string&)> protector,
                                             std::function<std::string(const std::string&)> unprotector) {
    // Installed once from the mobile host at boot, before the first Load. The lock orders the
    // install against a background config Save/Load that reads the providers (copy-then-call).
    std::lock_guard<std::mutex> lk(GetAndroidSecretProviderMutexRef());
    GetAndroidSecretProtectorRef() = std::move(protector);
    GetAndroidSecretUnprotectorRef() = std::move(unprotector);
}

// NOTE: these return BY VALUE (a snapshot copy taken under GetBaseDirMutexRef), NOT a reference
// into the globals. Returning a reference would let a caller read the std::string buffer after the
// lock is dropped, racing a concurrent SetUserDataDirectory that reassigns/reallocs it (the
// BackendAuditTrail writer thread re-resolves its path per event; TSan flagged exactly this). The
// copy is cheap relative to the I/O these paths gate. GetFilesBaseDirectory calls the public getter
// (not under the lock), so there is no recursive lock.
std::string ConfigManager::GetFilesBaseDirectory() { return GetUserDataDirectory(); }

std::string ConfigManager::GetRuntimeAssetDirectory() {
    std::lock_guard<std::mutex> lk(GetBaseDirMutexRef());
    const std::string& runtimeDir = GetRuntimeAssetDirectoryRef();
    if (!runtimeDir.empty()) {
        return runtimeDir;
    }
    return GetUserDataDirectoryRef();
}

std::string ConfigManager::GetUserDataDirectory() {
    std::lock_guard<std::mutex> lk(GetBaseDirMutexRef());
    const std::string& userDataDir = GetUserDataDirectoryRef();
    if (!userDataDir.empty()) {
        return userDataDir;
    }
    return GetRuntimeAssetDirectoryRef();
}

std::string ConfigManager::GetDefaultSettingsPath() {
    const std::string& base = GetRuntimeAssetDirectory();
    if (base.empty())
        return "default_settings.json";
    return base + "default_settings.json";
}

std::string ConfigManager::GetStoragePreferenceFlagPath(const std::string& runtimeAssetDir) {
    const std::string normalized = NormalizeDirectoryPath(runtimeAssetDir);
    if (normalized.empty()) {
        return "smatchet_storage_mode.txt";
    }
    return normalized + "smatchet_storage_mode.txt";
}

ConfigManager::StoragePreference ConfigManager::GetStoragePreference(const std::string& runtimeAssetDir,
                                                                     StoragePreference defaultIfMissing) {
    const std::string path = GetStoragePreferenceFlagPath(runtimeAssetDir);
    if (!FileExists(path)) {
        return defaultIfMissing;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return defaultIfMissing;
    }
    // Line-based parser: skip blank and `#`-prefixed comment lines, lowercase the first
    // bare token of the first content line, match against the two valid keywords.
    std::string line;
    while (std::getline(file, line)) {
        std::string::size_type start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t' || line[start] == '\r')) {
            ++start;
        }
        if (start == line.size() || line[start] == '#') {
            continue;
        }
        std::string token;
        while (start < line.size() && line[start] != ' ' && line[start] != '\t' && line[start] != '\r' &&
               line[start] != '\n' && line[start] != '#') {
            token.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(line[start]))));
            ++start;
        }
        if (token == "portable") {
            return StoragePreference::Portable;
        }
        if (token == "shared") {
            return StoragePreference::Shared;
        }
        break;
    }
    return defaultIfMissing;
}

VoidResult ConfigManager::SetStoragePreference(const std::string& runtimeAssetDir, StoragePreference pref) {
    const std::string path = GetStoragePreferenceFlagPath(runtimeAssetDir);
    EnsureParentDirectoryForFile(path);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        return VoidResult::Err("Could not write storage-mode marker file: " + path);
    }
    file << (pref == StoragePreference::Portable ? "portable" : "shared") << '\n'
         << "# Smatchet storage-mode marker. Authoritative across launches. Change via\n"
         << "# Preferences -> General -> Storage, or by editing the first non-comment line.\n";
    file.flush();
    if (file.fail()) {
        return VoidResult::Err("Marker write failed (flush): " + path);
    }
    return VoidOk();
}

std::string ConfigManager::GetPlatformSharedUserDataDirectory() {
    const std::string& overrideDir = GetPlatformSharedOverrideRef();
    if (!overrideDir.empty()) {
        return overrideDir;
    }
#if defined(_WIN32)
    char buf[MAX_PATH] = {};
    DWORD n = ::GetEnvironmentVariableA("LOCALAPPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        return NormalizeDirectoryPath(std::string(buf) + "\\Smatchet");
    }
    n = ::GetEnvironmentVariableA("APPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        return NormalizeDirectoryPath(std::string(buf) + "\\Smatchet");
    }
    return std::string();
#elif defined(__APPLE__)
    if (const char* home = std::getenv("HOME")) {
        return NormalizeDirectoryPath(std::string(home) + "/Library/Application Support/Smatchet");
    }
    return std::string();
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME")) {
        return NormalizeDirectoryPath(std::string(xdg) + "/Smatchet");
    }
    if (const char* home = std::getenv("HOME")) {
        return NormalizeDirectoryPath(std::string(home) + "/.config/Smatchet");
    }
    return std::string();
#endif
}

namespace smatchet {
namespace config_detail {

namespace {

#if defined(_WIN32)
// The value of an environment variable as UTF-8; empty when it is not set.
std::string EnvironmentUtf8(const wchar_t* name) {
    const DWORD size = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) {
        return std::string();
    }
    std::wstring wide(size, L'\0');
    const DWORD length = ::GetEnvironmentVariableW(name, &wide[0], size);
    if (length == 0 || length >= size) {
        return std::string();
    }
    const int bytes =
        ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return std::string();
    }
    std::string out(static_cast<std::size_t>(bytes), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(length), &out[0], bytes, nullptr, nullptr);
    return out;
}
#endif

// GetPlatformSharedUserDataDirectory reads the environment in the ANSI code page on Windows. That spelling decides
// where existing users' settings are, so it stays; this one names the same folder as the user sees it.
std::string SharedUserDataDirectoryUtf8() {
#if defined(_WIN32)
    if (GetPlatformSharedOverrideRef().empty()) {
        std::string base = EnvironmentUtf8(L"LOCALAPPDATA");
        if (base.empty()) {
            base = EnvironmentUtf8(L"APPDATA");
        }
        return base.empty() ? std::string() : NormalizeDirectoryPath(base + "\\Smatchet");
    }
#endif
    return ConfigManager::GetPlatformSharedUserDataDirectory();
}

} // namespace

std::string DefaultAgentsMdPath() {
    const std::string shared = SharedUserDataDirectoryUtf8();
    if (shared.empty()) {
        return std::string();
    }
    const std::string path = shared + "agents.md";
    try {
        (void)nlohmann::json(path).dump(); // the check a save makes
    } catch (const nlohmann::json::type_error&) {
        LOG_DEBUG("ConfigManager: the shared data folder's name is not UTF-8; no default agents.md path");
        return std::string();
    }
    return path;
}

} // namespace config_detail
} // namespace smatchet

namespace {

// File name of a user config that was read but holds no JSON object, until the UI takes it. Guarded by
// GetIoMutexRef().
std::string& PendingDamagedConfigNameRef() {
    static std::string name;
    return name;
}

// The last reason logged for an unreadable user config, empty after a good read. A load of an unreadable file is
// cached only briefly and other readers not at all: this keeps the log to one line per reason. Guarded by
// GetIoMutexRef().
std::string& LoggedUnreadableReasonRef() {
    static std::string reason;
    return reason;
}

// Bounds the memory of one read, and of the parse after it.
constexpr std::size_t kMaxConfigFileBytes = 64u * 1024u * 1024u;

enum class RawRead { Ok, Missing, Failed };

#if defined(_WIN32)

struct FileHandleCloser {
    using pointer = HANDLE;
    void operator()(HANDLE h) const { ::CloseHandle(h); }
};

bool IsNoSuchFileError(DWORD err) { return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND; }

std::string Win32Failure(const char* step, DWORD err) {
    return std::string(step) + " failed (Windows error " + std::to_string(err) + ")";
}

// Missing only when the file is known not to be there. A probe that fails for another reason (no access, a network
// drive that went away) is Failed, so the file never passes for a missing one (#2646).
RawRead ProbeFile(const std::string& path, std::string& reason) {
    const std::wstring wPath = smatchet::config_detail::Utf8ToWide(path);
    if (wPath.empty()) {
        reason = "its path is not valid UTF-8";
        return path.empty() ? RawRead::Missing : RawRead::Failed;
    }
    const DWORD attrs = ::GetFileAttributesW(wPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = ::GetLastError();
        if (smatchet::fileio::IsFileBusyWin32Error(err)) {
            return RawRead::Ok; // it may be in the middle of a replace: ReadRawFile tries more than once and decides
        }
        reason = Win32Failure("reading its attributes", err);
        return IsNoSuchFileError(err) ? RawRead::Missing : RawRead::Failed;
    }
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ? RawRead::Missing : RawRead::Ok;
}

// Win32 read avoids MinGW/libstdc++ ifstream/stringstream issues seen in release at startup.
RawRead ReadRawFile(const std::string& path, std::string& raw, std::string& reason) {
    const std::wstring wPath = smatchet::config_detail::Utf8ToWide(path);
    // FILE_SHARE_DELETE: a read never keeps another instance from replacing the file. While one does, the file can be
    // busy for a moment, which must not pass for a file that cannot be read.
    constexpr int kBusyRetries = 5;
    HANDLE opened = INVALID_HANDLE_VALUE;
    DWORD err = 0;
    for (int attempt = 0; attempt <= kBusyRetries; ++attempt) {
        opened = ::CreateFileW(wPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        err = opened == INVALID_HANDLE_VALUE ? ::GetLastError() : 0;
        if (!smatchet::fileio::IsFileBusyWin32Error(err)) {
            break;
        }
        ::Sleep(10);
    }
    if (opened == INVALID_HANDLE_VALUE) {
        reason = Win32Failure("opening it", err);
        return IsNoSuchFileError(err) ? RawRead::Missing : RawRead::Failed;
    }
    const std::unique_ptr<HANDLE, FileHandleCloser> file(opened);
    LARGE_INTEGER size{};
    if (!::GetFileSizeEx(file.get(), &size)) {
        reason = Win32Failure("reading its size", ::GetLastError());
        return RawRead::Failed;
    }
    if (size.QuadPart < 0 || size.QuadPart > static_cast<LONGLONG>(kMaxConfigFileBytes)) {
        reason = "it is larger than 64 MiB";
        return RawRead::Failed;
    }
    raw.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t off = 0;
    while (off < raw.size()) {
        const DWORD toRead = static_cast<DWORD>((std::min)(raw.size() - off, static_cast<std::size_t>(1u << 20)));
        DWORD got = 0;
        if (!::ReadFile(file.get(), &raw[off], toRead, &got, nullptr)) {
            reason = Win32Failure("reading it", ::GetLastError());
            return RawRead::Failed;
        }
        if (got == 0) {
            reason = "it ended before its reported size";
            return RawRead::Failed;
        }
        off += static_cast<std::size_t>(got);
    }
    return RawRead::Ok;
}

#else

std::string ErrnoFailure(const char* step, int err) {
    return std::string(step) + " failed (" + std::strerror(err) + ")";
}

// SECURITY (audit H2): on POSIX, verify the secret-bearing user config is not group/world readable.
// AtomicWriteTextFile lands new writes at 0600, but a config created by an older build (pre-H2) or relaxed by hand can
// still be loose — surface it loudly on read so the user can re-tighten. Scoped to the user config path only (the
// read-only default-settings file carries no secrets, so a warning there would just be noise).
void WarnIfUserConfigModeIsLoose(const std::string& path, const struct stat& st) {
    if (path == ConfigManager::GetConfigPath() &&
        smatchet::config_detail::IsLooseConfigFileMode(static_cast<unsigned int>(st.st_mode))) {
        LOG_WARN("ConfigManager: '%s' is group/world-readable (mode %#o) — it holds API secrets in "
                 "plaintext; run 'chmod 600' on it (audit H2)",
                 path.c_str(), static_cast<unsigned int>(st.st_mode) & 0777u);
    }
}

// Missing only when the file is known not to be there; see the Win32 sibling.
RawRead ProbeFile(const std::string& path, std::string& reason) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        const int err = errno;
        reason = ErrnoFailure("reading its status", err);
        return err == ENOENT || err == ENOTDIR ? RawRead::Missing : RawRead::Failed;
    }
    if (!S_ISREG(st.st_mode)) {
        return RawRead::Missing;
    }
    WarnIfUserConfigModeIsLoose(path, st);
    return RawRead::Ok;
}

RawRead ReadRawFile(const std::string& path, std::string& raw, std::string& reason) {
    errno = 0;
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        const int err = errno;
        reason = ErrnoFailure("opening it", err);
        return err == ENOENT ? RawRead::Missing : RawRead::Failed;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (!file || size < 0) {
        reason = "reading its size failed";
        return RawRead::Failed;
    }
    // The cap matches the Win32 sibling: a pathologically large file can't balloon the heap before the bounded parse.
    if (size > static_cast<std::streamoff>(kMaxConfigFileBytes)) {
        reason = "it is larger than 64 MiB";
        return RawRead::Failed;
    }
    raw.resize(static_cast<std::size_t>(size));
    if (size > 0 && !file.read(&raw[0], static_cast<std::streamsize>(size))) {
        reason = "reading it failed or it ended before its reported size";
        return RawRead::Failed;
    }
    return RawRead::Ok;
}

#endif

// The file's bytes as a JSON object; false with `error` set when they are not one.
bool ParseConfigObject(const std::string& raw, nlohmann::json& out, std::string& error) {
    if (raw.empty()) {
        error = "the file is empty";
        return false;
    }
    // Bounded parse: the config file is owner-only, but a deeply-nested document would otherwise stack-overflow the
    // recursive ~json teardown (Pillar 3). ParseBounded never throws — it signals failure via a non-empty error. The
    // byte bound matches the read cap: a config in the 4–64 MiB window is legitimately large (e.g. many
    // recents/boards), so ParseBounded's 4 MiB default would be too small.
    nlohmann::json parsed = smatchet::json_safe::ParseBounded(raw, error, kMaxConfigFileBytes);
    if (!error.empty()) {
        return false;
    }
    if (!parsed.is_object()) {
        error = "its root is not a JSON object";
        return false;
    }
    out = std::move(parsed);
    return true;
}

// Caller holds GetIoMutexRef().
void NoteUnreadableLocked(const std::string& path, bool isUserConfig, const std::string& reason) {
    if (!isUserConfig) {
        LOG_WARN("ConfigManager: '%s' exists but could not be read: %s", path.c_str(), reason.c_str());
        return;
    }
    if (LoggedUnreadableReasonRef() != reason) {
        LoggedUnreadableReasonRef() = reason;
        LOG_ERROR("ConfigManager: the config file '%s' exists but could not be read: %s. Defaults are in use and "
                  "settings are not saved over it.",
                  path.c_str(), reason.c_str());
    }
}

// Caller holds GetIoMutexRef().
void NoteDamagedLocked(const std::string& path, bool isUserConfig, const std::string& error) {
    LOG_ERROR("ConfigManager: failed to parse config '%s': %s", path.c_str(), error.c_str());
    if (isUserConfig) {
        // User config specifically (this loader also reads default-settings and locale files): latch the one-shot
        // startup warning so the UI can tell the user their settings reverted to defaults.
        PendingDamagedConfigNameRef() = FileNameOfPath(path);
    }
}

} // namespace

ConfigManager::StartupConfigWarning ConfigManager::TakeStartupConfigWarning(const TrackerConfig& live) {
    StartupConfigWarning out;
    {
        std::lock_guard<std::mutex> lock(GetIoMutexRef());
        std::swap(out.FileName, PendingDamagedConfigNameRef());
    }
    if (live.FromUnreadableFile) {
        out.FileName = FileNameOfPath(GetConfigPath());
        out.Unreadable = true;
    }
    return out;
}

namespace smatchet {
namespace config_detail {

ConfigFileRead ReadConfigFile(const std::string& path) {
    ConfigFileRead result;
    const bool isUserConfig = path == ConfigManager::GetConfigPath();
    std::string raw;
    std::string reason;
    // The probe comes before the file lock, which creates a sidecar: a file that is not there must not get one.
    RawRead read = ProbeFile(path, reason);
    const std::unique_ptr<ScopedFileLock> fileLock = read == RawRead::Ok ? LockForRead(path) : nullptr;
    std::lock_guard<std::mutex> lock(GetIoMutexRef());
    if (read == RawRead::Ok) {
        read = ReadRawFile(path, raw, reason);
    }
    if (read == RawRead::Missing) {
        return result;
    }
    if (read == RawRead::Failed) {
        result.State = ConfigFileState::Unreadable;
        NoteUnreadableLocked(path, isUserConfig, reason);
        return result;
    }
    if (isUserConfig) {
        LoggedUnreadableReasonRef().clear();
    }
    if (!ParseConfigObject(raw, result.Json, reason)) {
        result.State = ConfigFileState::Damaged;
        result.Raw = std::move(raw);
        NoteDamagedLocked(path, isUserConfig, reason);
        return result;
    }
    result.State = ConfigFileState::Loaded;
    return result;
}

bool KeepDamagedConfigCopy(const std::string& path, const std::string& raw) {
    if (raw.empty()) {
        return true;
    }
    static std::mutex copiesMutex;
    static std::map<std::string, std::string> lastCopyPaths; // by damaged file
    std::lock_guard<std::mutex> lock(copiesMutex);
    const auto last = lastCopyPaths.find(path);
    if (last != lastCopyPaths.end() && smatchet::fileio::FileContentEquals(last->second, raw.data(), raw.size())) {
        return true;
    }
    const std::int64_t now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const std::string copyPath = path + ".corrupt-" + std::to_string(now);
    if (!ConfigManager::AtomicWriteTextFile(copyPath, raw)) {
        LOG_ERROR("ConfigManager: the damaged config '%s' could not be copied to '%s', so it is not overwritten",
                  path.c_str(), copyPath.c_str());
        return false;
    }
    lastCopyPaths[path] = copyPath;
    LOG_WARN("ConfigManager: the damaged config '%s' is about to be replaced; a copy is kept as '%s'", path.c_str(),
             copyPath.c_str());
    return true;
}

nlohmann::json MergeOverDefaultSettings(const nlohmann::json& user) {
    nlohmann::json merged = ConfigManager::LoadJsonFile(ConfigManager::GetDefaultSettingsPath());
    merged.update(user);
    return merged;
}

bool LoadConfigWriteBase(nlohmann::json& out) {
    const std::string path = ConfigManager::GetConfigPath();
    const ConfigFileRead user = ReadConfigFile(path);
    const bool safe = user.State != ConfigFileState::Unreadable &&
                      (user.State != ConfigFileState::Damaged || KeepDamagedConfigCopy(path, user.Raw));
    if (!safe) {
        LOG_ERROR("ConfigManager: settings were not saved, to keep the existing file '%s'", path.c_str());
        NoteConfigWriteOutcome(false);
        return false;
    }
    NoteSettingsBeforeWrite(user.Json);
    out = MergeOverDefaultSettings(user.Json);
    return true;
}

} // namespace config_detail
} // namespace smatchet

nlohmann::json ConfigManager::LoadJsonFile(const std::string& path) {
    return smatchet::config_detail::ReadConfigFile(path).Json;
}

nlohmann::json ConfigManager::LoadMergedConfigJson(bool* outUnreadable) {
    const smatchet::config_detail::ConfigFileRead user = smatchet::config_detail::ReadConfigFile(GetConfigPath());
    if (outUnreadable != nullptr) {
        *outUnreadable = user.State == smatchet::config_detail::ConfigFileState::Unreadable;
    }
    return smatchet::config_detail::MergeOverDefaultSettings(user.Json);
}

std::string ConfigManager::NormalizeUiLanguageCode(const std::string& code) {
    std::string s;
    s.reserve(code.size());
    for (char c : code) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    if (s == "fr" || s == "fr-fr" || s == "fr_fr") {
        return "fr-FR";
    }
    return "en-US";
}

namespace {

// #2641: a failed config write used to be visible only as a LOG_ERROR line. `episodeOpen` is up from
// the first failed write until the next successful one; `noticePending` is raised once per episode
// and lowered by the UI's take, so a disk that keeps failing yields one cue, not one per retry.
std::atomic<bool>& ConfigWriteFailureEpisodeOpenRef() {
    static std::atomic<bool> open{false};
    return open;
}

std::atomic<bool>& ConfigWriteFailureNoticePendingRef() {
    static std::atomic<bool> pending{false};
    return pending;
}

// Config file whose failed Lua consent write must still settle it (NoteLuaConsentInitialized).
// Guarded by GetIoMutexRef().
std::string& LuaConsentInitializedPathRef() {
    static std::string path;
    return path;
}

} // namespace

namespace smatchet {
namespace config_detail {

void NoteConfigWriteOutcome(bool ok) {
    if (ok) {
        ConfigWriteFailureEpisodeOpenRef().store(false, std::memory_order_release);
        return;
    }
    if (!ConfigWriteFailureEpisodeOpenRef().exchange(true, std::memory_order_acq_rel)) {
        ConfigWriteFailureNoticePendingRef().store(true, std::memory_order_release);
    }
}

void NoteLuaConsentInitialized(const std::string& path) {
    std::lock_guard<std::mutex> lock(GetIoMutexRef());
    LuaConsentInitializedPathRef() = path;
}

bool IsLuaConsentInitializedNoted(const std::string& path) {
    std::lock_guard<std::mutex> lock(GetIoMutexRef());
    return LuaConsentInitializedPathRef() == path;
}

bool HasLuaConsentKeys(const nlohmann::json& j) {
    return j.contains("approved_lua_scripts") || j.contains("lua_script_consent_initialized") ||
           j.contains("lua_script_consent_enforced");
}

} // namespace config_detail
} // namespace smatchet

bool ConfigManager::TakeConfigWriteFailureNotice() {
    return ConfigWriteFailureNoticePendingRef().exchange(false, std::memory_order_acq_rel);
}

bool ConfigManager::WriteConfigJson(const nlohmann::json& j) {
    // Pillar-2 gate (close-gate-gaps Slice 1a): the central config-write chokepoint — every
    // ConfigManager::Save* funnels here. Blocking (lock + ScopedFileLock + atomic disk write),
    // so it must never run on the UI render thread (#565/#732). Warn-only for now; hardens to a
    // debug assert once Slice 1b clears the live violators.
    UiThreadAffinity::WarnIfOnUiThread("ConfigManager::WriteConfigJson");
    const std::string path = GetConfigPath();
    std::unique_ptr<ScopedFileLock> fileLock; // before the IO mutex, see ConfigFileTransaction
    if (!smatchet::config_detail::ConfigFileTransaction::HeldByThisThread(path)) {
        fileLock = std::make_unique<ScopedFileLock>(
            path, std::chrono::duration_cast<std::chrono::milliseconds>(smatchet::config_file_wait::WriteDeadline() -
                                                                        std::chrono::steady_clock::now()));
        if (fileLock->TimedOut()) {
            LOG_WARN("ConfigManager: another instance is using '%s', so it was not changed", path.c_str());
            smatchet::config_detail::NoteConfigWriteOutcome(false);
            return false;
        }
    }
    std::lock_guard<std::mutex> lock(GetIoMutexRef());
    // Defense-in-depth (security backlog 2026-06-15): strip CR/LF/NUL from the header/URL-bound keys
    // at this central chokepoint so the `config.set` / Lua direct-write paths (which bypass Save's
    // per-field sanitize) cannot persist an HTTP-header/URL-smuggling payload. Copy-then-sanitize
    // leaves the caller's json untouched; the copy is cheap on this infrequent (non-per-frame) path.
    nlohmann::json sanitized = j;
    smatchet::config_detail::SanitizeHeaderBoundConfigKeys(sanitized);
    const bool settlesLuaConsent =
        LuaConsentInitializedPathRef() == path && smatchet::config_detail::HasLuaConsentKeys(sanitized);
    if (settlesLuaConsent) {
        sanitized["lua_script_consent_initialized"] = true;
    }
    const std::string content = sanitized.dump(4);
    const bool ok = AtomicWriteTextFile(path, content);
    if (!ok) {
        LOG_ERROR("ConfigManager: atomic write failed for '%s'", path.c_str());
    } else if (settlesLuaConsent) {
        LuaConsentInitializedPathRef().clear(); // the file holds it now
    }
    if (ok) {
        smatchet::config_detail::NoteSettingsWritten(sanitized);
    }
    smatchet::config_detail::NoteConfigWriteOutcome(ok);
    return ok;
}

void ConfigManager::InvalidateCache() {
    std::lock_guard<std::mutex> lock(GetCacheMutexRef());
    GetHasCachedConfigRef() = false;
    ++smatchet::config_detail::GetConfigCacheGenerationRef();
}

std::string ConfigManager::GetConfigPath() {
    const std::string& base = GetUserDataDirectory();
    if (base.empty())
        return "smatchet_config.json";
    return base + "smatchet_config.json";
}

std::string ConfigManager::GetViewsPath() {
    const std::string& base = GetUserDataDirectory();
    if (base.empty())
        return "smatchet_views.json";
    return base + "smatchet_views.json";
}

std::string ConfigManager::GetImGuiSettingsPath() {
    const std::string& base = GetUserDataDirectory();
    if (base.empty())
        return "imgui.ini";
    return base + "imgui.ini";
}

std::string ConfigManager::GetMobileImGuiSettingsPath() {
    // Sibling of imgui.ini for the mobile content-dockspace layout. GetUserDataDirectory()
    // already resolves to the host-injected filesDir on Android, so the same base applies.
    const std::string& base = GetUserDataDirectory();
    if (base.empty())
        return "imgui_mobile.ini";
    return base + "imgui_mobile.ini";
}

namespace {

// The check for an existing file and the write are one step for another instance that starts now.
bool WriteDefaultImGuiLayout(const TrackerConfig& cfg, bool onlyIfMissing) {
    const std::string path = ConfigManager::GetImGuiSettingsPath();
    const ScopedFileLock fileLock(path,
                                  std::chrono::duration_cast<std::chrono::milliseconds>(
                                      smatchet::config_file_wait::WriteDeadline() - std::chrono::steady_clock::now()));
    std::lock_guard<std::mutex> lock(GetIoMutexRef());
    std::string reason;
    if (onlyIfMissing && ProbeFile(path, reason) != RawRead::Missing) {
        return true; // also when it is busy or denied: it holds the user's layout
    }
    if (fileLock.TimedOut() ||
        !ConfigManager::AtomicWriteTextFile(path, ConfigManager::DefaultImGuiDockLayoutIniFor(cfg))) {
        LOG_WARN("ConfigManager: could not write default ImGui layout '%s'.", path.c_str());
        return false;
    }
    return true;
}

} // namespace

bool ConfigManager::WriteDefaultImGuiSettingsFile(const TrackerConfig& cfg) {
    return WriteDefaultImGuiLayout(cfg, /*onlyIfMissing=*/false);
}

void ConfigManager::EnsureDefaultImGuiSettingsFile(const TrackerConfig& cfg) {
    (void)WriteDefaultImGuiLayout(cfg, /*onlyIfMissing=*/true); // logged; ImGui starts with its own layout then
}

void ConfigManager::PrepareImGuiSettingsForBoot() {
    TrackerConfig bootCfg = Load();
    if (bootCfg.LayoutSchemaVersion < kCurrentLayoutSchemaVersion) {
        if (!WriteDefaultImGuiSettingsFile(bootCfg)) {
            return; // the version stays, so the next start tries again
        }
        bootCfg.LayoutSchemaVersion = kCurrentLayoutSchemaVersion;
        Save(bootCfg);
    } else {
        EnsureDefaultImGuiSettingsFile(bootCfg);
    }
}

bool ConfigManager::AtomicWriteTextFile(const std::string& path, const std::string& content) {
    EnsureParentDirectoryForFile(path);
    // The one hardened writer lives in layer-0 FileIo: a unique exclusive temp sibling (POSIX: O_EXCL +
    // O_NOFOLLOW, created 0600 and fchmod'ed before the first byte, so a planted file or symlink can
    // neither be written through nor leave this secret-bearing config group/world readable), fsync of the
    // file and its parent directory, then one atomic rename. A failure removes the temp, keeps the prior
    // file, and is logged by FileIo.
    smatchet::fileio::AtomicWriteOptions options;
    options.OwnerOnly = true;
    options.Durable = true;
    std::string error;
    return smatchet::fileio::WriteFileAtomically(path, content.data(), content.size(), options, error);
}
