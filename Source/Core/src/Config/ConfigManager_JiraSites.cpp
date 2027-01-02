// Merges the Jira sites of two instances that share one settings file (DAT-07): each site with its account and token on
// its own, so that a new token of one does not undo a site, or the token of a site, that the other one changed.
//
// The first site is stored in `domain`, `email` and `token`, the others in the `jira_backends` list, and an instance
// can move a site between the two. A site without a token of its own uses the first one's, so it is only kept together
// with the first site it was meant for.

#include "ConfigManager_Internal.h"

#include "JiraBackendInstancesPure.h"
#include "JsonParseUtil.h"
#include "Logger.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace detail = smatchet::config_detail;
namespace jira = smatchet::jira_backends;

const std::vector<const char*>& FirstTokenKeys() {
    static const std::vector<const char*> keys = {"token", "token_enc", "token_site"};
    return keys;
}

const std::vector<const char*>& FirstSiteKeys() {
    static const std::vector<const char*> keys = {"domain", "email", "token", "token_enc", "token_site"};
    return keys;
}

struct Site {
    std::string Domain;
    nlohmann::json Row; // as in `jira_backends`
};

// The sites of one side; [0] is the first site, which may have no address.
using Sites = std::vector<Site>;

const Site* FindSite(const Sites& sites, const std::string& domain) {
    for (const Site& site : sites) {
        if (jira::HostsMatch(site.Domain, domain)) {
            return &site;
        }
    }
    return nullptr;
}

bool HasOwnToken(const Site& site) {
    return !TrimCopyAsciiWhitespace(JsonStringFieldOr(site.Row, "token")).empty() || // as a load trims it
           !JsonStringFieldOr(site.Row, "token_enc").empty();
}

Sites SitesOf(const nlohmann::json& settings) {
    Sites sites(1);
    sites[0].Domain = JsonStringFieldOr(settings, "domain");
    sites[0].Row = {{"domain", sites[0].Domain}, {"email", JsonStringFieldOr(settings, "email")}};
    const std::string tokenSite = JsonStringFieldOr(settings, "token_site");
    if (tokenSite.empty() || tokenSite == detail::SecretSiteOf(sites[0].Domain)) { // else it is for another address
        for (const char* const key : {"token", "token_enc"}) {
            const std::string value = JsonStringFieldOr(settings, key);
            if (!value.empty()) {
                sites[0].Row[key] = value;
            }
        }
    }
    const auto rows = settings.find("jira_backends");
    if (rows != settings.end() && rows->is_array()) {
        for (const nlohmann::json& row : *rows) {
            const std::string domain = row.is_object() ? JsonStringFieldOr(row, "domain") : std::string();
            if (!jira::NormalizeJiraHost(domain).empty() && FindSite(sites, domain) == nullptr) {
                sites.push_back({domain, row});
            }
        }
    }
    return sites;
}

// Whether the config changed the site between `then` and `now` (ComparableSettings), or added or removed it.
bool IsChanged(const Sites& then, const Sites& now, const std::string& domain) {
    const Site* const before = FindSite(then, domain);
    const Site* const after = FindSite(now, domain);
    if (before == nullptr || after == nullptr) {
        return before != after;
    }
    return !detail::SameSetting("domain", before->Domain, after->Domain) ||
           JsonStringFieldOr(before->Row, "email") != JsonStringFieldOr(after->Row, "email") ||
           JsonStringFieldOr(before->Row, "token_enc") != JsonStringFieldOr(after->Row, "token_enc");
}

void CopyKeys(const nlohmann::json& from, const std::vector<const char*>& keys, nlohmann::json& j) {
    for (const char* const key : keys) {
        const auto value = from.find(key);
        if (value == from.end()) {
            j.erase(key);
        } else {
            j[key] = *value;
        }
    }
}

// Stores a site of either side as the first one, its token bound to its own address.
void StoreFirstSite(const Site& site, nlohmann::json& j) {
    nlohmann::json first = {{"domain", site.Domain}, {"email", JsonStringFieldOr(site.Row, "email")}};
    if (!HasOwnToken(site)) {
        first["token"] = ""; // as a save writes a cleared token: without the key, a default one would apply
    }
    for (const char* const key : {"token", "token_enc"}) {
        const std::string value = JsonStringFieldOr(site.Row, key);
        if (!value.empty()) {
            first[key] = value;
            first["token_site"] = detail::SecretSiteOf(site.Domain);
        }
    }
    CopyKeys(first, FirstSiteKeys(), j);
}

nlohmann::json SealedFileSites(const nlohmann::json& settings) {
    nlohmann::json file = detail::JiraSiteSettings(settings);
    detail::EncryptKeptJiraTokens(file);
    return file;
}

// This config's sites. An overriding address of the first site is not one of them: it stays out of the file, and a
// stored site of that host must not be taken for it.
Sites OwnSitesOf(nlohmann::json settings, bool isDomainOverridden) {
    if (isDomainOverridden) {
        settings["domain"] = "";
    }
    return SitesOf(settings);
}

class SiteMerge {
  public:
    explicit SiteMerge(const detail::JiraSiteMerge& merge)
        : merge_(merge), file_(SealedFileSites(merge.File)), theirs_(SitesOf(file_)),
          ours_(OwnSitesOf(merge.Ours, merge.IsDomainOverridden)),
          then_(OwnSitesOf(merge.Then, merge.IsDomainOverridden)),
          now_(OwnSitesOf(merge.Now, merge.IsDomainOverridden)) {
        // The environment's address is no choice of the first site.
        isFirstOurs_ = !merge.IsDomainOverridden &&
                       (merge.IsFirstSiteChosen || !detail::SameSetting("domain", nlohmann::json(then_[0].Domain),
                                                                        nlohmann::json(now_[0].Domain)));
    }
    SiteMerge(const SiteMerge&) = delete;
    SiteMerge& operator=(const SiteMerge&) = delete;

    void Write(nlohmann::json& j) const {
        const Site& first = FirstSite();
        if (&first == &Lead()[0]) {
            CopyKeys(isFirstOurs_ ? merge_.Ours : file_, FirstSiteKeys(), j);
            if (!isFirstOurs_) {
                ChangeStoredFirstSite(j);
            }
        } else {
            StoreFirstSite(first, j);
        }
        if (merge_.IsDomainOverridden) { // what the user entered beside the overriding address
            const bool isTokenEntered = IsOtherFirst("token_enc") && HasOwnToken(now_[0]);
            const bool isTokenCleared = IsOtherFirst("token_enc") && !HasOwnToken(now_[0]);
            if (isTokenEntered ||
                (isTokenCleared && !HasNewToken(theirs_[0], then_[0]))) { // only what the user saw is cleared
                CopyKeys(merge_.Ours, FirstTokenKeys(), j);
            }
            // Without its token an account belongs to the first site it was entered beside, not to another instance's.
            if (IsOtherFirst("email") && (isTokenEntered || !merge_.IsDomainChangedElsewhere)) {
                CopyKeys(merge_.Ours, {"email"}, j);
            }
        }
        nlohmann::json rows = ExtraRows(first);
        if (rows.empty()) {
            j.erase("jira_backends");
        } else {
            j["jira_backends"] = std::move(rows);
        }
    }

  private:
    bool IsOtherFirst(const char* key) const {
        return JsonStringFieldOr(then_[0].Row, key) != JsonStringFieldOr(now_[0].Row, key);
    }
    // Whether the file's first site has a token that is not the one this config had for `before`.
    static bool HasNewToken(const Site& stored, const Site& before) {
        if (!HasOwnToken(stored)) {
            return false;
        }
        const detail::SecretCodec codec{detail::ProtectSecretForConfig, detail::UnprotectSecretFieldFromConfig};
        const std::string token = TrimCopyAsciiWhitespace(
            detail::ReadStoredSecret(stored.Row, "token", "token_enc", detail::PlatformSecretStorage(), codec).Value);
        const nlohmann::json now = detail::WithoutSecrets({{"token_enc", token}});
        return JsonStringFieldOr(now, "token_enc") != JsonStringFieldOr(before.Row, "token_enc");
    }

    // The file's first site is stored as it is, except for what the user changed here: the address, the
    // account, or the token they removed. Here it may be an extra site still, which another instance made the first
    // one.
    void ChangeStoredFirstSite(nlohmann::json& j) const {
        const Site* const before = FindSite(then_, theirs_[0].Domain);
        const Site* const after = FindSite(now_, theirs_[0].Domain);
        if (after == nullptr) {
            return;
        }
        const std::string email = JsonStringFieldOr(after->Row, "email");
        if (email != (before != nullptr ? JsonStringFieldOr(before->Row, "email") : std::string())) {
            j["email"] = email;
        }
        // The stored token goes along to an address entered here only when it is the one the user saw there.
        const bool isTokenSeen = before != nullptr && (!HasOwnToken(theirs_[0]) ||
                                                       (HasOwnToken(*before) && !HasNewToken(theirs_[0], *before)));
        if (isTokenSeen && !detail::SameSetting("domain", before->Domain, after->Domain)) {
            j["domain"] = after->Domain;
            if (HasOwnToken(theirs_[0])) {
                j["token_site"] = detail::SecretSiteOf(after->Domain);
            }
        }
        // Only what the user saw is cleared, so neither a new token nor one that this machine cannot decrypt.
        const bool isTokenCleared = before != nullptr && HasOwnToken(*before) && !HasOwnToken(*after);
        if (isTokenCleared && HasOwnToken(theirs_[0]) && !HasNewToken(theirs_[0], *before)) {
            CopyKeys({{"token", ""}}, FirstTokenKeys(), j); // as a save writes a cleared one
        }
    }
    const Sites& Lead() const { return isFirstOurs_ ? ours_ : theirs_; }
    const Sites& SideOf(const std::string& domain) const { return IsChanged(then_, now_, domain) ? ours_ : theirs_; }

    const Site& FirstSite() const {
        const Site& lead = Lead()[0];
        const Sites& side = SideOf(lead.Domain);
        const Site* const found = FindSite(side, lead.Domain);
        if (found == nullptr) {
            return lead;
        }
        if (isFirstOurs_) { // The address this config chose stands, also against the same host with another port.
            const bool isSameAddress = detail::SecretSiteOf(found->Domain) == detail::SecretSiteOf(lead.Domain);
            return HasOwnToken(*found) && isSameAddress ? *found : lead;
        }
        // A token entered here takes its site along. Any other change is made to the stored site, see
        // ChangeStoredFirstSite.
        return HasOwnToken(*found) && IsTokenChanged(lead.Domain) ? *found : lead;
    }

    // Whether a site of `side` has a token with `firstAddress` stored as the first one: its own, or that of the first
    // site it was meant for.
    bool Fits(const Site& site, const Sites& side, const std::string& firstAddress) const {
        const bool isMeantForTheirs =
            &side == &theirs_ || (merge_.IsDomainOverridden && !merge_.IsDomainChangedElsewhere);
        return HasOwnToken(site) ||
               detail::SecretSiteOf(isMeantForTheirs ? theirs_[0].Domain : JsonStringFieldOr(merge_.Now, "domain")) ==
                   firstAddress;
    }

    const Site* Pick(const std::string& domain, const std::string& firstAddress) const {
        const Sites& side = SideOf(domain);
        const Site* const site = FindSite(side, domain);
        if (site == nullptr || Fits(*site, side, firstAddress)) {
            return site;
        }
        LOG_WARN("ConfigManager: a Jira site without a token of its own is not kept as it was: the first site, whose "
                 "token it used, is now another one");
        const Sites& other = &side == &ours_ ? theirs_ : ours_;
        const Site* const instead = FindSite(other, domain);
        return instead != nullptr && Fits(*instead, other, firstAddress) ? instead : nullptr;
    }

    // An account entered for a site says nothing about its token.
    bool IsTokenChanged(const std::string& domain) const {
        const Site* const before = FindSite(then_, domain);
        const Site* const after = FindSite(now_, domain);
        if (before == nullptr || after == nullptr) {
            return before != after;
        }
        return JsonStringFieldOr(before->Row, "token_enc") != JsonStringFieldOr(after->Row, "token_enc");
    }

    // `config.set domain` can name an extra site as the first one. Its token then is only in its row, which `SitesOf`
    // leaves out. Null when there is none, or when this config changed the site's token.
    const nlohmann::json* RowOfFirst(const Site& first) const {
        const auto rows = file_.find("jira_backends");
        if (HasOwnToken(first) || rows == file_.end() || !rows->is_array() || IsTokenChanged(first.Domain)) {
            return nullptr;
        }
        for (const nlohmann::json& row : *rows) {
            if (row.is_object() && jira::HostsMatch(JsonStringFieldOr(row, "domain"), first.Domain) &&
                HasOwnToken({first.Domain, row})) {
                return &row;
            }
        }
        return nullptr;
    }

    nlohmann::json ExtraRows(const Site& first) const {
        const std::string firstAddress = detail::SecretSiteOf(first.Domain);
        Sites kept{first};
        nlohmann::json rows = nlohmann::json::array();
        const nlohmann::json* const rowOfFirst = RowOfFirst(first);
        if (rowOfFirst != nullptr) {
            rows.push_back(*rowOfFirst);
        }
        for (const Sites* const side : {&theirs_, &ours_}) {
            for (const Site& candidate : *side) {
                const Site* const site =
                    FindSite(kept, candidate.Domain) == nullptr ? Pick(candidate.Domain, firstAddress) : nullptr;
                if (site != nullptr) {
                    kept.push_back(*site);
                    rows.push_back(site->Row);
                }
            }
        }
        return rows;
    }

    const detail::JiraSiteMerge& merge_;
    const nlohmann::json file_;
    const Sites theirs_;
    const Sites ours_;
    const Sites then_;
    const Sites now_;
    bool isFirstOurs_ = false;
};

} // namespace

namespace smatchet {
namespace config_detail {

bool IsJiraSiteKey(const std::string& key) {
    for (const char* const siteKey : FirstSiteKeys()) {
        if (key == siteKey) {
            return true;
        }
    }
    return key == "jira_backends";
}

nlohmann::json JiraSiteSettings(const nlohmann::json& settings) {
    nlohmann::json out = nlohmann::json::object();
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        if (IsJiraSiteKey(it.key())) {
            out[it.key()] = it.value();
        }
    }
    return out;
}

void MergeJiraSites(const JiraSiteMerge& merge, nlohmann::json& j) { SiteMerge(merge).Write(j); }

} // namespace config_detail
} // namespace smatchet
