// LuaIssueCreateSpec.test.cpp — the table a script passes to `create_issue`, read by Lua/LuaIssueCreateSpec.h: values
// that are too deep, too large or refer to themselves are refused, an update sends only what the script named, the
// issue type the script asks for wins, and a script cannot attach files.

#include "Lua/LuaIssueCreateSpec.h"

#include <doctest/doctest.h>

#include <chrono>
#include <string>
#include <vector>

namespace {

struct Built {
    bool Ok = false;
    IssueDraft Draft;
    std::string Error;
};

/// What the last grid row and Settings give a new issue.
IssueDraft LastRowSeed() {
    IssueDraft seed;
    seed.ProjectKey = "PROJ";
    seed.IssueTypeId = "10001";
    seed.IssueTypeName = "Task";
    seed.ParentKey = "PROJ-1";
    seed.FieldValues["description"] = "the last row's description";
    seed.FieldValues["assignee"] = "Bob";
    return seed;
}

/// The draft made from the table `script` returns.
Built Build(const std::string& script, const std::vector<TrackerField>& catalog = {}) {
    sol::state lua;
    lua.open_libraries(sol::lib::base, sol::lib::string);
    const sol::table spec = lua.script(script);
    const int top = lua_gettop(lua.lua_state());
    Built built;
    built.Ok = smatchet::lua::BuildDraftFromIssueCreateSpec(smatchet::lua::ReadIssueCreateSpec(spec), catalog,
                                                            &LastRowSeed, built.Draft, built.Error);
    CHECK_EQ(lua_gettop(lua.lua_state()), top);
    return built;
}

} // namespace

TEST_CASE("Lua create_issue spec · values become the text JSON import would give") {
    const Built built = Build(R"(return {
        summary = "Crash", count = 3, ratio = 0.5, on = true, off = false, padded = "007",
        labels = {"a", "b", {"c", "d"}}, holes = {[1] = "x", [3] = "y"}, zero = {[0] = "x", [1] = "y", [3] = "z"},
        object = {name = "n"}, empty = {},
    })");
    REQUIRE(built.Ok);
    const auto& values = built.Draft.FieldValues;
    CHECK_EQ(values.at("summary"), "Crash");
    CHECK_EQ(values.at("count"), "3");
    CHECK_EQ(values.at("ratio"), std::to_string(0.5));
    CHECK_EQ(values.at("on"), "true");
    CHECK_EQ(values.at("off"), "false");
    CHECK_EQ(values.at("padded"), "007");
    CHECK_EQ(values.at("labels"), "a,b,c,d");
    CHECK_EQ(values.at("holes"), R"(["x",null,"y"])");
    CHECK_EQ(values.at("zero").front(), '[');
    CHECK_EQ(values.at("object"), R"({"name":"n"})");
    CHECK_EQ(values.at("empty"), "{}");
    CHECK_EQ(values.at("description"), "the last row's description"); // a new issue keeps the seed
    CHECK_EQ(built.Draft.ProjectKey, "PROJ");
}

TEST_CASE("Lua create_issue spec · deeply nested objects stay inside the Lua stack" *
          doctest::test_suite("[high-risk]")) {
    const Built built = Build(R"(
        local t = {}
        for i = 1, 60 do t = {a = t} end
        return {summary = "s", z = t}
    )");
    REQUIRE(built.Ok);
    CHECK_EQ(built.Draft.FieldValues.at("z").substr(0, 10), R"({"a":{"a":)");
}

TEST_CASE("Lua create_issue spec · a table that refers to itself is refused quickly" *
          doctest::test_suite("[high-risk]")) {
    const std::vector<std::string> scripts = {
        "local t = {} t[1] = t return {labels = t}",
        "local t = {} t[1] = t t[2] = t return {labels = t}",
        "local t = {} t.a = t t.b = t return {labels = t}",
        "local t = {} for i = 1, 40 do t = {t, t} end return {labels = t}",
        "local s = ('x'):rep(1024 * 1024) local t = {} for i = 1, 5000 do t[i] = s end return {labels = t}",
    };
    for (const std::string& script : scripts) {
        CAPTURE(script);
        const auto start = std::chrono::steady_clock::now();
        const Built built = Build(script);
        CHECK_FALSE(built.Ok);
        CHECK(built.Error.find("'labels'") != std::string::npos);
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
    }
}

TEST_CASE("Lua create_issue spec · one `fields` table is read, a second level is refused" *
          doctest::test_suite("[high-risk]")) {
    const Built one = Build("return {summary = 'top', fields = {priority = 'High', offline = true}}");
    REQUIRE(one.Ok);
    CHECK_EQ(one.Draft.FieldValues.at("summary"), "top");
    CHECK_EQ(one.Draft.FieldValues.at("priority"), "High");
    CHECK_EQ(one.Draft.FieldValues.count("offline"), 0u);

    for (const char* script : {"local t = {} t.fields = t return t", "return {fields = {fields = {summary = 's'}}}"}) {
        const Built nested = Build(script);
        CHECK_FALSE(nested.Ok);
        CHECK(nested.Error.find("another 'fields'") != std::string::npos);
    }
}

TEST_CASE("Lua create_issue spec · an update holds only the fields the script named" *
          doctest::test_suite("[high-risk]")) {
    for (const char* key : {"existing_issue_key", "existingIssueKey", "issuekey", "key"}) {
        CAPTURE(key);
        const Built built = Build(std::string("return {") + key + " = ' PROJ-5 ', summary = 'New title'}");
        REQUIRE(built.Ok);
        CHECK_EQ(built.Draft.ExistingIssueKey, "PROJ-5");
        CHECK_EQ(built.Draft.FieldValues.size(), 1u);
        CHECK_EQ(built.Draft.FieldValues.at("summary"), "New title");
        CHECK(built.Draft.ParentKey.empty());
        CHECK(built.Draft.IssueTypeId.empty());
        CHECK(built.Draft.ProjectKey.empty());
    }
    const Built blank = Build("return {existing_issue_key = '', summary = 's'}");
    REQUIRE(blank.Ok);
    CHECK_EQ(blank.Draft.ProjectKey, "PROJ"); // no key: a new issue
}

TEST_CASE("Lua create_issue spec · the issue type the script names replaces the last row's" *
          doctest::test_suite("[high-risk]")) {
    for (const char* key : {"issue_type_name", "issueTypeName", "issuetype"}) {
        CAPTURE(key);
        const Built byName = Build(std::string("return {") + key + " = 'Bug'}");
        REQUIRE(byName.Ok);
        CHECK_EQ(byName.Draft.IssueTypeName, "Bug");
        CHECK(byName.Draft.IssueTypeId.empty()); // the payload builders prefer an id
    }
    const Built byId = Build("return {issue_type_id = '10004'}");
    CHECK_EQ(byId.Draft.IssueTypeId, "10004");
    CHECK(byId.Draft.IssueTypeName.empty());

    const Built both = Build("return {issue_type_id = 10004, issue_type_name = 'Bug'}");
    CHECK_EQ(both.Draft.IssueTypeId, "10004");
    CHECK_EQ(both.Draft.IssueTypeName, "Bug");

    const Built column = Build("return {issue_type_id = 10004, issuetype = 'Bug'}");
    CHECK_EQ(column.Draft.IssueTypeId, "10004");
    CHECK_EQ(column.Draft.IssueTypeName, "Bug");

    const Built neither = Build("return {summary = 's', issue_type_id = ''}");
    CHECK_EQ(neither.Draft.IssueTypeId, "10001");
    CHECK_EQ(neither.Draft.IssueTypeName, "Task");
}

TEST_CASE("Lua create_issue spec · a script cannot attach files" * doctest::test_suite("[high-risk]")) {
    TrackerField renamed; // a tracker's own name for the column must not get past the check
    renamed.Id = "attachments";
    renamed.Name = "Files";
    const std::vector<std::string> refused = {
        "return {summary = 'x', attachments = '/home/user/.ssh/id_rsa'}",
        "return {summary = 'x', Attachment = 'C:/secret.txt'}",
        "return {summary = 'x', fields = {[' attachments '] = {'/etc/passwd', 'b'}}}",
        "return {summary = 'x', Files = '/etc/passwd'}",
        "return {existing_issue_key = 'PROJ-5', attachments = '/etc/passwd'}",
    };
    for (const std::string& script : refused) {
        CAPTURE(script);
        const Built built = Build(script, {renamed});
        CHECK_FALSE(built.Ok);
        CHECK(built.Error.find("cannot attach files") != std::string::npos);
        CHECK(built.Draft.StagedAttachments.empty());
    }
    // What an exported row has in that column names no file, so it stays accepted.
    for (const char* script :
         {"return {summary = 'x', attachments = ''}", "return {summary = 'x', attachments = '[]'}"}) {
        CHECK(Build(script).Ok);
    }
}
