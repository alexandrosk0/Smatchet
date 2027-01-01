#pragma once

// LinearAccount — whose Linear API key is whose (plan linear-account-identity). Linear's issue keys and team
// keys do not say which workspace they belong to, so every key is asked for its account once and the answer is kept in
// the settings: known offline, and the same after the key was replaced. Pure; no I/O, no Logger.h.

#include "Sha256.h"
#include "StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace linear_account {

/// One API key and the account it belongs to. The key and the ids are stored as hashes only.
struct LinearAccount {
    std::string KeyHash; ///< KeyHashOf(API key)
    std::string Host;    ///< the API host the key is used with
    /// IdHashOf(...) of the ids; both empty for a key that Linear was not asked about yet. The settings of an older
    /// version give one such entry, for the key they hold.
    std::string WorkspaceHash;
    std::string UserHash;
    std::string WorkspaceName;    ///< to show to the user
    std::string WorkspaceUrlName; ///< the workspace's part of an issue's web address
    bool ReadOlderRows = false;   ///< the settings of an older version held this key: its rows were read with it

    bool IsIdentified() const noexcept { return !WorkspaceHash.empty() && !UserHash.empty(); }
};

/// 48 bits of a digest: enough to tell a user's accounts apart, short enough to read in a log.
constexpr std::size_t kHashHexChars = 12;
/// A longer name or address is not one Linear gives: it is not kept, and the account stays usable.
constexpr std::size_t kMaxTextBytes = 256;
/// The list keeps the entries used last.
constexpr std::size_t kMaxAccounts = 32;

/// Hash of an API key, "" for none. Queued writes of older versions carry the same one as their mark.
inline std::string KeyHashOf(const std::string& apiKey) {
    const std::string key = TrimCopyAsciiWhitespace(apiKey);
    return key.empty() ? std::string() : hashing::Sha256Hex(key).substr(0, kHashHexChars);
}

/// Hash of a workspace or user id, "" for none. `kind` keeps the two apart.
inline std::string IdHashOf(const char* kind, const std::string& id) {
    return id.empty() ? std::string()
                      : hashing::Sha256Hex(std::string("linear-") + kind + ":" + id).substr(0, kHashHexChars);
}

/// The entry of a key on a host, or null.
inline const LinearAccount* Find(const std::vector<LinearAccount>& accounts, const std::string& keyHash,
                                 const std::string& host) {
    const auto it = std::find_if(accounts.begin(), accounts.end(), [&](const LinearAccount& account) {
        return account.KeyHash == keyHash && account.Host == host;
    });
    return it == accounts.end() ? nullptr : &*it;
}

/// True when both keys are known to be of one user of one workspace, used with the same host.
inline bool IsSameUser(const LinearAccount& a, const LinearAccount& b) {
    return a.IsIdentified() && a.Host == b.Host && a.WorkspaceHash == b.WorkspaceHash && a.UserHash == b.UserHash;
}

/// The identified entry of a host that was used last, or null.
inline const LinearAccount* LastIdentified(const std::vector<LinearAccount>& accounts, const std::string& host) {
    const auto it = std::find_if(accounts.rbegin(), accounts.rend(), [&host](const LinearAccount& account) {
        return account.Host == host && account.IsIdentified();
    });
    return it == accounts.rend() ? nullptr : &*it;
}

/// The start of the web address of every issue of the account's workspace, closing slash included ("acme" must not
/// match "acme-two"); "" when it is not known.
inline std::string IssueUrlPrefix(const LinearAccount& account) {
    const std::string& name = account.WorkspaceUrlName;
    const bool plain =
        !name.empty() && name.size() <= kMaxTextBytes && std::all_of(name.begin(), name.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
    return plain ? "https://linear.app/" + name + "/" : std::string();
}

/// Puts `account` last, in place of an older entry of the same key, and drops the oldest entries over the limit.
inline void Remember(std::vector<LinearAccount>& accounts, LinearAccount account) {
    if (const LinearAccount* const before = Find(accounts, account.KeyHash, account.Host)) {
        account.ReadOlderRows = account.ReadOlderRows || before->ReadOlderRows;
    }
    accounts.erase(std::remove_if(accounts.begin(), accounts.end(),
                                  [&account](const LinearAccount& other) {
                                      return other.KeyHash == account.KeyHash && other.Host == account.Host;
                                  }),
                   accounts.end());
    accounts.push_back(std::move(account));
    if (accounts.size() > kMaxAccounts) {
        const auto surplus = static_cast<std::ptrdiff_t>(accounts.size() - kMaxAccounts);
        accounts.erase(accounts.begin(), accounts.begin() + surplus);
    }
}

} // namespace linear_account
} // namespace smatchet
