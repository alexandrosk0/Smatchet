#ifndef SMATCHET_USER_INFO_TARGET_PURE_H
#define SMATCHET_USER_INFO_TARGET_PURE_H

// Whom "User Info..." in the right-click menu of a grid cell opens the window for.

#include "StringUtil.h"
#include "Tracker/TrackerFieldSchema.h"

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace ui {

/// True for a field whose cells offer "User Info...".
inline bool OffersUserInfo(const TrackerField& field) { return field.IsUserType; }

/// The person a cell names, the first one when it names several. Someone unknown keeps the cell's text as name and id,
/// which is enough for the commit feeds.
inline TrackerUser UserInfoTarget(const std::string& cellText, const std::vector<TrackerUser>& users) {
    const auto find = [&users](const std::string& name) -> const TrackerUser* {
        for (const TrackerUser& user : users) {
            if (user.DisplayName == name || user.AccountId == name || user.EmailAddress == name) {
                return &user;
            }
        }
        return nullptr;
    };
    std::string name = TrimCopy(cellText);
    const TrackerUser* match = find(name);
    const std::size_t comma = name.find(',');
    if (!match && comma != std::string::npos) {
        name = TrimCopy(name.substr(0, comma));
        match = find(name);
    }
    if (match) {
        return *match;
    }
    TrackerUser unknown;
    unknown.AccountId = name;
    unknown.DisplayName = name;
    return unknown;
}

/// Whom the commit feed asks GitHub for: the email address, else the account id.
inline std::string GitAuthorOf(const std::string& email, const std::string& accountId) {
    return email.empty() ? accountId : email;
}

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_USER_INFO_TARGET_PURE_H
