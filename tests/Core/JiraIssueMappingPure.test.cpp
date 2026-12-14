// Slice 1 of deterministic-jira-test-backend — pure-logic doctest
// for the Jira JSON → CachedTicket mapper and field-list builder. No HTTP, no cpr,
// no JiraClient instance. Mirrors PlaneIssueMappingPure.test.cpp in shape.

#include "JiraIssueMappingPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

// ViewsStore is needed to exercise BuildFetchFieldListsFromView.
#include "ConfigManager.h"

using smatchet::jira::AppendCachedTicketFromJiraSearchIssue;
using smatchet::jira::BuildFetchFieldListsFromView;
using smatchet::jira::ParseAvailableTransitionTargets;

namespace {

std::string GetField(const CachedTicket& t, const std::string& key) {
    const auto it = t.fieldValues.find(key);
    return it == t.fieldValues.end() ? std::string() : it->second;
}

std::string GetRichField(const CachedTicket& t, const std::string& key) {
    const auto it = t.fieldRichValues.find(key);
    return it == t.fieldRichValues.end() ? std::string() : it->second;
}

nlohmann::json MakeIssue(const std::string& key, nlohmann::json fields) {
    nlohmann::json issue;
    issue["key"] = key;
    issue["fields"] = std::move(fields);
    return issue;
}

auto NoCommentFetch() {
    return [](const std::string&, nlohmann::json&) -> bool { return false; };
}

} // namespace

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — basic key and selected field mapping") {
    nlohmann::json fields;
    fields["summary"] = "Fix the bug";
    fields["status"] = {{"name", "In Progress"}};
    fields["priority"] = {{"name", "High"}};
    fields["assignee"] = {{"displayName", "Alice"}};

    const nlohmann::json issue = MakeIssue("SMAT-1", fields);
    const std::vector<std::string> selected = {"summary", "status", "priority", "assignee"};

    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].id == "SMAT-1");
    CHECK(GetField(results[0], "summary") == "Fix the bug");
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — missing fields object does not throw") {
    nlohmann::json issue;
    issue["key"] = "SMAT-2";
    // deliberately no "fields" key

    const std::vector<std::string> selected = {"summary", "status"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].id == "SMAT-2");
    CHECK(GetField(results[0], "summary").empty());
    CHECK(GetField(results[0], "status").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — changelog mapped to history field") {
    nlohmann::json fields;
    fields["summary"] = "History test";

    nlohmann::json issue = MakeIssue("SMAT-3", fields);
    issue["changelog"]["histories"] = nlohmann::json::array();

    const std::vector<std::string> selected = {"summary", "history"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].fieldValues.count("history") == 1);
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — watchers falls back to watches alias") {
    nlohmann::json fields;
    fields["watches"] = {{"watchCount", 3}};

    const nlohmann::json issue = MakeIssue("SMAT-4", fields);
    const std::vector<std::string> selected = {"watchers"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(!GetField(results[0], "watchers").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — watchers absent yields empty string") {
    nlohmann::json fields;
    fields["summary"] = "No watchers";

    const nlohmann::json issue = MakeIssue("SMAT-5", fields);
    const std::vector<std::string> selected = {"watchers"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "watchers").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — comment mapped even when NOT a selected field "
          "(the production shape) [regression]") {
    // REGRESSION PIN: production selectedFields never contains "comment" — the legacy field is
    // erased from the picker (AppController::ApplyCatalogCorrections), so no view can select it. The wire
    // request still always asks for it (BuildFetchFieldListsFromView hard-codes it into
    // outFieldsList). Keying the mapping off selectedFields silently discarded the payload every
    // sync, leaving BOTH the Comments-cell hover tooltip (fieldValues["comment"]) and its numeric
    // count (fieldValues["comments"]) empty. The mapping must be unconditional.
    nlohmann::json commentBody;
    commentBody["body"] = "A comment";
    commentBody["author"]["displayName"] = "Alice";
    commentBody["created"] = "2024-01-15T12:34:56.000Z";

    nlohmann::json commentObj;
    commentObj["comments"] = nlohmann::json::array({commentBody});
    commentObj["total"] = 1;

    nlohmann::json fields;
    fields["summary"] = "Row without a comment column";
    fields["comment"] = commentObj;

    const nlohmann::json issue = MakeIssue("SMAT-40", fields);
    const std::vector<std::string> selected = {"summary", "status"}; // realistic: no "comment"
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    const std::string blob = GetField(results[0], "comment");
    CHECK(blob.find("Alice") != std::string::npos);
    CHECK(blob.find("A comment") != std::string::npos);
    CHECK(GetField(results[0], "comments") == "1");
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — unconditional comment mapping never fires the "
          "per-row network fallback (NO per-row network during sync) [regression]") {
    // The post-loop mapping passes a NO-OP fetch: with an empty inline array and total > 0,
    // ResolveJiraCommentField's per-issue HTTP top-up must NOT run during sync — the grid
    // cell's one-shot first-hover fetch covers that payload shape instead. The count still maps.
    nlohmann::json commentObj;
    commentObj["comments"] = nlohmann::json::array();
    commentObj["total"] = 2;

    nlohmann::json fields;
    fields["comment"] = commentObj;

    const nlohmann::json issue = MakeIssue("SMAT-42", fields);
    const std::vector<std::string> selected = {"summary"}; // production shape: no "comment"

    bool fetchCalled = false;
    auto liveFetch = [&](const std::string&, nlohmann::json&) -> bool {
        fetchCalled = true;
        return false;
    };

    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, liveFetch, results);

    CHECK(!fetchCalled);
    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "comments") == "2");
    CHECK(GetField(results[0], "comment").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — selecting the `comments` count column does not "
          "clobber the derived count [regression]") {
    // The loop's absent-key branch writes "" for `comments` (Jira's payload has no literal
    // `comments` key); the unconditional comment mapping runs AFTER the loop and must win.
    nlohmann::json commentBody;
    commentBody["body"] = "A comment";

    nlohmann::json commentObj;
    commentObj["comments"] = nlohmann::json::array({commentBody});
    commentObj["total"] = 3;

    nlohmann::json fields;
    fields["comment"] = commentObj;

    const nlohmann::json issue = MakeIssue("SMAT-41", fields);
    const std::vector<std::string> selected = {"comments"}; // the synthetic count column
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "comments") == "3");
    CHECK(!GetField(results[0], "comment").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — inline comments used when present") {
    nlohmann::json commentBody;
    commentBody["body"] = "A comment";

    nlohmann::json commentObj;
    commentObj["comments"] = nlohmann::json::array({commentBody});
    commentObj["total"] = 1;

    nlohmann::json fields;
    fields["comment"] = commentObj;

    const nlohmann::json issue = MakeIssue("SMAT-6", fields);
    const std::vector<std::string> selected = {"comment"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(!GetField(results[0], "comment").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — comments fetched lazily when inline empty but total > 0") {
    nlohmann::json commentObj;
    commentObj["comments"] = nlohmann::json::array();
    commentObj["total"] = 2;

    nlohmann::json fields;
    fields["comment"] = commentObj;

    const nlohmann::json issue = MakeIssue("SMAT-7", fields);
    const std::vector<std::string> selected = {"comment"};

    bool fetchCalled = false;
    auto lazyFetch = [&](const std::string& /*key*/, nlohmann::json& out) -> bool {
        fetchCalled = true;
        nlohmann::json c;
        c["body"] = "Lazy comment";
        out = nlohmann::json::array({c});
        return true;
    };

    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, lazyFetch, results);

    CHECK(fetchCalled);
    REQUIRE(results.size() == 1);
    CHECK(!GetField(results[0], "comment").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — an unusable comment total falls back to the inline count") {
    // `total` is tracker-sent. A number outside int's range was converted with undefined behaviour
    // (fuzz_jira_map, #2363) and a non-number threw; both now fall back to the inline array's size.
    const auto mapComments = [](const nlohmann::json& total, const nlohmann::json& comments, bool& fetched) {
        nlohmann::json commentObj;
        commentObj["comments"] = comments;
        commentObj["total"] = total;
        nlohmann::json fields;
        fields["comment"] = commentObj;
        fetched = false;
        const auto fetch = [&fetched](const std::string&, nlohmann::json&) -> bool {
            fetched = true;
            return false;
        };
        std::vector<CachedTicket> results;
        AppendCachedTicketFromJiraSearchIssue(MakeIssue("SM-7", fields), {"comment"}, fetch, results);
        REQUIRE(results.size() == 1);
        return GetField(results[0], "comments");
    };
    bool fetched = false;
    nlohmann::json one;
    one["body"] = "Inline";
    const nlohmann::json inlineOne = nlohmann::json::array({one});

    CHECK(mapComments(nlohmann::json::parse("1e71"), nlohmann::json::array(), fetched) == "0");
    CHECK_FALSE(fetched);
    CHECK(mapComments(nlohmann::json::parse("-1e71"), inlineOne, fetched) == "1");
    CHECK(mapComments(nlohmann::json(3000000000ULL), inlineOne, fetched) == "1"); // above INT_MAX
    CHECK(mapComments(nlohmann::json(-4), inlineOne, fetched) == "1");
    CHECK(mapComments(nlohmann::json("lots"), inlineOne, fetched) == "1");
    CHECK(mapComments(nlohmann::json("2 comments"), nlohmann::json::array(), fetched) == "0"); // not a whole integer
    CHECK_FALSE(fetched);
    CHECK(mapComments(nlohmann::json(""), inlineOne, fetched) == "1");
    CHECK(mapComments(nlohmann::json("-"), inlineOne, fetched) == "1");
    CHECK(mapComments(nlohmann::json(2.5), nlohmann::json::array(), fetched) == "0"); // a count is never fractional
    CHECK_FALSE(fetched);
    CHECK(mapComments(nlohmann::json(3.0), nlohmann::json::array(), fetched) == "3"); // a whole float still counts
    CHECK(mapComments(nlohmann::json(nullptr), inlineOne, fetched) == "1");
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — a usable comment total is kept and still drives the lazy fetch") {
    nlohmann::json commentObj;
    commentObj["comments"] = nlohmann::json::array();
    commentObj["total"] = "2"; // a numeric string, as some proxies re-encode counts
    nlohmann::json fields;
    fields["comment"] = commentObj;
    bool fetched = false;
    const auto fetch = [&fetched](const std::string&, nlohmann::json&) -> bool {
        fetched = true;
        return false;
    };
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(MakeIssue("SM-8", fields), {"comment"}, fetch, results);
    REQUIRE(results.size() == 1);
    CHECK(fetched);
    CHECK(GetField(results[0], "comments") == "2");
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — comment total outside int range falls back to the array size") {
    // Found by fuzz_jira_map: `.value<int>("total")` on 1e77 was undefined behaviour.
    const nlohmann::json totals[] = {nlohmann::json(1e77), nlohmann::json(-1e77), nlohmann::json(9999999999LL),
                                     nlohmann::json("not a number")};
    for (const nlohmann::json& total : totals) {
        CAPTURE(total.dump());
        nlohmann::json commentObj;
        commentObj["comments"] = nlohmann::json::array();
        commentObj["total"] = total;

        nlohmann::json fields;
        fields["comment"] = commentObj;

        bool fetchCalled = false;
        auto lazyFetch = [&](const std::string& /*key*/, nlohmann::json& /*out*/) -> bool {
            fetchCalled = true;
            return false;
        };

        std::vector<CachedTicket> results;
        AppendCachedTicketFromJiraSearchIssue(MakeIssue("SMAT-8", fields), {"comment"}, lazyFetch, results);

        CHECK_FALSE(fetchCalled);
        CHECK(results.size() == 1);
    }
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — numeric-string comment total still triggers the lazy fetch") {
    nlohmann::json commentObj;
    commentObj["comments"] = nlohmann::json::array();
    commentObj["total"] = "2";

    nlohmann::json fields;
    fields["comment"] = commentObj;

    bool fetchCalled = false;
    auto lazyFetch = [&](const std::string& /*key*/, nlohmann::json& /*out*/) -> bool {
        fetchCalled = true;
        return false;
    };

    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(MakeIssue("SMAT-9", fields), {"comment"}, lazyFetch, results);

    CHECK(fetchCalled);
    CHECK(results.size() == 1);
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — ADF doc object stored in fieldRichValues") {
    nlohmann::json adf;
    adf["type"] = "doc";
    adf["version"] = 1;
    adf["content"] = nlohmann::json::array();

    nlohmann::json fields;
    fields["description"] = adf;

    const nlohmann::json issue = MakeIssue("SMAT-8", fields);
    const std::vector<std::string> selected = {"description"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(!GetRichField(results[0], "description").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — custom object field stringified for grid") {
    nlohmann::json customVal;
    customVal["id"] = "option-1";
    customVal["value"] = "Some option";

    nlohmann::json fields;
    fields["customfield_10001"] = customVal;

    const nlohmann::json issue = MakeIssue("SMAT-9", fields);
    const std::vector<std::string> selected = {"customfield_10001"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    // Object should be stringified (not empty, not crash)
    CHECK(!GetField(results[0], "customfield_10001").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — watchers direct field stringified") {
    nlohmann::json fields;
    fields["watchers"] = {{"watchCount", 5}};

    const nlohmann::json issue = MakeIssue("SMAT-W", fields);
    const std::vector<std::string> selected = {"watchers"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(!GetField(results[0], "watchers").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — timetracking object formatted via display helper") {
    nlohmann::json tt;
    tt["originalEstimate"] = "1d";
    tt["timeSpent"] = "2h";

    nlohmann::json fields;
    fields["timetracking"] = tt;

    const nlohmann::json issue = MakeIssue("SMAT-TT", fields);
    const std::vector<std::string> selected = {"timetracking"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(!GetField(results[0], "timetracking").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — duration-seconds integer field formatted") {
    nlohmann::json fields;
    fields["timespent"] = 3600; // 1h in seconds

    const nlohmann::json issue = MakeIssue("SMAT-DS", fields);
    const std::vector<std::string> selected = {"timespent"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    // 3600s formats to a non-empty duration string (not the raw "3600").
    CHECK(!GetField(results[0], "timespent").empty());
    CHECK(GetField(results[0], "timespent") != "3600");
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — attachment array stringified for grid") {
    nlohmann::json fields;
    fields["attachment"] = nlohmann::json::array({{{"filename", "a.png"}}, {{"filename", "b.png"}}});

    const nlohmann::json issue = MakeIssue("SMAT-AT", fields);
    const std::vector<std::string> selected = {"attachment"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(!GetField(results[0], "attachment").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — issuetype always populated from fields") {
    nlohmann::json fields;
    fields["issuetype"] = {{"name", "Bug"}};
    fields["summary"] = "A bug";

    const nlohmann::json issue = MakeIssue("SMAT-10", fields);
    const std::vector<std::string> selected = {"summary"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(!GetField(results[0], "issuetype").empty());
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — returns false on completely malformed JSON") {
    // Pass an array (not an object) — causes an exception in the mapper.
    const nlohmann::json issue = nlohmann::json::array({"garbage"});
    const std::vector<std::string> selected = {"summary"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    CHECK_FALSE(ok);
    CHECK(results.empty());
}

// --- BuildFetchFieldListsFromView tests ---

TEST_CASE("BuildFetchFieldListsFromView — empty store produces default field set") {
    ViewsStore store;
    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    BuildFetchFieldListsFromView(store, fieldsList, selectedFields);

    CHECK(!fieldsList.empty());
    CHECK(!selectedFields.empty());
    // summary must always be present
    const auto hasField = [](const std::vector<std::string>& v, const std::string& s) {
        for (const auto& x : v)
            if (x == s)
                return true;
        return false;
    };
    CHECK(hasField(selectedFields, "summary"));
    CHECK(hasField(selectedFields, "status"));
    CHECK(hasField(selectedFields, "priority"));
}

TEST_CASE("BuildFetchFieldListsFromView — active view custom fields appended") {
    ViewsStore store;
    ViewDefinition view;
    view.Id = "v1";
    view.Fields = {"summary", "customfield_99999", "assignee"};
    store.Views.push_back(view);
    store.ActiveViewId = "v1";

    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    BuildFetchFieldListsFromView(store, fieldsList, selectedFields);

    const auto hasField = [](const std::vector<std::string>& v, const std::string& s) {
        for (const auto& x : v)
            if (x == s)
                return true;
        return false;
    };
    CHECK(hasField(fieldsList, "customfield_99999"));
    CHECK(hasField(selectedFields, "customfield_99999"));
}

TEST_CASE("BuildFetchFieldListsFromView — history field in selectedFields but not fieldsList extras") {
    ViewsStore store;
    ViewDefinition view;
    view.Id = "v1";
    view.Fields = {"summary", "history"};
    store.Views.push_back(view);
    store.ActiveViewId = "v1";

    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    BuildFetchFieldListsFromView(store, fieldsList, selectedFields);

    const auto hasField = [](const std::vector<std::string>& v, const std::string& s) {
        for (const auto& x : v)
            if (x == s)
                return true;
        return false;
    };
    // history is a virtual field: goes into selectedFields but not added to fieldsList
    // (changelog is already in fieldsList from the baseline set)
    CHECK(hasField(selectedFields, "history"));
    CHECK(!hasField(fieldsList, "history"));
}

TEST_CASE("BuildFetchFieldListsFromView — duplicate fields in view not duplicated in output") {
    ViewsStore store;
    ViewDefinition view;
    view.Id = "v1";
    view.Fields = {"summary", "summary", "assignee"};
    store.Views.push_back(view);
    store.ActiveViewId = "v1";

    std::vector<std::string> fieldsList;
    std::vector<std::string> selectedFields;
    BuildFetchFieldListsFromView(store, fieldsList, selectedFields);

    int count = 0;
    for (const auto& f : selectedFields)
        if (f == "summary")
            ++count;
    CHECK(count == 1);
}

// --- Slice 0 WS2 of multi-grid-tabs — null / missing-relation / empty-optional
// mapping edges. Characterization only: these pin CURRENT behaviour ahead of the
// multi-pane refactor; a surprising result here is documented, not "fixed".

TEST_CASE("WS2 edge — explicit-null fields map to empty strings without throwing") {
    nlohmann::json fields;
    fields["summary"] = nullptr;
    fields["assignee"] = nullptr;
    fields["priority"] = nullptr;

    const nlohmann::json issue = MakeIssue("SMAT-N1", fields);
    const std::vector<std::string> selected = {"summary", "assignee", "priority"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "summary").empty());
    CHECK(GetField(results[0], "assignee").empty());
    CHECK(GetField(results[0], "priority").empty());
}

TEST_CASE("WS2 edge — explicit-null comment field maps to empty string (no lazy fetch)") {
    nlohmann::json fields;
    fields["comment"] = nullptr;

    const nlohmann::json issue = MakeIssue("SMAT-N2", fields);
    const std::vector<std::string> selected = {"comment"};

    bool fetchCalled = false;
    auto trackingFetch = [&](const std::string&, nlohmann::json&) -> bool {
        fetchCalled = true;
        return false;
    };

    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, trackingFetch, results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "comment").empty());
    CHECK_FALSE(fetchCalled); // null short-circuits before the comments-object branch
}

TEST_CASE("WS2 edge — comment object missing the comments array bypasses the comment resolver") {
    // {"total": 2} without "comments" fails the `contains("comments")` guard and
    // falls into the generic object stringifier — the mapper must not throw.
    nlohmann::json fields;
    fields["comment"] = {{"total", 2}};

    const nlohmann::json issue = MakeIssue("SMAT-N3", fields);
    const std::vector<std::string> selected = {"comment"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].fieldValues.count("comment") == 1);
}

TEST_CASE("WS2 edge — null duration-seconds field formats to empty (not '0h')") {
    nlohmann::json fields;
    fields["timespent"] = nullptr;

    const nlohmann::json issue = MakeIssue("SMAT-N4", fields);
    const std::vector<std::string> selected = {"timespent"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "timespent").empty());
}

TEST_CASE("#943 — keyless AND idless issue is rejected as structurally unmappable") {
    // FIXED (#943): an issue with neither "key" nor "id" has no stable identity and
    // cannot be reconciled downstream — the mapper now rejects it (returns false,
    // appends nothing) instead of silently producing an empty-id ticket.
    nlohmann::json issue;
    issue["fields"] = {{"summary", "No key"}};

    const std::vector<std::string> selected = {"summary"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    CHECK_FALSE(ok);
    CHECK(results.empty());
}

TEST_CASE("#943 — keyless issue with a numeric id falls back to id for the row identity") {
    // An issue missing "key" but carrying "id" is still mappable: the id becomes the
    // ticket identity rather than dropping the row.
    nlohmann::json issue;
    issue["id"] = "10042";
    issue["fields"] = {{"summary", "Has id, no key"}};

    const std::vector<std::string> selected = {"summary"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].id == "10042");
    CHECK(GetField(results[0], "summary") == "Has id, no key");
}

TEST_CASE("#943 — explicit-null changelog with history selected degrades the column, keeps the row") {
    // FIXED (#943): an explicit-null `changelog` while history is selected no longer
    // drops the whole row. The history column degrades to empty and the row maps.
    nlohmann::json fields;
    fields["summary"] = "Null changelog";

    nlohmann::json issue = MakeIssue("SMAT-N5", fields);
    issue["changelog"] = nullptr;

    const std::vector<std::string> selected = {"summary", "history"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].id == "SMAT-N5");
    CHECK(GetField(results[0], "summary") == "Null changelog");
    // history column present but degraded to empty.
    CHECK(results[0].fieldValues.count("history") == 1);
    CHECK(GetField(results[0], "history").empty());
}

TEST_CASE("#943 — non-object (non-null) changelog with history selected also degrades, keeps the row") {
    // A changelog that exists but is the wrong type (e.g. a string) must not throw
    // through .value() either — same degrade-not-drop contract.
    nlohmann::json fields;
    fields["summary"] = "Malformed changelog";

    nlohmann::json issue = MakeIssue("SMAT-N5b", fields);
    issue["changelog"] = "oops-not-an-object";

    const std::vector<std::string> selected = {"summary", "history"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].fieldValues.count("history") == 1);
    CHECK(GetField(results[0], "history").empty());
}

TEST_CASE("#943 — missing changelog with history selected maps an empty history column") {
    // No changelog key at all (the common case for a search without expand=changelog)
    // maps history to empty without dropping the row.
    nlohmann::json fields;
    fields["summary"] = "No changelog key";

    const nlohmann::json issue = MakeIssue("SMAT-N5c", fields);
    const std::vector<std::string> selected = {"summary", "history"};
    std::vector<CachedTicket> results;
    const bool ok = AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(ok);
    REQUIRE(results.size() == 1);
    CHECK(results[0].fieldValues.count("history") == 1);
    CHECK(GetField(results[0], "history").empty());
}

TEST_CASE("WS2 edge — array field of nulls collapses to empty string") {
    nlohmann::json fields;
    fields["labels"] = nlohmann::json::array({nullptr, nullptr});

    const nlohmann::json issue = MakeIssue("SMAT-N6", fields);
    const std::vector<std::string> selected = {"labels"};
    std::vector<CachedTicket> results;
    AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results);

    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "labels").empty());
}

// ---- #670: transition matching prioritises status id/name GLOBALLY ----

using smatchet::jira::FindJiraTransitionId;
using smatchet::jira::JiraTransitionMatch;

TEST_CASE("FindJiraTransitionId — exact to.name beats an earlier transition-name match (#670)") {
    // Transition #11 is *named* "Done" but leads to status "In Review"; transition
    // #21 actually leads to status "Done". A per-transition priority returned #11
    // (name match) → the issue moved to the WRONG status. Global priority must pick #21.
    const nlohmann::json transitions = nlohmann::json::array({
        {{"id", "11"}, {"name", "Done"}, {"to", {{"id", "10001"}, {"name", "In Review"}}}},
        {{"id", "21"}, {"name", "Resolve Issue"}, {"to", {{"id", "10002"}, {"name", "Done"}}}},
    });
    const JiraTransitionMatch m = FindJiraTransitionId(transitions, "", "Done");
    CHECK(m.id == "21");
    CHECK_FALSE(m.usedNameFallback);
}

TEST_CASE("FindJiraTransitionId — status id wins outright") {
    const nlohmann::json transitions = nlohmann::json::array({
        {{"id", "11"}, {"name", "Done"}, {"to", {{"id", "10001"}, {"name", "In Review"}}}},
        {{"id", "21"}, {"name", "Finish"}, {"to", {{"id", "10002"}, {"name", "Done"}}}},
    });
    const JiraTransitionMatch m = FindJiraTransitionId(transitions, "10002", "Done");
    CHECK(m.id == "21");
    CHECK_FALSE(m.usedNameFallback);
}

TEST_CASE("FindJiraTransitionId — transition-name fallback only when no status match exists") {
    // No transition's to.name is "Done"; the only "Done" signal is a transition NAME.
    const nlohmann::json transitions = nlohmann::json::array({
        {{"id", "11"}, {"name", "Start"}, {"to", {{"id", "10001"}, {"name", "In Progress"}}}},
        {{"id", "31"}, {"name", "Done"}, {"to", {{"id", "10009"}, {"name", "Closed"}}}},
    });
    const JiraTransitionMatch m = FindJiraTransitionId(transitions, "", "Done");
    CHECK(m.id == "31");
    CHECK(m.usedNameFallback);
    CHECK(m.toStatusName == "Closed");
}

TEST_CASE("FindJiraTransitionId — the status id beats an earlier transition to the same name") {
    const nlohmann::json transitions = nlohmann::json::array({
        {{"id", "11"}, {"name", "Start"}, {"to", {{"id", "10001"}, {"name", "In Progress"}}}},
        {{"id", "21"}, {"name", "Begin"}, {"to", {{"id", "10023"}, {"name", "In Progress"}}}},
    });
    const JiraTransitionMatch m = FindJiraTransitionId(transitions, "10023", "In Progress");
    CHECK(m.id == "21");
    CHECK_FALSE(m.usedStatusNameMatch);
}

TEST_CASE("FindJiraTransitionId — an id from another workflow still finds this issue's status of that name") {
    const nlohmann::json transitions = nlohmann::json::array({
        {{"id", "21"}, {"name", "Begin"}, {"to", {{"id", "10023"}, {"name", "in progress"}}}},
    });
    const JiraTransitionMatch m = FindJiraTransitionId(transitions, "3", "In Progress");
    CHECK(m.id == "21");
    CHECK_FALSE(m.usedNameFallback);
    CHECK(m.usedStatusNameMatch);
    CHECK(m.toStatusId == "10023");
}

TEST_CASE("FindJiraTransitionId — a target with an id never follows a transition that is only named like it") {
    const nlohmann::json transitions = nlohmann::json::array({
        {{"id", "31"}, {"name", "Done"}, {"to", {{"id", "10009"}, {"name", "Closed"}}}},
    });
    CHECK(FindJiraTransitionId(transitions, "10002", "Done").id.empty());
}

TEST_CASE("FindJiraTransitionId — no candidate returns empty, integer ids stringified") {
    const nlohmann::json none = nlohmann::json::array({
        {{"id", 41}, {"name", "Reopen"}, {"to", {{"id", 10005}, {"name", "Reopened"}}}},
    });
    CHECK(FindJiraTransitionId(none, "", "Done").id.empty());
    // Integer id forms are accepted and stringified.
    const JiraTransitionMatch m = FindJiraTransitionId(none, "10005", "");
    CHECK(m.id == "41");
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — parent mapped even when NOT a selected field "
          "(the production shape) [regression]") {
    // REGRESSION PIN: BuildFetchFieldListsFromView always puts "parent" on the wire, but almost no
    // view carries it as a column, so keying the mapping off selectedFields dropped it on every
    // sync. With no parent value cached, the story-group / hide-parents toggles and the
    // missing-parent fetch had nothing to key on and looked like a no-op in the running app.
    nlohmann::json parentObj;
    parentObj["key"] = "SMAT-1";
    parentObj["fields"]["summary"] = "Epic story";

    nlohmann::json fields;
    fields["summary"] = "Child task";
    fields["parent"] = parentObj;

    const nlohmann::json issue = MakeIssue("SMAT-41", fields);
    const std::vector<std::string> selected = {"summary", "status"}; // realistic: no "parent"
    std::vector<CachedTicket> results;
    REQUIRE(AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results));
    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "parent") == "SMAT-1 - Epic story");
}

TEST_CASE("AppendCachedTicketFromJiraSearchIssue — parent absent on the wire stays unmapped so the "
          "issuelinks fallback can fill it") {
    nlohmann::json link;
    link["type"]["inward"] = "is part of";
    link["inwardIssue"]["key"] = "SMAT-2";
    link["inwardIssue"]["fields"]["summary"] = "Linked story";

    nlohmann::json fields;
    fields["summary"] = "Linked child";
    fields["issuelinks"] = nlohmann::json::array({link});

    const nlohmann::json issue = MakeIssue("SMAT-42", fields);
    const std::vector<std::string> selected = {"summary"};
    std::vector<CachedTicket> results;
    REQUIRE(AppendCachedTicketFromJiraSearchIssue(issue, selected, NoCommentFetch(), results));
    REQUIRE(results.size() == 1);
    CHECK(GetField(results[0], "parent") == "SMAT-2 - Linked story");
}

TEST_CASE("ParseAvailableTransitionTargets — basic transitions extraction") {
    nlohmann::json transitions = nlohmann::json::array();
    nlohmann::json t1;
    t1["id"] = "11";
    t1["name"] = "Start Progress";
    t1["to"]["id"] = "3";
    t1["to"]["name"] = "In Progress";
    transitions.push_back(t1);

    nlohmann::json t2;
    t2["id"] = "21";
    t2["name"] = "Resolve";
    t2["to"]["id"] = "5";
    t2["to"]["name"] = "Done";
    transitions.push_back(t2);

    const auto result = ParseAvailableTransitionTargets(transitions);
    REQUIRE(result.size() == 2);
    CHECK(result[0].Id == "3");
    CHECK(result[0].Value == "In Progress");
    CHECK(result[1].Id == "5");
    CHECK(result[1].Value == "Done");
}

TEST_CASE("ParseAvailableTransitionTargets — marks targets of global and looped transitions") {
    nlohmann::json transitions = nlohmann::json::array();
    nlohmann::json plain;
    plain["id"] = "11";
    plain["to"]["id"] = "3";
    plain["to"]["name"] = "In Progress";
    transitions.push_back(plain);
    nlohmann::json global;
    global["id"] = "31";
    global["isGlobal"] = true;
    global["to"]["id"] = "5";
    global["to"]["name"] = "Done";
    transitions.push_back(global);
    nlohmann::json looped;
    looped["id"] = "41";
    looped["isLooped"] = true;
    looped["to"]["id"] = "1";
    looped["to"]["name"] = "To Do";
    transitions.push_back(looped);
    nlohmann::json plainThenGlobal = global; // the same target again, through a plain transition first
    plainThenGlobal["id"] = "51";
    plainThenGlobal["isGlobal"] = true;
    plainThenGlobal["to"]["id"] = "3";
    transitions.push_back(plainThenGlobal);

    const auto result = ParseAvailableTransitionTargets(transitions);
    REQUIRE(result.size() == 3);
    CHECK(result[0].Id == "3");
    CHECK(result[0].ReachableFromAnyStatus); // also reachable through the global transition "51"
    CHECK(result[1].Id == "5");
    CHECK(result[1].ReachableFromAnyStatus);
    CHECK(result[2].Id == "1");
    CHECK(result[2].ReachableFromAnyStatus);
}

TEST_CASE("ParseAvailableTransitionTargets — handles numeric status ids") {
    nlohmann::json transitions = nlohmann::json::array();
    nlohmann::json t1;
    t1["id"] = 11;
    t1["name"] = "Start Progress";
    t1["to"]["id"] = 3;
    t1["to"]["name"] = "In Progress";
    transitions.push_back(t1);

    const auto result = ParseAvailableTransitionTargets(transitions);
    REQUIRE(result.size() == 1);
    CHECK(result[0].Id == "3");
    CHECK(result[0].Value == "In Progress");
}

TEST_CASE("ParseAvailableTransitionTargets — returns empty for invalid input") {
    nlohmann::json nonArray = nlohmann::json::object();
    const auto result = ParseAvailableTransitionTargets(nonArray);
    CHECK(result.empty());
}

TEST_CASE("ParseAvailableTransitionTargets — skips transitions with missing to object") {
    nlohmann::json transitions = nlohmann::json::array();
    nlohmann::json t1;
    t1["id"] = "11";
    t1["name"] = "Start Progress";
    // no "to" field
    transitions.push_back(t1);

    nlohmann::json t2;
    t2["id"] = "21";
    t2["name"] = "Resolve";
    t2["to"]["id"] = "5";
    t2["to"]["name"] = "Done";
    transitions.push_back(t2);

    const auto result = ParseAvailableTransitionTargets(transitions);
    REQUIRE(result.size() == 1);
    CHECK(result[0].Id == "5");
    CHECK(result[0].Value == "Done");
}

// --- delta-sync Phase 2: updated is always fetched; the changelog is expanded only for `history` ---

TEST_CASE("BuildFetchFieldListsFromView always requests and maps updated, and never lists the fake changelog field") {
    const auto has = [](const std::vector<std::string>& v, const std::string& s) {
        for (const auto& x : v)
            if (x == s)
                return true;
        return false;
    };
    {
        ViewsStore empty; // no active view: the defaults path
        std::vector<std::string> fieldsList;
        std::vector<std::string> selectedFields;
        BuildFetchFieldListsFromView(empty, fieldsList, selectedFields);
        CHECK(has(fieldsList, "updated"));
        CHECK(has(selectedFields, "updated"));
        CHECK_FALSE(has(fieldsList, "changelog"));
    }
    {
        ViewsStore store; // a view that does not list updated as a column
        ViewDefinition view;
        view.Id = "v1";
        view.Fields = {"summary", "assignee"};
        store.Views.push_back(view);
        store.ActiveViewId = "v1";
        std::vector<std::string> fieldsList;
        std::vector<std::string> selectedFields;
        BuildFetchFieldListsFromView(store, fieldsList, selectedFields);
        CHECK(has(fieldsList, "updated"));
        CHECK(has(selectedFields, "updated"));
        int count = 0;
        for (const auto& f : fieldsList)
            if (f == "updated")
                ++count;
        CHECK(count == 1);
    }
}

TEST_CASE("NeedsChangelogExpand is true only when the history column is selected") {
    using smatchet::jira::NeedsChangelogExpand;
    CHECK_FALSE(NeedsChangelogExpand({"summary", "status", "updated"}));
    CHECK(NeedsChangelogExpand({"summary", "history"}));
    CHECK_FALSE(NeedsChangelogExpand({}));
}

TEST_CASE("BuildJiraSearchUrl and BuildJiraIssueUrl add expand=changelog only on request") {
    using smatchet::jira::BuildJiraIssueUrl;
    using smatchet::jira::BuildJiraSearchUrl;
    CHECK(BuildJiraSearchUrl("https://x.example", "project%3DA", 100, "summary,updated", false) ==
          "https://x.example/rest/api/3/search/jql?jql=project%3DA&maxResults=100&fields=summary,updated");
    CHECK(BuildJiraSearchUrl("https://x.example", "project%3DA", 40, "summary", true) ==
          "https://x.example/rest/api/3/search/jql?jql=project%3DA&maxResults=40&fields=summary&expand=changelog");
    CHECK(BuildJiraIssueUrl("https://x.example", "A-1", "summary", false) ==
          "https://x.example/rest/api/3/issue/A-1?fields=summary");
    CHECK(BuildJiraIssueUrl("https://x.example", "A-1", "summary", true) ==
          "https://x.example/rest/api/3/issue/A-1?fields=summary&expand=changelog");
}

TEST_CASE("BuildJiraSearchUrl and BuildJiraIssueUrl URL-encode each field id and keep the comma separators") {
    using smatchet::jira::BuildJiraIssueUrl;
    using smatchet::jira::BuildJiraSearchUrl;
    // A field id from the view config must not be able to start a new query parameter.
    CHECK(BuildJiraSearchUrl("https://x.example", "j", 10, "summary,evil&maxResults=9999,customfield_1", false) ==
          "https://x.example/rest/api/3/search/jql?jql=j&maxResults=10&fields=summary,evil%26maxResults%3D9999,"
          "customfield_1");
    CHECK(BuildJiraIssueUrl("https://x.example", "A-1", "a#b,c d", true) ==
          "https://x.example/rest/api/3/issue/A-1?fields=a%23b,c%20d&expand=changelog");
    CHECK(BuildJiraSearchUrl("https://x.example", "j", 10, "*none", false) ==
          "https://x.example/rest/api/3/search/jql?jql=j&maxResults=10&fields=%2Anone");
}

TEST_CASE("ParseJiraAttachments reads the upload reply and the issue attachment list") {
    using smatchet::jira::ParseJiraAttachments;
    std::vector<TrackerIssueAttachment> out;

    // Upload reply: an array of attachment objects.
    const auto upload = nlohmann::json::parse(
        R"([{"id":"10000","filename":"shot.png","size":2048,"created":"2026-01-02T03:04:05.678+0100"}])");
    REQUIRE(ParseJiraAttachments(upload, out));
    REQUIRE(out.size() == 1);
    CHECK(out[0].Id == "10000");
    CHECK(out[0].FileName == "shot.png");
    CHECK(out[0].SizeBytes == 2048);
    CHECK(out[0].CreatedAtSec == 1767319445); // 2026-01-02T02:04:05Z

    // Issue fetched with ?fields=attachment; a numeric id and an entry without a filename.
    const auto issue = nlohmann::json::parse(
        R"({"key":"P-1","fields":{"attachment":[{"id":7,"filename":"a.log","size":1,"created":"2026-01-01T00:00:00.000Z"},{"id":"8"}]}})");
    REQUIRE(ParseJiraAttachments(issue, out));
    REQUIRE(out.size() == 1);
    CHECK(out[0].Id == "7");
    CHECK(out[0].CreatedAtSec == 1767225600);

    // An issue with no attachment field has none; other shapes are rejected.
    REQUIRE(ParseJiraAttachments(nlohmann::json::parse(R"({"fields":{}})"), out));
    CHECK(out.empty());
    CHECK_FALSE(ParseJiraAttachments(nlohmann::json::parse(R"({"errorMessages":["x"]})"), out));
    CHECK_FALSE(ParseJiraAttachments(nlohmann::json("text"), out));
}

TEST_CASE("ParseJiraTimestampToUnixSec handles offsets and rejects junk") {
    using smatchet::jira::ParseJiraTimestampToUnixSec;
    CHECK(ParseJiraTimestampToUnixSec("1970-01-01T00:00:00.000+0000") == 0);
    CHECK(ParseJiraTimestampToUnixSec("1970-01-01T01:00:00+01:00") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2000-03-01T00:00:00Z") == 951868800);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00.000-0500") == 1767243600);
    CHECK(ParseJiraTimestampToUnixSec("") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-13-01T00:00:00Z") == 0);
    CHECK(ParseJiraTimestampToUnixSec("not a date at all!!") == 0);
}

TEST_CASE("ParseJiraTimestampToUnixSec rejects a malformed offset instead of reading it as UTC") {
    using smatchet::jira::ParseJiraTimestampToUnixSec;
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00") == 1767225600);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T02:00:00+02") == 1767225600);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00Z") == 1767225600);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+0000") == 1767225600);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+00:00") == 1767225600);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+oops") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+0") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+01:0") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+2400") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+0160") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00Zjunk") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00+0100x") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-01-01T00:00:00.5x") == 0);
}

TEST_CASE("ParseJiraTimestampToUnixSec rejects impossible calendar dates and keeps leap days") {
    using smatchet::jira::ParseJiraTimestampToUnixSec;
    CHECK(ParseJiraTimestampToUnixSec("2026-02-31T00:00:00Z") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-04-31T00:00:00Z") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2026-02-29T00:00:00Z") == 0);
    CHECK(ParseJiraTimestampToUnixSec("1900-02-29T00:00:00Z") == 0);
    CHECK(ParseJiraTimestampToUnixSec("2024-02-29T00:00:00Z") == 1709164800);
    CHECK(ParseJiraTimestampToUnixSec("2000-02-29T00:00:00Z") == 951782400);
    CHECK(ParseJiraTimestampToUnixSec("2026-12-31T23:59:59Z") == 1798761599);
}

TEST_CASE("ParseJiraAttachmentMeta: enabled, disabled, limit absent, malformed") {
    using smatchet::jira::JiraAttachmentMeta;
    using smatchet::jira::ParseJiraAttachmentMeta;
    JiraAttachmentMeta meta;
    REQUIRE(ParseJiraAttachmentMeta(nlohmann::json::parse(R"({"enabled":true,"uploadLimit":10485760})"), meta));
    CHECK(meta.Enabled);
    CHECK(meta.UploadLimitBytes == 10485760u);

    REQUIRE(ParseJiraAttachmentMeta(nlohmann::json::parse(R"({"enabled":false})"), meta));
    CHECK_FALSE(meta.Enabled);
    CHECK(meta.UploadLimitBytes == 0u);

    REQUIRE(ParseJiraAttachmentMeta(nlohmann::json::parse(R"({"enabled":true,"uploadLimit":-5})"), meta));
    CHECK(meta.UploadLimitBytes == 0u);

    CHECK_FALSE(ParseJiraAttachmentMeta(nlohmann::json::parse(R"({"enabled":"yes"})"), meta));
    CHECK(meta.Enabled); // left at the default
    CHECK_FALSE(ParseJiraAttachmentMeta(nlohmann::json::parse(R"([1,2])"), meta));
}
