// The list of identified Linear accounts in the settings file (Config/LinearAccount.h). It has one writer,
// ConfigManager::RememberLinearAccount: a whole save never changes it, because the image it writes may be older.

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include "CacheBackendKeyPure.h"
#include "LinearAccount.h"
#include "Logger.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using smatchet::linear_account::LinearAccount;

const char* const kAccountsKey = "linear_accounts";
// A longer name or address is not one Linear gives: it is left out, and the account stays usable.
constexpr std::size_t kMaxTextBytes = 256;

// The members of an entry in the file.
struct Field {
    const char* Key;
    std::string LinearAccount::*Member;
    bool IsShown; // text for the user, which may be left out
};
const Field kFields[] = {
    {"key_hash", &LinearAccount::KeyHash, false},
    {"host", &LinearAccount::Host, false},
    {"workspace_hash", &LinearAccount::WorkspaceHash, false},
    {"user_hash", &LinearAccount::UserHash, false},
    {"workspace_name", &LinearAccount::WorkspaceName, true},
    {"workspace_url_name", &LinearAccount::WorkspaceUrlName, true},
};

// Accounts whose write failed. Loads add them, so a file that cannot be written costs one question per start, not one
// per sync.
std::mutex& UnsavedMutexRef() {
    static std::mutex mutex;
    return mutex;
}
std::vector<LinearAccount>& UnsavedRef() {
    static std::vector<LinearAccount> unsaved; // guarded by UnsavedMutexRef()
    return unsaved;
}

std::string TextOf(const nlohmann::json& entry, const char* key) {
    const nlohmann::json::const_iterator it = entry.find(key);
    return it != entry.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string ShortTextOf(const nlohmann::json& entry, const char* key) {
    std::string text = TextOf(entry, key);
    return text.size() <= kMaxTextBytes ? text : std::string();
}

bool IsHash(const std::string& text) {
    return text.size() == smatchet::linear_account::kHashHexChars &&
           text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// An entry that is half right could match the wrong account, so it counts as none.
bool IsUsable(const LinearAccount& account) {
    const bool idsUsable = (IsHash(account.WorkspaceHash) && IsHash(account.UserHash)) ||
                           (account.WorkspaceHash.empty() && account.UserHash.empty());
    return IsHash(account.KeyHash) && !account.Host.empty() && account.Host.size() <= kMaxTextBytes && idsUsable;
}

std::vector<LinearAccount> AccountsFromJson(const nlohmann::json& j) {
    std::vector<LinearAccount> accounts;
    const nlohmann::json::const_iterator list = j.find(kAccountsKey);
    if (list == j.end() || !list->is_array()) {
        return accounts;
    }
    for (const nlohmann::json& entry : *list) {
        if (!entry.is_object()) {
            continue;
        }
        LinearAccount account;
        for (const Field& field : kFields) {
            account.*field.Member = field.IsShown ? ShortTextOf(entry, field.Key) : TextOf(entry, field.Key);
        }
        if (IsUsable(account)) {
            smatchet::linear_account::Remember(accounts, std::move(account));
        }
    }
    return accounts;
}

nlohmann::json AccountsToJson(const std::vector<LinearAccount>& accounts) {
    nlohmann::json list = nlohmann::json::array();
    for (const LinearAccount& account : accounts) {
        nlohmann::json entry = nlohmann::json::object();
        for (const Field& field : kFields) {
            entry[field.Key] = account.*field.Member;
        }
        list.push_back(std::move(entry));
    }
    return list;
}

bool SameEntry(const LinearAccount& a, const LinearAccount& b) {
    return a.KeyHash == b.KeyHash && a.Host == b.Host && a.WorkspaceHash == b.WorkspaceHash && a.UserHash == b.UserHash;
}

// The accounts a file gives, or the first list for a file without one. A stored key that cannot be read gives an empty
// first list: the save that writes it drops the unreadable key too, so waiting would only make a later key, or one from
// the environment, pass for the older version's.
std::vector<LinearAccount> ReadAccounts(const nlohmann::json& j) {
    TrackerConfig file;
    if (!j.contains(kAccountsKey)) {
        try {
            smatchet::config_detail::SecretMigrationFlags ignored;
            smatchet::config_detail::LoadSecretFields(j, file, ignored);
        } catch (const nlohmann::json::exception& ex) { // a secret of the wrong type; the load ignores it too
            LOG_WARN("ConfigManager: the stored keys could not be read for the Linear account list: %s", ex.what());
        }
        const std::string baseUrl = TextOf(j, "linear_base_url");
        if (!baseUrl.empty()) {
            file.LinearBaseUrl = baseUrl;
        }
    }
    smatchet::config_detail::LoadLinearAccounts(j, file);
    return std::move(file.LinearAccounts);
}

} // namespace

namespace smatchet {
namespace config_detail {

void LoadLinearAccounts(const nlohmann::json& j, TrackerConfig& cfg) {
    cfg.LinearAccounts = AccountsFromJson(j);
    if (j.contains(kAccountsKey)) {
        return;
    }
    // Written by an older version: remember which key its saved rows were read with.
    LinearAccount account;
    account.KeyHash = linear_account::KeyHashOf(cfg.LinearApiKey);
    account.Host = cache_keys::LinearApiHost(cfg);
    if (IsUsable(account)) {
        cfg.LinearAccounts.push_back(std::move(account));
    }
}

void AddUnsavedLinearAccounts(TrackerConfig& cfg) {
    std::lock_guard<std::mutex> lock(UnsavedMutexRef());
    for (const LinearAccount& account : UnsavedRef()) {
        linear_account::Remember(cfg.LinearAccounts, account);
    }
}

void StartLinearAccountList(nlohmann::json& j) {
    if (!j.contains(kAccountsKey)) {
        j[kAccountsKey] = AccountsToJson(ReadAccounts(j));
    }
}

} // namespace config_detail
} // namespace smatchet

bool ConfigManager::RememberLinearAccount(const LinearAccount& account) {
    if (!IsUsable(account) || !account.IsIdentified()) {
        LOG_WARN("ConfigManager: an incomplete Linear account was not saved.");
        return false;
    }
    LinearAccount kept = account;
    if (kept.WorkspaceName.size() > kMaxTextBytes) {
        kept.WorkspaceName.clear();
    }
    if (kept.WorkspaceUrlName.size() > kMaxTextBytes) {
        kept.WorkspaceUrlName.clear();
    }
    std::vector<LinearAccount> unsaved;
    {
        std::lock_guard<std::mutex> lock(UnsavedMutexRef());
        smatchet::linear_account::Remember(UnsavedRef(), std::move(kept));
        unsaved = UnsavedRef();
    }
    InvalidateCache(); // from here on a load gives the account, whatever becomes of the write
    bool written = false;
    try {
        written = UpdateConfigJson([&unsaved](nlohmann::json& j) {
            std::vector<LinearAccount> accounts = ReadAccounts(j);
            for (const LinearAccount& entry : unsaved) {
                smatchet::linear_account::Remember(accounts, entry);
            }
            j[kAccountsKey] = AccountsToJson(accounts);
        });
    } catch (const std::exception& ex) {
        LOG_WARN("ConfigManager: the Linear account list could not be saved: %s", ex.what());
    }
    if (!written) {
        return false;
    }
    std::lock_guard<std::mutex> lock(UnsavedMutexRef());
    std::vector<LinearAccount>& left = UnsavedRef();
    left.erase(std::remove_if(left.begin(), left.end(),
                              [&unsaved](const LinearAccount& entry) {
                                  return std::any_of(
                                      unsaved.begin(), unsaved.end(),
                                      [&entry](const LinearAccount& other) { return SameEntry(entry, other); });
                              }),
               left.end());
    return true;
}
