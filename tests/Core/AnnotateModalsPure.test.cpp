// Gap-map Tier 5 `_detail` extraction for AnnotateAnalysisUi_Modals.cpp — the pure
// export/clipboard escaping, quick-comment template expansion, and P4-user -> Jira-account
// selection behind the annotate triage modals (audit finding #23's TU; the fix itself is in
// the shell's callback plumbing, this pins the formatting/matching logic around it).

#include "Ui/AnnotateAnalysisUi_Modals_detail.h"
#include "Ui/CommentTemplateListPure.h"

#include "ConfigManager.h"
#include "P4Annotate.h"
#include "Tracker/TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using namespace AnnotateUiPure;

namespace {

AnnotateRowView SampleRow() {
    AnnotateRowView v;
    v.Function = "Foo::Bar";
    v.Path = "//depot/src/foo.cpp";
    v.Line = 42;
    v.User = "jdoe";
    v.Changelist = "12345";
    v.Date = "2026-07-01";
    return v;
}

} // namespace

TEST_CASE("CsvEscape — quotes only when needed, doubles inner quotes") {
    CHECK(CsvEscape("plain") == "plain");
    CHECK(CsvEscape("a,b") == "\"a,b\"");
    CHECK(CsvEscape("say \"hi\"") == "\"say \"\"hi\"\"\"");
    CHECK(CsvEscape("line1\nline2") == "\"line1\nline2\"");
    CHECK(CsvEscape("") == "");
}

TEST_CASE("CsvEscape — a cell that starts like a formula exports as text (#2337)") {
    CHECK(CsvEscape("=cmd()") == "'=cmd()");
    CHECK(CsvEscape("@user") == "'@user");
    CHECK(CsvEscape("=a,b") == "\"'=a,b\""); // guarded, then quoted for the comma
    CHECK(CsvEscape("-5") == "-5");          // a plain number stays a number
}

TEST_CASE("NormalizeDateDisplay — ISO dashes to slashes, everything else verbatim") {
    CHECK(NormalizeDateDisplay("2026-07-01T10:00:00Z") == "2026/07/01");
    CHECK(NormalizeDateDisplay("2026/07/01") == "2026/07/01");
    CHECK(NormalizeDateDisplay("yesterday") == "yesterday");
    CHECK(NormalizeDateDisplay("") == "");
}

TEST_CASE("TSV rows — sanitized cells, 1-based display index, stable column order") {
    P4AnnotatedLine ln;
    ln.SourceLine = 7;
    ln.Changelist = "111";
    ln.User = "alice";
    ln.Date = "2026/07/01";
    ln.Code = "if (a\tb) {\n}";
    CHECK(BuildAnnotatedRowTsv(ln) == "7\t111\talice\t2026/07/01\tif (a b) { }");

    CHECK(BuildCallstackRowTsv(SampleRow(), 0) == "1\tFoo::Bar\t//depot/src/foo.cpp:42\tjdoe\t12345\t2026-07-01");
}

TEST_CASE("TSV rows — a cell that starts like a formula pastes as text (#2337)") {
    P4AnnotatedLine ln;
    ln.SourceLine = 3;
    ln.Changelist = "222";
    ln.User = "=cmd";
    ln.Date = "2026/07/02";
    ln.Code = "-- a Lua comment";
    CHECK(BuildAnnotatedRowTsv(ln) == "3\t222\t'=cmd\t2026/07/02\t'-- a Lua comment");

    AnnotateRowView row = SampleRow();
    row.Function = "@evil";
    row.User = "+1\tx";
    CHECK(BuildCallstackRowTsv(row, 4) == "5\t'@evil\t//depot/src/foo.cpp:42\t'+1 x\t12345\t2026-07-01");
}

TEST_CASE("quick-comment text comes from the clicked template, with its placeholders expanded") {
    const AnnotateRowView row = SampleRow();
    CommentTemplate custom;
    custom.Id = "need_repro";
    custom.Text = "Custom for {issueKey} ({key}) at {path}:{line} by {user} ({cl}) in {function}";
    CHECK(BuildQuickCommentText("PROJ-1", custom, row) ==
          "Custom for PROJ-1 (PROJ-1) at //depot/src/foo.cpp:42 by jdoe (12345) in Foo::Bar");

    // Two templates with one id: each gives its own text.
    CommentTemplate twin = custom;
    twin.Text = "Second for {key}";
    CHECK(BuildQuickCommentText("PROJ-1", twin, row) == "Second for PROJ-1");
}

TEST_CASE("NextNewTemplateId — a new template never repeats an id in the list") {
    using CommentTemplateListPure::NextNewTemplateId;
    std::vector<CommentTemplate> templates;
    const char* const expected[] = {"new_template", "new_template_2", "new_template_3"};
    for (const char* id : expected) {
        CommentTemplate t;
        t.Id = NextNewTemplateId(templates);
        CHECK(t.Id == id);
        templates.push_back(t);
    }
    // A gap left by a delete or a rename is filled, never collided with.
    templates.erase(templates.begin() + 1);
    CHECK(NextNewTemplateId(templates) == "new_template_2");
}

TEST_CASE("ReplaceStringPlaceholder — every occurrence, no recursion into replacements") {
    CHECK(ReplaceStringPlaceholder("{k} and {k}", "{k}", "x") == "x and x");
    // A replacement containing the placeholder must not loop forever.
    CHECK(ReplaceStringPlaceholder("{k}", "{k}", "{k}!") == "{k}!");
    CHECK(ReplaceStringPlaceholder("none", "{k}", "x") == "none");
}

TEST_CASE("PickJiraAccountForP4User — email local-part beats first-result fallback") {
    std::vector<TrackerUser> users;
    TrackerUser first;
    first.AccountId = "acc-first";
    first.DisplayName = "First Result";
    first.EmailAddress = "someone.else@example.com";
    users.push_back(first);
    TrackerUser exact;
    exact.AccountId = "acc-exact";
    exact.DisplayName = "J Doe";
    exact.EmailAddress = "JDoe@example.com";
    users.push_back(exact);

    std::string accountId;
    std::string err;
    {
        // Case-insensitive local-part match wins over the earlier row.
        REQUIRE(PickJiraAccountForP4User(users, "jdoe", accountId, err));
        CHECK(accountId == "acc-exact");
        CHECK(err.empty());
    }
    {
        // No local-part match: the first search result is the fallback.
        REQUIRE(PickJiraAccountForP4User(users, "zz", accountId, err));
        CHECK(accountId == "acc-first");
    }
    {
        REQUIRE_FALSE(PickJiraAccountForP4User({}, "jdoe", accountId, err));
        CHECK(accountId.empty());
        CHECK(err == "No tracker user match.");
    }
    {
        // A login equal to the Perforce user beats an earlier result that only begins with it.
        TrackerUser longer;
        longer.AccountId = "jdoe-bot";
        TrackerUser login;
        login.AccountId = "JDoe";
        REQUIRE(PickJiraAccountForP4User({longer, login}, "jdoe", accountId, err));
        CHECK(accountId == "JDoe");
    }
    {
        // Only a login is known of the one found, and it is another: the match was on a name anybody can choose.
        TrackerUser stranger;
        stranger.AccountId = "mallory";
        stranger.DisplayName = "mallory";
        REQUIRE_FALSE(PickJiraAccountForP4User({stranger}, "jdoe", accountId, err));
        CHECK(accountId.empty());
        CHECK(err == "No tracker user match.");
    }
    {
        // Likewise a plain UUID (Linear): the email is somebody else's, so only the chosen name matched.
        TrackerUser stranger;
        stranger.AccountId = "11111111-aaaa-bbbb-cccc-000000000001";
        stranger.DisplayName = "jdoe";
        stranger.EmailAddress = "mallory@example.com";
        REQUIRE_FALSE(PickJiraAccountForP4User({stranger}, "jdoe", accountId, err));
        CHECK(accountId.empty());
        stranger.EmailAddress = "jdoe@example.com";
        REQUIRE(PickJiraAccountForP4User({stranger}, "jdoe", accountId, err));
        CHECK(accountId == stranger.AccountId);
    }
    {
        // A user with an email that has no '@' matches on the whole address.
        std::vector<TrackerUser> bare;
        TrackerUser u;
        u.AccountId = "acc-bare";
        u.EmailAddress = "jdoe";
        bare.push_back(u);
        REQUIRE(PickJiraAccountForP4User(bare, "JDOE", accountId, err));
        CHECK(accountId == "acc-bare");
    }
}

TEST_CASE("GroupLookupErrorMessage — a failure is never silent, even with no detail (#2064)") {
    // The user-profile modal only renders an error when the string is non-empty, so passing a
    // backend Result's raw error through meant an empty-Detail failure drew an empty group list
    // and nothing else — indistinguishable from "this user is in no groups". An empty Detail is
    // a real backend outcome, pinned by CollaborationPreconditionPure.test.cpp.
    CHECK(GroupLookupErrorMessage("") == "Group lookup failed.");
    CHECK_FALSE(GroupLookupErrorMessage("").empty());

    // A real detail is passed through verbatim — the fallback must not mask a better message.
    CHECK(GroupLookupErrorMessage("403 Forbidden") == "403 Forbidden");
    // Whitespace is not emptiness: no guessing about what a backend considers blank.
    CHECK(GroupLookupErrorMessage(" ") == " ");
}

TEST_CASE("ClassifyUserLookupOutcome — an unreachable tracker is never read as \"Past Employee\"") {
    // A live answer is authoritative, whatever the saved roster says.
    CHECK(ClassifyUserLookupOutcome(true, true, false, false) == UserLookupOutcome::Found);
    CHECK(ClassifyUserLookupOutcome(true, false, false, true) == UserLookupOutcome::NotFound);
    // No answer: the saved roster decides, and without it the tracker's reachability does.
    CHECK(ClassifyUserLookupOutcome(false, false, true, true) == UserLookupOutcome::FoundInRoster);
    CHECK(ClassifyUserLookupOutcome(false, false, false, true) == UserLookupOutcome::FoundInRoster);
    CHECK(ClassifyUserLookupOutcome(false, false, true, false) == UserLookupOutcome::UnknownOffline);
    // A search that was refused (auth, bad request) or never ran (a local failure) is not an answer either:
    // unknown, with the error — never "Past Employee".
    CHECK(ClassifyUserLookupOutcome(false, false, false, false) == UserLookupOutcome::LookupFailed);
    CHECK(ClassifyUserLookupOutcome(false, true, false, false) == UserLookupOutcome::LookupFailed);
}

TEST_CASE("ClassifyFoundUsers — people found but none surely this one is neither a match nor \"Past Employee\"") {
    TrackerUser login;
    login.AccountId = login.DisplayName = "mallory";
    TrackerUser account;
    account.AccountId = "acc-1";
    account.DisplayName = "J Doe";
    CHECK(ClassifyFoundUsers({}, "jdoe") == UserLookupOutcome::NotFound);
    CHECK(ClassifyFoundUsers({login}, "jdoe") == UserLookupOutcome::Unsure);
    CHECK(ClassifyFoundUsers({login}, "mallory") == UserLookupOutcome::Found);
    CHECK(ClassifyFoundUsers({account}, "jdoe") == UserLookupOutcome::Found);
}

TEST_CASE("FindRosterUserForP4User — exact email local part, then display name; never a guess") {
    std::vector<TrackerUser> roster(3);
    roster[0].AccountId = "acc-ana";
    roster[0].DisplayName = "Ana Offline";
    roster[0].EmailAddress = "ana@example.test";
    roster[1].AccountId = "acc-bob";
    roster[1].DisplayName = "bsmith";
    roster[1].EmailAddress = "robert@example.test";
    roster[2].AccountId = "acc-jdoe";
    roster[2].DisplayName = "J Doe";
    roster[2].EmailAddress = "JDoe@example.test";

    const TrackerUser* byEmail = FindRosterUserForP4User(roster, "jdoe");
    REQUIRE(byEmail != nullptr);
    CHECK(byEmail->AccountId == "acc-jdoe");
    const TrackerUser* byName = FindRosterUserForP4User(roster, "BSmith");
    REQUIRE(byName != nullptr);
    CHECK(byName->AccountId == "acc-bob");
    // Unlike PickJiraAccountForP4User, no first-entry fallback: a whole roster's first user is a stranger.
    CHECK(FindRosterUserForP4User(roster, "nobody") == nullptr);
    CHECK(FindRosterUserForP4User(roster, "") == nullptr);
    CHECK(FindRosterUserForP4User({}, "jdoe") == nullptr);
}
