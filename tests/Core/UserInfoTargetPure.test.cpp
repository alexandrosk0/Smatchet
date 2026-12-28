// Whom "User Info..." opens the window for.

#include "Ui/UserInfoTargetPure.h"

#include <doctest/doctest.h>

#include <string>
#include <utility>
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

TrackerField PeopleField(const std::vector<std::pair<std::string, std::string>>& idsAndNames) {
    TrackerField field;
    for (const auto& person : idsAndNames) {
        TrackerFieldOption option;
        option.Id = person.first;
        option.Value = person.second;
        field.AllowedValueOptions.push_back(option);
    }
    return field;
}

} // namespace

TEST_CASE("User info target: which cells offer it") {
    TrackerField field;
    CHECK_FALSE(OffersUserInfo(field));
    field.IsUserType = true;
    CHECK(OffersUserInfo(field));
    field.IsUserType = false;
    for (const TrackerFieldFamily family : {TrackerFieldFamily::UserSingle, TrackerFieldFamily::UserMulti}) {
        field.Family = family;
        CHECK(OffersUserInfo(field));
    }
    field.Family = TrackerFieldFamily::Text;
    CHECK_FALSE(OffersUserInfo(field));
}

TEST_CASE("User info target: GitHub's assignee without a people list") {
    TrackerField field;
    field.Id = "assignee";
    field.Family = TrackerFieldFamily::Text;
    CHECK(OffersUserInfo(field));
    CHECK(UserInfoTarget("ada, bo", field, {}).AccountId == "ada"); // the login is all that GitHub's feed needs
}

TEST_CASE("User info target: the tracker's user list comes first") {
    const std::vector<TrackerUser> users{User("a1", "Ada", "ada@example.com"), User("b2", "Bo", "")};
    const TrackerField field = PeopleField({{"other", "Ada"}});
    for (const char* cell : {"Ada", " Ada ", "a1", "ada@example.com", "Ada, Bo"}) {
        CAPTURE(cell);
        const TrackerUser person = UserInfoTarget(cell, field, users);
        CHECK(person.AccountId == "a1");
        CHECK(person.DisplayName == "Ada");
        CHECK(person.EmailAddress == "ada@example.com");
    }
}

TEST_CASE("User info target: a comma inside one name") {
    const std::vector<TrackerUser> users{User("a1", "Lovelace", ""), User("b2", "Lovelace, Ada", "")};
    CHECK(UserInfoTarget("Lovelace, Ada", TrackerField(), users).AccountId == "b2");
}

TEST_CASE("User info target: without a user list the field's options name the person") {
    const TrackerField field = PeopleField({{"a1", "Ada"}, {"b2", "Lovelace, Bo"}});
    CHECK(UserInfoTarget("Ada", field, {}).AccountId == "a1");
    CHECK(UserInfoTarget("a1", field, {}).DisplayName == "Ada");
    CHECK(UserInfoTarget("Lovelace, Bo", field, {}).AccountId == "b2"); // a comma inside one name
    CHECK(UserInfoTarget("Ada, Cy", field, {}).AccountId == "a1");
}

TEST_CASE("User info target: nobody is guessed") {
    TrackerField field = PeopleField({{"a1", "Ada"}, {"a2", "Ada"}});
    CHECK(UserInfoTarget("Ada", field, {}).AccountId == "Ada"); // two people with one name
    CHECK(UserInfoTarget("Cy", field, {}).AccountId == "Cy");
    CHECK(UserInfoTarget("Cy, Di", field, {}).DisplayName == "Cy");
    // "Lee" is somebody else than "Lee, Kim".
    field = PeopleField({{"k1", "Lee, Kim"}, {"k2", "Lee, Kim"}, {"l", "Lee"}});
    CHECK(UserInfoTarget("Lee, Kim", field, {}).AccountId == "Lee, Kim");
    field = PeopleField({{"l", "Lee"}});
    field.Family = TrackerFieldFamily::UserSingle;
    CHECK(UserInfoTarget("Lee, Kim", field, {}).AccountId == "Lee, Kim");
    // Nor is a blank cell a user without an email address.
    for (const char* blank : {"  ", ", Bo"}) {
        CHECK(UserInfoTarget(blank, field, {User("a1", "Ada", "")}).AccountId != "a1");
    }
}

TEST_CASE("User info target: whose commits are asked for") {
    using smatchet::ui::GitAuthorOf;
    CHECK(GitAuthorOf("ada@example.com", "id", false) == "ada@example.com");
    CHECK(GitAuthorOf("", "ada-login", true) == "ada-login");
    CHECK(GitAuthorOf("", "ada@example.com", false) == "ada@example.com"); // the cell's own text
    // An '@' alone makes no address: these are names, and a name can be a stranger's login.
    for (const char* name : {"Bob @ Ops", "@octocat", "bob@ops", "bob@.com", "bob@ops.", "a@b@c.de", "@b.de", "@"}) {
        CAPTURE(name);
        CHECK(GitAuthorOf("", name, false).empty());
    }
    CHECK(GitAuthorOf("", "ada", false).empty()); // a name elsewhere can be a stranger's login
}
