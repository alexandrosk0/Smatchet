// The table `create_issue` gives a script for a live create (Source/Core/include/Lua/LuaIssueCreateResult.h,
// documented in docs/guides/lua.md).

#include "Lua/LuaIssueCreateResult.h"

#include <doctest/doctest.h>

#include <sol/sol.hpp>

#include <string>

namespace {

sol::table Fill(sol::state& lua, const IssueCreateResult& r) {
    sol::state_view view(lua);
    sol::table result = view.create_table();
    smatchet::lua::FillIssueCreateResultTable(view, r, result);
    return result;
}

bool IsNil(const sol::table& t, const char* key) { return t[key].get<sol::object>().get_type() == sol::type::lua_nil; }

} // namespace

TEST_CASE("LuaIssueCreateResult: a clean create has only ok, key and an empty error") {
    sol::state lua;
    IssueCreateResult r;
    r.Ok = true;
    r.IssueKey = "SMAT-7";
    const sol::table t = Fill(lua, r);
    CHECK(t["ok"].get<bool>());
    CHECK(t["issue_key"].get<std::string>() == "SMAT-7");
    CHECK(t["error"].get<std::string>().empty());
    CHECK(IsNil(t, "missing_field_ids"));
    CHECK(IsNil(t, "attachment_failures"));
    CHECK(IsNil(t, "attachments_queued"));
}

TEST_CASE("LuaIssueCreateResult: a refused create names the missing fields") {
    sol::state lua;
    IssueCreateResult r;
    r.Error = "missing fields";
    r.MissingFieldIds = {"summary", "priority"};
    const sol::table t = Fill(lua, r);
    CHECK_FALSE(t["ok"].get<bool>());
    CHECK(IsNil(t, "issue_key"));
    CHECK(t["error"].get<std::string>() == "missing fields");
    const sol::table missing = t["missing_field_ids"];
    CHECK(missing[1].get<std::string>() == "summary");
    CHECK(missing[2].get<std::string>() == "priority");
}

TEST_CASE("LuaIssueCreateResult: files the queue sends later are counted beside the failures") {
    sol::state lua;
    IssueCreateResult r;
    r.Ok = true;
    r.IssueKey = "SMAT-8";
    r.AttachmentFailures = {{"a.png", "timed out"}, {"b.png", "too large"}};
    r.AttachmentsQueued = 1;
    const sol::table t = Fill(lua, r);
    const sol::table failures = t["attachment_failures"];
    const sol::table first = failures[1];
    CHECK(first["path"].get<std::string>() == "a.png");
    CHECK(first["reason"].get<std::string>() == "timed out");
    CHECK(failures.size() == 2u);
    CHECK(t["attachments_queued"].get<int>() == 1);
}

TEST_CASE("LuaIssueCreateResult: a status the tracker refused is listed with the reason") {
    sol::state lua;
    IssueCreateResult r;
    r.Ok = true;
    r.IssueKey = "SMAT-9";
    FieldStepFailure status;
    status.FieldId = "status";
    status.Value = "Done";
    status.Error = TrackerErrorTransport("timed out");
    r.FieldFailures.push_back(status);
    r.FieldsQueued = 1;
    const sol::table t = Fill(lua, r);
    const sol::table failures = t["field_failures"];
    const sol::table first = failures[1];
    CHECK(first["field_id"].get<std::string>() == "status");
    CHECK(first["value"].get<std::string>() == "Done");
    CHECK(first["reason"].get<std::string>() == "timed out");
    CHECK(t["fields_queued"].get<int>() == 1);
}
