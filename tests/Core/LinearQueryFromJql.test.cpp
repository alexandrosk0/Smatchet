// LinearQueryFromJql doctest — JQL subset -> Linear IssueFilter.
// Slice 2 of docs/plans/linear-tracker-backend.md.

#include "LinearQueryFromJql.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

using namespace smatchet::linear;

TEST_CASE("TranslateJqlToLinearFilter — empty input is Ok with no filter") {
    JqlToLinearResult r = TranslateJqlToLinearFilter("");
    CHECK(r.Ok);
    CHECK_FALSE(r.HasFilter());
    CHECK(r.Warning.empty());
}

TEST_CASE("TranslateJqlToLinearFilter — assignee currentUser + named") {
    JqlToLinearResult me = TranslateJqlToLinearFilter("assignee = currentUser()");
    CHECK(me.Filter["assignee"]["isMe"]["eq"] == true);

    JqlToLinearResult named = TranslateJqlToLinearFilter("assignee = \"jdoe\"");
    // Rows and lists show the display name, so both names are asked for.
    const nlohmann::json either = {
        {"or", {{{"name", {{"containsIgnoreCase", "jdoe"}}}}, {{"displayName", {{"containsIgnoreCase", "jdoe"}}}}}}};
    CHECK(named.Filter["assignee"] == either);
    CHECK(TranslateJqlToLinearFilter("reporter = jdoe").Filter["creator"] == either);
}

TEST_CASE("TranslateJqlToLinearFilter — status eq / neq / in") {
    CHECK(TranslateJqlToLinearFilter("status = \"In Progress\"").Filter["state"]["name"]["eq"] == "In Progress");
    CHECK(TranslateJqlToLinearFilter("status != Done").Filter["state"]["name"]["neq"] == "Done");

    JqlToLinearResult in = TranslateJqlToLinearFilter("status in (\"Todo\", \"In Progress\")");
    REQUIRE(in.Filter["state"]["name"]["in"].is_array());
    CHECK(in.Filter["state"]["name"]["in"].size() == 2);
    CHECK(in.Filter["state"]["name"]["in"][0] == "Todo");
    CHECK(in.Filter["state"]["name"]["in"][1] == "In Progress");

    // 2-char quoted operands ("" and '') unquote to empty (pins the >= 2 unquote bound).
    CHECK(TranslateJqlToLinearFilter("status = \"\"").Filter["state"]["name"]["eq"] == "");
    CHECK(TranslateJqlToLinearFilter("status = ''").Filter["state"]["name"]["eq"] == "");
}

TEST_CASE("TranslateJqlToLinearFilter — labels eq / in") {
    CHECK(TranslateJqlToLinearFilter("labels = bug").Filter["labels"]["name"]["eq"] == "bug");
    JqlToLinearResult in = TranslateJqlToLinearFilter("labels in (bug, p1)");
    CHECK(in.Filter["labels"]["name"]["in"].size() == 2);
}

TEST_CASE("TranslateJqlToLinearFilter — priority name -> 0-4 int") {
    CHECK(TranslateJqlToLinearFilter("priority = High").Filter["priority"]["eq"] == 2);
    CHECK(TranslateJqlToLinearFilter("priority = Urgent").Filter["priority"]["eq"] == 1);
    JqlToLinearResult in = TranslateJqlToLinearFilter("priority in (Urgent, Low)");
    REQUIRE(in.Filter["priority"]["in"].is_array());
    CHECK(in.Filter["priority"]["in"][0] == 1);
    CHECK(in.Filter["priority"]["in"][1] == 4);

    JqlToLinearResult bad = TranslateJqlToLinearFilter("priority = Bogus");
    CHECK_FALSE(bad.HasFilter());
    CHECK(bad.Warning.find("priority") != std::string::npos);
}

TEST_CASE("TranslateJqlToLinearFilter — project / team / text") {
    CHECK(TranslateJqlToLinearFilter("project = \"Q3 Roadmap\"").Filter["project"]["name"]["eq"] == "Q3 Roadmap");
    CHECK(TranslateJqlToLinearFilter("team = ENG").Filter["team"]["key"]["eq"] == "ENG");

    JqlToLinearResult txt = TranslateJqlToLinearFilter("text ~ \"crash on launch\"");
    CHECK(txt.Filter["or"] == nlohmann::json::array({{{"title", {{"containsIgnoreCase", "crash on launch"}}}},
                                                     {{"description", {{"containsIgnoreCase", "crash on launch"}}}}}));
}

TEST_CASE("TranslateJqlToLinearFilter — an issue key becomes its team and number (#2887)") {
    for (const char* query : {"key = \"ENG-12\"", "issuekey = ENG-12"}) {
        CAPTURE(query);
        const JqlToLinearResult r = TranslateJqlToLinearFilter(query);
        CHECK(r.Filter["team"]["key"]["eq"] == "ENG");
        CHECK(r.Filter["number"]["eq"] == 12);
        CHECK(r.Warning.empty());
    }
    for (const char* query : {"key = 12", "key != ENG-12", "key = \"owner/repo#12\""}) {
        CAPTURE(query);
        const JqlToLinearResult r = TranslateJqlToLinearFilter(query);
        CHECK_FALSE(r.HasFilter());
        CHECK(r.Warning.find("key") != std::string::npos);
    }

    // A team that contradicts the key is dropped with a warning; it must not turn ENG-12 into OPS-12.
    const JqlToLinearResult clash = TranslateJqlToLinearFilter("key = ENG-12 AND team = OPS");
    CHECK(clash.Filter["team"]["key"]["eq"] == "ENG");
    CHECK(clash.Filter["number"]["eq"] == 12);
    CHECK(clash.Warning.find("OPS") != std::string::npos);
    const JqlToLinearResult twoKeys = TranslateJqlToLinearFilter("key = ENG-12 AND key = ENG-13");
    CHECK(twoKeys.Filter["number"]["eq"] == 12);
    CHECK(twoKeys.Warning.find("ENG-13") != std::string::npos);
    CHECK(TranslateJqlToLinearFilter("team = ENG AND key = ENG-12").Warning.empty());
}

TEST_CASE("TranslateJqlToLinearFilter — AND combines into one filter (implicit AND)") {
    JqlToLinearResult r =
        TranslateJqlToLinearFilter("assignee = currentUser() AND status = \"Open\" AND priority = High");
    CHECK(r.Filter["assignee"]["isMe"]["eq"] == true);
    CHECK(r.Filter["state"]["name"]["eq"] == "Open");
    CHECK(r.Filter["priority"]["eq"] == 2);
    CHECK(r.Warning.empty());
}

TEST_CASE("TranslateJqlToLinearFilter — ORDER BY stripped with warning") {
    JqlToLinearResult r = TranslateJqlToLinearFilter("status = Open ORDER BY updated DESC");
    CHECK(r.Filter["state"]["name"]["eq"] == "Open");
    CHECK(r.Warning.find("ORDER BY") != std::string::npos);
}

TEST_CASE("TranslateJqlToLinearFilter — OR and unknown fields warn + drop") {
    JqlToLinearResult orq = TranslateJqlToLinearFilter("status = Open OR status = Done");
    CHECK(orq.Warning.find("OR") != std::string::npos);
    CHECK_FALSE(orq.HasFilter());

    JqlToLinearResult unk = TranslateJqlToLinearFilter("sprint = 5");
    CHECK(unk.Warning.find("unsupported field") != std::string::npos);
    CHECK_FALSE(unk.HasFilter());

    // A recognized AND clause survives even when another is dropped.
    JqlToLinearResult mixed = TranslateJqlToLinearFilter("status = Open AND sprint = 5");
    CHECK(mixed.Filter["state"]["name"]["eq"] == "Open");
    CHECK(mixed.Warning.find("unsupported field") != std::string::npos);
}

TEST_CASE("TranslateJqlToLinearFilter — an OR after a list is refused, not folded into it (#2943)") {
    JqlToLinearResult r = TranslateJqlToLinearFilter("status in (Open, Done) OR assignee = currentUser()");
    CHECK_FALSE(r.HasFilter());
    CHECK(r.Warning.find("OR is not supported") != std::string::npos);

    JqlToLinearResult rest = TranslateJqlToLinearFilter("status in (Open, \"Done, (really)\") garbage");
    CHECK(rest.Filter["state"]["name"]["in"] == nlohmann::json::array({"Open", "Done, (really)"}));
    CHECK(rest.Warning.find("garbage") != std::string::npos);
}

TEST_CASE("TranslateJqlToLinearFilter — two conditions on one field both count (#2943)") {
    JqlToLinearResult r = TranslateJqlToLinearFilter("labels = bug AND labels = ui AND labels = p1");
    CHECK(r.Filter["labels"]["name"]["eq"] == "bug");
    REQUIRE(r.Filter["and"].size() == 2);
    CHECK(r.Filter["and"][0]["labels"]["name"]["eq"] == "ui");
    CHECK(r.Filter["and"][1]["labels"]["name"]["eq"] == "p1");
    CHECK(r.Warning.empty());
}

TEST_CASE("TranslateJqlToLinearFilter — each text field is searched where it says (#2943)") {
    CHECK(TranslateJqlToLinearFilter("description ~ \"timeout\"").Filter ==
          nlohmann::json{{"description", {{"containsIgnoreCase", "timeout"}}}});
    CHECK(TranslateJqlToLinearFilter("summary ~ timeout").Filter ==
          nlohmann::json{{"title", {{"containsIgnoreCase", "timeout"}}}});
}

TEST_CASE("TranslateJqlToLinearFilter — an apostrophe inside a list item is text; a list without an end warns") {
    const JqlToLinearResult r = TranslateJqlToLinearFilter("labels in (won't-fix, bug)");
    CHECK(r.Filter["labels"]["name"]["in"] == nlohmann::json::array({"won't-fix", "bug"}));
    CHECK(r.Warning.empty());
    CHECK(TranslateJqlToLinearFilter("labels in (\"open, bug)").Warning.find("has no end") != std::string::npos);
    CHECK(TranslateJqlToLinearFilter("labels in (bug, ui").Warning.find("has no end") != std::string::npos);
}

TEST_CASE("TranslateJqlToLinearFilter — an issue key clause") {
    for (const char* query : {"key = \"ENG-42\"", "issuekey = eng-42", "KEY = 'ENG-42' "}) {
        CAPTURE(query);
        const JqlToLinearResult r = TranslateJqlToLinearFilter(query);
        CHECK(r.Warning.empty());
        CHECK(r.Filter["team"]["key"]["eq"] == "ENG");
        CHECK(r.Filter["number"]["eq"] == 42);
        CHECK(r.Filter.size() == 2);
    }
    for (const char* query :
         {"key = 42", "key = \"o/r#7\"", "key != ENG-42", "key in (ENG-1, ENG-2)", "key = ENG-99999999999999999999"}) {
        CAPTURE(query);
        const JqlToLinearResult r = TranslateJqlToLinearFilter(query);
        CHECK_FALSE(r.HasFilter());
        CHECK_FALSE(r.Warning.empty());
    }
}

TEST_CASE("TranslateJqlToLinearFilter — a team clause never turns an issue key into another issue") {
    for (const char* query : {"key = \"ENG-42\" AND team = \"OPS\"", "team = \"OPS\" AND key = \"ENG-42\""}) {
        CAPTURE(query);
        const JqlToLinearResult r = TranslateJqlToLinearFilter(query);
        CHECK(r.Filter["team"]["key"]["eq"] == "ENG");
        CHECK(r.Filter["number"]["eq"] == 42);
        CHECK(r.Warning.find("team 'OPS' ignored") != std::string::npos);
    }
    CHECK(TranslateJqlToLinearFilter("key = ENG-42 AND team = eng").Warning.empty());
    CHECK(TranslateJqlToLinearFilter("team = eng AND key = ENG-42").Warning.empty());

    const JqlToLinearResult two = TranslateJqlToLinearFilter("key = ENG-42 AND key = OPS-7");
    CHECK(two.Filter["team"]["key"]["eq"] == "ENG");
    CHECK(two.Filter["number"]["eq"] == 42);
    CHECK(two.Warning.find("only one key") != std::string::npos);
}
