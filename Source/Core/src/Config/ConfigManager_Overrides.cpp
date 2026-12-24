// Values that hold for this process and differ from the file's: what the environment and the command line set for one
// run (#3073), and a read-only choice whose save is still queued.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "JiraBackendInstancesPure.h"
#include "Logger.h"
#include "StringUtil.h"
#include "Tracker/TrackerInputNormalisePure.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace config_detail {

namespace {

// A tracker's site and the secret that goes to it. Listed first in kStrings, two entries for each.
struct SitePair {
    std::string TrackerConfig::*Url;
    std::string TrackerConfig::*Secret;
    const char* DefaultScheme;     // see SecretSiteOf
    bool TrackerConfig::*Withheld; // null: the tracker has no such flag
    bool OverridableSettings::*WasWithheld;
};

const SitePair kSitePairs[] = {
    {&TrackerConfig::Domain, &TrackerConfig::ApiToken, "https://", &TrackerConfig::ApiTokenWithheld,
     &OverridableSettings::ApiTokenWithheld},
    {&TrackerConfig::PlaneUrl, &TrackerConfig::PlaneApiKey, "http://", &TrackerConfig::PlaneApiKeyWithheld,
     &OverridableSettings::PlaneApiKeyWithheld},
    {&TrackerConfig::GitHubBaseUrl, &TrackerConfig::GitHubPat, "https://", nullptr, nullptr},
    {&TrackerConfig::LinearBaseUrl, &TrackerConfig::LinearApiKey, "https://", nullptr, nullptr},
};
constexpr std::size_t kSitePairCount = sizeof(kSitePairs) / sizeof(kSitePairs[0]);
constexpr std::size_t kJiraPair = 0;
constexpr std::size_t kPlanePair = 1;
constexpr std::size_t kGitHubPair = 2;
constexpr std::size_t kLinearPair = 3;

// Strings: url and secret of each pair above, then these.
std::string TrackerConfig::*const kPlainStrings[] = {&TrackerConfig::LogMinLevel};
const char* const kPlainStringKeys[] = {"log_min_level"};
constexpr std::size_t kPlainStringCount = sizeof(kPlainStrings) / sizeof(kPlainStrings[0]);
constexpr std::size_t kFirstPlainString = 2 * kSitePairCount;
constexpr std::size_t kTrackerTypeString = kFirstPlainString + kPlainStringCount;

int TrackerConfig::*const kInts[] = {&TrackerConfig::McpPort};
const char* const kIntKeys[] = {"mcp_port"};
bool TrackerConfig::*const kBools[] = {&TrackerConfig::McpAllowRemote, &TrackerConfig::McpRequireTokenOnLoopback,
                                       &TrackerConfig::UpdateCheckEnabled};
const char* const kBoolKeys[] = {"mcp_allow_remote", "mcp_require_token_on_loopback", "update_check_enabled"};
static_assert(sizeof(kPlainStringKeys) / sizeof(kPlainStringKeys[0]) == kPlainStringCount, "one key per member");
static_assert(sizeof(kIntKeys) / sizeof(kIntKeys[0]) == sizeof(kInts) / sizeof(kInts[0]), "one key per member");
static_assert(sizeof(kBoolKeys) / sizeof(kBoolKeys[0]) == sizeof(kBools) / sizeof(kBools[0]), "one key per member");

// The form a tracker's site address has once Preferences stored it: a pasted browser URL is cut back to the site, and
// an empty field means the tracker's own cloud.
std::string PlainSiteUrl(std::size_t pairIndex, const std::string& url) {
    using TrackerInputNormalise::SiteField;
    std::string s = TrimCopyAsciiWhitespace(url);
    if (pairIndex == kLinearPair) {
        s = s.empty() ? "https://api.linear.app/graphql" : s;
    } else {
        const SiteField field = pairIndex == kJiraPair    ? SiteField::JiraDomain
                                : pairIndex == kPlanePair ? SiteField::PlaneUrl
                                                          : SiteField::GitHubBaseUrl;
        const TrackerInputNormalise::SiteUrlParse parsed = TrackerInputNormalise::NormaliseSiteField(s, field);
        s = parsed.Ok ? parsed.Value : s;
        if (s.empty() && pairIndex == kGitHubPair) {
            s = "https://api.github.com";
        }
    }
    if (s.compare(0, 8, "https://") == 0) {
        s.erase(0, 8);
    }
    while (!s.empty() && s.back() == '/') {
        s.pop_back();
    }
    return s;
}

// Two spellings of one site address.
bool SameUrl(std::size_t pairIndex, const std::string& a, const std::string& b) {
    return PlainSiteUrl(pairIndex, a) == PlainSiteUrl(pairIndex, b);
}

void RestoreSitePair(const RunOverrides& run, std::size_t index, TrackerConfig& config) {
    const SitePair& pair = kSitePairs[index];
    const std::string& savedUrl = run.Saved.Strings[2 * index];
    const std::string& runUrl = run.Running.Strings[2 * index];
    const std::string& savedSecret = run.Saved.Strings[2 * index + 1];
    const std::string& runSecret = run.Running.Strings[2 * index + 1];
    std::string& url = config.*pair.Url;
    std::string& secret = config.*pair.Secret;

    // A secret entered in this run was entered for the site of this run: then both are the user's.
    const bool entered = !secret.empty() && secret != runSecret && secret != savedSecret;
    if (!entered && savedUrl != runUrl && SameUrl(index, url, runUrl)) {
        url = savedUrl;
        // Load moves the active site along with an overridden first one.
        if (index == kJiraPair && smatchet::jira_backends::HostsMatch(config.ActiveJiraDomain, runUrl) &&
            !smatchet::jira_backends::HostsMatch(runUrl, savedUrl)) {
            config.ActiveJiraDomain = run.Saved.ActiveJiraDomain;
        }
    }
    if (secret != runSecret || runSecret == savedSecret) {
        return;
    }
    // SameUrl also knows that an empty address is the tracker's own cloud, which Preferences writes out.
    const bool sameSite = SameUrl(index, url, savedUrl) ||
                          SecretSiteOf(url, pair.DefaultScheme) == SecretSiteOf(savedUrl, pair.DefaultScheme);
    secret = sameSite ? savedSecret : std::string();
    if (pair.Withheld != nullptr) {
        config.*pair.Withheld = !sameSite || run.Saved.*pair.WasWithheld;
    } else if (!sameSite && !savedSecret.empty()) {
        LOG_WARN(
            "ConfigManager: a tracker's site was changed while its token came from the environment. The saved token "
            "of the old site is removed, because it must not be sent to the new one.");
    }
}

} // namespace

OverridableSettings CaptureOverridable(const TrackerConfig& cfg) {
    OverridableSettings out;
    out.Strings.reserve(kTrackerTypeString + 1);
    for (const SitePair& pair : kSitePairs) {
        out.Strings.push_back(cfg.*pair.Url);
        out.Strings.push_back(cfg.*pair.Secret);
    }
    for (const auto member : kPlainStrings) {
        out.Strings.push_back(cfg.*member);
    }
    out.Strings.push_back(cfg.TrackerType);
    for (const auto member : kInts) {
        out.Ints.push_back(cfg.*member);
    }
    for (const auto member : kBools) {
        out.Bools.push_back(cfg.*member);
    }
    out.ActiveJiraDomain = cfg.ActiveJiraDomain;
    out.ApiTokenWithheld = cfg.ApiTokenWithheld;
    out.PlaneApiKeyWithheld = cfg.PlaneApiKeyWithheld;
    return out;
}

void RecordOverrides(OverridableSettings saved, TrackerConfig& cfg) {
    OverridableSettings running = CaptureOverridable(cfg);
    if (saved.Strings == running.Strings && saved.Ints == running.Ints && saved.Bools == running.Bools) {
        cfg.Overrides.reset(); // the usual case: nothing was overridden
        return;
    }
    const auto run = std::make_shared<RunOverrides>();
    run->Saved = std::move(saved);
    run->Running = std::move(running);
    cfg.Overrides = run;
}

void NoteKeySaved(const std::string& jsonKey, const TrackerConfig& from, TrackerConfig& to) {
    if (!to.Overrides && !from.Overrides) {
        return; // the values in use are the saved ones
    }
    const OverridableSettings saved = from.Overrides ? from.Overrides->Saved : CaptureOverridable(from);
    const auto run = std::make_shared<RunOverrides>();
    if (to.Overrides) {
        *run = *to.Overrides;
    } else { // the environment's value was the saved one until this write
        run->Running = CaptureOverridable(to);
        run->Saved = run->Running;
    }
    for (std::size_t i = 0; i < kPlainStringCount; ++i) {
        if (jsonKey == kPlainStringKeys[i]) {
            run->Saved.Strings[kFirstPlainString + i] = saved.Strings[kFirstPlainString + i];
        }
    }
    for (std::size_t i = 0; i < saved.Ints.size(); ++i) {
        if (jsonKey == kIntKeys[i]) {
            run->Saved.Ints[i] = saved.Ints[i];
        }
    }
    for (std::size_t i = 0; i < saved.Bools.size(); ++i) {
        if (jsonKey == kBoolKeys[i]) {
            run->Saved.Bools[i] = saved.Bools[i];
        }
    }
    to.Overrides = run;
}

void NoteKeyChosen(const std::string& jsonKey, TrackerConfig& cfg) {
    TrackerConfig chosen = cfg;
    chosen.Overrides.reset(); // its running values count as the saved ones
    NoteKeySaved(jsonKey, chosen, cfg);
}

void RestoreSavedOverrides(TrackerConfig& config) {
    if (!config.Overrides) {
        return;
    }
    const RunOverrides& run = *config.Overrides;
    for (std::size_t i = 0; i < kSitePairCount; ++i) {
        RestoreSitePair(run, i, config);
    }
    for (std::size_t i = 0; i < kPlainStringCount; ++i) {
        std::string& value = config.*kPlainStrings[i];
        if (value == run.Running.Strings[kFirstPlainString + i]) {
            value = run.Saved.Strings[kFirstPlainString + i];
        }
    }
    const std::string& savedType = run.Saved.Strings[kTrackerTypeString];
    const std::string& runType = run.Running.Strings[kTrackerTypeString];
    // The UI writes the tracker's canonical name whatever the override's spelling was.
    if (savedType != runType && ConfigManager::NormalizeViewsBackendKey(config.TrackerType) ==
                                    ConfigManager::NormalizeViewsBackendKey(runType)) {
        config.TrackerType = savedType;
    }
    for (std::size_t i = 0; i < run.Running.Ints.size(); ++i) {
        if (config.*kInts[i] == run.Running.Ints[i]) {
            config.*kInts[i] = run.Saved.Ints[i];
        }
    }
    for (std::size_t i = 0; i < run.Running.Bools.size(); ++i) {
        if (config.*kBools[i] == run.Running.Bools[i]) {
            config.*kBools[i] = run.Saved.Bools[i];
        }
    }
}

namespace {

// A read-only choice of the live config that no save has written yet. `Load` runs on any thread, often once per frame
// or request, so `Active` answers the usual "none" without the mutex.
struct PublishedReadOnly {
    std::atomic<bool> Active{false};
    std::mutex Mutex; // leaf
    std::string Path; // the config file it belongs to
    bool On = false;
    std::string ChosenPath; // the config file whose mode was chosen since the process started
};

PublishedReadOnly& PublishedReadOnlyRef() {
    static PublishedReadOnly published;
    return published;
}

} // namespace

bool HasPublishedReadOnly() { return PublishedReadOnlyRef().Active.load(std::memory_order_acquire); }

void NoteReadOnlyChosen() {
    const std::string path = ConfigManager::GetConfigPath();
    PublishedReadOnly& published = PublishedReadOnlyRef();
    std::lock_guard<std::mutex> lock(published.Mutex);
    published.ChosenPath = path;
}

void ApplyPublishedReadOnly(TrackerConfig& cfg) {
    PublishedReadOnly& published = PublishedReadOnlyRef();
    if (!HasPublishedReadOnly()) {
        return;
    }
    const std::string path = ConfigManager::GetConfigPath();
    std::lock_guard<std::mutex> lock(published.Mutex);
    if (published.Active.load(std::memory_order_relaxed) && published.Path == path) {
        cfg.ReadOnlyMode = published.On;
        cfg.ReadOnlyModeFirstRun = false;
    }
}

void PublishReadOnly(bool on, bool chosen) {
    const std::string path = ConfigManager::GetConfigPath();
    PublishedReadOnly& published = PublishedReadOnlyRef();
    std::lock_guard<std::mutex> lock(published.Mutex);
    published.Path = path;
    if (chosen) {
        published.ChosenPath = path;
    }
    published.On = on;
    published.Active.store(true, std::memory_order_release);
}

void ForgetPublishedReadOnly() {
    PublishedReadOnly& published = PublishedReadOnlyRef();
    std::lock_guard<std::mutex> lock(published.Mutex);
    published.Active.store(false, std::memory_order_release);
}

void ForgetPublishedReadOnlyIfSaved(const nlohmann::json& written) {
    PublishedReadOnly& published = PublishedReadOnlyRef();
    if (!published.Active.load(std::memory_order_acquire)) {
        return;
    }
    const auto it = written.find("read_only_mode");
    std::lock_guard<std::mutex> lock(published.Mutex);
    if (it != written.end() && it->is_boolean() && it->get<bool>() == published.On) {
        published.Active.store(false, std::memory_order_release);
    }
}

} // namespace config_detail
} // namespace smatchet

void ConfigManager::PublishReadOnlyMode(bool on) { smatchet::config_detail::PublishReadOnly(on, /*chosen=*/true); }

bool ConfigManager::ReadOnlyModeChosen() {
    const std::string path = GetConfigPath();
    smatchet::config_detail::PublishedReadOnly& published = smatchet::config_detail::PublishedReadOnlyRef();
    std::lock_guard<std::mutex> lock(published.Mutex);
    return !published.ChosenPath.empty() && published.ChosenPath == path;
}
