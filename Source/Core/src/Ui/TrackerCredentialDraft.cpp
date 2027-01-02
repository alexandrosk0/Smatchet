// The credential fields of Preferences: settings to text fields and back. See the header.

#include "TrackerCredentialDraft.h"

#include "Config/JiraBackendInstancesPure.h"
#include "ConfigManager.h"
#include "SecureClear.h"
#include "SmatchetPreferencesUi_detail.h"
#include "SmatchetUiSession.h"
#include "Tracker/TrackerInputNormalisePure.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace SmatchetPreferencesUiDetail {

namespace {

std::array<const std::string*, kTrackerConnectionFields> ConnectionFields(const UiDrawSession& d) {
    return {{&d.domainBuf, &d.emailBuf, &d.tokenBuf, &d.trackerTypeBuf, &d.planeUrlBuf, &d.planeWorkspaceBuf,
             &d.planeApiKeyBuf}};
}

void ClearExtraJiraRows(UiDrawSession& d) {
    for (UiDrawSession::JiraBackendEditRow& row : d.extraJiraRows) {
        smatchet::SecureClear(row.token);
    }
    d.extraJiraRows.clear();
}

} // namespace

bool TrackerConnectionDiffers(const UiDrawSession& d, const TrackerConnectionText& from) {
    const auto fields = ConnectionFields(d);
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (*fields[i] != from[i]) {
            return true;
        }
    }
    return false;
}

void NoteTrackerConnection(const UiDrawSession& d, TrackerConnectionText& to) {
    const auto fields = ConnectionFields(d);
    for (std::size_t i = 0; i < fields.size(); ++i) {
        smatchet::SecureAssign(to[i], *fields[i]);
    }
}

void LoadJiraCredentialDraft(UiDrawSession& d) {
    // The Domain, Email and Token fields always edit the first site, not an extra one that is active.
    const bool hasSites = !d.cfg.JiraBackends.empty();
    d.domainBuf = hasSites ? d.cfg.JiraBackends[0].Domain : d.cfg.Domain;
    d.emailBuf = hasSites ? d.cfg.JiraBackends[0].Email : d.cfg.Email;
    smatchet::SecureAssign(d.tokenBuf, hasSites ? d.cfg.JiraBackends[0].ApiToken : d.cfg.ApiToken);
    ClearExtraJiraRows(d);
    d.extraJiraRows.reserve(hasSites ? d.cfg.JiraBackends.size() - 1 : 0);
    for (std::size_t i = 1; i < d.cfg.JiraBackends.size(); ++i) {
        UiDrawSession::JiraBackendEditRow row;
        row.domain = d.cfg.JiraBackends[i].Domain;
        row.email = d.cfg.JiraBackends[i].Email;
        row.token = d.cfg.JiraBackends[i].ApiToken;
        row.originalDomain = d.cfg.JiraBackends[i].Domain;
        d.extraJiraRows.push_back(std::move(row));
    }
    d.trackerConnectionTouched = false;
    NoteTrackerConnection(d, d.trackerConnectionLoaded);
    NoteTrackerConnection(d, d.trackerConnectionLastFrame);
}

void LoadTrackerCredentialDraft(UiDrawSession& d) {
    // No projectKeyBuf / planeProjectBuf — see SmatchetUiSession.h.
    d.trackerTypeBuf = d.cfg.TrackerType;
    d.planeUrlBuf = d.cfg.PlaneUrl;
    d.planeWorkspaceBuf = d.cfg.PlaneWorkspaceSlug;
    smatchet::SecureAssign(d.planeApiKeyBuf, d.cfg.PlaneApiKey);
    d.githubBaseUrlBuf = d.cfg.GitHubBaseUrl.empty() ? std::string("https://api.github.com") : d.cfg.GitHubBaseUrl;
    smatchet::SecureAssign(d.githubPatBuf, d.cfg.GitHubPat);
    d.githubOwnerBuf = d.cfg.GitHubOwner;
    d.githubRepoBuf = d.cfg.GitHubRepo;
    d.githubProjectNumber = d.cfg.GitHubProjectNumber;
    smatchet::SecureAssign(d.linearApiKeyBuf, d.cfg.LinearApiKey);
    d.linearBaseUrlBuf =
        d.cfg.LinearBaseUrl.empty() ? std::string("https://api.linear.app/graphql") : d.cfg.LinearBaseUrl;
    d.linearTeamKeyBuf = d.cfg.LinearTeamKey;
    d.linearTeamIdBuf = d.cfg.LinearTeamId;
    d.linearWorkspaceUrlBuf = d.cfg.LinearWorkspaceUrl;
    d.extraJiraAddDomainBuf.clear();
    LoadJiraCredentialDraft(d);
}

// The site a Jira domain field names, read like the first site's: a pasted board URL gives its host. Text that is no
// site gives "": stored as typed, "a.atlassian.net@other.example" would send the first site's token to the other
// host.
std::string JiraSiteFromField(const std::string& text) {
    TrackerInputNormalise::SiteUrlParse site =
        TrackerInputNormalise::NormaliseSiteField(text, TrackerInputNormalise::SiteField::JiraDomain);
    return site.Ok ? std::move(site.Value) : std::string();
}

// True when an extra site's Domain field holds text that JiraSiteFromField refuses.
bool JiraSiteRefused(const UiDrawSession::JiraBackendEditRow& row) {
    return !row.domain.empty() && JiraSiteFromField(row.domain).empty();
}

// The credential half of CopyTrackerDraftToConfig: every field the fingerprint and the
// required-field check read, trimmed and normalised exactly as a save would, without the extra
// Jira sites. Cheap enough to run each frame the Tracker page draws (the #76 Connect gate and the
// "Credentials changed since last test" cue), which the full copy is not.
void CopyTrackerCredentialDraft(const UiDrawSession& d, TrackerConfig& cfg) {
    using namespace SmatchetPreferencesUiDetail;
    const bool hasOverrides = d.cfg.Overrides != nullptr;
    const TrackerAddresses loaded = hasOverrides ? LoadedAddresses(d.cfg) : TrackerAddresses(); // `cfg` may be `d.cfg`
    cfg.Domain = d.domainBuf;
    cfg.Email = d.emailBuf;
    smatchet::SecureAssign(cfg.ApiToken, d.tokenBuf);
    // No ProjectKey / PlaneProjectId writebacks — project is per-operation.
    cfg.TrackerType = ConfigManager::NormalizeViewsBackendKey(d.trackerTypeBuf);
    cfg.PlaneUrl = d.planeUrlBuf;
    cfg.PlaneWorkspaceSlug = d.planeWorkspaceBuf;
    smatchet::SecureAssign(cfg.PlaneApiKey, d.planeApiKeyBuf);
    cfg.GitHubBaseUrl = d.githubBaseUrlBuf;
    smatchet::SecureAssign(cfg.GitHubPat, d.githubPatBuf);
    cfg.GitHubOwner = d.githubOwnerBuf;
    cfg.GitHubRepo = d.githubRepoBuf;
    cfg.GitHubProjectNumber = d.githubProjectNumber < 0 ? 0 : d.githubProjectNumber;
    smatchet::SecureAssign(cfg.LinearApiKey, d.linearApiKeyBuf);
    cfg.LinearBaseUrl = d.linearBaseUrlBuf;
    cfg.LinearTeamKey = d.linearTeamKeyBuf;
    cfg.LinearTeamId = d.linearTeamIdBuf;
    cfg.LinearWorkspaceUrl = d.linearWorkspaceUrlBuf;
    TrimTrackerCredentialFields(cfg);
    if (hasOverrides) {
        NormaliseTouchedSiteFields(loaded, {d.domainBuf, d.planeUrlBuf, d.githubBaseUrlBuf, d.linearBaseUrlBuf}, cfg);
    } else {
        NormaliseTrackerSiteFields(cfg);
    }
    ForgetWithheldTokensReplaced(cfg);
    if (cfg.GitHubBaseUrl.empty()) {
        cfg.GitHubBaseUrl = "https://api.github.com";
    }
    if (cfg.LinearBaseUrl.empty()) {
        cfg.LinearBaseUrl = "https://api.linear.app/graphql";
    }
}

// Buffer -> config copy for every credential/identity field the Tracker tab edits.
// Shared by Save & Sync (writes d.cfg) and the "Test connection" probe (writes a
// throwaway copy - P2-M12). Canonicalizes TrackerType (issue #820), trims whitespace
// BEFORE the base-URL empty-defaults (issue #979: a trailing space in the Jira email
// made Atlassian 401 every request; a whitespace-only base URL still gets the default).
void CopyTrackerDraftToConfig(const UiDrawSession& d, TrackerConfig& cfg) {
    CopyTrackerCredentialDraft(d, cfg);
    smatchet::jira_backends::EnsureHydrated(cfg);
    cfg.JiraBackends[0].Domain = cfg.Domain;
    cfg.JiraBackends[0].Email = cfg.Email;
    smatchet::SecureAssign(cfg.JiraBackends[0].ApiToken, cfg.ApiToken);
    std::vector<JiraBackendInstance> extras;
    std::vector<std::string> previousHosts;
    extras.reserve(d.extraJiraRows.size());
    previousHosts.reserve(d.extraJiraRows.size());
    for (std::size_t i = 0; i < d.extraJiraRows.size(); ++i) {
        JiraBackendInstance inst;
        inst.Domain = JiraSiteFromField(d.extraJiraRows[i].domain);
        inst.Email = d.extraJiraRows[i].email;
        smatchet::SecureAssign(inst.ApiToken, d.extraJiraRows[i].token);
        if (JiraSiteRefused(d.extraJiraRows[i])) {
            // A saved site keeps what it has, a new token included in the refusal; a new row is dropped, and so is
            // a saved one whose own text is no site (stored before this check existed).
            const std::string& saved = d.extraJiraRows[i].originalDomain;
            const auto it =
                std::find_if(cfg.JiraBackends.begin(), cfg.JiraBackends.end(), [&saved](const JiraBackendInstance& b) {
                    return b.Domain == saved && !JiraSiteFromField(b.Domain).empty();
                });
            if (it != cfg.JiraBackends.end()) {
                inst = *it;
            }
        }
        extras.push_back(std::move(inst));
        previousHosts.push_back(d.extraJiraRows[i].originalDomain);
    }
    smatchet::jira_backends::ReplaceExtras(cfg, extras, &previousHosts);
    for (JiraBackendInstance& site : extras) {
        smatchet::SecureClear(site.ApiToken);
    }
}

// True when any field the Tracker tab edits differs between its draft and the
// saved cfg value (P2-H3 — the Assistant tab's AssistantAiFieldsDiffer pattern). Drives
// the `Tracker *` dirty-tab marker and the close guard in drawPreferencesWindow. The
// base-URL compares mirror loadPreferencesBuffers' seeded defaults and the backend key
// compares normalized, so an untouched window always reads clean.
bool TrackerPrefsFieldsDiffer(const UiDrawSession& d) {
    using SmatchetPreferencesUiDetail::JiraDomainTextDiffers;
    const std::string githubBaseSaved =
        d.cfg.GitHubBaseUrl.empty() ? std::string("https://api.github.com") : d.cfg.GitHubBaseUrl;
    const std::string linearBaseSaved =
        d.cfg.LinearBaseUrl.empty() ? std::string("https://api.linear.app/graphql") : d.cfg.LinearBaseUrl;
    const std::string firstDomain = d.cfg.JiraBackends.empty() ? d.cfg.Domain : d.cfg.JiraBackends[0].Domain;
    const std::string firstEmail = d.cfg.JiraBackends.empty() ? d.cfg.Email : d.cfg.JiraBackends[0].Email;
    const std::string& firstToken = d.cfg.JiraBackends.empty() ? d.cfg.ApiToken : d.cfg.JiraBackends[0].ApiToken;
    if (JiraDomainTextDiffers(firstDomain, d.domainBuf) || firstEmail != d.emailBuf || firstToken != d.tokenBuf) {
        return true;
    }
    const std::size_t extraCount = d.cfg.JiraBackends.size() > 0 ? d.cfg.JiraBackends.size() - 1 : 0;
    if (d.extraJiraRows.size() != extraCount) {
        return true;
    }
    for (std::size_t i = 0; i < extraCount; ++i) {
        const JiraBackendInstance& saved = d.cfg.JiraBackends[i + 1];
        const UiDrawSession::JiraBackendEditRow& row = d.extraJiraRows[i];
        if (JiraDomainTextDiffers(saved.Domain, row.domain) || saved.Email != row.email ||
            saved.ApiToken != row.token) {
            return true;
        }
    }
    return ConfigManager::NormalizeViewsBackendKey(d.trackerTypeBuf) != d.cfg.TrackerType ||
           d.cfg.PlaneUrl != d.planeUrlBuf || d.cfg.PlaneWorkspaceSlug != d.planeWorkspaceBuf ||
           d.cfg.PlaneApiKey != d.planeApiKeyBuf || githubBaseSaved != d.githubBaseUrlBuf ||
           d.cfg.GitHubPat != d.githubPatBuf || d.cfg.GitHubOwner != d.githubOwnerBuf ||
           d.cfg.GitHubRepo != d.githubRepoBuf || d.cfg.GitHubProjectNumber != d.githubProjectNumber ||
           d.cfg.LinearApiKey != d.linearApiKeyBuf || linearBaseSaved != d.linearBaseUrlBuf ||
           d.cfg.LinearTeamKey != d.linearTeamKeyBuf || d.cfg.LinearTeamId != d.linearTeamIdBuf ||
           d.cfg.LinearWorkspaceUrl != d.linearWorkspaceUrlBuf;
}

void WipeCredentialDrafts(UiDrawSession& d) {
    for (std::string* secret :
         {&d.tokenBuf, &d.planeApiKeyBuf, &d.githubPatBuf, &d.linearApiKeyBuf, &d.mcpAuthTokenBuf}) {
        smatchet::SecureClear(*secret);
    }
    ClearExtraJiraRows(d);
    for (TrackerConnectionText* text : {&d.trackerConnectionLoaded, &d.trackerConnectionLastFrame}) {
        for (std::string& field : *text) {
            smatchet::SecureClear(field);
        }
    }
#if defined(SMATCHET_WITH_AI)
    WipeSecrets(d.assistantPrefsWorking);
#endif
}

void WipeSecrets(TrackerConfig& cfg) {
    for (std::string* secret :
         {&cfg.ApiToken, &cfg.PlaneApiKey, &cfg.GitHubPat, &cfg.LinearApiKey, &cfg.McpAuthToken, &cfg.AiApiKey,
          &cfg.AiAnthropicApiKey, &cfg.AiDeepSeekApiKey, &cfg.BugReportGitHubPat, &cfg.BugReportRelayKey}) {
        smatchet::SecureClear(*secret);
    }
#if defined(SMATCHET_WITH_WHISPER)
    smatchet::SecureClear(cfg.WhisperApiKey);
#endif
    for (JiraBackendInstance& site : cfg.JiraBackends) {
        smatchet::SecureClear(site.ApiToken);
    }
}

} // namespace SmatchetPreferencesUiDetail
