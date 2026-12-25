#include "Tracker/TrackerFieldDisplayTextPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using tracker_field_text::ChoiceRef;
using tracker_field_text::IsPlainTextValue;
using tracker_field_text::ValuesFromText;

namespace {

using Values = std::vector<std::string>;

const char* const kUuid = "3f2504e0-4f89-41d3-9a0c-0305e82c3301";

TrackerFieldOption Option(const std::string& id, const std::string& value) {
    TrackerFieldOption o;
    o.Id = id;
    o.Value = value;
    return o;
}

TrackerField Field(TrackerFieldFamily family, const std::vector<TrackerFieldOption>& options = {}) {
    TrackerField f;
    f.Id = "customfield_1";
    f.Type = "string";
    f.Family = family;
    f.AllowedValueOptions = options;
    return f;
}

TrackerField ArrayField(TrackerFieldFamily family, const std::string& itemsType,
                        const std::vector<TrackerFieldOption>& options = {}) {
    TrackerField f = Field(family, options);
    f.Type = "array";
    f.ItemsType = itemsType;
    f.IsArray = true;
    f.IsUserType = itemsType == "user";
    return f;
}

Values Ok(const TrackerField& field, const std::string& text, ChoiceRef ref = ChoiceRef::NameAllowed) {
    const Result<Values> r = ValuesFromText(field, text, ref);
    REQUIRE_MESSAGE(static_cast<bool>(r), text);
    return r.value();
}

bool Refused(const TrackerField& field, const std::string& text, ChoiceRef ref = ChoiceRef::NameAllowed) {
    const Result<Values> r = ValuesFromText(field, text, ref);
    return !r && !r.error().empty();
}

} // namespace

TEST_CASE("ValuesFromText: a multi-select gives one id per value") {
    const TrackerField f =
        ArrayField(TrackerFieldFamily::SelectMulti, "option", {Option("1", "Red"), Option("2", "Blue")});
    CHECK(Ok(f, "Red, Blue") == Values{"1", "2"});
    CHECK(Ok(f, " 2 ,Red,, Blue,") == Values{"2", "1"}); // ids, blanks and a repeat
    CHECK(Ok(f, "Red") == Values{"1"});
    CHECK(Ok(f, "  ").empty()); // clears
    CHECK(Refused(f, "Red, Purple"));
    CHECK(Refused(f, "10099"));
}

TEST_CASE("ValuesFromText: a comma inside an option name does not split it") {
    TrackerField users = ArrayField(TrackerFieldFamily::UserMulti, "user",
                                    {Option("u1", "Smith, John"), Option("u2", "Ann Lee"), Option("u3", "A, B, C")});
    CHECK(Ok(users, "Smith, John") == Values{"u1"});
    CHECK(Ok(users, "Ann Lee, Smith, John, A, B, C") == Values{"u2", "u1", "u3"});
    CHECK(Refused(users, "Smith, Ann Lee"));

    users.AllowedValueOptions = {Option("1", "Red"), Option("2", "Blue"), Option("3", "Red, Blue")};
    CHECK(Refused(users, "Red, Blue")); // one option or two
    CHECK(Ok(users, "3") == Values{"3"});
}

TEST_CASE("ValuesFromText: values the loaded options do not name") {
    SUBCASE("a component is sent by name, unless a comma leaves open where the name ends") {
        TrackerField f = ArrayField(TrackerFieldFamily::SelectMulti, "component", {Option("7", "Core")});
        CHECK(Ok(f, "Docs") == Values{"Docs"});
        CHECK(Refused(f, "R&D, Platform")); // one component or two
        CHECK(Refused(f, "Core, Docs"));
        f.AllowedValueOptions.push_back(Option("8", "R&D, Platform"));
        CHECK(Ok(f, "Core, R&D, Platform") == Values{"7", "8"});
    }
    SUBCASE("users need an account id") {
        const TrackerField f = ArrayField(TrackerFieldFamily::UserMulti, "user");
        CHECK(Ok(f, kUuid) == Values{kUuid});
        CHECK(Refused(f, "Ann Lee"));
        TrackerField one = Field(TrackerFieldFamily::UserSingle);
        one.IsUserType = true;
        CHECK(Refused(one, "Ann Lee"));
    }
    SUBCASE("an array of options or versions needs its options") {
        CHECK(Refused(ArrayField(TrackerFieldFamily::SelectMulti, "option"), "Red"));
        CHECK(Refused(ArrayField(TrackerFieldFamily::Text, "version"), "1.0"));
    }
    SUBCASE("an array of text takes any text") {
        CHECK(Ok(ArrayField(TrackerFieldFamily::Text, "string"), "a, b") == Values{"a", "b"});
    }
    SUBCASE("a single option needs an id") {
        TrackerField f = Field(TrackerFieldFamily::Text);
        f.Type = "option";
        CHECK(Ok(f, " 10001 ") == Values{"10001"});
        CHECK(Refused(f, "High"));
        CHECK(Refused(Field(TrackerFieldFamily::IssueType), "Bug"));
    }
}

TEST_CASE("ValuesFromText: labels are free text on Jira and records on Plane") {
    const TrackerField free = ArrayField(TrackerFieldFamily::Labels, "string");
    CHECK(Ok(free, "ui, new label") == Values{"ui", "new label"});
    CHECK(Ok(free, "").empty());

    TrackerField records = Field(TrackerFieldFamily::Labels, {Option(kUuid, "ui")});
    records.Id = "labels";
    CHECK(Ok(records, "ui", ChoiceRef::IdOnly) == Values{kUuid});
    CHECK(Ok(records, "", ChoiceRef::IdOnly).empty());
    CHECK(Refused(records, "ui, new", ChoiceRef::IdOnly));
    records.AllowedValueOptions.clear();
    CHECK(Refused(records, "ui", ChoiceRef::IdOnly));
}

TEST_CASE("ValuesFromText: a status label becomes its id") {
    TrackerFieldOption done = Option("3", "Done");
    done.MergedIds = {"30"};
    const TrackerField f = Field(TrackerFieldFamily::Status, {Option("1", "To Do"), done});
    for (const ChoiceRef ref : {ChoiceRef::NameAllowed, ChoiceRef::IdOnly}) {
        CHECK(Ok(f, "Done", ref) == Values{"3"});
        CHECK(Ok(f, "30", ref) == Values{"30"}); // the picked id of a merged status is kept
        CHECK(Refused(f, " ", ref));
    }
    // Jira matches a transition by name, listed or not.
    CHECK(Ok(f, " In QA ") == Values{"In QA"});
    CHECK(Refused(f, "In QA", ChoiceRef::IdOnly));
    const TrackerField unloaded = Field(TrackerFieldFamily::Status);
    CHECK(Ok(unloaded, "Done") == Values{"Done"});
    CHECK(Refused(unloaded, "Done", ChoiceRef::IdOnly));
    CHECK(Ok(unloaded, std::string(" ") + kUuid + " ", ChoiceRef::IdOnly) == Values{kUuid});
}

TEST_CASE("ValuesFromText: a name two people share is refused, their ids are not") {
    TrackerField people = Field(TrackerFieldFamily::UserMulti,
                                {Option("u1", "Alex Kim"), Option("u2", "Alex Kim"), Option("u3", "Bo Ito")});
    people.IsUserType = true;
    CHECK(Refused(people, "Alex Kim", ChoiceRef::IdOnly));
    CHECK(Refused(people, "Bo Ito, Alex Kim", ChoiceRef::IdOnly));
    CHECK(Ok(people, "u2, Bo Ito", ChoiceRef::IdOnly) == Values{"u2", "u3"});
    people.Family = TrackerFieldFamily::UserSingle;
    CHECK(Refused(people, "Alex Kim", ChoiceRef::IdOnly));
    CHECK(Refused(people, "Alex Kim"));
}

TEST_CASE("ValuesFromText: current gap — a name that options share is guessed or sent as text") {
    const std::vector<TrackerFieldOption> cores = {Option("7", "Core"), Option("8", "Core")};
    CHECK(Ok(ArrayField(TrackerFieldFamily::SelectMulti, "component", cores), "Core") == Values{"Core"});
    CHECK(Ok(Field(TrackerFieldFamily::Status, cores), "Core") == Values{"Core"});
    CHECK(Ok(Field(TrackerFieldFamily::CascadingSelect, cores), "Core") == Values{"7"});
    const TrackerField colours =
        ArrayField(TrackerFieldFamily::SelectMulti, "option",
                   {Option("1", "Red"), Option("2", "Blue"), Option("3", "Red, Blue"), Option("4", "Red, Blue")});
    CHECK(Ok(colours, "Red, Blue") == Values{"1", "2"});
}

TEST_CASE("ValuesFromText: a blank text clears a record with no values, not with an empty id") {
    TrackerField assignee = Field(TrackerFieldFamily::UserSingle);
    assignee.IsUserType = true;
    CHECK(Ok(assignee, "", ChoiceRef::IdOnly).empty());
    CHECK(Ok(Field(TrackerFieldFamily::Sprint), " ", ChoiceRef::IdOnly).empty());
    CHECK(Ok(Field(TrackerFieldFamily::SelectSingle), "").empty());
}

TEST_CASE("ValuesFromText: a cascading select reads parent > child") {
    TrackerFieldOption eu = Option("1", "EU > EEA");
    eu.Children = {Option("11", "Paris"), Option("12", "Oslo")};
    TrackerFieldOption us = Option("2", "US");
    us.Children = {Option("21", "Austin")};
    const TrackerField f = Field(TrackerFieldFamily::CascadingSelect, {eu, us});
    CHECK(Ok(f, "US") == Values{"2"});
    CHECK(Ok(f, "US > Austin") == Values{"2\x1f"
                                         "21"});
    CHECK(Ok(f, "EU > EEA > Oslo") == Values{"1\x1f"
                                             "12"});
    CHECK(Refused(f, "US > Paris"));
    CHECK(Refused(f, "Austin")); // a child alone says no parent
    CHECK(Ok(f, "") == Values{""});
}

TEST_CASE("ValuesFromText: a cascading text with two readings is refused") {
    TrackerFieldOption eu = Option("1", "EU");
    eu.Children = {Option("11", "EEA > Oslo"), Option("12", "Paris")};
    TrackerFieldOption eea = Option("2", "EU > EEA");
    eea.Children = {Option("21", "Oslo")};
    TrackerField f = Field(TrackerFieldFamily::CascadingSelect, {eu, eea});
    CHECK(Refused(f, "EU > EEA > Oslo"));
    CHECK(Ok(f, "EU > EEA") == Values{"2"});
    CHECK(Ok(f, "EU > Paris") == Values{"1\x1f"
                                        "12"});
    f.AllowedValueOptions.push_back(Option("3", "EU > Paris"));
    CHECK(Refused(f, "EU > Paris")); // a parent of that name, or Paris under EU
    CHECK(Ok(f, "3") == Values{"3"});
}

TEST_CASE("ValuesFromText: free text is not trimmed, split or refused") {
    const TrackerField f = Field(TrackerFieldFamily::Text);
    CHECK(Ok(f, " a, b ") == Values{" a, b "});
    CHECK(Ok(f, " a, b ", ChoiceRef::IdOnly) == Values{" a, b "});
    CHECK(Ok(f, "") == Values{""});
}

TEST_CASE("IsPlainTextValue: only a queued text that is no record id") {
    CHECK(IsPlainTextValue(nlohmann::json("Old summary")));
    CHECK(IsPlainTextValue(nlohmann::json("")));
    CHECK_FALSE(IsPlainTextValue(nlohmann::json(kUuid)));
    CHECK_FALSE(IsPlainTextValue(nlohmann::json("2026-12-20")));
    CHECK_FALSE(IsPlainTextValue(nlohmann::json("2026-12-20T10:00:00.000+0000")));
    CHECK(IsPlainTextValue(nlohmann::json("2026-12 plan")));
    CHECK_FALSE(IsPlainTextValue(nlohmann::json(nullptr)));
    CHECK_FALSE(IsPlainTextValue(nlohmann::json(5.0)));
    CHECK_FALSE(IsPlainTextValue(nlohmann::json::array({"a", "b"})));
    CHECK_FALSE(IsPlainTextValue(nlohmann::json{{"id", "3"}}));
}
