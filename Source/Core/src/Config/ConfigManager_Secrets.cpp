// Secret persistence for ConfigManager: the table of stored secrets, how each platform stores one, and the Save/Load
// secret entry points. Concentrates the DPAPI / Android Keystore secret-at-rest surface into one reviewable TU.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "JiraBackendInstancesPure.h"
#include "JsonParseUtil.h"
#include "Logger.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <utility>

namespace {

// Purge legacy keys carried over from the deleted SMATCHET_WITH_AGENTIC config block.
// Save() merges over existing on-disk JSON via LoadMergedConfigJson(); without explicit
// j.erase() the agentic-era settings would persist indefinitely.
void PurgeLegacyAgenticKeys(nlohmann::json& j) {
    j.erase("agentic_poll_enabled");
    j.erase("agentic_poll_interval_sec");
    j.erase("agentic_poll_source");
    j.erase("agentic_poll_query");
    j.erase("handoff_harness_bin_path");
    j.erase("handoff_runner_name");
    j.erase("handoff_clarification_post_to_github");
    j.erase("handoff_auto_create_pr_if_missing");
    j.erase("handoff_pr_base_branch");
    j.erase("handoff_pr_body_template");
    j.erase("handoff_git_bin_path");
    j.erase("handoff_gh_bin_path");
    j.erase("handoff_pr_iteration_budget");
    j.erase("handoff_pr_comment_poll_interval_sec");
    j.erase("handoff_auto_start_on_approve");
    j.erase("coderabbit_react");
    j.erase("ci_react");
}

} // namespace

namespace smatchet {
namespace config_detail {

// Persist-decision for one config secret. `encrypted` is the ProtectSecretForConfig result — empty
// means the DPAPI encrypt FAILED (or `value` was empty, i.e. nothing to protect). Issue #1770: a
// non-empty secret whose encrypt failed must fall back to the plaintext key rather than be dropped.
SecretPersistAction DecideSecretPersist(const std::string& value, const std::string& encrypted) {
    if (!encrypted.empty()) {
        return SecretPersistAction::StoreCiphertext;
    }
    if (value.empty()) {
        return SecretPersistAction::ClearBoth;
    }
    return SecretPersistAction::StorePlaintext; // encrypt failed on a real secret — keep plaintext
}

void ApplySecretPersist(nlohmann::json& j, const char* plainKey, const char* encKey, const std::string& value,
                        const std::string& encrypted) {
    switch (DecideSecretPersist(value, encrypted)) {
    case SecretPersistAction::StoreCiphertext:
        j[encKey] = encrypted; // ciphertext replaces any prior plaintext copy
        j.erase(plainKey);
        break;
    case SecretPersistAction::StorePlaintext:
        // DPAPI failed on a real secret — persist the current plaintext rather than drop the only
        // copy (#1770), but never silently: this downgrades the at-rest posture to cleartext, so
        // the operator gets a loud, per-key signal (key name only — never the value).
        LOG_WARN("Config: secret '%s' could not be encrypted (DPAPI failure) — storing it in PLAINTEXT in "
                 "smatchet_config.json. Check the Windows Data Protection service, then re-save preferences to "
                 "re-encrypt.",
                 plainKey);
        j[plainKey] = value; // DPAPI failed — persist the current plaintext, not an empty ciphertext
        j.erase(encKey);
        break;
    case SecretPersistAction::ClearBoth:
        j.erase(encKey);
        j.erase(plainKey);
        break;
    }
}

SecretStorage PlatformSecretStorage() {
#if defined(_WIN32)
    return SecretStorage::Dpapi;
#elif defined(__ANDROID__)
    return SecretStorage::Keystore;
#else
    return SecretStorage::Plain;
#endif
}

LoadedSecret ReadStoredSecret(const nlohmann::json& holder, const char* plainKey, const char* encKey,
                              SecretStorage storage, const SecretCodec& codec) {
    LoadedSecret out;
    std::string plain = JsonStringFieldOr(holder, plainKey);
    std::string sealed = JsonStringFieldOr(holder, encKey);
    out.PlainTextFound = storage != SecretStorage::Plain && !plain.empty();
    if (!sealed.empty() && storage != SecretStorage::Plain) {
        out.Value = codec.Unprotect(encKey, sealed);
        if (!out.Value.empty()) {
            out.Status = LoadedSecret::State::Ok;
            out.PlainTextFound = false; // a plain-text sibling is ignored, and the next save drops it
            return out;
        }
    }
    // SECURITY (audit H21357#1357): on Android a stored ciphertext that cannot be unsealed (tampering, a rotated key, a
    // file from another device) is never downgraded to a plain-text sibling, which someone may have injected.
    const bool trustPlain = storage != SecretStorage::Keystore || sealed.empty();
    if (trustPlain && !plain.empty()) {
        out.Status = LoadedSecret::State::Ok;
        out.Value = std::move(plain);
    } else if (!sealed.empty()) {
        out.Status = LoadedSecret::State::Undecryptable;
        out.Ciphertext = std::move(sealed);
    }
    return out;
}

void WriteStoredSecret(nlohmann::json& holder, const char* plainKey, const char* encKey, const std::string& value,
                       SecretStorage storage, const SecretCodec& codec) {
    if (value.empty()) {
        holder.erase(plainKey);
        holder.erase(encKey);
        return;
    }
    const std::string stored = storage == SecretStorage::Plain ? std::string() : JsonStringFieldOr(holder, encKey);
    if (!stored.empty() && codec.Unprotect(encKey, stored) == value) {
        holder.erase(plainKey);
        return;
    }
    switch (storage) {
    case SecretStorage::Dpapi:
        ApplySecretPersist(holder, plainKey, encKey, value, codec.Protect(value));
        break;
    case SecretStorage::Keystore: {
        // SECURITY (audit H21357#1357): fails closed. An Android profile file is no reliable owner-only boundary, so a
        // secret that cannot be sealed is dropped rather than written as plain text.
        holder.erase(plainKey);
        const std::string sealed = codec.Protect(value);
        if (sealed.empty()) {
            holder.erase(encKey);
        } else {
            holder[encKey] = sealed;
        }
        break;
    }
    case SecretStorage::Plain:
        holder[plainKey] = value;
        holder.erase(encKey);
        break;
    }
}

void EncryptKeptSecret(nlohmann::json& holder, const char* plainKey, const char* encKey, SecretStorage storage,
                       const SecretCodec& codec) {
    if (storage == SecretStorage::Plain) {
        return;
    }
    const LoadedSecret stored = ReadStoredSecret(holder, plainKey, encKey, storage, codec);
    if (stored.Status == LoadedSecret::State::Ok) {
        WriteStoredSecret(holder, plainKey, encKey, stored.Value, storage, codec);
    } else {
        holder.erase(plainKey); // Android: plain text beside a ciphertext it cannot read
    }
}

namespace {

const SecretCodec& PlatformSecretCodec() {
    static const SecretCodec codec{ProtectSecretForConfig, UnprotectSecretFieldFromConfig};
    return codec;
}

struct StoredSecret {
    const char* PlainKey;
    const char* EncKey;
    std::string TrackerConfig::*Value;
    // Goes into an HTTP header: CR, LF and NUL are stripped before it is stored (security backlog 2026-05-17).
    // config.set and Lua cannot write these keys (ConfigSetKeyTable); if one ever becomes writable there, it needs the
    // same.
    bool HeaderBound;
    // Windows: plain text found under the plain key is encrypted at the next load, not at the next save. May be null.
    bool SecretMigrationFlags::*EagerMigration;
};

// Also names its keys for the two-instance save: see SettingGroupOf.
const StoredSecret kStoredSecrets[] = {
    {"token", "token_enc", &TrackerConfig::ApiToken, false, nullptr},
    {"plane_api_key", "plane_api_key_enc", &TrackerConfig::PlaneApiKey, false, nullptr},
    {"github_pat", "github_pat_enc", &TrackerConfig::GitHubPat, false, nullptr},
    {"linear_api_key", "linear_api_key_enc", &TrackerConfig::LinearApiKey, false, nullptr},
    {"bugreport_github_pat", "bugreport_github_pat_enc", &TrackerConfig::BugReportGitHubPat, false, nullptr},
    {"mcp_auth_token", "mcp_auth_token_enc", &TrackerConfig::McpAuthToken, true, &SecretMigrationFlags::McpAuthToken},
    {"ai_api_key", "ai_api_key_enc", &TrackerConfig::AiApiKey, true, &SecretMigrationFlags::AiApiKey},
    {"ai_anthropic_api_key", "ai_anthropic_api_key_enc", &TrackerConfig::AiAnthropicApiKey, true,
     &SecretMigrationFlags::AiAnthropicApiKey},
    {"ai_deepseek_api_key", "ai_deepseek_api_key_enc", &TrackerConfig::AiDeepSeekApiKey, true,
     &SecretMigrationFlags::AiDeepSeekApiKey},
#if defined(SMATCHET_WITH_WHISPER)
    {"whisper_api_key", "whisper_api_key_enc", &TrackerConfig::WhisperApiKey, false,
     &SecretMigrationFlags::WhisperApiKey},
#endif
};

void NotePlainTextFound(const StoredSecret* secret, SecretMigrationFlags& migrate) {
#if defined(__ANDROID__)
    (void)secret;
    migrate.LegacyPlaintext = true; // sealed, or dropped, by the save that follows this load
#else
    if (secret != nullptr && secret->EagerMigration != nullptr) {
        migrate.*(secret->EagerMigration) = true;
    }
#endif
}

struct SiteBoundSecret {
    const char* PlainKey;
    const char* EncKey;
    const char* SiteKey;
    const char* UrlKey;
    const char* DefaultScheme; // see SecretSiteOf
    std::string TrackerConfig::*Secret;
    std::string TrackerConfig::*Url;
    bool TrackerConfig::*Withheld;
};

const SiteBoundSecret kSiteBoundSecrets[] = {
    {"token", "token_enc", "token_site", "domain", "https://", &TrackerConfig::ApiToken, &TrackerConfig::Domain,
     &TrackerConfig::ApiTokenWithheld},
    {"plane_api_key", "plane_api_key_enc", "plane_api_key_site", "plane_url", "http://", &TrackerConfig::PlaneApiKey,
     &TrackerConfig::PlaneUrl, &TrackerConfig::PlaneApiKeyWithheld},
};

// The keys without a recorded site. The AI keys are not here: two of them share one address field, which changes with
// the provider, and a server of the user's own gets a key only after a separate consent.
struct AddressedSecret {
    std::string TrackerConfig::*Secret;
    const char* UrlKey;
    std::string TrackerConfig::*Url;
    const char* DefaultUrl; // what an empty address means
};

const AddressedSecret kAddressedSecrets[] = {
    {&TrackerConfig::GitHubPat, "github_base_url", &TrackerConfig::GitHubBaseUrl, "https://api.github.com"},
    {&TrackerConfig::LinearApiKey, "linear_base_url", &TrackerConfig::LinearBaseUrl, "https://api.linear.app"},
    {&TrackerConfig::BugReportGitHubPat, "bugreport_github_base_url", &TrackerConfig::BugReportGitHubBaseUrl,
     "https://api.github.com"},
};

// Whether a save of `config` over `j` gives the secret another address than the one it is stored with.
bool ChangesAddress(const nlohmann::json& j, const TrackerConfig& config, const StoredSecret& secret) {
    for (const AddressedSecret& s : kAddressedSecrets) {
        if (s.Secret != secret.Value) {
            continue;
        }
        const std::string& next = config.*s.Url;
        const auto siteOf = [&s](const std::string& url) {
            const std::string site = SecretSiteOf(url);
            return site.empty() ? std::string(s.DefaultUrl) : site;
        };
        return !IsSettingOverridden(config, s.UrlKey, next) && siteOf(JsonStringFieldOr(j, s.UrlKey)) != siteOf(next);
    }
    return false;
}

const SiteBoundSecret* FindSiteBound(const StoredSecret& secret) {
    for (const SiteBoundSecret& s : kSiteBoundSecrets) {
        if (s.Secret == secret.Value) {
            return &s;
        }
    }
    return nullptr;
}

LoadedSecret ReadPlatformSecret(const nlohmann::json& holder, const char* plainKey, const char* encKey) {
    return ReadStoredSecret(holder, plainKey, encKey, PlatformSecretStorage(), PlatformSecretCodec());
}

// Trimmed, as Preferences does with what it shows.
bool IsStoredValue(const nlohmann::json& j, const StoredSecret& secret, const std::string& value) {
    return TrimCopyAsciiWhitespace(ReadPlatformSecret(j, secret.PlainKey, secret.EncKey).Value) ==
           TrimCopyAsciiWhitespace(value);
}

// Whether `config` had the secret when it was loaded or last saved, and the user removed it since.
bool IsSecretCleared(const TrackerConfig& config, const char* encKey, const std::string& value) {
    return value.empty() && config.Baseline && !JsonStringFieldOr(config.Baseline->Settings, encKey).empty();
}

// True when a save of `config` must leave the stored secret, and the site recorded for it, alone.
bool KeepsStoredSecret(const nlohmann::json& j, const TrackerConfig& config, const StoredSecret& secret) {
    const std::string& value = config.*secret.Value;
    const SiteBoundSecret* const site = FindSiteBound(secret);
    if (value.empty()) {
        // The load withheld it, or could not decrypt it, and no new one was entered.
        if (site != nullptr && config.*site->Withheld && j.contains(site->SiteKey) &&
            !IsSecretCleared(config, secret.EncKey, value)) {
            return true;
        }
        const std::string stored = JsonStringFieldOr(j, secret.EncKey);
        return !stored.empty() && std::any_of(config.UnreadableSecrets.begin(), config.UnreadableSecrets.end(),
                                              [&](const UnreadableSecret& unreadable) {
                                                  return unreadable.Key == secret.EncKey &&
                                                         unreadable.Ciphertext == stored;
                                              });
    }
    if (IsSecretOverridden(config, secret.EncKey, value)) {
        return true;
    }
    // The stored token while the environment replaces its site: saved again, it would be recorded for that site.
    return site != nullptr && IsSettingOverridden(config, site->UrlKey, config.*site->Url) &&
           IsStoredValue(j, secret, value);
}

// A key is about to replace the stored one while the environment gives its address: the two belong together. A stored
// key that cannot be read just now counts as replaced: that stores an address too many, the other way round a new key
// could go to the old address.
void KeepOverriddenAddressWithNewSecret(const nlohmann::json& j, const TrackerConfig& config,
                                        const StoredSecret& secret) {
    const std::string& value = config.*secret.Value;
    for (const AddressedSecret& s : kAddressedSecrets) {
        if (s.Secret == secret.Value && !value.empty() && IsSettingOverridden(config, s.UrlKey, config.*s.Url) &&
            !IsStoredValue(j, secret, value)) {
            config.Overrides->NoteChanged(s.UrlKey);
        }
    }
}

} // namespace

std::string PlainKeyOfSecret(const std::string& key) {
    for (const StoredSecret& secret : kStoredSecrets) {
        if (key == secret.PlainKey || key == secret.EncKey) {
            return secret.PlainKey;
        }
    }
    return std::string();
}

void AddSecretValues(nlohmann::json& j, const TrackerConfig& config) {
    for (const StoredSecret& secret : kStoredSecrets) {
        j[secret.EncKey] = TrimCopyAsciiWhitespace(config.*secret.Value);
    }
    nlohmann::json sites = nlohmann::json::array();
    for (std::size_t i = 1; i < config.JiraBackends.size(); ++i) {
        const JiraBackendInstance& site = config.JiraBackends[i];
        sites.push_back({{"domain", site.Domain}, {"email", site.Email}, {"token_enc", site.ApiToken}});
    }
    j["jira_backends"] = std::move(sites);
}

std::string SecretSiteOf(const std::string& url, const char* defaultScheme) {
    std::string authority = TrimCopyAsciiWhitespace(SanitizeConfigStringValue(url));
    if (authority.empty()) {
        return std::string();
    }
    std::string scheme = defaultScheme;
    if (authority.compare(0, 8, "https://") == 0) {
        scheme = "https://";
        authority.erase(0, 8);
    } else if (authority.compare(0, 7, "http://") == 0) {
        scheme = "http://";
        authority.erase(0, 7);
    }
    const std::string::size_type slash = authority.find('/');
    // An empty host ("https:///x") or a second scheme ("HTTPS://x"): HTTP clients read those differently, so keep it
    // all.
    if (slash != std::string::npos && slash != 0 && authority[slash - 1] != ':') {
        authority.resize(slash);
    }
    return scheme + ToLowerAsciiCopy(std::move(authority));
}

void WithholdSecretsOfOtherSites(const nlohmann::json& j, TrackerConfig& cfg) {
    for (const SiteBoundSecret& s : kSiteBoundSecrets) {
        if ((cfg.*s.Secret).empty() || !j.contains(s.SiteKey)) {
            continue;
        }
        const nlohmann::json& site = j[s.SiteKey];
        if (site.is_string() && site.get_ref<const std::string&>() == SecretSiteOf(cfg.*s.Url, s.DefaultScheme)) {
            continue;
        }
        (cfg.*s.Secret).clear();
        cfg.*s.Withheld = true;
    }
}

namespace {

// SMATCHET_TRACKER_BASE_URL replaces the active tracker's site after the load, so the file's site says nothing about
// where the token goes: give that tracker its stored token back.
void RestoreSecretForEnvironmentSite(const nlohmann::json& j, TrackerConfig& cfg) {
    const char* const envSite = std::getenv("SMATCHET_TRACKER_BASE_URL");
    if (envSite == nullptr || envSite[0] == '\0') {
        return;
    }
    const std::string tracker = ToLowerAsciiCopy(cfg.TrackerType);
    if (tracker == "github" || tracker == "linear") {
        return;
    }
    const SiteBoundSecret& s = kSiteBoundSecrets[tracker == "plane" ? 1 : 0];
    // A --backend-type override comes after the variable was routed: then it named another tracker's site.
    if (!(cfg.*s.Withheld) || !(cfg.*s.Secret).empty() || cfg.*s.Url != envSite) {
        return;
    }
    cfg.*s.Secret = ReadPlatformSecret(j, s.PlainKey, s.EncKey).Value;
}

} // namespace

void SettleWithheldSecrets(const nlohmann::json& j, TrackerConfig& cfg, bool log) {
    RestoreSecretForEnvironmentSite(j, cfg);
    for (const SiteBoundSecret& s : kSiteBoundSecrets) {
        cfg.*s.Withheld = cfg.*s.Withheld && (cfg.*s.Secret).empty();
        if (log && cfg.*s.Withheld) {
            LOG_WARN("ConfigManager: '%s' changed since the tracker token was saved, so the token is not used. Check "
                     "the site in Preferences, then enter the token again.",
                     s.UrlKey);
        }
    }
}

void RecordSecretSiteBeforeChange(nlohmann::json& j, const std::string& urlKey) {
    for (const SiteBoundSecret& s : kSiteBoundSecrets) {
        if (urlKey == s.UrlKey && !j.contains(s.SiteKey) &&
            !(JsonStringFieldOr(j, s.PlainKey).empty() && JsonStringFieldOr(j, s.EncKey).empty())) {
            j[s.SiteKey] = SecretSiteOf(JsonStringFieldOr(j, s.UrlKey), s.DefaultScheme);
        }
    }
}

void SettleSitesOfKeptSecrets(nlohmann::json& j, const TrackerConfig& config) {
    for (const StoredSecret& secret : kStoredSecrets) {
        if (!KeepsStoredSecret(j, config, secret)) {
            KeepOverriddenAddressWithNewSecret(j, config, secret);
            continue;
        }
        if (const SiteBoundSecret* const site = FindSiteBound(secret)) {
            RecordSecretSiteBeforeChange(j, site->UrlKey);
        } else if (ChangesAddress(j, config, secret) &&
                   !(JsonStringFieldOr(j, secret.PlainKey).empty() && JsonStringFieldOr(j, secret.EncKey).empty())) {
            LOG_WARN(
                "ConfigManager: the address for '%s' changed, so the stored key, which was not in use, is removed. "
                "Enter a key for the new address in Preferences.",
                secret.PlainKey);
            j.erase(secret.PlainKey);
            j.erase(secret.EncKey);
        }
    }
}

void SaveSecretsAndPurgeLegacy(nlohmann::json& j, const TrackerConfig& config) {
    PurgeLegacyAgenticKeys(j);
    for (const StoredSecret& secret : kStoredSecrets) {
        // The bug-report token is stored only while the user asks for it.
        const bool wanted = secret.Value != &TrackerConfig::BugReportGitHubPat || config.BugReportPersistPat;
        if (wanted && KeepsStoredSecret(j, config, secret)) {
            EncryptKeptSecret(j, secret.PlainKey, secret.EncKey, PlatformSecretStorage(), PlatformSecretCodec());
            continue;
        }
        if (config.Overrides && config.Overrides->Secrets.count(secret.EncKey) != 0) {
            config.Overrides->NoteChanged(secret.EncKey);
        }
        std::string value = wanted ? config.*secret.Value : std::string();
        if (secret.HeaderBound) {
            value = SanitizeConfigStringValue(value);
        }
        WriteStoredSecret(j, secret.PlainKey, secret.EncKey, value, PlatformSecretStorage(), PlatformSecretCodec());
        if (wanted && value.empty() && PlatformSecretStorage() == SecretStorage::Plain) {
            j[secret.PlainKey] = ""; // over a value of the default settings, which would come back otherwise
        }
        if (const SiteBoundSecret* const site = FindSiteBound(secret)) {
            if (value.empty()) {
                j.erase(site->SiteKey);
            } else {
                j[site->SiteKey] = SecretSiteOf(config.*site->Url, site->DefaultScheme);
            }
        }
    }
}

void LoadSecretFields(const nlohmann::json& j, TrackerConfig& cfg, SecretMigrationFlags& migrate) {
    cfg.UnreadableSecrets.clear();
    for (const StoredSecret& secret : kStoredSecrets) {
        LoadedSecret loaded = ReadPlatformSecret(j, secret.PlainKey, secret.EncKey);
        cfg.*secret.Value = std::move(loaded.Value);
        if (loaded.Status == LoadedSecret::State::Undecryptable) {
            cfg.UnreadableSecrets.push_back({secret.EncKey, std::move(loaded.Ciphertext)});
        }
        if (loaded.PlainTextFound) {
            NotePlainTextFound(&secret, migrate);
        }
    }
}

void LoadJiraBackendExtras(const nlohmann::json& j, TrackerConfig& cfg, SecretMigrationFlags& migrate) {
    cfg.JiraBackends.clear();
    const auto sites = j.find("jira_backends");
    if (sites == j.end() || !sites->is_array()) {
        return;
    }
    for (const nlohmann::json& item : *sites) {
        // One bad row or field must not cost the sites after it.
        const std::string domain = item.is_object() ? JsonStringFieldOr(item, "domain") : std::string();
        if (domain.empty()) {
            continue;
        }
        JiraBackendInstance inst;
        inst.Domain = domain;
        inst.Email = JsonStringFieldOr(item, "email");
        LoadedSecret loaded = ReadPlatformSecret(item, "token", "token_enc");
        inst.ApiToken = std::move(loaded.Value);
        inst.UnreadableToken = std::move(loaded.Ciphertext);
        if (loaded.PlainTextFound) {
            NotePlainTextFound(nullptr, migrate);
        }
        cfg.JiraBackends.push_back(std::move(inst));
    }
}

namespace {

// A site's row that is kept as it is, except that plain text is encrypted where the platform does that.
nlohmann::json KeptSite(nlohmann::json row) {
    EncryptKeptSecret(row, "token", "token_enc", PlatformSecretStorage(), PlatformSecretCodec());
    return row;
}

// The row `j` has for the extra Jira site `domain`; null when there is none.
const nlohmann::json* FindStoredExtra(const nlohmann::json& j, const std::string& domain) {
    const auto rows = j.find("jira_backends");
    if (rows != j.end() && rows->is_array()) {
        for (const nlohmann::json& row : *rows) {
            if (row.is_object() && jira_backends::HostsMatch(JsonStringFieldOr(row, "domain"), domain)) {
                return &row;
            }
        }
    }
    return nullptr;
}

// Whether an extra site's row stays although the site is now the first one: a load leaves such a row out as a
// duplicate, so the user never saw it.
bool IsRowOfFirstSiteKept(const nlohmann::json& j, const TrackerConfig& config) {
    if (IsSettingOverridden(config, "domain", config.Domain)) {
        return true; // only for this run
    }
    // `config.set domain` named it: its token is still only in the row, until one is entered or cleared for the first
    // site.
    const nlohmann::json* const row = FindStoredExtra(j, config.Domain);
    const bool hasToken =
        row != nullptr && !(JsonStringFieldOr(*row, "token").empty() && JsonStringFieldOr(*row, "token_enc").empty());
    const bool isFirstSinceLoad =
        !config.Baseline ||
        jira_backends::HostsMatch(JsonStringFieldOr(config.Baseline->Settings, "domain"), config.Domain);
    // One from the environment is never stored, so it replaces none.
    const bool isTokenReplaced =
        (!config.ApiToken.empty() && !IsSecretOverridden(config, "token_enc", config.ApiToken)) ||
        IsSecretCleared(config, "token_enc", config.ApiToken);
    return hasToken && !isTokenReplaced && isFirstSinceLoad;
}

} // namespace

void EncryptKeptSecrets(nlohmann::json& j, const std::set<std::string>& keys) {
    for (const StoredSecret& secret : kStoredSecrets) {
        if (keys.count(secret.PlainKey) != 0 || keys.count(secret.EncKey) != 0) {
            EncryptKeptSecret(j, secret.PlainKey, secret.EncKey, PlatformSecretStorage(), PlatformSecretCodec());
        }
    }
}

void EncryptKeptJiraTokens(nlohmann::json& j) {
    j = KeptSite(std::move(j)); // the first site's token has the same keys as a row's
    const auto sites = j.find("jira_backends");
    if (sites != j.end() && sites->is_array()) {
        for (nlohmann::json& row : *sites) {
            if (row.is_object()) {
                row = KeptSite(std::move(row));
            }
        }
    }
}

void SaveJiraBackendExtras(nlohmann::json& j, const TrackerConfig& config) {
    nlohmann::json arr = nlohmann::json::array();
    for (std::size_t i = 1; i < config.JiraBackends.size(); ++i) {
        const JiraBackendInstance& inst = config.JiraBackends[i];
        if (inst.Domain.empty()) {
            continue;
        }
        nlohmann::json one = nlohmann::json::object();
        one["domain"] = inst.Domain;
        if (!inst.Email.empty()) {
            one["email"] = inst.Email;
        }
        if (inst.ApiToken.empty() && !inst.UnreadableToken.empty()) {
            one["token_enc"] = inst.UnreadableToken;
        } else {
            if (const nlohmann::json* const stored = FindStoredExtra(j, inst.Domain)) {
                one["token_enc"] = JsonStringFieldOr(*stored, "token_enc"); // which WriteStoredSecret may keep
            }
            WriteStoredSecret(one, "token", "token_enc", inst.ApiToken, PlatformSecretStorage(), PlatformSecretCodec());
        }
        arr.push_back(std::move(one));
    }
    if (IsRowOfFirstSiteKept(j, config)) {
        const nlohmann::json* const stored = FindStoredExtra(j, config.Domain);
        const bool written = std::any_of(arr.begin(), arr.end(), [&config](const nlohmann::json& row) {
            return jira_backends::HostsMatch(JsonStringFieldOr(row, "domain"), config.Domain);
        });
        if (stored != nullptr && !written) {
            arr.push_back(KeptSite(*stored));
        }
    }
    if (arr.empty()) {
        j.erase("jira_backends");
    } else {
        j["jira_backends"] = std::move(arr);
    }
}

} // namespace config_detail
} // namespace smatchet
