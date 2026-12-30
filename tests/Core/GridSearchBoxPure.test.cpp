#include <doctest/doctest.h>

#include "Ui/GridSearchBoxPure.h"

#include <string>
#include <vector>

using smatchet::gridsearch::GridSearchBackend;
using smatchet::gridsearch::GridSearchLine;
using smatchet::gridsearch::GridSearchLineKind;
using smatchet::gridsearch::GridSearchQueryProblem;
using smatchet::gridsearch::GridSearchValidationStale;
using smatchet::gridsearch::PickGridSearchLine;
using smatchet::gridsearch::QueryRejectWatch;
using smatchet::gridsearch::ResolveQueryRejectWatch;
using smatchet::sync::SyncSessionStats;
using TrackerParseExplain::MakeParseMessage;
using TrackerParseExplain::ParseMessage;
using TrackerParseExplain::ParseMessageId;

namespace {

ParseMessage Blocking() { return MakeParseMessage(ParseMessageId::QueryUnbalancedOpen, "", 7, 1); }
ParseMessage UnknownField() { return MakeParseMessage(ParseMessageId::QueryUnknownField, "sprintt", 0, 7); }
ParseMessage Dropped() { return MakeParseMessage(ParseMessageId::QueryClausesDropped, "OR is not supported", 0, 0); }
ParseMessage Rejected() {
    return MakeParseMessage(ParseMessageId::QueryRejectedByTracker, "Field 'sprintt' does not exist", 0, 0);
}

QueryRejectWatch ArmedWatch() {
    QueryRejectWatch w;
    w.Armed = true;
    w.BaselineRequestId = 4;
    w.ViewId = "view-1";
    w.Query = "status = Open";
    return w;
}

SyncSessionStats FinishedSession(std::uint64_t requestId) {
    SyncSessionStats s;
    s.Valid = true;
    s.RequestId = requestId;
    s.Mode = "full";
    s.ViewId = "view-1";
    s.Query = "status = Open";
    return s;
}

} // namespace

TEST_CASE("PickGridSearchLine: blocking error > tracker rejection > warning > hint") {
    const ParseMessage none;
    CHECK(PickGridSearchLine(none, none, false).Kind == GridSearchLineKind::None);
    CHECK_FALSE(PickGridSearchLine(none, none, false).Msg.IsError());

    const GridSearchLine blocking = PickGridSearchLine(Blocking(), Rejected(), true);
    CHECK(blocking.Kind == GridSearchLineKind::BlockingError);
    CHECK(blocking.Msg.Id == ParseMessageId::QueryUnbalancedOpen);

    const GridSearchLine rejection = PickGridSearchLine(UnknownField(), Rejected(), true);
    CHECK(rejection.Kind == GridSearchLineKind::TrackerRejection);
    CHECK(rejection.Msg.Id == ParseMessageId::QueryRejectedByTracker);
    CHECK(rejection.Msg.Arg == "Field 'sprintt' does not exist");

    // An unknown field is the tracker's call (the catalog may be stale): a warning, not a block.
    CHECK(PickGridSearchLine(UnknownField(), none, true).Kind == GridSearchLineKind::Warning);
    const GridSearchLine dropped = PickGridSearchLine(Dropped(), none, false);
    CHECK(dropped.Kind == GridSearchLineKind::Warning);
    CHECK(dropped.Msg.Id == ParseMessageId::QueryClausesDropped);

    const GridSearchLine hint = PickGridSearchLine(none, none, true);
    CHECK(hint.Kind == GridSearchLineKind::Hint);
    CHECK_FALSE(hint.Msg.IsError());
}

TEST_CASE("GridSearchQueryProblem: each backend's dialect, and what a subset tracker will ignore") {
    // A structural fault blocks on every backend.
    const ParseMessage open = GridSearchQueryProblem("(status = Open", GridSearchBackend::Jira, nullptr);
    CHECK(open.Id == ParseMessageId::QueryUnbalancedOpen);
    CHECK(JqlQueryValidate::IsBlockingQueryError(open));
    CHECK(GridSearchQueryProblem("(status = \"Open\"", GridSearchBackend::GitHub, nullptr).Id ==
          ParseMessageId::QueryUnbalancedOpen);
    CHECK(GridSearchQueryProblem("(status = \"Open\"", GridSearchBackend::Linear, nullptr).Id ==
          ParseMessageId::QueryUnbalancedOpen);

    // An OR on a GitHub pane is said before Enter, as a warning that does not block.
    const ParseMessage githubOr =
        GridSearchQueryProblem("status = \"Open\" OR status = \"Closed\"", GridSearchBackend::GitHub, nullptr);
    CHECK(githubOr.Id == ParseMessageId::QueryClausesDropped);
    CHECK_FALSE(githubOr.Arg.empty());
    CHECK_FALSE(JqlQueryValidate::IsBlockingQueryError(githubOr));
    CHECK_FALSE(GridSearchQueryProblem("status = \"Open\"", GridSearchBackend::GitHub, nullptr).IsError());

    // Linear: JQL structure, no Jira field names (team is Linear's), and its translator's own warning.
    CHECK_FALSE(GridSearchQueryProblem("team = \"Core\"", GridSearchBackend::Linear, nullptr).IsError());
    CHECK(GridSearchQueryProblem("status = \"Open\" OR status = \"Done\"", GridSearchBackend::Linear, nullptr).Id ==
          ParseMessageId::QueryClausesDropped);

    // Jira runs every clause: an OR is not a warning there. Plane is field:value structure only.
    CHECK_FALSE(GridSearchQueryProblem("status = Open OR status = Done", GridSearchBackend::Jira, nullptr).IsError());
    CHECK_FALSE(GridSearchQueryProblem("state:done", GridSearchBackend::Plane, nullptr).IsError());
}

TEST_CASE("GridSearchValidationStale: unchanged text is validated again when what it was checked against moves") {
    CHECK_FALSE(GridSearchValidationStale("status = Open", "status = Open", "Jira", "Jira", 3, 3));
    CHECK(GridSearchValidationStale("status = Ope", "status = Open", "Jira", "Jira", 3, 3));
    // The pane moved to another backend under the same text: another dialect reads it.
    CHECK(GridSearchValidationStale("status = Open", "status = Open", "GitHub", "Jira", 3, 3));
    // The catalog loaded or refreshed: an unknown field may now be known, or the other way round.
    CHECK(GridSearchValidationStale("status = Open", "status = Open", "Jira", "Jira", 4, 3));
}

TEST_CASE("ResolveQueryRejectWatch: a refusal of this view's query resolves the watch") {
    QueryRejectWatch w = ArmedWatch();
    SyncSessionStats s = FinishedSession(5);
    s.Error = "Field 'sprintt' does not exist";
    bool resolved = false;
    const ParseMessage msg = ResolveQueryRejectWatch(w, s, resolved);
    CHECK(resolved);
    CHECK_FALSE(w.Armed);
    CHECK(msg.Id == ParseMessageId::QueryRejectedByTracker);
    CHECK(msg.Arg == "Field 'sprintt' does not exist");
}

TEST_CASE("ResolveQueryRejectWatch: a refusal ends when a later session runs the same query (#3245)") {
    QueryRejectWatch w = ArmedWatch();
    bool resolved = false;
    SyncSessionStats s = FinishedSession(5);
    s.Error = "401 Unauthorized";
    CHECK(ResolveQueryRejectWatch(w, s, resolved).IsError());
    ResolveQueryRejectWatch(w, s, resolved); // the same session is not a new answer
    CHECK_FALSE(resolved);

    s = FinishedSession(6);
    s.Error = "timed out";
    s.ErrorTransient = true;
    ResolveQueryRejectWatch(w, s, resolved); // an outage leaves the message
    CHECK_FALSE(resolved);

    s = FinishedSession(7);
    s.Error = "403 Forbidden";
    CHECK(ResolveQueryRejectWatch(w, s, resolved).Arg == "403 Forbidden");
    CHECK(resolved);

    CHECK_FALSE(ResolveQueryRejectWatch(w, FinishedSession(8), resolved).IsError());
    CHECK(resolved); // it ran: the message goes
    ResolveQueryRejectWatch(w, FinishedSession(9), resolved);
    CHECK_FALSE(resolved); // nothing left to wait for
}

TEST_CASE("ResolveQueryRejectWatch: a clean session resolves with nothing to show") {
    QueryRejectWatch w = ArmedWatch();
    bool resolved = false;
    const ParseMessage msg = ResolveQueryRejectWatch(w, FinishedSession(5), resolved);
    CHECK(resolved);
    CHECK_FALSE(w.Armed);
    CHECK_FALSE(msg.IsError());
}

TEST_CASE("ResolveQueryRejectWatch: an outage is never the tracker's refusal") {
    SUBCASE("transient error") {
        QueryRejectWatch w = ArmedWatch();
        SyncSessionStats s = FinishedSession(5);
        s.Error = "Could not reach the tracker";
        s.ErrorTransient = true;
        bool resolved = false;
        CHECK_FALSE(ResolveQueryRejectWatch(w, s, resolved).IsError());
        CHECK(resolved);
        CHECK_FALSE(w.Armed);
    }
}

TEST_CASE("ResolveQueryRejectWatch: a cancelled session of the same query keeps waiting for the next one") {
    // Enter on the same query while its session is in flight cancels that session and parks a new one.
    QueryRejectWatch w = ArmedWatch();
    SyncSessionStats cancelled = FinishedSession(5);
    smatchet::sync::NoteSessionEndedWithoutResult(cancelled);
    REQUIRE(cancelled.Cancelled);
    bool resolved = true;
    CHECK_FALSE(ResolveQueryRejectWatch(w, cancelled, resolved).IsError());
    CHECK_FALSE(resolved);
    CHECK(w.Armed);

    SyncSessionStats refused = FinishedSession(6);
    refused.Error = "Field 'sprintt' does not exist";
    const ParseMessage msg = ResolveQueryRejectWatch(w, refused, resolved);
    CHECK(resolved);
    CHECK_FALSE(w.Armed);
    CHECK(msg.Id == ParseMessageId::QueryRejectedByTracker);
}

TEST_CASE("ResolveQueryRejectWatch: any other session leaves the watch armed") {
    bool resolved = true;
    SUBCASE("stale request id (the session before the apply)") {
        QueryRejectWatch w = ArmedWatch();
        SyncSessionStats s = FinishedSession(4);
        s.Error = "old error";
        CHECK_FALSE(ResolveQueryRejectWatch(w, s, resolved).IsError());
        CHECK_FALSE(resolved);
        CHECK(w.Armed);
    }
    SUBCASE("another view's session") {
        QueryRejectWatch w = ArmedWatch();
        SyncSessionStats s = FinishedSession(6);
        s.ViewId = "view-2";
        s.Error = "rejected";
        CHECK_FALSE(ResolveQueryRejectWatch(w, s, resolved).IsError());
        CHECK_FALSE(resolved);
        CHECK(w.Armed);
    }
    SUBCASE("another query's session (an older apply finishing late)") {
        QueryRejectWatch w = ArmedWatch();
        SyncSessionStats s = FinishedSession(6);
        s.Query = "status = Done";
        s.Error = "rejected";
        CHECK_FALSE(ResolveQueryRejectWatch(w, s, resolved).IsError());
        CHECK_FALSE(resolved);
        CHECK(w.Armed);
    }
    SUBCASE("no session recorded yet") {
        QueryRejectWatch w = ArmedWatch();
        CHECK_FALSE(ResolveQueryRejectWatch(w, SyncSessionStats(), resolved).IsError());
        CHECK_FALSE(resolved);
        CHECK(w.Armed);
    }
    SUBCASE("a watch that is not armed") {
        QueryRejectWatch w = ArmedWatch();
        w.Armed = false;
        SyncSessionStats s = FinishedSession(5);
        s.Error = "rejected";
        CHECK_FALSE(ResolveQueryRejectWatch(w, s, resolved).IsError());
        CHECK_FALSE(resolved);
    }
}

namespace {

std::vector<TrackerField> JiraFields() {
    std::vector<TrackerField> fields(4);
    fields[0].Id = "status";
    fields[0].Name = "Status";
    fields[1].Id = "assignee";
    fields[1].Name = "Assignee";
    fields[2].Id = "customfield_10020";
    fields[2].Name = "Sprint";
    fields[3].Id = "fixVersions";
    fields[3].Name = "Fix Version";
    return fields;
}

smatchet::gridsearch::GridSearchSuggestMode Mode(const char* text, GridSearchBackend b,
                                                 const std::vector<TrackerField>* fields, int cursor = -1) {
    const int caret = cursor < 0 ? static_cast<int>(std::string(text).size()) : cursor;
    return smatchet::gridsearch::SuggestModeFor(text, caret, b, fields);
}

} // namespace

TEST_CASE("SuggestModeFor: an empty box lists recent queries on every tracker") {
    using smatchet::gridsearch::GridSearchSuggestMode;
    const std::vector<TrackerField> fields = JiraFields();
    for (GridSearchBackend b :
         {GridSearchBackend::Jira, GridSearchBackend::Plane, GridSearchBackend::GitHub, GridSearchBackend::Linear}) {
        CHECK(Mode("", b, &fields) == GridSearchSuggestMode::Recents);
        CHECK(Mode("   ", b, nullptr) == GridSearchSuggestMode::Recents);
    }
    CHECK(smatchet::gridsearch::SuggestModeFor(nullptr, 0, GridSearchBackend::Jira, &fields) ==
          GridSearchSuggestMode::Recents);
}

TEST_CASE("SuggestModeFor: a Jira pane gets the engine only for text that reads as a query") {
    using smatchet::gridsearch::GridSearchSuggestMode;
    const std::vector<TrackerField> fields = JiraFields();
    const GridSearchBackend jira = GridSearchBackend::Jira;
    // A query.
    CHECK(Mode("status = Done", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("status in (", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("status in", jira, &fields) == GridSearchSuggestMode::Off); // the caret is still in the word
    // One word of two or more letters that starts a field name, by name or id, in any case.
    CHECK(Mode("sta", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("SPR", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("customfield_1", jira, &fields) == GridSearchSuggestMode::Off); // letters only
    CHECK(Mode("s", jira, &fields) == GridSearchSuggestMode::Off);
    // A field and a word operator before the caret.
    CHECK(Mode("assignee is ", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("status not in ", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("assignee is not ", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("assignee was ", jira, &fields) == GridSearchSuggestMode::Query);
    // The three-word "was not in" reads its field before it, and the list offers values after it.
    CHECK(Mode("status was not in ", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("status was not in (Do", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("was not in ", jira, &fields) == GridSearchSuggestMode::Off); // no field before it
    {
        // A field whose name ends in "was" keeps its list after "not in": the two-word reading is tried too.
        std::vector<TrackerField> withWas = fields;
        withWas.push_back(TrackerField());
        withWas.back().Id = "customfield_20001";
        withWas.back().Name = "Last was";
        CHECK(Mode("\"Last was\" not in (", jira, &withWas) == GridSearchSuggestMode::Query);
        CHECK(Mode("Last was not in ", jira, &withWas) == GridSearchSuggestMode::Query);
        CHECK(Mode("status was not in ", jira, &withWas) == GridSearchSuggestMode::Query);
        CHECK(Mode("Last was in (", jira, &withWas) == GridSearchSuggestMode::Query); // "in" after "Last was"
        CHECK(Mode("status was in ", jira, &withWas) == GridSearchSuggestMode::Query);
    }
    // A value being typed after them keeps the list.
    CHECK(Mode("status in (Do", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("assignee is jo", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("assignee is jo sm", jira, &fields) == GridSearchSuggestMode::Off); // a second word is a title
    // A field name with a space, quoted or not.
    CHECK(Mode("\"Fix Version\" in (", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("fix version in (1.", jira, &fields) == GridSearchSuggestMode::Query);
    CHECK(Mode("fixVersions in (", jira, &fields) == GridSearchSuggestMode::Query);
    // A title word: no list.
    CHECK(Mode("login", jira, &fields) == GridSearchSuggestMode::Off);
    CHECK(Mode("login page is ", jira, &fields) == GridSearchSuggestMode::Off); // "page" is no field
    CHECK(Mode("status page broken", jira, &fields) == GridSearchSuggestMode::Off);
    // The operator test reads the text before the caret only.
    CHECK(Mode("assignee is x y", jira, &fields, 12) == GridSearchSuggestMode::Query);
    CHECK(Mode("assignee is x y", jira, &fields) == GridSearchSuggestMode::Off);
    // No catalog yet: never the engine.
    CHECK(Mode("status = Done", jira, nullptr) == GridSearchSuggestMode::Off);
}

TEST_CASE("SuggestModeFor: a pane other than Jira gets no engine list") {
    using smatchet::gridsearch::GridSearchSuggestMode;
    const std::vector<TrackerField> fields = JiraFields();
    for (GridSearchBackend b : {GridSearchBackend::Plane, GridSearchBackend::GitHub, GridSearchBackend::Linear}) {
        CHECK(Mode("status = Done", b, &fields) == GridSearchSuggestMode::Off);
        CHECK(Mode("sta", b, &fields) == GridSearchSuggestMode::Off);
    }
}

TEST_CASE("ClearTakesBackQuery: only the query this box applied, while it is still the view's unsaved one") {
    using smatchet::gridsearch::ClearTakesBackQuery;
    smatchet::gridsearch::UnsavedViewQuery now;
    now.Unsaved = true;
    now.ViewId = "v1";
    now.Query = "status = Open";
    CHECK(ClearTakesBackQuery("status = Open", "v1", "v1", now));
    CHECK_FALSE(ClearTakesBackQuery("", "", "v1", now));                // the box applied nothing
    CHECK_FALSE(ClearTakesBackQuery("status = Done", "v1", "v1", now)); // a chip edit or another apply came after
    CHECK_FALSE(ClearTakesBackQuery("status = Open", "v1", "v2", now)); // the pane shows another view now
    now.ViewId = "v2";
    CHECK_FALSE(ClearTakesBackQuery("status = Open", "v1", "v1", now)); // the unsaved query is another view's
    now.ViewId = "v1";
    now.Unsaved = false;
    CHECK_FALSE(ClearTakesBackQuery("status = Open", "v1", "v1", now)); // saved since
}

TEST_CASE("GridSearchQueryProblem: a view of fixed issues is said to be damaged, and is silent when whole") {
    const struct {
        GridSearchBackend Backend;
        const char* Whole;
        const char* Damaged;
    } kCases[] = {
        {GridSearchBackend::GitHub, "key in (\"acme/app#7\") AND place = \"github.com/acme/app\"",
         "key in (\"acme/app#7\") AND place = \"github.com/acme/app\" AND status = \"Open\""},
        {GridSearchBackend::Linear, "key in (\"ENG-7\") AND place = \"linear.app/acme/eng\"",
         "key = \"ENG-7\" AND place = \"linear.app/acme/eng\""},
        {GridSearchBackend::Plane, "{\"key\":[\"WEB-7\"],\"place\":\"app.plane.so/acme\"}",
         "{\"key\":[],\"place\":\"app.plane.so/acme\"}"},
    };
    for (const auto& c : kCases) {
        CAPTURE(c.Whole);
        CHECK_FALSE(GridSearchQueryProblem(c.Whole, c.Backend, nullptr).IsError());
        const ParseMessage damaged = GridSearchQueryProblem(c.Damaged, c.Backend, nullptr);
        CHECK(damaged.Id == ParseMessageId::QueryFixedListDamaged);
        CHECK_FALSE(JqlQueryValidate::IsBlockingQueryError(damaged)); // the client refuses it before it sends anything
    }
}
