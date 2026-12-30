// The part of the link gesture for GitHub, Linear and Plane links (Ui/SmatchetLinkGestureTrackers.h, work item 04):
// which tracker a text opens, whether the settings still name its place, and what the messages say.

#include "../support/LinearTestAccounts.h"

#include "Ui/SmatchetLinkGestureTrackers.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using namespace smatchet::linkgesture;
using smatchet::tracker_links::Choice;

namespace {

const char* const kGitHub = "https://github.com/acme/app/issues/7 ";
const char* const kLinear = "https://linear.app/acme/issue/ENG-7 ";
const char* const kPlane = "https://app.plane.so/acme/browse/WEB-7 ";
const char* const kJira = "https://acme.atlassian.net/browse/A-1 ";
const char* const kUnknownJira = "https://other.atlassian.net/browse/A-1 ";

TrackerConfig JiraOnly() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "acme.atlassian.net";
    cfg.Email = "someone@example.invalid";
    cfg.ApiToken = "token";
    return cfg;
}

TrackerConfig AllSetUp() {
    TrackerConfig cfg = JiraOnly();
    cfg.GitHubPat = "pat";
    cfg.GitHubOwner = "acme";
    cfg.GitHubRepo = "app";
    cfg.LinearApiKey = "key";
    cfg.LinearTeamKey = "ENG";
    smatchet::linear_account::LinearAccount account = smatchet_tests::KnownLinearAccount("key", "org-1", "user-1");
    account.WorkspaceUrlName = "acme";
    cfg.LinearAccounts = {account};
    cfg.PlaneApiKey = "key";
    cfg.PlaneUrl = "https://api.plane.so";
    cfg.PlaneWorkspaceSlug = "acme";
    return cfg;
}

Session Read(const std::string& text, const TrackerConfig& cfg, const std::string& focused) {
    Session s;
    const bool opens = ReadGestureText(s, cfg, focused, text, false);
    CHECK(opens == !s.opened.BackendKey.empty());
    return s;
}

bool Has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

} // namespace

TEST_CASE("Link gesture: with no tracker but Jira set up, the text is read as before") {
    const std::string text = std::string(kPlane) + kGitHub + kJira;
    const Session s = Read(text, JiraOnly(), "Jira");
    CHECK(s.opened.BackendKey.empty());
    CHECK(s.claimedLinks == 0);
    const smatchet::jira_links::ParsedLinks before =
        smatchet::jira_links::ParseLinkText(text.data(), text.size(), false);
    CHECK(s.parsed.Links.size() == before.Links.size());
    CHECK(s.parsed.NotJira == before.NotJira);
    CHECK(LeftOutTrackerLines(s).empty());
}

TEST_CASE("Link gesture: which tracker a text opens") {
    const TrackerConfig cfg = AllSetUp();
    const std::string all = std::string(kLinear) + kJira + kGitHub + kPlane;
    const struct {
        std::string Text;
        const char* Focused;
        const char* Opens; // "": the Jira stages decide
    } kCases[] = {
        {all, "GitHub", "GitHub"},
        {all, "Linear", "Linear"},
        {all, "Plane", "Plane"},
        {all, "Jira", ""},
        {std::string(kLinear) + kJira, "Plane", "Linear"},
        {std::string(kJira) + kLinear, "Plane", ""},
        {std::string(kUnknownJira) + kLinear, "Jira", "Linear"}, // would ask, so it loses to one that opens
        {"A-1 " + std::string(kLinear), "Jira", "Linear"},       // a bare key does not compete
        {kUnknownJira, "GitHub", ""},
        {"https://github.com/acme/other/issues/7", "GitHub", ""},
        {"no link", "GitHub", ""},
    };
    for (const auto& c : kCases) {
        CAPTURE(c.Text);
        CAPTURE(c.Focused);
        CHECK(Read(c.Text, cfg, c.Focused).opened.BackendKey == c.Opens);
    }
    const Session s = Read(all, cfg, "GitHub");
    CHECK(s.opened.Keys == std::vector<std::string>{"acme/app#7"});
    CHECK(s.opened.Query == "key in (\"acme/app#7\") AND place = \"github.com/acme/app\"");
    CHECK(s.opened.Label == "github.com/acme/app");
}

TEST_CASE("Link gesture: a Plane link outside its place asks nothing about a Jira site") {
    const Session s = Read("https://app.plane.so/other/browse/WEB-7", AllSetUp(), "Jira");
    CHECK(s.parsed.Links.empty());
    CHECK(Has(LeftOutTrackerLines(s), "1 link(s) were not opened: they are for another server"));
    CHECK(OtherWebLinks(s) == 0);
}

TEST_CASE("Link gesture: the settings are compared again before the view opens") {
    const TrackerConfig cfg = AllSetUp();
    const OpenedView view = Read(kGitHub, cfg, "Jira").opened;
    CHECK(PlaceStillSet(view, cfg));
    TrackerConfig changed = cfg;
    changed.PlaneWorkspaceSlug = "another"; // another tracker's setting
    changed.GitHubOwner = "ACME";           // the same place
    CHECK(PlaceStillSet(view, changed));
    SUBCASE("another repository") { changed.GitHubRepo = "other"; }
    SUBCASE("another server") { changed.GitHubBaseUrl = "https://git.corp.example/api/v3"; }
    SUBCASE("another API address of the same pages") { changed.GitHubBaseUrl = "https://github.com"; }
    SUBCASE("no secret") { changed.GitHubPat.clear(); }
    SUBCASE("no repository") { changed.GitHubRepo.clear(); }
    CHECK_FALSE(PlaceStillSet(view, changed));
}

TEST_CASE("Link gesture: the message names every reason a link was left out, and never the link") {
    TrackerConfig cfg = AllSetUp();
    cfg.LinearAccounts.clear();
    const std::string text = std::string(kGitHub) + "https://github.com/secret-org/secret/issues/1 " + kLinear +
                             kPlane + kJira + "https://example.com/x https://github.com/acme/app/issues/8\xE2\x80\x9D";
    Session s = Read(text, cfg, "GitHub");
    s.viewReused = true;
    const ToastText toast = OpenedTrackerText(s);
    CHECK(toast.LeftOut);
    CHECK(Has(toast.Text, "Opened 1 issue link(s) on github.com/acme/app."));
    CHECK(Has(toast.Text, "Reused the saved view"));
    CHECK(Has(toast.Text, "2 link(s) of another tracker were not opened."));
    CHECK(Has(toast.Text, "1 link(s) were not opened: they are for another server"));
    CHECK(Has(toast.Text, "1 Linear link(s) were not opened: Smatchet does not know yet"));
    CHECK(Has(toast.Text, "1 link(s) could not be read"));
    CHECK(Has(toast.Text, "1 link(s) were not links of an issue."));
    CHECK_FALSE(Has(toast.Text, "secret"));
    CHECK_FALSE(Has(toast.Text, "example.com"));

    const ToastText whole = OpenedTrackerText(Read(kGitHub, cfg, "GitHub"));
    CHECK_FALSE(whole.LeftOut);
    CHECK(whole.Text == "Opened 1 issue link(s) on github.com/acme/app.");

    cfg.GitHubRepo.clear();
    CHECK(Has(LeftOutTrackerLines(Read(kGitHub, cfg, "Jira")), "set the owner and the repository"));
    cfg = AllSetUp();
    cfg.LinearTeamKey.clear();
    cfg.LinearTeamId = "99999999-aaaa-bbbb-cccc-000000000001";
    CHECK(Has(LeftOutTrackerLines(Read(kLinear, cfg, "Jira")), "set the team key"));
    cfg.GitHubRepo.clear(); // two settings are missing: each names its own links
    const std::string both = LeftOutTrackerLines(Read(std::string(kLinear) + kGitHub, cfg, "Jira"));
    CHECK(Has(both, "1 Linear link(s) were not opened: set the team key"));
    CHECK(Has(both, "1 GitHub link(s) were not opened: set the owner"));
}

TEST_CASE("Link gesture: when Jira opens, its own links are not counted as another tracker's") {
    const Session s = Read(std::string(kJira) + kGitHub + "https://example.com/x", AllSetUp(), "Jira");
    CHECK(s.trackers.Opens == Choice::Jira);
    CHECK(Has(LeftOutTrackerLines(s), "1 link(s) of another tracker"));
    CHECK(OtherWebLinks(s) == 1);
}

TEST_CASE("Link gesture: what the first answer to a view of named issues says") {
    FirstFetchWatch w;
    w.BackendKey = "Plane";
    w.Keys = {"WEB-1", "WEB-2", "WEB-3"};
    smatchet::sync::SyncSessionStats stats;
    stats.Completed = true;
    stats.BodiesFetched = 3;
    CHECK(FirstAnswerText(w, FirstFetch::Answered, stats).empty());
    stats.BodiesFetched = 2;
    CHECK(Has(FirstAnswerText(w, FirstFetch::Answered, stats), "Plane returned 2 of the 3 issues"));
    // The sync has its own message for each of these: no answer about the third issue, none at all, a refused view.
    stats.Completed = false;
    CHECK(FirstAnswerText(w, FirstFetch::Answered, stats).empty());
    stats.BodiesFetched = 0;
    CHECK(FirstAnswerText(w, FirstFetch::Answered, stats).empty());
    stats.Error = "This view belongs to another server.";
    CHECK(FirstAnswerText(w, FirstFetch::QueryRejected, stats).empty());
    CHECK(Has(FirstAnswerText(w, FirstFetch::AuthRejected, stats), "Plane did not accept the saved account"));
    CHECK(FirstAnswerText(w, FirstFetch::Transient, stats).empty());
    CHECK(FirstAnswerText(w, FirstFetch::OtherError, stats).empty());
}

TEST_CASE("Link gesture: the title of its messages") {
    CHECK(std::string(GestureToastTitle("Jira")) == "Jira links");
    CHECK(std::string(GestureToastTitle("GitHub")) == "Issue links");
    CHECK(std::string(GestureToastTitle("")) == "Issue links");
}
