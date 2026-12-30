// The reader of GitHub, Linear and Plane links (Tracker/TrackerLinkGesturePure.h). The text is untrusted: the tables
// here are the proof of what counts as a link, which links may be opened, and that nothing else of a link gets out.

#include "Tracker/JiraLinkGesturePure.h"
#include "Tracker/NamedIssueView.h"
#include "Tracker/TrackerLinkGesturePure.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace smatchet::tracker_links;
using smatchet::named_view::NamedViewKind;
using smatchet::named_view::ReadNamedView;

namespace {

Place GitHubPlace() {
    Place place;
    place.Kind = Tracker::GitHub;
    place.Id = "github.com/acme/app";
    place.ApiAddress = "https://api.github.com";
    place.Authority = "github.com";
    place.KeyPrefix = "Acme/App#";
    return place;
}

Place LinearPlace() {
    Place place;
    place.Kind = Tracker::Linear;
    place.Id = "linear.app/acme/eng";
    place.ApiAddress = "https://api.linear.app/graphql";
    place.Authority = "linear.app";
    return place;
}

Place PlanePlace(const std::string& authority = "app.plane.so", const std::string& prefix = "") {
    Place place;
    place.Kind = Tracker::Plane;
    place.Id = authority + prefix + "/acme";
    place.ApiAddress = "https://" + authority + prefix;
    place.Authority = authority;
    return place;
}

std::vector<Place> All() { return {GitHubPlace(), LinearPlace(), PlanePlace()}; }

std::vector<TrackerLink> Read(const std::string& text, const std::vector<Place>& places = All()) {
    return ReadTrackerLinks(text.data(), text.size(), false, places);
}

/// "GitHub Acme/App#7", "Linear outside", ... or "none" for the one link in `text`.
std::string One(const std::string& text, const std::vector<Place>& places = All()) {
    const std::vector<TrackerLink> links = Read(text, places);
    if (links.size() != 1) {
        return links.empty() ? "none" : "many";
    }
    const std::string name = TrackerName(links[0].Kind);
    switch (links[0].State) {
    case LinkState::InPlace:
        return name + " " + links[0].Key;
    case LinkState::Outside:
        return name + " outside" + links[0].Key;
    case LinkState::Gap:
        return name + " gap" + links[0].Key;
    case LinkState::Unreadable:
        return name + " unreadable" + links[0].Key;
    }
    return "?";
}

} // namespace

TEST_CASE("Tracker links: each address form, with and without a query, a fragment and a closing slash") {
    const struct {
        const char* Url;
        const char* Expected;
    } kForms[] = {
        {"https://github.com/acme/app/issues/7", "GitHub Acme/App#7"},
        {"https://github.com/acme/app/pull/12", "GitHub Acme/App#12"},
        {"https://GitHub.com/ACME/App/issues/7", "GitHub Acme/App#7"},
        {"https://linear.app/acme/issue/ENG-7", "Linear ENG-7"},
        {"https://linear.app/Acme/issue/eng-7", "Linear ENG-7"},
        {"https://linear.app/acme/issue/ENG-7/fix-the-login", "Linear ENG-7"},
        {"https://app.plane.so/acme/browse/WEB-7", "Plane WEB-7"},
        {"https://app.plane.so/Acme/browse/my_web-7", "Plane MY_WEB-7"},
    };
    for (const auto& form : kForms) {
        for (const char* tail : {"", "/", "?a=b", "#c-1", "/?a=/issues/8#c", "?next=https://evil.example/x"}) {
            CAPTURE(form.Url);
            CAPTURE(tail);
            CHECK(One(std::string(form.Url) + tail) == form.Expected);
            CHECK(One("see (" + std::string(form.Url) + tail + ").") == form.Expected);
        }
    }
}

TEST_CASE("Tracker links: what is no issue link of a tracker that is set up") {
    for (const char* url : {
             "http://github.com/acme/app/issues/7",                          // not https
             "https://github.com:443/acme/app/issues/7",                     // another port
             "https://github.com:8443/acme/app/issues/7",                    //
             "https://user@github.com/acme/app/issues/7",                    // login part
             "https://github.com@evil.example/acme/app/issues/7",            //
             "https://github.com./acme/app/issues/7",                        // trailing dot
             "https://github.com.evil.example/acme/app/issues/7",            // look-alike
             "https://www.github.com/acme/app/issues/7",                     //
             "https://api.github.com/repos/acme/app/issues/7",               //
             "https://g\xC4\xB1thub.com/acme/app/issues/7",                  // not ASCII
             "https://github.com\\acme/app/issues/7",                        // backslash
             "https://github.com/acme\\app/issues/7",                        //
             "https://github.com/acme/app%2fissues/7",                       // escape
             "https://github.com/acme/%61pp/issues/7",                       //
             "https://github.com/acme/../app/issues/7",                      // two readings
             "https://github.com/acme/./app/issues/7",                       //
             "https://github.com//acme/app/issues/7",                        //
             "https://github.com/acme/app/issues//7",                        //
             "https://github.com/acme/app/issues/7//",                       //
             "https://github.com/acme/app/issues/07",                        // another number
             "https://github.com/acme/app/issues/0",                         //
             "https://github.com/acme/app/issues/12345678901",               // 11 digits
             "https://github.com/acme/app/issues/7a",                        //
             "https://github.com/acme/app/issues/-7",                        //
             "https://github.com/acme/app/issues",                           // no issue
             "https://github.com/acme/app/pull/7/files",                     //
             "https://github.com/acme/app/commit/7",                         //
             "https://github.com/acme/issues/7",                             //
             "https://github.com",                                           //
             "https://linear.app/acme/issue/ENG-07",                         //
             "https://linear.app/acme/issue/ENG_X-7",                        // no team key of Linear
             "https://linear.app/acme/issue/ENG-7/a/b",                      //
             "https://linear.app/acme/issue/99999999-aaaa-bbbb-cccc-000001", // an id
             "https://linear.app/acme/project/ENG-7",                        //
             "https://linear.app/issue/ENG-7",                               //
             "https://eu.linear.app/acme/issue/ENG-7",                       //
             "https://app.plane.so/a%63me/browse/WEB-7",                     //
             "https://app.plane.so/browse/WEB-7",                            // no workspace
             "https://app.plane.so/x/acme/browse/WEB-7",                     // the cloud has no path
             "https://app.plane.so/acme/projects/1234/issues/5678",          // ids only
             "https://api.plane.so/acme/browse/WEB-7",                       //
             "https://plane.corp.example/acme/browse/WEB-7",                 // a server that is not set up
             "https://acme.atlassian.net/browse/ABC-1",                      //
         }) {
        CAPTURE(url);
        CHECK(One(url) == "none");
    }
    CHECK(One("https://linear.app/acme/issue/" + std::string(65, 'E') + "-7") == "none");
    CHECK(One("https://github.com/acme/app/issues/7?" + std::string(8192, 'a')) == "none");
    CHECK(One("xhttps://github.com/acme/app/issues/7") == "none"); // in the middle of a word
    CHECK(ReadTrackerLinks(nullptr, 10, false, All()).empty());
}

TEST_CASE("Tracker links: a link outside the place that is set up is found, never opened") {
    for (const char* url : {"https://github.com/acme/other/issues/7", "https://github.com/other/app/pull/7",
                            "https://github.com/acme/app-two/issues/7"}) {
        CAPTURE(url);
        CHECK(One(url) == "GitHub outside");
    }
    CHECK(One("https://linear.app/other/issue/ENG-7") == "Linear outside");
    CHECK(One("https://linear.app/acme/issue/OPS-7") == "Linear outside");
    CHECK(One("https://app.plane.so/other/browse/WEB-7") == "Plane outside");

    Place enterprise = GitHubPlace();
    enterprise.Id = "git.corp.example:8443/acme/app";
    enterprise.Authority = "git.corp.example:8443";
    CHECK(One("https://git.corp.example:8443/acme/app/issues/7", {enterprise}) == "GitHub Acme/App#7");
    CHECK(One("https://github.com/acme/app/issues/7", {enterprise}) == "GitHub outside"); // the public server
    CHECK(One("https://git.corp.example/acme/app/issues/7", {enterprise}) == "none");     // another port
    CHECK(One("https://app.plane.so/acme/browse/WEB-7", {PlanePlace("plane.corp.example")}) == "Plane outside");
}

TEST_CASE("Tracker links: a Plane server under a path") {
    const std::vector<Place> places = {PlanePlace("corp.example", "/plane")};
    CHECK(One("https://corp.example/plane/acme/browse/WEB-7", places) == "Plane WEB-7");
    CHECK(One("https://corp.example/plane/Acme/browse/WEB-7/", places) == "Plane WEB-7");
    CHECK(One("https://corp.example/Plane/acme/browse/WEB-7", places) == "Plane outside"); // a path has case
    CHECK(One("https://corp.example/planes/acme/browse/WEB-7", places) == "Plane outside");
    CHECK(One("https://corp.example/acme/browse/WEB-7", places) == "Plane outside");
    CHECK(One("https://corp.example/plane/x/acme/browse/WEB-7", places) == "Plane outside");
    CHECK(One("https://corp.example/plane/browse/WEB-7", places) == "Plane outside"); // "plane" as a workspace
}

TEST_CASE("Tracker links: a missing setting, and an address that is cut short") {
    Place repository = GitHubPlace();
    repository.Id.clear();
    repository.Gap = PlaceGap::Repository;
    Place workspace = LinearPlace();
    workspace.Id.clear();
    workspace.Gap = PlaceGap::LinearWorkspace;
    CHECK(One("https://github.com/acme/app/issues/7", {repository}) == "GitHub gap");
    CHECK(One("https://linear.app/acme/issue/ENG-7", {workspace}) == "Linear gap");
    Place noPages = PlanePlace(); // set up with http: no link can be in it
    noPages.Id.clear();
    noPages.Authority.clear();
    CHECK(One("https://app.plane.so/acme/browse/WEB-7", {noPages}) == "Plane outside");
    CHECK(One("https:///acme/browse/WEB-7", {noPages}) == "none");

    // A curly quote, and digits of another script, directly after the number.
    CHECK(One("https://github.com/acme/app/issues/7\xE2\x80\x9D") == "GitHub unreadable");
    CHECK(One("https://github.com/acme/app/issues/7\xD9\xA7") == "GitHub unreadable");
    CHECK(One("https://github.com/acme/app/issues/12...") == "GitHub unreadable");
    CHECK(One("https://github.com/acme/app/issues/12..") == "GitHub Acme/App#12");
    // More after the key: not a Jira site's link either.
    CHECK(One("https://app.plane.so/acme/browse/WEB-7/comments") == "Plane unreadable");
    CHECK(One("https://app.plane.so/other/browse/WEB-7/comments") == "Plane outside");
    CHECK(One("https://app.plane.so/a/acme/browse/WEB-7/comments") == "none");
    // A title a browser could read as another page. The link is counted, not dropped without a word.
    CHECK(One("https://linear.app/acme/issue/ENG-7/../") == "Linear unreadable");
    CHECK(One("https://linear.app/acme/issue/ENG-7/%2e%2e") == "Linear unreadable");
    CHECK(One("https://linear.app/acme/issue/ENG-7/caf%C3%A9") == "Linear unreadable");
    CHECK(One("https://linear.app/other/issue/ENG-7/caf%C3%A9") == "Linear outside");
    CHECK(One("https://linear.app/%61cme/issue/ENG-7") == "none");
    CHECK(One("https://github.com/acme/app/issues/7 \xE2\x80\x9D") == "GitHub Acme/App#7");

    const std::string text = "https://github.com/acme/app/issues/7";
    CHECK(ReadTrackerLinks(text.data(), text.size(), true, All()).empty()); // the number may go on after the cut
    const std::string more = text + "\n";
    CHECK(ReadTrackerLinks(more.data(), more.size(), true, All()).size() == 1);
}

TEST_CASE("Tracker links: the limits of a gesture") {
    std::string many;
    for (int i = 1; i <= 250; ++i) {
        many += "https://github.com/acme/app/issues/" + std::to_string(i) + "\n";
    }
    CHECK(Read(many).size() == 200);
    std::string far(64 * 1024, ' ');
    far += "https://github.com/acme/app/issues/7 and more";
    CHECK(Read(far).empty());
}

TEST_CASE("Tracker links: the Jira reader does not see a link that was found") {
    const std::string text = "a https://app.plane.so/acme/browse/WEB-7/, https://acme.atlassian.net/browse/A-1 "
                             "https://app.plane.so/other/browse/WEB-8 https://plane.corp.example/x/browse/WEB-9";
    const std::vector<TrackerLink> links = Read(text);
    CHECK(links.size() == 2);
    const std::string rest = WithoutTrackerLinks(text.data(), text.size(), links);
    CHECK(rest.size() == text.size());
    const smatchet::jira_links::ParsedLinks jira = smatchet::jira_links::ParseLinkText(rest.data(), rest.size(), false);
    REQUIRE(jira.Links.size() == 2);
    CHECK(jira.Links[0].Key == "A-1");
    CHECK(jira.Links[1].Key == "WEB-9"); // no tracker that is set up: read as before
    CHECK(jira.NotJira == 2);
    CHECK(WithoutTrackerLinks(text.data(), text.size(), {}) == text);
    CHECK(WithoutTrackerLinks(nullptr, 5, {}).empty());
}

TEST_CASE("Tracker links: on a server that is also a Jira site, only a link in the place is taken from Jira") {
    Place plane = PlanePlace("corp.example");
    plane.HostIsAlsoJira = true;
    CHECK(One("https://corp.example/acme/browse/WEB-7", {plane}) == "Plane WEB-7");
    CHECK(One("https://corp.example/jira/browse/WEB-7", {plane}) == "none");
    CHECK(One("https://corp.example/acme/browse/WEB-7/x", {plane}) == "none");
    CHECK(One("https://corp.example/browse/WEB-7/x", {plane}) == "none");
    CHECK(One("https://app.plane.so/acme/browse/WEB-7", {plane}) == "Plane outside"); // that one is no Jira site
}

TEST_CASE("Tracker links: one gesture opens one tracker") {
    const std::vector<TrackerLink> links =
        Read("https://linear.app/other/issue/ENG-1 https://linear.app/acme/issue/ENG-7 "
             "https://github.com/acme/app/issues/7");
    REQUIRE(links.size() == 3);
    CHECK(FirstInPlaceOffset(links) == links[1].Span.Begin);
    CHECK(FirstInPlaceOffset({}) == std::string::npos);
    // The focused tracker, when it opens something.
    CHECK(ChooseTracker(links, "GitHub", true, true) == Choice::GitHub);
    CHECK(ChooseTracker(links, "github", false, false) == Choice::GitHub);
    CHECK(ChooseTracker(links, "Jira", true, false) == Choice::Jira);
    // Else the first link that opens.
    CHECK(ChooseTracker(links, "Jira", false, false) == Choice::Linear);
    CHECK(ChooseTracker(links, "Plane", false, false) == Choice::Linear);
    CHECK(ChooseTracker(links, "Plane", true, true) == Choice::Jira);
    CHECK(ChooseTracker(links, "Plane", true, false) == Choice::Linear);
    // A link outside its place opens nothing.
    const std::vector<TrackerLink> outside = Read("https://github.com/acme/other/issues/7");
    CHECK(ChooseTracker(outside, "GitHub", false, false) == Choice::None);
    CHECK(ChooseTracker(outside, "GitHub", true, false) == Choice::Jira);
    CHECK(ChooseTracker({}, "GitHub", false, false) == Choice::None);
}

TEST_CASE("Tracker links: the plan names the issues once, and counts the rest") {
    std::vector<Place> places = All();
    places[2].Id.clear();
    places[2].Gap = PlaceGap::Repository;
    const std::string text = "https://github.com/acme/app/issues/12 https://github.com/acme/app/pull/7 "
                             "https://github.com/ACME/app/issues/12#c https://github.com/acme/other/issues/1 "
                             "https://linear.app/acme/issue/ENG-7 https://linear.app/acme/issue/ENG-7 "
                             "https://app.plane.so/acme/browse/WEB-7 https://github.com/acme/app/issues/8\xC2\xA0x";
    const std::vector<TrackerLink> links = Read(text, places);
    const TrackerPlan plan = PlanTrackerLinks(links, places, Choice::GitHub);
    CHECK(plan.Opens == Choice::GitHub);
    CHECK(plan.PlaceId == "github.com/acme/app");
    CHECK(plan.ApiAddress == "https://api.github.com");
    CHECK(plan.Keys == std::vector<std::string>{"Acme/App#12", "Acme/App#7"});
    CHECK(plan.Query == "key in (\"Acme/App#7\",\"Acme/App#12\") AND place = \"github.com/acme/app\"");
    CHECK(plan.Outside == 1);
    CHECK(plan.OtherTrackers == 2);
    REQUIRE(plan.Gaps.size() == 1);
    CHECK(plan.Gaps[0].Links == 1);
    CHECK(plan.Gaps[0].Gap == PlaceGap::Repository);
    CHECK(plan.Unreadable == 1);
    CHECK(plan.KeysOverCap == 0);

    const TrackerPlan jira = PlanTrackerLinks(links, places, Choice::Jira);
    CHECK(jira.Opens == Choice::Jira);
    CHECK(jira.Query.empty());
    CHECK(jira.Keys.empty());
    CHECK(jira.OtherTrackers == 6 - 1);
    // A tracker that has no link to open.
    CHECK(PlanTrackerLinks(links, places, Choice::Plane).Opens == Choice::None);
}

TEST_CASE("Tracker links: the query is the same for any order, and is one that a client reads") {
    const std::vector<std::string> urls = {
        "https://app.plane.so/acme/browse/WEB-12", "https://app.plane.so/acme/browse/API-3",
        "https://app.plane.so/acme/browse/WEB-7", "https://app.plane.so/acme/browse/WEB2-1"};
    std::vector<std::string> order = urls;
    std::sort(order.begin(), order.end());
    std::string query;
    do {
        std::string text;
        for (const std::string& url : order) {
            text += url + " ";
        }
        const TrackerPlan plan = PlanTrackerLinks(Read(text), All(), Choice::Plane);
        query = query.empty() ? plan.Query : query;
        CHECK(plan.Query == query);
    } while (std::next_permutation(order.begin(), order.end()));
    const smatchet::named_view::NamedView view = ReadNamedView("Plane", query);
    CHECK(view.Kind == NamedViewKind::Named);
    CHECK(view.Keys == std::vector<std::string>{"API-3", "WEB-7", "WEB-12", "WEB2-1"});

    std::string many;
    for (int i = 25; i >= 1; --i) {
        many += "https://linear.app/acme/issue/ENG-" + std::to_string(i) + " ";
    }
    many += many; // each issue linked twice
    const TrackerPlan capped = PlanTrackerLinks(Read(many), All(), Choice::Linear);
    CHECK(capped.Keys.size() == 20);
    CHECK(capped.Keys.front() == "ENG-25");
    CHECK(capped.KeysOverCap == 5);
    CHECK(ReadNamedView("Linear", capped.Query).Kind == NamedViewKind::Named);
}
