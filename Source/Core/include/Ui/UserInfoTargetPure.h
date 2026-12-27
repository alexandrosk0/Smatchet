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

/// True for a field whose cells offer "User Info...". Linear and GitHub mark no field with IsUserType, which also
/// decides how a value is written; their people fields are known by their family. GitHub's assignee is
/// plain text while its people list is missing or too long to pick from, so it is also known by its id.
inline bool OffersUserInfo(const TrackerField& field) {
    return field.IsUserType || field.Family == TrackerFieldFamily::UserSingle ||
           field.Family == TrackerFieldFamily::UserMulti || field.Id == "assignee";
}

/// Finds the person called `name` in the tracker's user list, else among the options of the cell's field (Linear and
/// GitHub give no user list). True when somebody has that name; `person` stays empty when more than one option does.
inline bool FindUserInfoPerson(const std::string& name, const TrackerField& field,
                               const std::vector<TrackerUser>& users, TrackerUser& person) {
    person = TrackerUser();
    for (const TrackerUser& user : users) {
        if (user.DisplayName == name || user.AccountId == name || user.EmailAddress == name) {
            person = user;
            return true;
        }
    }
    bool found = false;
    for (const TrackerFieldOption& option : field.AllowedValueOptions) {
        if (option.Id != name && option.Value != name) {
            continue;
        }
        if (found && person.AccountId != option.Id) {
            person = TrackerUser(); // two people with one name: no guess
            return true;
        }
        found = true;
        person.AccountId = option.Id;
        person.DisplayName = option.Value;
    }
    return found;
}

/// The person a cell of `field` names, the first one when it can name several. Someone unknown keeps the cell's text as
/// name and id.
inline TrackerUser UserInfoTarget(const std::string& cellText, const TrackerField& field,
                                  const std::vector<TrackerUser>& users) {
    std::string name = TrimCopy(cellText);
    TrackerUser person;
    bool found = !name.empty() && FindUserInfoPerson(name, field, users, person);
    const std::size_t comma = name.find(',');
    // In a field for one person the comma is part of the name.
    if (!found && field.Family != TrackerFieldFamily::UserSingle && comma != std::string::npos && comma > 0) {
        name = TrimCopy(name.substr(0, comma));
        FindUserInfoPerson(name, field, users, person);
    }
    if (person.AccountId.empty()) {
        person.AccountId = name;
        person.DisplayName = name;
    }
    return person;
}

/// "name@host.tld": one '@' with text before it, a dot inside the host, no white space.
inline bool HasEmailShape(const std::string& text) {
    const std::size_t at = text.find('@');
    if (at == 0 || at == std::string::npos || text.find('@', at + 1) != std::string::npos ||
        text.find_first_of(" \t\r\n") != std::string::npos) {
        return false;
    }
    const std::size_t dot = text.rfind('.');
    return dot != std::string::npos && dot > at + 1 && dot + 1 < text.size();
}

/// Whom the commit feed asks GitHub for: an email address, or the login that is the account id on a GitHub pane. Empty
/// for anything else: the name or id of another tracker can be the login of a stranger.
inline std::string GitAuthorOf(const std::string& email, const std::string& accountId, bool onGitHub) {
    if (!email.empty()) {
        return email;
    }
    return onGitHub || HasEmailShape(accountId) ? accountId : std::string();
}

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_USER_INFO_TARGET_PURE_H
