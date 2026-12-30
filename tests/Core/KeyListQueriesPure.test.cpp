// What a view query with a list of issue keys, or with the word `place`, means to the translators and the facet chips.
// Only a query in the exact form of a named view (NamedIssueView.h) is read by key; every other one keeps the meaning
// pinned here, so no saved view changes its result.

#include "Tracker/GitHubQueryFromJql.h"
#include "Tracker/LinearQueryFromJql.h"
#include "Tracker/QueryFacetClausesPure.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>

using smatchet::github::TranslateJqlToGitHubSearch;
using smatchet::linear::TranslateJqlToLinearFilter;

TEST_CASE("Key lists: GitHub drops the list with a warning and keeps the other clauses") {
    for (const char* query : {"key in (\"o/r#7\",\"o/r#8\")", "key in (\"o/r#7\")", "key not in (\"o/r#7\")",
                              "key in ()", "key in (\"o/r#7\"", "key in (\"o/r#7\",\"other/repo#1\")",
                              "key in (\"o/r#7\",\"SMT-1\")", "key in (\"o/r#7\") AND key in (\"o/r#8\")"}) {
        CAPTURE(query);
        const auto r = TranslateJqlToGitHubSearch(query, "o", "r");
        CHECK(r.Ok);
        CHECK(r.KeyFilter.empty());
        CHECK(r.Query == "repo:o/r"); // the whole repository
        CHECK_FALSE(r.Warning.empty());
    }
    const auto beside = TranslateJqlToGitHubSearch("status = Open AND key in (\"o/r#7\")", "o", "r");
    CHECK(beside.Ok);
    CHECK(beside.Query == "repo:o/r is:open");
    CHECK_FALSE(beside.Warning.empty());
}

TEST_CASE("Key lists: Linear drops the list with a warning and keeps the other clauses") {
    for (const char* query : {"key in (\"ENG-7\",\"ENG-8\")", "key in (ENG-7)", "key not in (ENG-7)", "key in ()",
                              "key in (ENG-7, 42)", "key in (ENG-7) AND key in (ENG-8)", "key in (\"ENG-7\", ENG-8"}) {
        CAPTURE(query);
        const auto r = TranslateJqlToLinearFilter(query);
        CHECK_FALSE(r.HasFilter());
        CHECK_FALSE(r.Warning.empty());
    }
    const auto beside = TranslateJqlToLinearFilter("status = Done AND key in (ENG-7)");
    CHECK(beside.Filter["state"]["name"]["eq"] == "Done");
    CHECK(beside.Filter.size() == 1);
    CHECK_FALSE(beside.Warning.empty());
}

TEST_CASE("Key lists: a list joined with OR gives no filter on Linear and the other clause on GitHub") {
    const auto linear = TranslateJqlToLinearFilter("key in (ENG-7) OR status = Done");
    CHECK_FALSE(linear.HasFilter());
    CHECK(linear.Warning.find("OR is not supported") != std::string::npos);
    const auto github = TranslateJqlToGitHubSearch("key in (\"o/r#7\") OR status = Open", "o", "r");
    CHECK(github.KeyFilter.empty());
    CHECK(github.Query == "repo:o/r is:open");
    CHECK_FALSE(github.Warning.empty());
}

TEST_CASE("Key lists: `place` is an unknown field, and only text inside quotes") {
    const auto github = TranslateJqlToGitHubSearch("status = Open AND place = \"github.com/o/r\"", "o", "r");
    CHECK(github.Ok);
    CHECK(github.Query == "repo:o/r is:open");
    CHECK(github.Warning.find("place") != std::string::npos);
    const auto linear = TranslateJqlToLinearFilter("status = Done AND place = \"linear.app/acme/eng\"");
    CHECK(linear.Filter.size() == 1);
    CHECK(linear.Warning.find("place") != std::string::npos);

    CHECK(TranslateJqlToGitHubSearch("summary ~ \"place = x\"", "o", "r").Warning.empty());
    CHECK(TranslateJqlToLinearFilter("summary ~ \"place = x\"").Filter["title"]["containsIgnoreCase"] == "place = x");
}

TEST_CASE("Key lists: a view with a list still takes a chip for another field") {
    using namespace query_facets;
    const std::string query = "key in (\"o/r#7\",\"o/r#8\")";
    for (const FacetDialect dialect : {FacetDialect::Jql, FacetDialect::GitHubSubset, FacetDialect::LinearSubset}) {
        CAPTURE(static_cast<int>(dialect));
        const FacetParse parse = ParseFacetClauses(query, dialect, FacetFieldIds(dialect));
        CHECK(parse.Chippable);
        CHECK(parse.Clauses.empty());
        CHECK(parse.OtherSpans.size() == 1);
        CHECK(std::find(parse.LockedFieldIds.begin(), parse.LockedFieldIds.end(), "status") ==
              parse.LockedFieldIds.end());
    }
}
