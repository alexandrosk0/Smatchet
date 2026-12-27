// Whom "User Info..." opens the window for.

#include "Ui/UserInfoTargetPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::ui::OffersUserInfo;
using smatchet::ui::UserInfoTarget;

namespace {

TrackerUser User(const std::string& id, const std::string& name, const std::string& email) {
    TrackerUser user;
    user.AccountId = id;
    user.DisplayName = name;
    user.EmailAddress = email;
    return user;
}

} // namespace

TEST_CASE("User info target: which cells offer it") {
    TrackerField field;
    field.Family = TrackerFieldFamily::UserSingle;
    CHECK_FALSE(OffersUserInfo(field)); // by the flag alone
    field.IsUserType = true;
    CHECK(OffersUserInfo(field));
}

TEST_CASE("User info target: the tracker's user list") {
    const std::vector<TrackerUser> users{User("a1", "Ada", "ada@example.com"), User("b2", "Bo", "")};
    for (const char* cell : {"Ada", " Ada ", "a1", "ada@example.com", "Ada, Bo"}) {
        CAPTURE(cell);
        const TrackerUser person = UserInfoTarget(cell, users);
        CHECK(person.AccountId == "a1");
        CHECK(person.DisplayName == "Ada");
        CHECK(person.EmailAddress == "ada@example.com");
    }
}

TEST_CASE("User info target: someone unknown keeps the cell's text") {
    for (const char* cell : {"Cy", "Cy, Di"}) {
        const TrackerUser person = UserInfoTarget(cell, {});
        CHECK(person.AccountId == "Cy");
        CHECK(person.DisplayName == "Cy");
        CHECK(person.EmailAddress.empty());
    }
}

TEST_CASE("User info target: whose commits are asked for") {
    using smatchet::ui::GitAuthorOf;
    CHECK(GitAuthorOf("ada@example.com", "id") == "ada@example.com");
    CHECK(GitAuthorOf("", "ada-login") == "ada-login");
}
