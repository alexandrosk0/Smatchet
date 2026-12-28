#pragma once

// Two users of one Linear workspace in the settings: each has a cache key of their own, and a queued write belongs to
// the user who wrote it.

#include "ConfigManager.h"
#include "LinearAccount.h"

#include <doctest/doctest.h>

#include <string>

namespace smatchet_tests {

inline smatchet::linear_account::LinearAccount
KnownLinearAccount(const std::string& apiKey, const std::string& workspaceId, const std::string& userId) {
    smatchet::linear_account::LinearAccount account;
    account.KeyHash = smatchet::linear_account::KeyHashOf(apiKey);
    account.Host = "api.linear.app";
    account.WorkspaceHash = smatchet::linear_account::IdHashOf("workspace", workspaceId);
    account.UserHash = smatchet::linear_account::IdHashOf("user", userId);
    return account;
}

/// The settings of an older version held this account's key, so its user read the rows that name no account.
inline smatchet::linear_account::LinearAccount ReadOlderRows(smatchet::linear_account::LinearAccount account) {
    account.ReadOlderRows = true;
    return account;
}

/// Saves the accounts of the API keys "lin_api_first_user" and "lin_api_second_user".
inline void RememberTwoLinearUsers() {
    REQUIRE(ConfigManager::RememberLinearAccount(KnownLinearAccount("lin_api_first_user", "org-1", "user-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(KnownLinearAccount("lin_api_second_user", "org-1", "user-2")));
}

} // namespace smatchet_tests
