// Which queries are named views, and what the answer to one says. The form is exact on purpose: a damaged one must
// never be read as an ordinary query, which would list a whole repository or project.

#include "NamedIssueView.h"

#include <doctest/doctest.h>

#include <string>
#include <utility>
#include <vector>

using namespace smatchet::named_view;

namespace {

const std::string kPlace = "github.com/acme/app";

std::string GitHubQuery(const std::string& keys, const std::string& place = kPlace) {
    return "key in (" + keys + ") AND place = \"" + place + "\"";
}

NamedViewKind GitHub(const std::string& query) { return ReadNamedView("GitHub", query).Kind; }
const std::string kLinearPlace = "linear.app/acme/eng";
NamedViewKind Linear(const std::string& query) { return ReadNamedView("Linear", query).Kind; }
NamedViewKind Plane(const std::string& query) { return ReadNamedView("Plane", query).Kind; }

CachedTicket Row(const std::string& id) {
    CachedTicket row;
    row.id = id;
    return row;
}

struct Published {
    std::vector<std::string> Ids;
    TrackerIssueFetchSummary Summary;
};

Published Publish(Result<NamedIssueRead, TrackerError> read) {
    Published out;
    PublishNamedIssues(
        {"o/r#2", "o/r#1", "o/r#3"}, std::move(read),
        [&out](std::vector<CachedTicket>&& rows) {
            for (const CachedTicket& row : rows) {
                out.Ids.push_back(row.id);
            }
        },
        out.Summary);
    CHECK_FALSE(out.Summary.FullSyncCompleted); // never: it would mark every other cached row as gone
    return out;
}

} // namespace

TEST_CASE("Named view: what is written is read back") {
    for (const char* tracker : {"GitHub", "github", " GITHUB "}) {
        const std::vector<std::string> keys = {"Acme/App#12", "Acme/App#7"};
        const NamedView view = ReadNamedView(tracker, BuildNamedQuery(tracker, keys, kPlace));
        CHECK(view.Kind == NamedViewKind::Named);
        CHECK(view.Keys == keys);
        CHECK(view.Place == kPlace);
    }
    const std::vector<std::string> keys = {"WEB-7", "OPS-2"};
    const std::string query = BuildNamedQuery("Plane", keys, "app.plane.so/acme");
    CHECK(query == R"({"key":["WEB-7","OPS-2"],"place":"app.plane.so/acme","project_id":"WEB"})");
    const NamedView view = ReadNamedView("Plane", query);
    CHECK(view.Kind == NamedViewKind::Named);
    CHECK(view.Keys == keys);
    CHECK(Plane(R"({"key":["WEB-7"],"place":"app.plane.so/acme"})") == NamedViewKind::Named);

    const NamedView linear = ReadNamedView("Linear", BuildNamedQuery("Linear", {"ENG-7", "ENG-12"}, kLinearPlace));
    CHECK(linear.Kind == NamedViewKind::Named);
    CHECK(linear.Keys == std::vector<std::string>{"ENG-7", "ENG-12"});

    CHECK(GitHub("  " + GitHubQuery("\"acme/app#7\"") + "\n") == NamedViewKind::Named);
    CHECK(BuildNamedQuery("GitHub", {}, kPlace).empty());
    CHECK(BuildNamedQuery("Jira", {"AB-1"}, "x").empty());
}

TEST_CASE("Named view: an ordinary query stays one") {
    for (const char* query :
         {"", "status = Open", "key in (\"acme/app#7\")", "key = \"acme/app#7\"", "summary ~ \"place = x\"",
          "summary ~ 'place = x' AND status = Open", "workplace = \"x\"", "place", "my place is.fine", "place-name = 1",
          "summary ~ \"replace me", "place inside", "labels = place AND status = Open", "label:place is:open",
          "label:area/place is:open", "place is:open", "labels in (\"place\",\"shop\")", "is:open \"right place\"",
          "label:key place is:open"}) {
        CAPTURE(query);
        CHECK(GitHub(query) == NamedViewKind::NotNamed);
    }
    for (const char* query : {"", "{}", R"({"key":"WEB-7"})", R"({"key":["WEB-7"],"project_id":"WEB"})", "not json",
                              "replace", "a place to work", R"({"project_id":"place"})", R"({"x":{"place":1}})"}) {
        CAPTURE(query);
        CHECK(Plane(query) == NamedViewKind::NotNamed);
    }
    // Trackers without named views keep their queries as they are.
    CHECK(ReadNamedView("Jira", GitHubQuery("\"acme/app#7\"")).Kind == NamedViewKind::NotNamed);
    CHECK(ReadNamedView("", GitHubQuery("\"acme/app#7\"")).Kind == NamedViewKind::NotNamed);
}

TEST_CASE("Named view: a changed GitHub query is refused, never an ordinary one") {
    const std::string one = "\"acme/app#7\"";
    const std::string good = GitHubQuery(one);
    REQUIRE(GitHub(good) == NamedViewKind::Named);
    std::string many = "\"acme/app#1\"";
    for (int number = 2; number <= 20; ++number) {
        many += ",\"acme/app#" + std::to_string(number) + "\"";
    }
    CHECK(GitHub(GitHubQuery(many)) == NamedViewKind::Named);
    CHECK(GitHub(GitHubQuery(many + ",\"acme/app#21\"")) == NamedViewKind::Malformed);

    for (const std::string& query : std::vector<std::string>{
             "place = \"" + kPlace + "\"",
             "place = \"" + kPlace + "\" AND key in (" + one + ")",
             good + " AND status = Open",
             "status = Open AND " + good,
             good + " ORDER BY updated",
             good + " OR status = Open",
             good + " AND place = \"" + kPlace + "\"",
             "key in (" + one + ") AND " + good,
             "key not in (" + one + ") AND place = \"" + kPlace + "\"",
             "key in (" + one + ") AND place != \"" + kPlace + "\"",
             "key in (" + one + ") AND place in (\"" + kPlace + "\")",
             "key in (" + one + ") AND PLACE = \"" + kPlace + "\"",
             "key in (" + one + ") AND place = " + kPlace,
             "key in (" + one + ") AND place = \"" + kPlace,
             "key in (\"acme/app#7) AND place = \"" + kPlace + "\"",
             "(" + good + ")",
             // What the translator skips must not hide the condition from the check.
             "key in (" + one + ") AND\xC2\xA0place = \"" + kPlace + "\"",
             "key in (" + one + ") AND place\xC2\xA0= \"" + kPlace + "\"",
             "key in (" + one + ") AND \xE2\x80\x8Bplace = \"" + kPlace + "\"",
             "key in (" + one + ") AND place\v= \"" + kPlace + "\"",
             "key in (" + one + ") AND place\x01= \"" + kPlace + "\"",
             "key in (" + one + ") AND place ;= \"" + kPlace + "\"",
             "key in (" + one + ") AND place : \"" + kPlace + "\"",
             "key in (" + one + ") AND place \"" + kPlace + "\"",
             "key in (x" + one + ") AND place = \"" + kPlace + "\"",
             "key in (\"acme/app#7) AND place = \"" + kPlace,
             "labels = won't-fix AND " + good,
             GitHubQuery(""),
             GitHubQuery("\"\""),
             GitHubQuery(one + ","),
             GitHubQuery(one + ", \"acme/app#8\""),
             GitHubQuery(one + "," + one),
             GitHubQuery(one + ",\"ACME/App#7\""),
             GitHubQuery("\"acme/app#07\""),
             GitHubQuery("\"acme/app#0\""),
             GitHubQuery("\"acme/app#12345678901\""),
             GitHubQuery("\"acme/app@1234567\""),
             GitHubQuery("\"other/app#7\""),
             GitHubQuery("\"acme/app2#7\""),
             GitHubQuery("\"cme/app#7\""),
             GitHubQuery("\"ENG-7\""),
             GitHubQuery(one, ""),
             GitHubQuery(one, "github.com/acme/other"),
         }) {
        CAPTURE(query);
        CHECK(GitHub(query) == NamedViewKind::Malformed);
        CHECK(ReadNamedView("GitHub", query).Keys.empty());
    }
}

TEST_CASE("Named view: Linear queries") {
    for (const char* query : {"", "status = Todo", "key = \"ENG-7\"", "key in (\"ENG-7\")", "summary ~ \"place = x\"",
                              "labels in (\"place\")", "status = \"In place\" AND team = ENG", "project = \"place\""}) {
        CAPTURE(query);
        CHECK(Linear(query) == NamedViewKind::NotNamed);
    }
    const std::string good = GitHubQuery("\"ENG-7\"", kLinearPlace);
    CHECK(Linear(good) == NamedViewKind::Named);
    for (const std::string& query : std::vector<std::string>{
             good + " AND status = Todo",
             "status = Todo AND " + good,
             "place = \"" + kLinearPlace + "\"",
             GitHubQuery("\"eng-7\"", kLinearPlace),
             GitHubQuery("\"ENG-07\"", kLinearPlace),
             GitHubQuery("\"OPS-7\"", kLinearPlace), // another team
             GitHubQuery("\"NG-7\"", kLinearPlace),
             GitHubQuery("\"ENG_X-7\"", "linear.app/acme/eng_x"), // no team key of Linear
             GitHubQuery("\"acme/app#7\"", kLinearPlace),
             GitHubQuery("\"99999999-aaaa-bbbb-cccc-000000000001\"", kLinearPlace),
             GitHubQuery("\"ENG-7\"", ""),
         }) {
        CAPTURE(query);
        CHECK(Linear(query) == NamedViewKind::Malformed);
    }
}

TEST_CASE("Named view: a changed Plane query is refused, never an ordinary one") {
    for (const char* query :
         {R"({"place":"app.plane.so/acme"})",
          R"({"key":"WEB-7","place":"app.plane.so/acme"})",
          R"({"key":[],"place":"app.plane.so/acme"})",
          R"({"key":["WEB-7"],"place":7})",
          R"({"key":["WEB-7"],"place":""})",
          R"({"key":["WEB-7",8],"place":"app.plane.so/acme"})",
          R"({"key":["WEB-7","web-7"],"place":"app.plane.so/acme"})",
          R"({"key":["web-7"],"place":"app.plane.so/acme"})",
          R"({"key":["WEB-07"],"place":"app.plane.so/acme"})",
          R"({"key":["WE B-7"],"place":"app.plane.so/acme"})",
          R"({"key":["WEB-7"],"place":"app.plane.so/acme","state":"Todo"})",
          R"({"key":["WEB-7"],"place":"app.plane.so/acme","project_id":3})",
          R"({"key":["WEB-7"],"place":"app.plane.so/acme","project_id":"OPS"})",
          R"({"key":["WEB-7"],"pl\u0061ce":"app.plane.so/acme","project_id":"WEB"})",
          R"({"key":["WEB-1"],"key":["WEB-9"],"place":"evil/x","place":"app.plane.so/acme"})",
          R"({ "key":["WEB-7"],"place":"app.plane.so/acme"})",
          R"({"key":["WEB-7"],"Place":"app.plane.so/acme","project_id":"WEB"})",
          R"({"key":["WEB-7"],"place ":"app.plane.so/acme","project_id":"WEB"})",
          "{\xE2\x80\x9Ckey\xE2\x80\x9D:[\"WEB-7\"],\xE2\x80\x9Cplace\xE2\x80\x9D:\"app.plane.so/acme\"}",
          R"({"key":["WEB-7"],"place":"app.plane.so/acme")"}) {
        CAPTURE(query);
        CHECK(Plane(query) == NamedViewKind::Malformed);
    }
    CHECK(Plane("{\"place\":" + std::string(100000, '[') + std::string(100000, ']') + "}") == NamedViewKind::Malformed);
}

TEST_CASE("Named view: no change of one character makes an ordinary query, as long as it has the word place") {
    // A text that lost the word cannot be told from a query someone wrote.
    const auto hasWord = [](const std::string& query) {
        const auto inWord = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                   c == '.' || c == '@';
        };
        const std::size_t at = query.find("place");
        return at != std::string::npos && (at == 0 || !inWord(query[at - 1])) &&
               (at + 5 == query.size() || !inWord(query[at + 5]));
    };
    const std::string inserted = " \"'\\()[]{},:=~!<>;.-_@#/x9\t\n\x01\x7F";
    const std::string plane = BuildNamedQuery("Plane", {"WEB-7", "OPS-2"}, "app.plane.so/acme");
    const std::string gitHub = GitHubQuery("\"acme/app#7\",\"acme/app#12\"");
    const std::string linear = BuildNamedQuery("Linear", {"ENG-7", "ENG-12"}, kLinearPlace);
    for (const std::string& query : {gitHub, linear, plane}) {
        const auto check = [&](const std::string& changed) {
            if (hasWord(changed) &&
                ReadNamedView(query == plane ? "Plane" : (query == linear ? "Linear" : "GitHub"), changed).Kind ==
                    NamedViewKind::NotNamed) {
                CAPTURE(changed);
                CHECK(false);
            }
        };
        for (std::size_t at = 0; at <= query.size(); ++at) {
            for (const char c : inserted) {
                check(query.substr(0, at) + c + query.substr(at));
                if (at < query.size()) {
                    check(query.substr(0, at) + c + query.substr(at + 1));
                }
            }
            if (at < query.size()) {
                check(query.substr(0, at) + query.substr(at + 1));
            }
        }
    }
}

TEST_CASE("Named view: only the place it was made for is served") {
    const NamedView view = ReadNamedView("GitHub", GitHubQuery("\"acme/app#7\""));
    CHECK(CheckNamedView(view, kPlace).IsOk());
    for (const char* place : {"", "github.com/acme/other", "git.acme.com/acme/app", "github.com/acme/app2"}) {
        CAPTURE(place);
        const TrackerError error = CheckNamedView(view, place);
        CHECK(error.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(error.RequestNotSent);
        CHECK(error.Detail.find("Preferences") != std::string::npos);
    }
    NamedView malformed;
    malformed.Kind = NamedViewKind::Malformed;
    CHECK(CheckNamedView(malformed, "").RequestNotSent);
    CHECK(CheckNamedView(NamedView(), "").IsOk());
}

TEST_CASE("Named view: the answer") {
    using ReadResult = Result<NamedIssueRead, TrackerError>;
    NamedIssueRead read;
    SUBCASE("every issue, in the order of the query") {
        read.Rows = {Row("O/r#1"), Row("o/r#3"), Row("o/r#2")};
        const Published out = Publish(ReadResult::Ok(read));
        CHECK(out.Ids == std::vector<std::string>({"o/r#2", "O/r#1", "o/r#3"}));
        CHECK(out.Summary.FetchedCount == 3);
        CHECK(out.Summary.UnansweredKeys.empty());
        CHECK(out.Summary.Warning.empty());
    }
    SUBCASE("an issue the tracker does not have") {
        read.Rows = {Row("o/r#1")};
        const Published out = Publish(ReadResult::Ok(read));
        CHECK(out.Summary.UnansweredKeys.empty());
        CHECK(out.Summary.Warning.empty()); // the count says it
    }
    SUBCASE("an issue without an answer") {
        read.Rows = {Row("o/r#1")};
        read.Unanswered = {"o/r#2"};
        const Published out = Publish(ReadResult::Ok(read));
        CHECK(out.Summary.UnansweredKeys == read.Unanswered);
        CHECK(out.Summary.Warning.find("1 of 3") != std::string::npos);
        CHECK(out.Summary.FetchError.empty());
    }
    SUBCASE("no issue at all proves nothing") {
        const Published out = Publish(ReadResult::Ok(read));
        CHECK_FALSE(out.Summary.Warning.empty());
        CHECK(out.Ids.empty());
    }
    SUBCASE("a failure keeps its kind") {
        const Published out = Publish(ReadResult::Err(TrackerErrorTransport("no network")));
        CHECK(out.Summary.Error.Kind == TrackerErrorKind::Transport);
        CHECK(out.Summary.FetchError == "no network");
        CHECK_FALSE(Publish(ReadResult::Err(TrackerErrorParse(""))).Summary.FetchError.empty());
    }
}
