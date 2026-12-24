#include "JiraBackendInstancesPure.h"

#include "StringUtil.h"

#include <cstddef>
#include <iterator>

namespace smatchet {
namespace jira_backends {
namespace {

std::string StripScheme(const std::string& raw) {
    std::string s = TrimCopyAsciiWhitespace(raw);
    if (s.size() >= 8 && ToLowerAsciiCopy(s.substr(0, 8)) == "https://") {
        s.erase(0, 8);
    } else if (s.size() >= 7 && ToLowerAsciiCopy(s.substr(0, 7)) == "http://") {
        s.erase(0, 7);
    }
    return s;
}

} // namespace

std::string NormalizeJiraHost(const std::string& domain) {
    std::string s = StripScheme(domain);
    const std::string::size_type slash = s.find('/');
    if (slash != std::string::npos) {
        s.resize(slash);
    }
    if (!s.empty() && s.front() == '[') {
        const std::string::size_type close = s.find(']');
        if (close != std::string::npos) {
            s.resize(close + 1);
            return ToLowerAsciiCopy(s);
        }
    }
    const std::string::size_type colon = s.find(':');
    if (colon != std::string::npos) {
        s.resize(colon);
    }
    while (!s.empty() && s.back() == '.') {
        s.pop_back();
    }
    return ToLowerAsciiCopy(s);
}

std::string UndecryptedTokenKey(const std::string& domain) { return "jira_backends/" + NormalizeJiraHost(domain); }

bool HostsMatch(const std::string& a, const std::string& b) {
    const std::string ha = NormalizeJiraHost(a);
    const std::string hb = NormalizeJiraHost(b);
    return !ha.empty() && ha == hb;
}

void EnsureHydrated(TrackerConfig& cfg) {
    if (!cfg.JiraBackends.empty()) {
        return;
    }
    JiraBackendInstance first;
    first.Domain = cfg.Domain;
    first.Email = cfg.Email;
    first.ApiToken = cfg.ApiToken;
    cfg.JiraBackends.push_back(std::move(first));
}

void AdoptLoadedExtras(TrackerConfig& cfg) {
    std::vector<JiraBackendInstance> extras = std::move(cfg.JiraBackends);
    cfg.JiraBackends.clear();
    EnsureHydrated(cfg);
    cfg.JiraBackends[0].Domain = cfg.Domain;
    cfg.JiraBackends[0].Email = cfg.Email;
    cfg.JiraBackends[0].ApiToken = cfg.ApiToken;
    for (std::size_t i = 0; i < extras.size(); ++i) {
        AddExtra(cfg, extras[i]);
    }
}

void PrepareForPersist(TrackerConfig& cfg) {
    EnsureHydrated(cfg);
    const bool firstIsActive =
        cfg.ActiveJiraDomain.empty() || HostsMatch(cfg.ActiveJiraDomain, cfg.JiraBackends[0].Domain);
    if (firstIsActive) {
        cfg.JiraBackends[0].Domain = cfg.Domain;
        cfg.JiraBackends[0].Email = cfg.Email;
        cfg.JiraBackends[0].ApiToken = cfg.ApiToken;
    }
    cfg.Domain = cfg.JiraBackends[0].Domain;
    cfg.Email = cfg.JiraBackends[0].Email;
    cfg.ApiToken = cfg.JiraBackends[0].ApiToken;
}

const JiraBackendInstance* FindByHost(const TrackerConfig& cfg, const std::string& domain) {
    const std::string want = NormalizeJiraHost(domain);
    if (want.empty()) {
        return nullptr;
    }
    for (const JiraBackendInstance& inst : cfg.JiraBackends) {
        if (NormalizeJiraHost(inst.Domain) == want) {
            return &inst;
        }
    }
    return nullptr;
}

void ApplyActiveLiveFields(TrackerConfig& cfg) {
    EnsureHydrated(cfg);
    const std::string want = cfg.ActiveJiraDomain.empty() ? cfg.JiraBackends[0].Domain : cfg.ActiveJiraDomain;
    const JiraBackendInstance* inst = FindByHost(cfg, want);
    if (!inst) {
        inst = &cfg.JiraBackends[0];
        cfg.ActiveJiraDomain = cfg.JiraBackends[0].Domain;
    }
    cfg.Domain = inst->Domain;
    cfg.Email = inst->Email.empty() ? cfg.JiraBackends[0].Email : inst->Email;
    // A site with a token of its own never gets the first site's, not even while its own cannot be decrypted (#2953).
    const bool inherits =
        inst->ApiToken.empty() && cfg.UndecryptedSecrets.count(UndecryptedTokenKey(inst->Domain)) == 0;
    cfg.ApiToken = inherits ? cfg.JiraBackends[0].ApiToken : inst->ApiToken;
}

bool SelectActive(TrackerConfig& cfg, const std::string& domain) {
    EnsureHydrated(cfg);
    const JiraBackendInstance* inst = FindByHost(cfg, domain);
    if (!inst) {
        return false;
    }
    cfg.ActiveJiraDomain = inst->Domain;
    ApplyActiveLiveFields(cfg);
    return true;
}

bool AddExtra(TrackerConfig& cfg, const JiraBackendInstance& inst) {
    EnsureHydrated(cfg);
    const std::string host = NormalizeJiraHost(inst.Domain);
    if (host.empty()) {
        return false;
    }
    if (FindByHost(cfg, inst.Domain) != nullptr) {
        return false;
    }
    JiraBackendInstance copy = inst;
    copy.Domain = TrimCopyAsciiWhitespace(inst.Domain);
    copy.Email = TrimCopyAsciiWhitespace(inst.Email);
    copy.ApiToken = TrimCopyAsciiWhitespace(inst.ApiToken);
    cfg.JiraBackends.push_back(std::move(copy));
    return true;
}

bool ReplaceExtras(TrackerConfig& cfg, const std::vector<JiraBackendInstance>& extras,
                   const std::vector<std::string>* previousHosts) {
    EnsureHydrated(cfg);
    // The active extra's host before the edit; empty when instance 0 (or nothing) is active.
    std::string activeHost;
    if (!cfg.ActiveJiraDomain.empty() && !HostsMatch(cfg.ActiveJiraDomain, cfg.JiraBackends[0].Domain)) {
        for (std::size_t i = 1; i < cfg.JiraBackends.size(); ++i) {
            if (HostsMatch(cfg.JiraBackends[i].Domain, cfg.ActiveJiraDomain)) {
                activeHost = cfg.JiraBackends[i].Domain;
                break;
            }
        }
    }
    // Notes about tokens that could not be decrypted follow their row, like the active site: a renamed row must not
    // start to use the first site's token. A removed row takes its note along.
    std::map<std::string, std::string> notes;
    if (previousHosts != nullptr) {
        const std::string prefix = UndecryptedTokenKey(std::string());
        for (auto it = cfg.UndecryptedSecrets.begin(); it != cfg.UndecryptedSecrets.end();) {
            if (it->first.compare(0, prefix.size(), prefix) == 0) {
                notes.insert(*it);
                it = cfg.UndecryptedSecrets.erase(it);
            } else {
                ++it;
            }
        }
    }
    cfg.JiraBackends.resize(1);
    bool allAccepted = true;
    for (std::size_t i = 0; i < extras.size(); ++i) {
        if (!AddExtra(cfg, extras[i])) {
            allAccepted = false;
            continue;
        }
        if (previousHosts != nullptr && i < previousHosts->size() && cfg.JiraBackends.back().ApiToken.empty()) {
            const auto note = notes.find(UndecryptedTokenKey((*previousHosts)[i]));
            if (note != notes.end()) {
                cfg.UndecryptedSecrets[UndecryptedTokenKey(extras[i].Domain)] = note->second;
            }
        }
    }
    if (activeHost.empty()) {
        return allAccepted;
    }
    // Follow the active row by identity, never by position: removing or adding a row in front of it
    // must not switch the live site to another one.
    std::string newActiveHost;
    if (previousHosts != nullptr) {
        for (std::size_t i = 0; i < extras.size() && i < previousHosts->size(); ++i) {
            if (!(*previousHosts)[i].empty() && HostsMatch((*previousHosts)[i], activeHost)) {
                newActiveHost = extras[i].Domain;
                break;
            }
        }
    } else {
        newActiveHost = activeHost;
    }
    const JiraBackendInstance* inst = newActiveHost.empty() ? nullptr : FindByHost(cfg, newActiveHost);
    cfg.ActiveJiraDomain = inst != nullptr ? inst->Domain : cfg.JiraBackends[0].Domain;
    return allAccepted;
}

bool RemoveExtraAt(TrackerConfig& cfg, std::size_t extraIndex) {
    EnsureHydrated(cfg);
    const std::size_t idx = extraIndex + 1;
    if (idx >= cfg.JiraBackends.size()) {
        return false;
    }
    const bool removingActive = HostsMatch(cfg.JiraBackends[idx].Domain, cfg.ActiveJiraDomain) ||
                                HostsMatch(cfg.JiraBackends[idx].Domain, cfg.Domain);
    cfg.JiraBackends.erase(cfg.JiraBackends.begin() + static_cast<std::ptrdiff_t>(idx));
    if (removingActive) {
        cfg.ActiveJiraDomain = cfg.JiraBackends[0].Domain;
        ApplyActiveLiveFields(cfg);
    }
    return true;
}

} // namespace jira_backends
} // namespace smatchet
