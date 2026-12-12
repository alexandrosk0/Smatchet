// LinkGestureSession.test.cpp — bucket-A coverage for the Jira link gesture's session data and text slot
// (Ui/LinkGestureSession.h, Ui/SmatchetLinkGesture.h; work item 02, design C3 and C4).
//
// ResolveFirstFetch decides which first answer of a link-opened pane counts and what it means; GridHasNoSelection
// gates Ctrl+V; BuildSiteTable turns the live configuration into the planner's site table without touching it; the
// slot keeps one text, cut to the parser's limit, and takes a drop only between frames when the last frame allowed it.

#include "Ui/LinkGestureSession.h"
#include "Ui/SmatchetLinkGesture.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::linkgesture::BareKeyWarning;
using smatchet::linkgesture::BuildSiteTable;
using smatchet::linkgesture::ChooseBareKeyWarning;
using smatchet::linkgesture::FirstFetch;
using smatchet::linkgesture::FirstFetchWatch;
using smatchet::linkgesture::GridHasNoSelection;
using smatchet::linkgesture::kProjectCueSeconds;
using smatchet::linkgesture::kProjectWaitSeconds;
using smatchet::linkgesture::ProjectCueDue;
using smatchet::linkgesture::ProjectWait;
using smatchet::linkgesture::ResolveFirstFetch;
using smatchet::linkgesture::Source;
using smatchet::linkgesture::StepProjectWait;
namespace ui = smatchet::ui;
namespace jira_links = smatchet::jira_links;

namespace {

FirstFetchWatch Watch() {
    FirstFetchWatch w;
    w.PaneId = "pane-2";
    w.ViewId = "links-1";
    w.Query = "key in (\"A-1\")";
    w.BaselineRequestId = 10;
    w.BaselineSet = true;
    return w;
}

smatchet::sync::SyncSessionStats Answer() {
    smatchet::sync::SyncSessionStats s;
    s.Valid = true;
    s.RequestId = 11;
    s.ViewId = "links-1";
    s.Query = "key in (\"A-1\")";
    return s;
}

smatchet::sync::SyncSessionStats Failed(TrackerErrorKind kind, bool transient) {
    smatchet::sync::SyncSessionStats s = Answer();
    s.Error = "failed";
    s.ErrorKind = kind;
    s.ErrorTransient = transient;
    return s;
}

JiraBackendInstance Site(const std::string& domain, const std::string& email, const std::string& token) {
    JiraBackendInstance inst;
    inst.Domain = domain;
    inst.Email = email;
    inst.ApiToken = token;
    return inst;
}

/// Empties the slot and restores the between-frames default so each case starts clean.
void ResetSlot() {
    std::string text;
    Source source = Source::Paste;
    bool truncated = false;
    ui::TakeLinkText(text, source, truncated);
    ui::SetLinkTextDropAcceptable(false);
}

} // namespace

TEST_CASE("ResolveFirstFetch - every guard leaves the watch pending") {
    const FirstFetchWatch w = Watch();
    CHECK(ResolveFirstFetch(w, Answer()) == FirstFetch::Answered);

    FirstFetchWatch noBaseline = w;
    noBaseline.BaselineSet = false;
    CHECK(ResolveFirstFetch(noBaseline, Answer()) == FirstFetch::Pending);

    smatchet::sync::SyncSessionStats s = Answer();
    s.Valid = false;
    CHECK(ResolveFirstFetch(w, s) == FirstFetch::Pending);

    s = Failed(TrackerErrorKind::Cancelled, false);
    s.Cancelled = true;
    CHECK(ResolveFirstFetch(w, s) == FirstFetch::Pending);

    s = Answer();
    s.RequestId = 10;
    CHECK(ResolveFirstFetch(w, s) == FirstFetch::Pending);
    s.RequestId = 9;
    CHECK(ResolveFirstFetch(w, s) == FirstFetch::Pending);

    s = Answer();
    s.ViewId = "other";
    CHECK(ResolveFirstFetch(w, s) == FirstFetch::Pending);

    s = Answer();
    s.Query = "key in (\"A-2\")";
    CHECK(ResolveFirstFetch(w, s) == FirstFetch::Pending);
}

TEST_CASE("ResolveFirstFetch - outcomes by error kind") {
    const FirstFetchWatch w = Watch();
    CHECK(ResolveFirstFetch(w, Answer()) == FirstFetch::Answered);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::Auth, false)) == FirstFetch::AuthRejected);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::Auth, true)) == FirstFetch::AuthRejected);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::InvalidRequest, false)) == FirstFetch::QueryRejected);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::Transport, true)) == FirstFetch::Transient);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::ServerError, true)) == FirstFetch::Transient);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::NotFound, false)) == FirstFetch::OtherError);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::Unknown, false)) == FirstFetch::OtherError);
    CHECK(ResolveFirstFetch(w, Failed(TrackerErrorKind::Parse, false)) == FirstFetch::OtherError);
}

TEST_CASE("GridHasNoSelection - each kind of selection counts") {
    SpreadsheetState gs;
    CHECK(GridHasNoSelection(gs));

    SpreadsheetState active;
    active.ActiveIssueId = "A-1";
    CHECK_FALSE(GridHasNoSelection(active));

    SpreadsheetState activeRow;
    activeRow.ActiveRow = 0;
    CHECK_FALSE(GridHasNoSelection(activeRow));

    SpreadsheetState range;
    range.RectSel.Active = true;
    CHECK_FALSE(GridHasNoSelection(range));

    SpreadsheetState rows;
    rows.RectSel.Rows.insert(3);
    CHECK_FALSE(GridHasNoSelection(rows));

    SpreadsheetState editing;
    editing.EditingId = "A-1";
    CHECK_FALSE(GridHasNoSelection(editing));
}

TEST_CASE("BuildSiteTable - no site") {
    TrackerConfig cfg;
    const jira_links::SiteTable t = BuildSiteTable(cfg);
    CHECK(t.Sites.empty());
    CHECK(t.ActiveIndex == -1);
    CHECK_FALSE(t.FirstSiteHasCredentials);
}

TEST_CASE("BuildSiteTable - live fields before hydration, config untouched") {
    TrackerConfig cfg;
    cfg.Domain = "https://Acme.Atlassian.net/jira";
    cfg.Email = "e";
    cfg.ApiToken = "t";
    const jira_links::SiteTable t = BuildSiteTable(cfg);
    REQUIRE(t.Sites.size() == 1);
    CHECK(t.Sites[0].Authority == "acme.atlassian.net");
    CHECK(t.Sites[0].HasOwnCredentials);
    CHECK(t.FirstSiteHasCredentials);
    CHECK(t.ActiveIndex == 0);
    CHECK(cfg.JiraBackends.empty());

    cfg.ApiToken.clear();
    const jira_links::SiteTable noToken = BuildSiteTable(cfg);
    CHECK_FALSE(noToken.Sites[0].HasOwnCredentials);
    CHECK_FALSE(noToken.FirstSiteHasCredentials);
}

TEST_CASE("BuildSiteTable - extras, own credentials and the active row") {
    TrackerConfig cfg;
    cfg.JiraBackends.push_back(Site("acme.atlassian.net", "e", "t"));
    cfg.JiraBackends.push_back(Site("other.atlassian.net", "", ""));
    cfg.JiraBackends.push_back(Site("jira.corp.example:8443", "e2", "t2"));
    cfg.JiraBackends.push_back(Site("half.atlassian.net", "e3", ""));

    jira_links::SiteTable t = BuildSiteTable(cfg);
    REQUIRE(t.Sites.size() == 4);
    CHECK(t.FirstSiteHasCredentials);
    CHECK(t.Sites[1].Authority == "other.atlassian.net");
    CHECK_FALSE(t.Sites[1].HasOwnCredentials);
    CHECK(t.Sites[2].Authority == "jira.corp.example:8443");
    CHECK(t.Sites[2].HasOwnCredentials);
    CHECK_FALSE(t.Sites[3].HasOwnCredentials);
    CHECK(t.ActiveIndex == 0);

    cfg.ActiveJiraDomain = "https://OTHER.atlassian.net";
    t = BuildSiteTable(cfg);
    CHECK(t.ActiveIndex == 1);

    cfg.ActiveJiraDomain = "jira.corp.example:8443";
    t = BuildSiteTable(cfg);
    CHECK(t.ActiveIndex == 2);

    cfg.ActiveJiraDomain = "unknown.atlassian.net";
    t = BuildSiteTable(cfg);
    CHECK(t.ActiveIndex == 0);
    CHECK(cfg.ActiveJiraDomain == "unknown.atlassian.net");
}

TEST_CASE("BuildSiteTable - first site without credentials, hostile domain") {
    TrackerConfig cfg;
    cfg.JiraBackends.push_back(Site("user@evil.example", "e", "t"));
    cfg.JiraBackends.push_back(Site("acme.atlassian.net", "", ""));
    const jira_links::SiteTable t = BuildSiteTable(cfg);
    REQUIRE(t.Sites.size() == 2);
    CHECK(t.Sites[0].Authority.empty());
    CHECK(t.Sites[1].Authority == "acme.atlassian.net");

    TrackerConfig noEmail;
    noEmail.JiraBackends.push_back(Site("acme.atlassian.net", "", "t"));
    CHECK_FALSE(BuildSiteTable(noEmail).FirstSiteHasCredentials);
}

TEST_CASE("LinkGesture slot - paste round trip and first one wins") {
    ResetSlot();
    CHECK_FALSE(ui::LinkTextPending());
    ui::PostLinkTextPaste("https://acme.atlassian.net/browse/A-1", false);
    CHECK(ui::LinkTextPending());
    ui::PostLinkTextPaste("https://acme.atlassian.net/browse/B-2", true);

    std::string text;
    Source source = Source::Drop;
    bool truncated = true;
    REQUIRE(ui::TakeLinkText(text, source, truncated));
    CHECK(text == "https://acme.atlassian.net/browse/A-1");
    CHECK(source == Source::Paste);
    CHECK_FALSE(truncated);
    CHECK_FALSE(ui::LinkTextPending());
    CHECK_FALSE(ui::TakeLinkText(text, source, truncated));
    CHECK(text == "https://acme.atlassian.net/browse/A-1");

    ui::PostLinkTextPaste("", false);
    CHECK_FALSE(ui::LinkTextPending());
    ui::PostLinkTextPaste("x", true);
    REQUIRE(ui::TakeLinkText(text, source, truncated));
    CHECK(truncated);
}

TEST_CASE("LinkGesture slot - text over the limit is cut and marked") {
    ResetSlot();
    ui::PostLinkTextPaste(std::string(jira_links::kMaxTextBytes + 5, 'a'), false);
    std::string text;
    Source source = Source::Drop;
    bool truncated = false;
    REQUIRE(ui::TakeLinkText(text, source, truncated));
    CHECK(text.size() == jira_links::kMaxTextBytes);
    CHECK(truncated);

    std::string multibyte(jira_links::kMaxTextBytes - 1, 'a');
    multibyte += "\xC3\xA9tail";
    ui::PostLinkTextPaste(multibyte, false);
    REQUIRE(ui::TakeLinkText(text, source, truncated));
    CHECK(text.size() == jira_links::kMaxTextBytes - 1);
    CHECK(truncated);

    ui::PostLinkTextPaste(std::string(jira_links::kMaxTextBytes, 'a'), false);
    REQUIRE(ui::TakeLinkText(text, source, truncated));
    CHECK(text.size() == jira_links::kMaxTextBytes);
    CHECK_FALSE(truncated);
}

TEST_CASE("LinkGesture slot - a drop is kept only between frames when the last frame allowed it") {
    ResetSlot();
    CHECK(ui::OsDropAcceptable());
    CHECK_FALSE(ui::LinkTextDropAcceptable());
    ui::PostLinkTextDrop("https://acme.atlassian.net/browse/A-1", false);
    CHECK_FALSE(ui::LinkTextPending());

    ui::SetLinkTextDropAcceptable(true);
    {
        ui::DrawScope outer;
        CHECK_FALSE(ui::OsDropAcceptable());
        {
            ui::DrawScope inner;
            CHECK_FALSE(ui::LinkTextDropAcceptable());
        }
        CHECK_FALSE(ui::OsDropAcceptable());
        ui::PostLinkTextDrop("https://acme.atlassian.net/browse/A-1", false);
        CHECK_FALSE(ui::LinkTextPending());
    }
    CHECK(ui::OsDropAcceptable());
    CHECK(ui::LinkTextDropAcceptable());

    ui::PostLinkTextDrop("https://acme.atlassian.net/browse/A-1", true);
    std::string text;
    Source source = Source::Paste;
    bool truncated = false;
    REQUIRE(ui::TakeLinkText(text, source, truncated));
    CHECK(source == Source::Drop);
    CHECK(truncated);

    ui::PostLinkTextPaste("first", false);
    ui::PostLinkTextDrop("second", false);
    REQUIRE(ui::TakeLinkText(text, source, truncated));
    CHECK(text == "first");
    CHECK(source == Source::Paste);
    ResetSlot();
}

// ---- the bare-key lookup stage (spec B6.6, B6.7; design C10.4) ------------------------------------------------

TEST_CASE("StepProjectWait - done wins, the deadline ends the wait, nothing else does") {
    const double start = 100.0;
    const double deadline = start + kProjectWaitSeconds;
    CHECK(StepProjectWait(false, start, deadline) == ProjectWait::Waiting);
    CHECK(StepProjectWait(false, deadline, deadline) == ProjectWait::Waiting); // the bound is exclusive
    CHECK(StepProjectWait(false, deadline + 0.001, deadline) == ProjectWait::TimedOut);
    CHECK(StepProjectWait(true, start, deadline) == ProjectWait::Ready);
    CHECK(StepProjectWait(true, deadline + 10.0, deadline) == ProjectWait::Ready); // its answer is whole
    CHECK(kProjectWaitSeconds == 5.0);
}

TEST_CASE("ProjectCueDue - once, after 0.3 s, only for a live list asked by a keys-only text") {
    const double start = 50.0;
    CHECK_FALSE(ProjectCueDue(true, true, false, start + kProjectCueSeconds - 0.01, start));
    CHECK(ProjectCueDue(true, true, false, start + kProjectCueSeconds + 0.001, start));
    CHECK(ProjectCueDue(true, true, false, start + 4.0, start));
    CHECK_FALSE(ProjectCueDue(true, true, true, start + 4.0, start));   // already shown
    CHECK_FALSE(ProjectCueDue(true, false, false, start + 4.0, start)); // no live list was asked
    CHECK_FALSE(ProjectCueDue(false, true, false, start + 4.0, start)); // a sentence never shows it
    CHECK(kProjectCueSeconds == 0.3);
}

TEST_CASE("ChooseBareKeyWarning - only a keys-only text where nothing was placed warns") {
    CHECK(ChooseBareKeyWarning(true, 0, 1, false) == BareKeyWarning::Unknown);
    CHECK(ChooseBareKeyWarning(true, 0, 3, true) == BareKeyWarning::Unchecked); // timed out, offline or a failed read
    CHECK(ChooseBareKeyWarning(false, 0, 2, false) == BareKeyWarning::None);    // prose that mentions UTF-8
    CHECK(ChooseBareKeyWarning(false, 0, 2, true) == BareKeyWarning::None);
    CHECK(ChooseBareKeyWarning(true, 1, 1, false) == BareKeyWarning::None); // some opened: the result toast says
    CHECK(ChooseBareKeyWarning(true, 0, 0, false) == BareKeyWarning::None);
}
