#include <doctest/doctest.h>

#include "Ui/GridFacetChipsPure.h"

#include <string>
#include <vector>

// The facet chips' decisions (docs/plans/input-ux-w3-filter-without-jql.md S6) on every dialect. The UI tests
// drive the chip row on Jira and GitHub panes; the Linear and Plane cases are pinned here only.

namespace gf = smatchet::gridfacets;
namespace qf = query_facets;
using smatchet::gridsearch::GridSearchBackend;

namespace {

qf::FacetParse Parse(const std::string& q, qf::FacetDialect d) {
    return qf::ParseFacetClauses(q, d, qf::FacetFieldIds(d));
}

} // namespace

TEST_CASE("GridFacetChips: a pane's backend picks its dialect, and Plane has none") {
    qf::FacetDialect d = qf::FacetDialect::Jql;
    CHECK(gf::DialectForBackend(GridSearchBackend::Jira, d));
    CHECK(d == qf::FacetDialect::Jql);
    CHECK(gf::DialectForBackend(GridSearchBackend::GitHub, d));
    CHECK(d == qf::FacetDialect::GitHubSubset);
    CHECK(gf::DialectForBackend(GridSearchBackend::Linear, d));
    CHECK(d == qf::FacetDialect::LinearSubset);
    CHECK_FALSE(gf::DialectForBackend(GridSearchBackend::Plane, d));
}

TEST_CASE(
    "GridFacetChips: + Filter is disabled on Plane, without a view, and for a query GitHub or Linear cannot wrap") {
    const qf::FacetParse none;
    CHECK(gf::MenuBlockFor(false, true, qf::FacetDialect::Jql, none, "") == gf::FacetMenuBlock::NoDialect);
    CHECK(gf::MenuBlockFor(true, false, qf::FacetDialect::Jql, none, "") == gf::FacetMenuBlock::NoView);

    const std::string orQuery = "status = a OR status = b";
    // Jira wraps the query and adds a chip.
    CHECK(gf::MenuBlockFor(true, true, qf::FacetDialect::Jql, Parse(orQuery, qf::FacetDialect::Jql), orQuery) ==
          gf::FacetMenuBlock::None);
    // GitHub and Linear would drop the parentheses of the wrap.
    for (qf::FacetDialect d : {qf::FacetDialect::GitHubSubset, qf::FacetDialect::LinearSubset}) {
        CHECK(gf::MenuBlockFor(true, true, d, Parse(orQuery, d), orQuery) == gf::FacetMenuBlock::NotChippableSubset);
        CHECK(gf::MenuBlockFor(true, true, d, Parse("", d), "") == gf::FacetMenuBlock::None);
        const std::string orderOnly = "ORDER BY updated DESC";
        CHECK(gf::MenuBlockFor(true, true, d, Parse(orderOnly, d), orderOnly) == gf::FacetMenuBlock::None);
    }
    // Two clauses on one Linear field are not chippable, so + Filter is disabled there.
    const std::string twice = "status = \"Open\" AND state = \"Closed\"";
    CHECK(gf::MenuBlockFor(true, true, qf::FacetDialect::LinearSubset, Parse(twice, qf::FacetDialect::LinearSubset),
                           twice) == gf::FacetMenuBlock::NotChippableSubset);
}

TEST_CASE("GridFacetChips: + Filter opens the chip that is there on a field that does not repeat") {
    // GitHub: is:closed is the status chip, so Status opens it instead of adding a contradicting status = "Open".
    const qf::FacetParse closed = Parse("is:closed", qf::FacetDialect::GitHubSubset);
    REQUIRE(closed.Clauses.size() == 1);
    gf::FacetAddPlan plan = gf::PlanFacetAdd(closed, qf::FacetDialect::GitHubSubset, "status");
    CHECK(plan.Kind == gf::FacetAddKind::EditChip);
    CHECK(plan.ChipIndex == 0);
    // A GitHub label is one clause per value: + Filter always adds.
    const qf::FacetParse label = Parse("labels = \"a\"", qf::FacetDialect::GitHubSubset);
    plan = gf::PlanFacetAdd(label, qf::FacetDialect::GitHubSubset, "labels");
    CHECK(plan.Kind == gf::FacetAddKind::AddNew);
    CHECK(plan.ChipIndex == -1);
    // A field with no chip adds.
    CHECK(gf::PlanFacetAdd(closed, qf::FacetDialect::GitHubSubset, "assignee").Kind == gf::FacetAddKind::AddNew);
    // Jira: the first status chip of two opens.
    const qf::FacetParse two = Parse("status = a AND status = b", qf::FacetDialect::Jql);
    plan = gf::PlanFacetAdd(two, qf::FacetDialect::Jql, "status");
    CHECK(plan.Kind == gf::FacetAddKind::EditChip);
    CHECK(plan.ChipIndex == 0);
}

TEST_CASE("GridFacetChips: a field a non-chip clause names is locked in + Filter") {
    const qf::FacetParse p = Parse("priority in (\"High\", \"Unknown\")", qf::FacetDialect::LinearSubset);
    REQUIRE(p.Chippable);
    CHECK(p.Clauses.empty());
    CHECK(gf::PlanFacetAdd(p, qf::FacetDialect::LinearSubset, "priority").Kind == gf::FacetAddKind::Locked);
    CHECK(gf::PlanFacetAdd(p, qf::FacetDialect::LinearSubset, "status").Kind == gf::FacetAddKind::AddNew);
    const qf::FacetParse gh = Parse("assignee != \"bob\"", qf::FacetDialect::GitHubSubset);
    CHECK(gf::PlanFacetAdd(gh, qf::FacetDialect::GitHubSubset, "assignee").Kind == gf::FacetAddKind::Locked);
}

TEST_CASE("GridFacetChips: a picker's choice is = for one value, IN for several, and keeps a negation") {
    qf::FacetClause c = gf::ClauseForPick("status", false, {"Open"});
    CHECK(c.Op == qf::FacetOp::Eq);
    CHECK(c.Values == std::vector<std::string>{"Open"});
    c = gf::ClauseForPick("status", false, {"Open", "Done"});
    CHECK(c.Op == qf::FacetOp::In);
    c = gf::ClauseForPick("status", true, {"Open"});
    CHECK(c.Op == qf::FacetOp::NotEq);
    c = gf::ClauseForPick("status", true, {"Open", "Done"});
    CHECK(c.Op == qf::FacetOp::NotIn);
    c = gf::ClauseForPick("assignee", false, {gf::kCurrentUserValue});
    CHECK(c.CurrentUser);
    CHECK(c.Values.empty());
    CHECK(c.Op == qf::FacetOp::Eq);
    c = gf::ClauseForPick("assignee", false, {gf::kCurrentUserValue, "abc"});
    CHECK(c.CurrentUser);
    CHECK(c.Op == qf::FacetOp::In);
    CHECK(gf::IsNegated(qf::FacetOp::NotEq));
    CHECK(gf::IsNegated(qf::FacetOp::NotIn));
    CHECK_FALSE(gf::IsNegated(qf::FacetOp::In));
}

TEST_CASE("GridFacetChips: a pick adds, rewrites the chip it was made on, or removes it") {
    const qf::FacetDialect jql = qf::FacetDialect::Jql;
    const std::string base = "project = SMAT";
    // + Filter adds after the filter; an empty pick leaves the query.
    const std::string added =
        gf::QueryAfterPick(base, jql, Parse(base, jql), -1, gf::ClauseForPick("status", false, {"Open"}));
    CHECK(added == "project = SMAT AND status = \"Open\"");
    CHECK(gf::QueryAfterPick(base, jql, Parse(base, jql), -1, gf::ClauseForPick("status", false, {})) == base);
    // Removing the added chip gives the query back.
    const qf::FacetParse addedParse = Parse(added, jql);
    REQUIRE(addedParse.Clauses.size() == 1);
    CHECK(gf::QueryWithoutChip(added, addedParse, 0) == base);
    CHECK(gf::QueryWithoutChip(added, addedParse, 1) == added);
    CHECK(gf::QueryWithoutChip(added, addedParse, -1) == added);
    // An empty pick on a chip removes it.
    CHECK(gf::QueryAfterPick(added, jql, addedParse, 0, gf::ClauseForPick("status", false, {})) == base);

    // A pick on the second of two status chips changes the second clause only.
    const std::string two = "status = \"Open\" AND status = \"Closed\"";
    const qf::FacetParse twoParse = Parse(two, jql);
    REQUIRE(twoParse.Clauses.size() == 2);
    CHECK(gf::QueryAfterPick(two, jql, twoParse, 1, gf::ClauseForPick("status", false, {"Done"})) ==
          "status = \"Open\" AND status = \"Done\"");
    // A chip index out of range changes nothing.
    CHECK(gf::QueryAfterPick(two, jql, twoParse, 5, gf::ClauseForPick("status", false, {"Done"})) == two);

    // Several values become one IN clause that parses back as one chip with both values.
    const std::string multi =
        gf::QueryAfterPick(base, jql, Parse(base, jql), -1, gf::ClauseForPick("status", false, {"Open", "Done"}));
    const qf::FacetParse multiParse = Parse(multi, jql);
    REQUIRE(multiParse.Clauses.size() == 1);
    CHECK(multiParse.Clauses[0].Op == qf::FacetOp::In);
    CHECK(multiParse.Clauses[0].Values == std::vector<std::string>{"Open", "Done"});
}

TEST_CASE("GridFacetChips: + Filter on a Jira OR query wraps it and adds a chip that can be removed") {
    const qf::FacetDialect jql = qf::FacetDialect::Jql;
    const std::string orQuery = "status = a OR status = b";
    const std::string wrapped =
        gf::QueryAfterPick(orQuery, jql, Parse(orQuery, jql), -1, gf::ClauseForPick("labels", false, {"x"}));
    CHECK(wrapped == "(status = a OR status = b) AND labels = \"x\"");
    const qf::FacetParse p = Parse(wrapped, jql);
    REQUIRE(p.Chippable);
    REQUIRE(p.Clauses.size() == 1);
    CHECK(p.OtherSpans.size() == 1);
    CHECK(gf::QueryWithoutChip(wrapped, p, 0) == "(status = a OR status = b)");
}

TEST_CASE("GridFacetChips: a second GitHub label from + Filter keeps the first") {
    const qf::FacetDialect gh = qf::FacetDialect::GitHubSubset;
    const std::string one = "labels = \"a\"";
    const std::string two = gf::QueryAfterPick(one, gh, Parse(one, gh), -1, gf::ClauseForPick("labels", false, {"b"}));
    CHECK(two == "labels = \"a\" AND labels = \"b\"");
    CHECK(Parse(two, gh).Clauses.size() == 2);
    // The GitHub label picker is single-select; Linear and Jira tick several.
    CHECK_FALSE(gf::PickerIsMulti(gh, "labels"));
    CHECK_FALSE(gf::PickerIsMulti(gh, "status"));
    CHECK(gf::PickerIsMulti(qf::FacetDialect::LinearSubset, "labels"));
    CHECK_FALSE(gf::PickerIsMulti(qf::FacetDialect::LinearSubset, "assignee"));
    CHECK(gf::PickerIsMulti(qf::FacetDialect::Jql, "status"));
}

TEST_CASE("GridFacetChips: a picker lists only values the tracker applies as written") {
    CHECK(gf::PickerValueWritable(qf::FacetDialect::GitHubSubset, "status", "Open"));
    CHECK(gf::PickerValueWritable(qf::FacetDialect::GitHubSubset, "status", "Closed"));
    CHECK_FALSE(gf::PickerValueWritable(qf::FacetDialect::GitHubSubset, "status", "Blocked"));
    CHECK(gf::PickerValueWritable(qf::FacetDialect::LinearSubset, "priority", "High"));
    CHECK_FALSE(gf::PickerValueWritable(qf::FacetDialect::LinearSubset, "priority", "Unknown"));
    CHECK(gf::PickerValueWritable(qf::FacetDialect::Jql, "status", "Blocked"));
    CHECK(gf::PickerValueWritable(qf::FacetDialect::Jql, "assignee", gf::kCurrentUserValue));
    CHECK_FALSE(gf::PickerValueWritable(qf::FacetDialect::GitHubSubset, "labels", "say \"hi\""));
    // Every fixed value is one the dialect writes.
    for (qf::FacetDialect d : {qf::FacetDialect::GitHubSubset, qf::FacetDialect::LinearSubset}) {
        for (const std::string& field : qf::FacetFieldIds(d)) {
            for (const std::string& v : gf::FixedPickerValues(d, field)) {
                CHECK(gf::PickerValueWritable(d, field, v));
            }
        }
    }
    CHECK(gf::FixedPickerValues(qf::FacetDialect::Jql, "status").empty());
}

TEST_CASE("GridFacetChips: people are written as the dialect reads them") {
    CHECK(gf::IsUserField("assignee"));
    CHECK(gf::IsUserField("reporter"));
    CHECK_FALSE(gf::IsUserField("status"));
    CHECK(gf::UserQueryValue(qf::FacetDialect::Jql, "5b10ac", "Jane Doe") == "5b10ac");
    CHECK(gf::UserQueryValue(qf::FacetDialect::GitHubSubset, "octocat", "The Octocat") == "octocat");
    CHECK(gf::UserQueryValue(qf::FacetDialect::LinearSubset, "uuid-1", "Jane Doe") == "Jane Doe");
    CHECK(gf::UserQueryValue(qf::FacetDialect::Jql, "", "Jane Doe") == "Jane Doe");
}

TEST_CASE("GridFacetChips: the row field that names a person") {
    CHECK(gf::PersonRowKey(qf::FacetDialect::LinearSubset, "reporter") == "author"); // Linear rows have no reporter
    CHECK(gf::PersonRowKey(qf::FacetDialect::LinearSubset, "assignee") == "assignee");
    CHECK(gf::PersonRowKey(qf::FacetDialect::GitHubSubset, "reporter") == "reporter");
    CHECK(gf::PersonRowKey(qf::FacetDialect::Jql, "reporter") == "reporter");
    CHECK(gf::PersonFromRowUsable(qf::FacetDialect::GitHubSubset, "octo-cat", ""));
    CHECK(gf::PersonFromRowUsable(qf::FacetDialect::GitHubSubset, "octo-cat", "Octo Cat"));
    CHECK_FALSE(gf::PersonFromRowUsable(qf::FacetDialect::GitHubSubset, "jdoe", "jdoe")); // no linked account
    CHECK_FALSE(
        gf::PersonFromRowUsable(qf::FacetDialect::GitHubSubset, "Jane Doe", "Jane Doe")); // a commit author's git name
    CHECK(gf::PersonFromRowUsable(qf::FacetDialect::LinearSubset, "Jane Doe", ""));
}

TEST_CASE("GridFacetChips: a whole value keeps its commas and is listed once") {
    std::vector<std::string> values;
    std::unordered_set<std::string> seen;
    gf::AppendWholeValue("Doe, Jane", values, seen);
    gf::AppendWholeValue("Doe, Jane", values, seen);
    gf::AppendWholeValue("", values, seen);
    CHECK(values == std::vector<std::string>{"Doe, Jane"});
}

TEST_CASE("GridFacetChips: row values and chip text") {
    CHECK(gf::RowFieldKey("component") == "components");
    CHECK(gf::RowFieldKey("fixVersion") == "fixVersions");
    CHECK(gf::RowFieldKey("status") == "status");

    std::vector<std::string> values;
    gf::AppendCellValues("a, b ,c", values);
    gf::AppendCellValues("b", values);
    gf::AppendCellValues("", values);
    gf::AppendCellValues(" , ,", values);
    CHECK(values == std::vector<std::string>{"a", "b", "c"});

    CHECK(gf::JoinChipValues({"Open"}, false, "me") == "Open");
    CHECK(gf::JoinChipValues({"Open", "Done"}, false, "me") == "Open, Done");
    CHECK(gf::JoinChipValues({"Open", "Done", "Closed", "New"}, false, "me") == "Open, Done +2");
    CHECK(gf::JoinChipValues({}, true, "me") == "me");
    CHECK(gf::JoinChipValues({"bob"}, true, "me") == "me, bob");
}

TEST_CASE("GridFacetChips: a value with a comma in it is offered whole (#3204)") {
    CHECK(gf::RowCellIsJoinedList("labels"));
    CHECK(gf::RowCellIsJoinedList("component"));
    CHECK(gf::RowCellIsJoinedList("fixVersion"));
    CHECK_FALSE(gf::RowCellIsJoinedList("project"));

    std::vector<std::string> values;
    std::unordered_set<std::string> seen;
    gf::AppendWholeValue("UI, Frontend", values, seen); // a catalog option
    gf::AppendJoinedCell("Backend, UI, Frontend, Docs", values, seen);
    gf::AppendJoinedCell("UI, Frontend", values, seen);
    gf::AppendJoinedCell("Docs,Ops", values, seen);
    gf::AppendJoinedCell("", values, seen);
    gf::AppendJoinedCell(" , ,", values, seen);
    CHECK(values == std::vector<std::string>{"UI, Frontend", "Backend", "Docs", "Ops"});
}

TEST_CASE("Grid facets: + Filter is off for a view of fixed issues") {
    const std::string query = "key in (\"ENG-7\") AND place = \"linear.app/acme/eng\"";
    const qf::FacetDialect d = qf::FacetDialect::LinearSubset;
    CHECK(gf::MenuBlockFor(true, true, d, Parse(query, d), query) == gf::FacetMenuBlock::FixedIssues);
}
