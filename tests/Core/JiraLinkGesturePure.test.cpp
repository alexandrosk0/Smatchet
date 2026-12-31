// JiraLinkGesturePure.test.cpp — bucket-A coverage for the pure half of the Jira link gesture
// (Tracker/JiraLinkGesturePure.h; docs/work/closed/02-jira-link-drop-paste-view.md).
//
// Dropped and pasted text is untrusted, so the tables here are the proof of the trust rules: which strings are
// a Jira link at all, which host may be offered the saved account, which site one gesture opens, and that every
// cap holds.

#include "DroppedTextPure.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Tracker/UrlTokenBreakPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::jira_links::BareKeyResolution;
using smatchet::jira_links::BuildKeyInJql;
using smatchet::jira_links::BuildViewName;
using smatchet::jira_links::ChooseSiteAuthority;
using smatchet::jira_links::ConfiguredSiteAuthority;
using smatchet::jira_links::GesturePlan;
using smatchet::jira_links::IsAtlassianCloudAuthority;
using smatchet::jira_links::JiraLink;
using smatchet::jira_links::kMaxBareKeys;
using smatchet::jira_links::kMaxJqlBytes;
using smatchet::jira_links::kMaxTextBytes;
using smatchet::jira_links::kMaxUrls;
using smatchet::jira_links::kMaxUrlTokenBytes;
using smatchet::jira_links::KnownSiteVerdict;
using smatchet::jira_links::ParsedLinks;
using smatchet::jira_links::ParseHttpsAuthority;
using smatchet::jira_links::ParseLinkText;
using smatchet::jira_links::PlanGesture;
using smatchet::jira_links::PreferencesReason;
using smatchet::jira_links::ProjectOfKey;
using smatchet::jira_links::ResolveBareKeys;
using smatchet::jira_links::SiteAction;
using smatchet::jira_links::SiteProjects;
using smatchet::jira_links::SiteRow;
using smatchet::jira_links::SiteTable;

namespace {

ParsedLinks Parse(const std::string& text) { return ParseLinkText(text.data(), text.size(), false); }

/// The authority of `url`, or "<rejected>".
std::string Authority(const std::string& url) {
    std::string out;
    return ParseHttpsAuthority(url, out) ? out : std::string("<rejected>");
}

SiteRow Row(const std::string& domain, bool ownCredentials) {
    SiteRow row;
    row.Authority = ConfiguredSiteAuthority(domain);
    row.HasOwnCredentials = ownCredentials;
    return row;
}

/// A table whose first site is `first` (with credentials) and is active.
SiteTable Sites(const std::string& first, const std::vector<SiteRow>& extras = {}) {
    SiteTable t;
    t.Sites.push_back(Row(first, true));
    t.Sites.insert(t.Sites.end(), extras.begin(), extras.end());
    t.ActiveIndex = 0;
    t.FirstSiteHasCredentials = true;
    return t;
}

GesturePlan Plan(const std::string& text, const SiteTable& sites) { return PlanGesture(Parse(text), sites); }

} // namespace

TEST_CASE("ParseHttpsAuthority: a plain host, lower-cased, with its port when it has one") {
    CHECK(Authority("https://acme.atlassian.net/browse/A-1") == "acme.atlassian.net");
    CHECK(Authority("HTTPS://ACME.Atlassian.NET/browse/A-1") == "acme.atlassian.net");
    CHECK(Authority("https://jira.corp.example:8443/browse/A-1") == "jira.corp.example:8443");
    CHECK(Authority("https://acme.atlassian.net") == "acme.atlassian.net");
    CHECK(Authority("https://acme.atlassian.net?x=1") == "acme.atlassian.net");
    CHECK(Authority("https://acme.atlassian.net#frag") == "acme.atlassian.net");
    CHECK(Authority("https://localhost/browse/A-1") == "localhost");
    CHECK(Authority("https://10.0.0.1/browse/A-1") == "10.0.0.1");
}

TEST_CASE("ParseHttpsAuthority: everything that could hide another host is rejected") {
    // user-info: the real host is the part after '@'
    CHECK(Authority("https://acme.atlassian.net@evil.example/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:443@evil.example/browse/A-1") == "<rejected>");
    CHECK(Authority("https://user:pass@acme.atlassian.net/browse/A-1") == "<rejected>");
    // a backslash, which some URL readers treat as '/'
    CHECK(Authority("https://acme.atlassian.net\\evil.example/browse/A-1") == "<rejected>");
    CHECK(Authority("https:\\\\acme.atlassian.net/browse/A-1") == "<rejected>");
    // percent-encoding inside the host
    CHECK(Authority("https://acme.atlassian.net%2eevil.example/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme%2Eatlassian.net/browse/A-1") == "<rejected>");
    // IPv6 literals and brackets
    CHECK(Authority("https://[::1]/browse/A-1") == "<rejected>");
    CHECK(Authority("https://[2001:db8::1]:8443/browse/A-1") == "<rejected>");
    // empty labels
    CHECK(Authority("https://acme.atlassian.net./browse/A-1") == "<rejected>");
    CHECK(Authority("https://.acme.atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme..atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("https:///browse/A-1") == "<rejected>");
    CHECK(Authority("https://") == "<rejected>");
    // label shape
    CHECK(Authority("https://-acme.atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme-.atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("https://" + std::string(64, 'a') + ".atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("https://ac_me.atlassian.net/browse/A-1") == "<rejected>");
    // ports
    CHECK(Authority("https://acme.atlassian.net:/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:0/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:00443/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:0443/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:65536/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:123456/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:80:80/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net:8a/browse/A-1") == "<rejected>");
    // bytes outside the alphabet
    CHECK(Authority("https://acme.atlassian.net evil.example/browse/A-1") == "<rejected>");
    CHECK(Authority(std::string("https://acme.atlassian.net\0evil.example/browse/A-1", 50)) == "<rejected>");
    CHECK(Authority("https://acm\xC3\xA9.atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("https://acme.atlassian.net\tevil/browse/A-1") == "<rejected>");
    // length
    CHECK(Authority("https://" + std::string(60, 'a') + "." + std::string(60, 'b') + "." + std::string(60, 'c') + "." +
                    std::string(60, 'd') + "." + std::string(60, 'e') + "/x") == "<rejected>");
    // not https
    CHECK(Authority("http://acme.atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("acme.atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("ftp://acme.atlassian.net/browse/A-1") == "<rejected>");
    CHECK(Authority("") == "<rejected>");
}

TEST_CASE("ParseHttpsAuthority: the authority ends at the first '/', '?' or '#'") {
    CHECK(Authority("https://evil.example#.atlassian.net/browse/A-1") == "evil.example");
    CHECK(Authority("https://evil.example/.atlassian.net/browse/A-1") == "evil.example");
    CHECK(Authority("https://evil.example?.atlassian.net/browse/A-1") == "evil.example");
    CHECK(Authority("https://acme.atlassian.net?x=@evil.example/") == "acme.atlassian.net");
}

TEST_CASE("IsAtlassianCloudAuthority: exactly one label before the literal suffix") {
    CHECK(IsAtlassianCloudAuthority("acme.atlassian.net"));
    CHECK(IsAtlassianCloudAuthority("acme-corp-2.atlassian.net"));
    CHECK(IsAtlassianCloudAuthority("a.atlassian.net"));
    CHECK(IsAtlassianCloudAuthority(std::string(63, 'a') + ".atlassian.net"));

    CHECK_FALSE(IsAtlassianCloudAuthority("atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority(".atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority("acme.atlassian.net.evil.example"));
    CHECK_FALSE(IsAtlassianCloudAuthority("a.b.atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority("evilatlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority("acme.atlassian.net:443"));
    CHECK_FALSE(IsAtlassianCloudAuthority("acme.atlassian.net."));
    CHECK_FALSE(IsAtlassianCloudAuthority("ACME.atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority("acme.ATLASSIAN.NET"));
    CHECK_FALSE(IsAtlassianCloudAuthority("xn--acm-dma.atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority("-acme.atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority("acme-.atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority(std::string(64, 'a') + ".atlassian.net"));
    CHECK_FALSE(IsAtlassianCloudAuthority("acme.atlassian.com"));
    CHECK_FALSE(IsAtlassianCloudAuthority("acme.jira.com"));
    CHECK_FALSE(IsAtlassianCloudAuthority("10.0.0.1"));
    CHECK_FALSE(IsAtlassianCloudAuthority(""));
}

TEST_CASE("ConfiguredSiteAuthority: a saved Domain reduced like a link's authority") {
    CHECK(ConfiguredSiteAuthority("acme.atlassian.net") == "acme.atlassian.net");
    CHECK(ConfiguredSiteAuthority("  https://Acme.Atlassian.net/jira/software  ") == "acme.atlassian.net");
    CHECK(ConfiguredSiteAuthority("http://jira.corp.example:8080/jira") == "jira.corp.example:8080");
    CHECK(ConfiguredSiteAuthority("acme.atlassian.net.") == "acme.atlassian.net");
    CHECK(ConfiguredSiteAuthority("jira.corp.example.:8443") == "jira.corp.example:8443");
    CHECK(ConfiguredSiteAuthority("") == "");
    CHECK(ConfiguredSiteAuthority("user@acme.atlassian.net") == "");
    CHECK(ConfiguredSiteAuthority("[::1]") == "");
}

TEST_CASE("ParseLinkText: the forms Jira puts an issue key in") {
    const ParsedLinks p = Parse("https://acme.atlassian.net/browse/ABC-12\n"
                                "https://acme.atlassian.net/issues/abc-13?filter=1\n"
                                "https://acme.atlassian.net/jira/software/projects/ABC/boards/3?selectedIssue=ABC-14\n"
                                "https://acme.atlassian.net/jira/servicedesk/projects/SD/queues/custom/1/SD-15\n"
                                "https://acme.atlassian.net/servicedesk/customer/portal/2/SD-16");
    REQUIRE(p.Links.size() == 5);
    CHECK(p.Links[0].Key == "ABC-12");
    CHECK(p.Links[1].Key == "ABC-13");
    CHECK(p.Links[2].Key == "ABC-14");
    CHECK(p.Links[3].Key == "SD-15");
    CHECK(p.Links[4].Key == "SD-16");
    for (const JiraLink& link : p.Links) {
        CHECK(link.Authority == "acme.atlassian.net");
    }
    CHECK(p.NotJira == 0);
    CHECK_FALSE(p.TextTruncated);
    CHECK_FALSE(p.UrlCapHit);
}

TEST_CASE("ParseLinkText: links inside prose, markdown, mail and chat markup") {
    const ParsedLinks p = Parse("Please look at https://acme.atlassian.net/browse/A-1, then "
                                "(https://acme.atlassian.net/browse/A-2) and "
                                "[the bug](https://acme.atlassian.net/browse/A-3). "
                                "<https://acme.atlassian.net/browse/A-4|A-4> "
                                "\"https://acme.atlassian.net/browse/A-5\" "
                                "see https://acme.atlassian.net/browse/A-6?focusedCommentId=10#comment-10!");
    REQUIRE(p.Links.size() == 6);
    for (std::size_t i = 0; i < p.Links.size(); ++i) {
        CHECK(p.Links[i].Key == "A-" + std::to_string(i + 1));
    }
    CHECK(p.NotJira == 0);
}

TEST_CASE("ParseLinkText: what is not a Jira link is counted, never read") {
    const ParsedLinks p = Parse("http://acme.atlassian.net/browse/A-1 "               // not https
                                "https://github.com/owner/repo/issues/12 "            // GitHub
                                "https://linear.app/team/issue/ENG-12/title "         // another tracker's route
                                "https://example.com/wiki/Release-2 "                 // a key-shaped page name
                                "https://acme.atlassian.net/wiki/spaces/X/pages/1 "   // no key
                                "https://acme.atlassian.net@evil.example/browse/A-2 " // user-info
                                "https://acme.atlassian.net./browse/A-3 "             // trailing dot
                                "https://evil.example#.atlassian.net/browse/A-4");    // the route is in the fragment
    CHECK(p.Links.empty());
    CHECK(p.NotJira == 8);
}

TEST_CASE("ParseLinkText: the key must sit on a Jira route, not merely beside one") {
    // another tracker's route with a Jira marker elsewhere in the URL
    CHECK(Parse("https://yt.example/issue/ABC-1?r=/browse/").Links.empty());
    CHECK(Parse("https://acme.atlassian.net/x/issue/A-1?next=/issues/").Links.empty());
    CHECK(Parse("https://acme.atlassian.net/browse/other/issue/A-1").Links.empty());
    // selectedIssue must be the parameter that holds the key
    CHECK(Parse("https://acme.atlassian.net/issue/A-1?selectedIssue=B-2").Links.size() == 1);
    CHECK(Parse("https://acme.atlassian.net/issue/A-1?selectedIssue=B-2").Links[0].Key == "B-2");
    CHECK(Parse("https://acme.atlassian.net/issue/A-1?xselectedIssue=A-1").Links.empty());
    // the real forms still pass, in either case
    CHECK(Parse("https://acme.atlassian.net/jira/browse/abc-7").Links.size() == 1);
    CHECK(Parse("https://acme.atlassian.net/jira/x?a=1&selectedIssue=abc-7&b=2").Links.size() == 1);
}

TEST_CASE("ParseLinkText: which addresses of other trackers read as Jira links (#3518)") {
    // The route decides, not the host: these carry a Jira route, so the text alone makes them Jira links.
    const struct {
        const char* Url;
        const char* Key;
    } kReadAsJira[] = {
        {"https://app.plane.so/acme/browse/WEB-7/", "WEB-7"},
        {"https://plane.corp.example:8443/plane/acme/browse/web-7", "WEB-7"},
        {"https://linear.app/acme/issue/ENG-7?selectedIssue=ENG-7", "ENG-7"},
        {"https://linear.app/acme/issue/ENG-7/servicedesk", "ENG-7"}, // the title of the issue
        {"https://git.corp.example/acme/app/issues/7?selectedIssue=ABC-7", "ABC-7"},
    };
    for (const auto& row : kReadAsJira) {
        CAPTURE(row.Url);
        const ParsedLinks p = Parse(row.Url);
        REQUIRE(p.Links.size() == 1);
        CHECK(p.Links[0].Key == row.Key);
        CHECK(p.NotJira == 0);
    }
    for (const char* url :
         {"https://github.com/acme/app/issues/7", "https://github.com/acme/app/pull/7",
          "https://github.com/acme/app/issues/7#issuecomment-1", "https://git.corp.example/acme/app/pull/7/files",
          "https://linear.app/acme/issue/ENG-7", "https://linear.app/acme/issue/ENG-7/fix-the-login",
          "https://linear.app/acme/issue/ENG-7#comment-1", "https://app.plane.so/acme/projects/1234/issues/5678"}) {
        CAPTURE(url);
        const ParsedLinks p = Parse(url);
        CHECK(p.Links.empty());
        CHECK(p.NotJira == 1);
    }
}

TEST_CASE("PlanGesture: a Plane link is an unknown Jira site, or changes which site is opened (#3518)") {
    const SiteTable sites = Sites("acme.atlassian.net", {Row("other.atlassian.net", false)});
    const GesturePlan alone = Plan("https://app.plane.so/acme/browse/WEB-7/", sites);
    CHECK(alone.Action == SiteAction::PreferencesOnly);
    CHECK(alone.Reason == PreferencesReason::NotCloud);
    CHECK(alone.Authority == "app.plane.so");
    const GesturePlan without = Plan("https://other.atlassian.net/browse/A-1", sites);
    CHECK(without.Action == SiteAction::SwitchToKnown);
    CHECK(without.Authority == "other.atlassian.net");
    // The first link decides when none is on the active site.
    const GesturePlan first =
        Plan("https://app.plane.so/acme/browse/WEB-7/ https://other.atlassian.net/browse/A-1", sites);
    CHECK(first.Authority == "app.plane.so");
    CHECK(first.OtherSiteLinks == 1);
}

TEST_CASE("ParseLinkText: text with no URL, and URL-like text that is not at a word start") {
    CHECK(Parse("").Links.empty());
    CHECK(Parse("ABC-12 and ABC-13, no links here").Links.empty());
    CHECK(Parse("ABC-12").NotJira == 0);
    CHECK(Parse("xhttps://acme.atlassian.net/browse/A-1").Links.empty());
    CHECK(ParseLinkText(nullptr, 100, false).Links.empty());
}

TEST_CASE("ParseLinkText: NUL, control and non-ASCII bytes end a URL") {
    const std::string nul("https://acme.atlassian.net/browse/A-1\0https://acme.atlassian.net/browse/A-2", 75);
    const ParsedLinks a = Parse(nul);
    REQUIRE(a.Links.size() == 2);
    CHECK(a.Links[1].Key == "A-2");

    const ParsedLinks b = Parse("https://acme.atlassian.net/browse/A-1\xE2\x80\x8B"
                                "https://acme.atlassian.net/browse/A-2\x7F");
    REQUIRE(b.Links.size() == 2);
    CHECK(b.Links[0].Key == "A-1");
}

TEST_CASE("ParseLinkText: key bounds") {
    const std::string longPrefix(65, 'A');
    const std::string okPrefix(64, 'A');
    CHECK(Parse("https://acme.atlassian.net/browse/" + okPrefix + "-1").Links.size() == 1);
    CHECK(Parse("https://acme.atlassian.net/browse/" + longPrefix + "-1").Links.empty());
    CHECK(Parse("https://acme.atlassian.net/browse/A-1234567890").Links.size() == 1);
    CHECK(Parse("https://acme.atlassian.net/browse/A-12345678901").Links.empty());
    // a quote or a JQL fragment cannot ride in a key
    CHECK(Parse("https://acme.atlassian.net/browse/A-1\")%20or%20project=X").Links.size() == 1);
    CHECK(Parse("https://acme.atlassian.net/browse/A-1\")%20or%20project=X").Links[0].Key == "A-1");
    CHECK(Parse("https://acme.atlassian.net/browse/A-1%22").Links.empty());
    CHECK(Parse("https://acme.atlassian.net/jira?selectedIssue=A-1%22").Links.empty());
}

TEST_CASE("ParseLinkText: the text cap drops the URL it cuts") {
    std::string text(kMaxTextBytes - 30, ' ');
    text += "https://acme.atlassian.net/browse/A-1"; // crosses the cap
    const ParsedLinks cut = Parse(text);
    CHECK(cut.TextTruncated);
    CHECK(cut.Links.empty());
    CHECK(cut.NotJira == 0); // a cut URL is not called "not a Jira link": TextTruncated reports the loss

    std::string fits = "https://acme.atlassian.net/browse/A-1 ";
    fits.resize(kMaxTextBytes + 100, 'x');
    const ParsedLinks kept = Parse(fits);
    CHECK(kept.TextTruncated);
    REQUIRE(kept.Links.size() == 1);

    // a sender that already cut the text: the last URL's end is unknown
    const std::string tail = "https://acme.atlassian.net/browse/A-1 https://acme.atlassian.net/browse/A-22";
    const ParsedLinks source = ParseLinkText(tail.data(), tail.size(), true);
    CHECK(source.TextTruncated);
    REQUIRE(source.Links.size() == 1);
    CHECK(source.Links[0].Key == "A-1");
    CHECK(source.NotJira == 0);

    // a sender that cut on an entry boundary ends the text with a newline: its last URL is whole
    const std::string closed = tail + "\n";
    const ParsedLinks boundary = ParseLinkText(closed.data(), closed.size(), true);
    CHECK(boundary.TextTruncated);
    REQUIRE(boundary.Links.size() == 2);
    CHECK(boundary.Links[1].Key == "A-22");
    CHECK(boundary.NotJira == 0);

    // exactly at the cap, nothing cut
    std::string exact(kMaxTextBytes - 37, ' ');
    exact += "https://acme.atlassian.net/browse/A-1";
    REQUIRE(exact.size() == kMaxTextBytes);
    const ParsedLinks whole = Parse(exact);
    CHECK_FALSE(whole.TextTruncated);
    CHECK(whole.Links.size() == 1);
}

TEST_CASE("ParseLinkText: at most kMaxUrls URLs are examined") {
    std::string text;
    for (std::size_t i = 0; i < kMaxUrls; ++i) {
        text += "http://x.example/" + std::to_string(i) + " ";
    }
    text += "https://acme.atlassian.net/browse/A-1"; // URL number kMaxUrls + 1
    const ParsedLinks over = Parse(text);
    CHECK(over.UrlCapHit);
    CHECK(over.Links.empty());
    CHECK(over.NotJira == kMaxUrls);

    std::string atCap;
    for (std::size_t i = 0; i + 1 < kMaxUrls; ++i) {
        atCap += "http://x.example/" + std::to_string(i) + " ";
    }
    atCap += "https://acme.atlassian.net/browse/A-1";
    const ParsedLinks ok = Parse(atCap);
    CHECK_FALSE(ok.UrlCapHit);
    CHECK(ok.Links.size() == 1);
}

TEST_CASE("ParseLinkText: a URL longer than kMaxUrlTokenBytes is not parsed") {
    const std::string head = "https://acme.atlassian.net/browse/A-1?x=";
    const std::string atCap = head + std::string(kMaxUrlTokenBytes - head.size(), 'y');
    CHECK(Parse(atCap).Links.size() == 1);
    const ParsedLinks over = Parse(atCap + "y");
    CHECK(over.Links.empty());
    CHECK(over.NotJira == 1);
}

TEST_CASE("PlanGesture: no Jira link is no gesture") {
    const GesturePlan plan = Plan("just text and http://acme.atlassian.net/browse/A-1", Sites("acme.atlassian.net"));
    CHECK(plan.Action == SiteAction::None);
    CHECK(plan.Keys.empty());
    CHECK(plan.Jql.empty());
    CHECK(plan.NotJira == 1);
}

TEST_CASE("PlanGesture: links on the active site open there; keys de-duplicated in first-seen order") {
    const GesturePlan plan = Plan("https://acme.atlassian.net/browse/B-2 https://acme.atlassian.net/browse/A-10 "
                                  "https://acme.atlassian.net/browse/b-2 https://acme.atlassian.net/browse/A-9",
                                  Sites("https://acme.atlassian.net/"));
    CHECK(plan.Action == SiteAction::OpenOnActive);
    CHECK(plan.Reason == PreferencesReason::None);
    CHECK(plan.Authority == "acme.atlassian.net");
    CHECK(plan.SiteIndex == 0);
    CHECK(plan.Keys == std::vector<std::string>{"B-2", "A-10", "A-9"});
    CHECK(plan.Jql == "key in (\"A-9\", \"A-10\", \"B-2\")");
    CHECK(plan.OtherSiteLinks == 0);
}

TEST_CASE("PlanGesture: the active site wins over the first link; the others are reported") {
    const SiteTable sites = Sites("acme.atlassian.net", {Row("other.atlassian.net", false)});
    const GesturePlan plan = Plan("https://other.atlassian.net/browse/O-1 https://acme.atlassian.net/browse/A-1 "
                                  "https://third.atlassian.net/browse/T-1 https://other.atlassian.net/browse/O-2",
                                  sites);
    CHECK(plan.Action == SiteAction::OpenOnActive);
    CHECK(plan.Authority == "acme.atlassian.net");
    CHECK(plan.Keys == std::vector<std::string>{"A-1"});
    CHECK(plan.OtherSiteLinks == 3);
    CHECK(plan.OtherSiteHosts == std::vector<std::string>{"other.atlassian.net", "third.atlassian.net"});
}

TEST_CASE("PlanGesture: with no link on the active site, the first link's site is chosen") {
    const SiteTable sites = Sites("acme.atlassian.net", {Row("other.atlassian.net", false)});
    const GesturePlan plan =
        Plan("https://other.atlassian.net/browse/O-1 https://third.atlassian.net/browse/T-1", sites);
    CHECK(plan.Action == SiteAction::SwitchToKnown);
    CHECK(plan.Authority == "other.atlassian.net");
    CHECK(plan.SiteIndex == 1);
    CHECK(plan.OtherSiteLinks == 1);
}

TEST_CASE("PlanGesture: at most kMaxReportedHosts other hosts are named") {
    const GesturePlan plan = Plan("https://acme.atlassian.net/browse/A-1 https://b.atlassian.net/browse/B-1 "
                                  "https://c.atlassian.net/browse/C-1 https://d.atlassian.net/browse/D-1 "
                                  "https://e.atlassian.net/browse/E-1 https://b.atlassian.net/browse/B-2",
                                  Sites("acme.atlassian.net"));
    CHECK(plan.OtherSiteLinks == 5);
    CHECK(plan.OtherSiteHosts.size() == 3);
}

TEST_CASE("PlanGesture: a configured site that is not active") {
    SUBCASE("a Cloud row that inherits the first site's account may be switched to") {
        const GesturePlan plan = Plan("https://other.atlassian.net/browse/O-1",
                                      Sites("acme.atlassian.net", {Row("other.atlassian.net", false)}));
        CHECK(plan.Action == SiteAction::SwitchToKnown);
    }
    SUBCASE("a self-hosted row with its own credentials may be switched to") {
        const GesturePlan plan =
            Plan("https://jira.corp.example/browse/O-1", Sites("acme.atlassian.net", {Row("jira.corp.example", true)}));
        CHECK(plan.Action == SiteAction::SwitchToKnown);
    }
    SUBCASE("a self-hosted row that would inherit the first site's account is never switched to") {
        const GesturePlan plan = Plan("https://jira.corp.example/browse/O-1",
                                      Sites("acme.atlassian.net", {Row("jira.corp.example", false)}));
        CHECK(plan.Action == SiteAction::PreferencesOnly);
        CHECK(plan.Reason == PreferencesReason::KnownWouldInherit);
        CHECK(plan.SiteIndex == 1);
    }
    SUBCASE("a port must match exactly") {
        const SiteTable sites = Sites("acme.atlassian.net", {Row("jira.corp.example:8443", true)});
        CHECK(Plan("https://jira.corp.example:8443/browse/O-1", sites).Action == SiteAction::SwitchToKnown);
        const GesturePlan other = Plan("https://jira.corp.example/browse/O-1", sites);
        CHECK(other.Action == SiteAction::PreferencesOnly);
        CHECK(other.Reason == PreferencesReason::AmbiguousSite);
        CHECK(other.SiteIndex == -1);
    }
    SUBCASE("a host configured twice with different ports is not followed") {
        const SiteTable sites =
            Sites("acme.atlassian.net", {Row("jira.corp.example:8443", true), Row("jira.corp.example:9443", true)});
        const GesturePlan plan = Plan("https://jira.corp.example:9443/browse/O-1", sites);
        CHECK(plan.Action == SiteAction::PreferencesOnly);
        CHECK(plan.Reason == PreferencesReason::AmbiguousSite);
    }
    SUBCASE("a link on the active site opens there even when its host is configured twice") {
        SiteTable sites = Sites("jira.corp.example:8443", {Row("jira.corp.example:9443", true)});
        CHECK(Plan("https://jira.corp.example:8443/browse/O-1", sites).Action == SiteAction::OpenOnActive);
    }
}

TEST_CASE("PlanGesture: a configured Cloud row never inherits the account of a first site that is not Atlassian's") {
    const SiteTable sites = Sites("jira.corp.example", {Row("acme.atlassian.net", false)});
    const GesturePlan inherits = Plan("https://acme.atlassian.net/browse/A-1", sites);
    CHECK(inherits.Action == SiteAction::PreferencesOnly);
    CHECK(inherits.Reason == PreferencesReason::FirstSiteNotCloud);
    CHECK(inherits.SiteIndex == 1);

    const SiteTable own = Sites("jira.corp.example", {Row("acme.atlassian.net", true)});
    CHECK(Plan("https://acme.atlassian.net/browse/A-1", own).Action == SiteAction::SwitchToKnown);
}

TEST_CASE("PlanGesture: the active row is the one opened, even when its authority repeats in the table") {
    SiteTable sites = Sites("acme.atlassian.net", {Row("acme.atlassian.net", false)});
    sites.ActiveIndex = 1;
    const GesturePlan plan = Plan("https://acme.atlassian.net/browse/A-1", sites);
    CHECK(plan.Action == SiteAction::OpenOnActive);
    CHECK(plan.SiteIndex == 1);
}

TEST_CASE("PlanGesture: an unknown site is offered the saved account only when both ends are Atlassian Cloud") {
    SUBCASE("unknown Cloud host, first site Cloud with credentials") {
        const GesturePlan plan = Plan("https://new-site.atlassian.net/browse/N-1", Sites("acme.atlassian.net"));
        CHECK(plan.Action == SiteAction::OfferAddSite);
        CHECK(plan.Reason == PreferencesReason::None);
        CHECK(plan.Authority == "new-site.atlassian.net");
        CHECK(plan.SiteIndex == -1);
        CHECK(plan.Jql == "key in (\"N-1\")");
    }
    SUBCASE("first site is self-hosted: its account is not Atlassian's to reuse") {
        const GesturePlan plan = Plan("https://new-site.atlassian.net/browse/N-1", Sites("jira.corp.example"));
        CHECK(plan.Action == SiteAction::PreferencesOnly);
        CHECK(plan.Reason == PreferencesReason::FirstSiteNotCloud);
    }
    SUBCASE("no first site, or one without credentials") {
        SiteTable none;
        CHECK(Plan("https://new-site.atlassian.net/browse/N-1", none).Reason == PreferencesReason::NoFirstSite);
        SiteTable incomplete = Sites("acme.atlassian.net");
        incomplete.FirstSiteHasCredentials = false;
        const GesturePlan plan = Plan("https://new-site.atlassian.net/browse/N-1", incomplete);
        CHECK(plan.Action == SiteAction::PreferencesOnly);
        CHECK(plan.Reason == PreferencesReason::NoFirstSite);
    }
    SUBCASE("hosts that are not Atlassian Cloud are never offered it") {
        const char* const hosts[] = {
            "https://acme.atlassian.net.evil.example/browse/N-1",
            "https://atlassian.net/browse/N-1",
            "https://a.b.atlassian.net/browse/N-1",
            "https://evilatlassian.net/browse/N-1",
            "https://new-site.atlassian.net:8443/browse/N-1",
            "https://xn--acm-dma.atlassian.net/browse/N-1",
            "https://10.0.0.1/browse/N-1",
            "https://jira.evil.example/browse/N-1",
            "https://localhost/browse/N-1",
        };
        for (const char* url : hosts) {
            CAPTURE(url);
            const GesturePlan plan = Plan(url, Sites("acme.atlassian.net"));
            CHECK(plan.Action == SiteAction::PreferencesOnly);
            CHECK(plan.Reason == PreferencesReason::NotCloud);
        }
    }
}

TEST_CASE("PlanGesture: keys that do not fit the 511-byte query are counted, and the query never exceeds it") {
    std::string text;
    for (int i = 1; i <= 80; ++i) {
        text += "https://acme.atlassian.net/browse/PROJECT-" + std::to_string(1000 + i) + "\n";
    }
    const GesturePlan plan = Plan(text, Sites("acme.atlassian.net"));
    CHECK(plan.Action == SiteAction::OpenOnActive);
    CHECK(plan.Jql.size() <= kMaxJqlBytes);
    CHECK(plan.Keys.size() + plan.KeysOverCap == 80);
    CHECK(plan.KeysOverCap > 0);
    CHECK(plan.Jql == BuildKeyInJql(plan.Keys));
    // one more key of the same length would not fit
    std::vector<std::string> oneMore = plan.Keys;
    oneMore.push_back("PROJECT-9999");
    CHECK(BuildKeyInJql(oneMore).size() > kMaxJqlBytes);
}

TEST_CASE("BuildKeyInJql: the list form, sorted by project then number, the same for any order") {
    CHECK(BuildKeyInJql({}).empty());
    CHECK(BuildKeyInJql({"A-1"}) == "key in (\"A-1\")");
    CHECK(BuildKeyInJql({"B-2", "A-10", "A-9", "AB-1"}) == "key in (\"A-9\", \"A-10\", \"AB-1\", \"B-2\")");
    CHECK(BuildKeyInJql({"A-9", "AB-1", "B-2", "A-10"}) == BuildKeyInJql({"B-2", "A-10", "A-9", "AB-1"}));
}

TEST_CASE("BuildViewName: the first two keys as they appeared, then how many more") {
    CHECK(BuildViewName({}, "Links: ") == "Links: ");
    CHECK(BuildViewName({"B-2"}, "Links: ") == "Links: B-2");
    CHECK(BuildViewName({"B-2", "A-1"}, "Links: ") == "Links: B-2, A-1");
    CHECK(BuildViewName({"B-2", "A-1", "C-3", "D-4"}, "Links: ") == "Links: B-2, A-1 +2");
}

TEST_CASE("PlanGesture: counters of the parse are carried to the plan") {
    std::string text = "https://acme.atlassian.net/browse/A-1 http://x.example/y ";
    text.resize(kMaxTextBytes + 10, ' ');
    const GesturePlan plan = Plan(text, Sites("acme.atlassian.net"));
    CHECK(plan.TextTruncated);
    CHECK(plan.NotJira == 1);
    CHECK_FALSE(plan.UrlCapHit);
}

// ---- bare issue keys (spec B6, design C10) --------------------------------------------------------------------

namespace {

/// The bare keys `text` yields, joined with a space ("" when none).
std::string Bare(const std::string& text) {
    std::string out;
    for (const std::string& key : Parse(text).BareKeys) {
        out += out.empty() ? key : " " + key;
    }
    return out;
}

SiteProjects Knows(const std::string& domain, const std::vector<std::string>& projects) {
    SiteProjects entry;
    entry.Authority = ConfiguredSiteAuthority(domain);
    entry.Projects = projects;
    return entry;
}

} // namespace

TEST_CASE("ParseLinkText: a bare key stands alone between the boundary bytes") {
    CHECK(Bare("BLOOP-109") == "BLOOP-109");
    CHECK(Bare("  BLOOP-109\n") == "BLOOP-109");
    CHECK(Bare("(BLOOP-109)") == "BLOOP-109");
    CHECK(Bare("[BLOOP-109] and {A-1}") == "BLOOP-109 A-1");
    CHECK(Bare("\"BLOOP-109\" 'A-1' <B-2>") == "BLOOP-109 A-1 B-2");
    CHECK(Bare("Fixes: BLOOP-109.") == "BLOOP-109");
    CHECK(Bare("see BLOOP-109, BLOOP-110; BLOOP-111!") == "BLOOP-109 BLOOP-110 BLOOP-111");
    CHECK(Bare("key:BLOOP-109") == "BLOOP-109");
    CHECK(Bare("A_B-7") == "A_B-7");
    CHECK(Bare("BLOOP-109 BLOOP-109") == "BLOOP-109 BLOOP-109"); // repeats are kept; the planner de-duplicates
}

TEST_CASE("ParseLinkText: what is not a bare key") {
    CHECK(Bare("").empty());
    CHECK(Bare("bloop-109").empty());  // upper case only
    CHECK(Bare("xBLOOP-109").empty()); // inside a word
    CHECK(Bare("BLOOP-109x").empty());
    CHECK(Bare("browse/BLOOP-109").empty()); // after a path separator
    CHECK(Bare("host.BLOOP-109").empty());
    CHECK(Bare("a=BLOOP-109").empty());
    CHECK(Bare("ABC-123-456").empty()); // a longer dashed token
    CHECK(Bare("ABC-123-").empty());
    CHECK(Bare("ABC-123.txt").empty()); // a '.' only ends a sentence
    CHECK(Bare("ABC-123.5").empty());
    CHECK(Bare("BLOOP-").empty());
    CHECK(Bare("-109").empty());
    CHECK(Bare("1BLOOP-109").empty());                     // the project starts with a letter
    CHECK(Bare("BLOOP-12345678901").empty());              // 11 digits
    CHECK(Bare("BLOOP-1234567890") == "BLOOP-1234567890"); // 10 digits
    CHECK(Bare(std::string(65, 'A') + "-1").empty());      // 65 bytes before the dash
    CHECK(Bare(std::string(64, 'A') + "-1") == std::string(64, 'A') + "-1");
    CHECK(Bare(std::string("BLOOP-109\0X", 11)) == "BLOOP-109"); // a NUL is a separator
    CHECK(Bare("BLOOP\xE2\x80\x93"
               "109")
              .empty()); // an en dash is not a hyphen
    CHECK(Bare("BLOOP -109").empty());
}

TEST_CASE("ParseLinkText: a bare key inside a URL token is read only as the link it is") {
    const ParsedLinks linked = Parse("see https://acme.atlassian.net/browse/BLOOP-109 now");
    CHECK(linked.BareKeys.empty());
    REQUIRE(linked.Links.size() == 1);
    CHECK(linked.Links[0].Key == "BLOOP-109");
    CHECK_FALSE(linked.Links[0].FromBareKey);
    CHECK(Parse("https://wiki.example/pages/ABC-12").BareKeys.empty());
    CHECK(Parse("(https://wiki.example/pages/ABC-12)").BareKeys.empty());
    CHECK(Bare("https://acme.atlassian.net/browse/A-1 B-2") == "B-2"); // after the URL's end
}

TEST_CASE("ParseLinkText: BareKeysOnly tells a list of keys from prose") {
    CHECK(Parse("BLOOP-109").BareKeysOnly);
    CHECK(Parse("BLOOP-109, BLOOP-110\nBLOOP-111").BareKeysOnly);
    CHECK(Parse("(BLOOP-109);").BareKeysOnly);
    CHECK(Parse("\"A-1\" 'B-2'.").BareKeysOnly);
    CHECK(Parse("UTF-8").BareKeysOnly); // keys only; whether it is a project is the lookup's business
    CHECK_FALSE(Parse("Fixed UTF-8 handling").BareKeysOnly);
    CHECK_FALSE(Parse("BLOOP-109 done").BareKeysOnly);
    CHECK_FALSE(Parse("BLOOP-109 https://acme.atlassian.net/browse/A-1").BareKeysOnly);
    CHECK_FALSE(Parse("BLOOP-109 https://example.com/x").BareKeysOnly);
    CHECK_FALSE(Parse("").BareKeysOnly);
    CHECK_FALSE(Parse("   ").BareKeysOnly);
    CHECK_FALSE(Parse("BLOOP-109 \xC3\xA9").BareKeysOnly); // non-ASCII is text
}

TEST_CASE("ParseLinkText: at most kMaxBareKeys bare keys are examined") {
    std::string text;
    for (std::size_t i = 1; i <= kMaxBareKeys + 5; ++i) {
        text += "A-" + std::to_string(i) + " ";
    }
    const ParsedLinks parsed = Parse(text);
    CHECK(parsed.BareKeys.size() == kMaxBareKeys);
    CHECK(parsed.BareKeyCapHit);
    CHECK(parsed.BareKeys.front() == "A-1");

    std::string exact;
    for (std::size_t i = 1; i <= kMaxBareKeys; ++i) {
        exact += "A-" + std::to_string(i) + " ";
    }
    const ParsedLinks fit = Parse(exact);
    CHECK(fit.BareKeys.size() == kMaxBareKeys);
    CHECK_FALSE(fit.BareKeyCapHit);
}

TEST_CASE("ParseLinkText: a bare key that reaches the cut of a truncated text is dropped") {
    // cut by the cap: BLOOP-10 must never be read out of a BLOOP-109 that was cut
    std::string text(kMaxTextBytes - 8, ' ');
    text += "BLOOP-109"; // crosses the cap by one byte
    const ParsedLinks cut = Parse(text);
    CHECK(cut.TextTruncated);
    CHECK(cut.BareKeys.empty());

    std::string fits(kMaxTextBytes - 10, ' '); // the key ends one byte before the cap, a space fills the last
    fits += "BLOOP-109 ";
    fits.resize(kMaxTextBytes + 50, 'x');
    const ParsedLinks kept = Parse(fits);
    CHECK(kept.TextTruncated);
    REQUIRE(kept.BareKeys.size() == 1);
    CHECK(kept.BareKeys[0] == "BLOOP-109");

    // a sender that cut the text: the last token's end is unknown unless a newline closes it
    const std::string tail = "A-1 BLOOP-10";
    const ParsedLinks source = ParseLinkText(tail.data(), tail.size(), true);
    REQUIRE(source.BareKeys.size() == 1);
    CHECK(source.BareKeys[0] == "A-1");
    const std::string closed = tail + "\n";
    CHECK(ParseLinkText(closed.data(), closed.size(), true).BareKeys.size() == 2);
    // an untruncated text ending in a key keeps it
    CHECK(Bare("A-1 BLOOP-10") == "A-1 BLOOP-10");
}

TEST_CASE("ParseLinkText: a scan over text built to be slow stays linear and bounded") {
    std::string text;
    for (int i = 0; i < 700; ++i) {
        text += std::string(74, 'A') + "-" + std::string(11, '9') + " "; // a near-miss at every boundary
    }
    text.resize(std::min(text.size(), kMaxTextBytes));
    const ParsedLinks parsed = Parse(text);
    CHECK(parsed.BareKeys.empty());
    CHECK_FALSE(parsed.BareKeysOnly);
}

TEST_CASE("ProjectOfKey: the part before the dash") {
    CHECK(ProjectOfKey("BLOOP-109") == "BLOOP");
    CHECK(ProjectOfKey("A_B-7") == "A_B");
    CHECK(ProjectOfKey("nodash").empty());
}

TEST_CASE("ChooseSiteAuthority: the active site wins, else the first link's site") {
    const SiteTable sites = Sites("acme.atlassian.net", {Row("other.atlassian.net", true)});
    CHECK(ChooseSiteAuthority(Parse(""), sites).empty());
    CHECK(ChooseSiteAuthority(Parse("https://other.atlassian.net/browse/A-1"), sites) == "other.atlassian.net");
    CHECK(ChooseSiteAuthority(Parse("https://other.atlassian.net/browse/A-1 https://acme.atlassian.net/browse/B-2"),
                              sites) == "acme.atlassian.net");
    CHECK(ChooseSiteAuthority(Parse("https://new.atlassian.net/browse/A-1"), sites) == "new.atlassian.net");
}

TEST_CASE("KnownSiteVerdict: the same table PlanGesture applies to a configured, non-active row") {
    const SiteTable own = Sites("acme.atlassian.net", {Row("other.atlassian.net", true)});
    CHECK(KnownSiteVerdict(own, 1, false).Action == SiteAction::SwitchToKnown);
    CHECK(KnownSiteVerdict(own, 1, true).Reason == PreferencesReason::AmbiguousSite);
    const SiteTable inheritsCloud = Sites("acme.atlassian.net", {Row("other.atlassian.net", false)});
    CHECK(KnownSiteVerdict(inheritsCloud, 1, false).Action == SiteAction::SwitchToKnown);
    const SiteTable inheritsServer = Sites("acme.atlassian.net", {Row("jira.corp.example", false)});
    CHECK(KnownSiteVerdict(inheritsServer, 1, false).Reason == PreferencesReason::KnownWouldInherit);
    const SiteTable firstServer = Sites("jira.corp.example", {Row("other.atlassian.net", false)});
    CHECK(KnownSiteVerdict(firstServer, 1, false).Reason == PreferencesReason::FirstSiteNotCloud);
    CHECK(KnownSiteVerdict(own, 9, false).Action == SiteAction::PreferencesOnly); // out of range is never a switch
}

TEST_CASE("ResolveBareKeys: with no link, the active site that has the project") {
    const SiteTable sites = Sites("acme.atlassian.net", {Row("other.atlassian.net", true)});
    ParsedLinks parsed = Parse("BLOOP-109 BLOOP-110");
    const BareKeyResolution r = ResolveBareKeys(
        parsed, sites, {Knows("acme.atlassian.net", {"BLOOP"}), Knows("other.atlassian.net", {"BLOOP"})});
    CHECK(r.NotOpened == 0);
    CHECK(parsed.BareKeys.empty());
    REQUIRE(parsed.Links.size() == 2);
    CHECK(parsed.Links[0].Authority == "acme.atlassian.net");
    CHECK(parsed.Links[0].Key == "BLOOP-109");
    CHECK(parsed.Links[0].FromBareKey);
    const GesturePlan plan = PlanGesture(parsed, sites);
    CHECK(plan.Action == SiteAction::OpenOnActive);
    CHECK(plan.Keys == std::vector<std::string>{"BLOOP-109", "BLOOP-110"});
    CHECK(plan.Authority == "acme.atlassian.net");
}

TEST_CASE("ResolveBareKeys: with no link, a key goes to the configured site that has its project, by the link rules") {
    const SiteTable sites = Sites("acme.atlassian.net", {Row("other.atlassian.net", true)});
    ParsedLinks parsed = Parse("OTHERP-5");
    const BareKeyResolution r = ResolveBareKeys(parsed, sites, {Knows("other.atlassian.net", {"OTHERP"})});
    CHECK(r.NotOpened == 0);
    REQUIRE(parsed.Links.size() == 1);
    CHECK(parsed.Links[0].Authority == "other.atlassian.net");
    const GesturePlan plan = PlanGesture(parsed, sites);
    CHECK(plan.Action == SiteAction::SwitchToKnown);
    CHECK(plan.SiteIndex == 1);

    // an inheriting non-Cloud row keeps the link rules: Preferences, never a switch
    const SiteTable server = Sites("acme.atlassian.net", {Row("jira.corp.example", false)});
    ParsedLinks viaServer = Parse("CORP-5");
    CHECK(ResolveBareKeys(viaServer, server, {Knows("jira.corp.example", {"CORP"})}).NotOpened == 0);
    const GesturePlan blocked = PlanGesture(viaServer, server);
    CHECK(blocked.Action == SiteAction::PreferencesOnly);
    CHECK(blocked.Reason == PreferencesReason::KnownWouldInherit);
}

TEST_CASE("ResolveBareKeys: a row a link could open is preferred over an earlier one it could not") {
    // row 1 inherits and is not Cloud; row 2 has its own account; both know the project; the active site does not
    const SiteTable sites =
        Sites("acme.atlassian.net", {Row("jira.corp.example", false), Row("third.atlassian.net", true)});
    ParsedLinks parsed = Parse("SHARED-5");
    ResolveBareKeys(parsed, sites, {Knows("jira.corp.example", {"SHARED"}), Knows("third.atlassian.net", {"SHARED"})});
    REQUIRE(parsed.Links.size() == 1);
    CHECK(parsed.Links[0].Authority == "third.atlassian.net");
    CHECK(PlanGesture(parsed, sites).Action == SiteAction::SwitchToKnown);

    // when only the unusable row has it, it is still chosen: the user sees why in the Preferences dialog
    ParsedLinks only = Parse("SHARED-5");
    ResolveBareKeys(only, sites, {Knows("jira.corp.example", {"SHARED"})});
    REQUIRE(only.Links.size() == 1);
    CHECK(only.Links[0].Authority == "jira.corp.example");
}

TEST_CASE("ResolveBareKeys: a key nobody is known to have a project for is counted, never opened") {
    const SiteTable sites = Sites("acme.atlassian.net");
    ParsedLinks parsed = Parse("UTF-8 and SHA-256 and BLOOP-1");
    const BareKeyResolution r = ResolveBareKeys(parsed, sites, {Knows("acme.atlassian.net", {"BLOOP"})});
    CHECK(r.NotOpened == 2);
    CHECK(r.FirstUnknownProject == "UTF");
    REQUIRE(parsed.Links.size() == 1);
    CHECK(parsed.Links[0].Key == "BLOOP-1");

    ParsedLinks none = Parse("FOO-1");
    const BareKeyResolution nothing = ResolveBareKeys(none, sites, {});
    CHECK(nothing.NotOpened == 1);
    CHECK(nothing.FirstUnknownProject == "FOO");
    CHECK(none.Links.empty());
    CHECK(PlanGesture(none, sites).Action == SiteAction::None);

    ParsedLinks emptyTable = Parse("FOO-1");
    CHECK(ResolveBareKeys(emptyTable, SiteTable(), {}).NotOpened == 1);
}

TEST_CASE("ResolveBareKeys: with links, a key joins only the site the links chose, and only if it has the project") {
    const SiteTable sites = Sites("acme.atlassian.net", {Row("other.atlassian.net", true)});
    const std::string link = "https://acme.atlassian.net/browse/A-1 ";
    ParsedLinks joins = Parse(link + "BLOOP-109");
    const BareKeyResolution r = ResolveBareKeys(
        joins, sites, {Knows("acme.atlassian.net", {"BLOOP"}), Knows("other.atlassian.net", {"BLOOP"})});
    CHECK(r.NotOpened == 0);
    REQUIRE(joins.Links.size() == 2);
    CHECK_FALSE(joins.Links[0].FromBareKey); // links first, then bare keys
    CHECK(joins.Links[1].FromBareKey);
    CHECK(PlanGesture(joins, sites).Keys == std::vector<std::string>{"A-1", "BLOOP-109"});

    ParsedLinks notThere = Parse(link + "OTHERP-5");
    const BareKeyResolution miss = ResolveBareKeys(notThere, sites, {Knows("other.atlassian.net", {"OTHERP"})});
    CHECK(miss.NotOpened == 1); // the chosen site (acme) does not have it, the other one does: not opened
    CHECK(notThere.Links.size() == 1);

    // a key never picks the site: the link's site stays chosen even when the key's project lives elsewhere
    const GesturePlan plan = PlanGesture(notThere, sites);
    CHECK(plan.Authority == "acme.atlassian.net");
    CHECK(plan.OtherSiteLinks == 0);
}

TEST_CASE("ResolveBareKeys: a link to an unknown host can never take a key, and no key offers Add site") {
    const SiteTable sites = Sites("acme.atlassian.net");
    ParsedLinks parsed = Parse("https://new.atlassian.net/browse/A-1 BLOOP-109");
    const BareKeyResolution r = ResolveBareKeys(parsed, sites, {Knows("acme.atlassian.net", {"BLOOP"})});
    CHECK(r.NotOpened == 1);
    REQUIRE(parsed.Links.size() == 1);
    CHECK_FALSE(parsed.Links[0].FromBareKey);
    CHECK(PlanGesture(parsed, sites).Action == SiteAction::OfferAddSite); // the link's own offer, as before
}

TEST_CASE("PlanGesture: a bare-key row whose site is no longer configured is dropped, never offered") {
    const SiteTable before = Sites("acme.atlassian.net", {Row("other.atlassian.net", true)});
    ParsedLinks parsed = Parse("OTHERP-5");
    ResolveBareKeys(parsed, before, {Knows("other.atlassian.net", {"OTHERP"})});
    REQUIRE(parsed.Links.size() == 1);

    const SiteTable removed = Sites("acme.atlassian.net"); // the row was removed while the gesture waited
    const GesturePlan plan = PlanGesture(parsed, removed);
    CHECK(plan.Action == SiteAction::None);
    CHECK(plan.BareKeysDropped == 1);
    CHECK(plan.Keys.empty());

    // a mixed text: only the orphaned key goes; the link's own plan, offer included, is the link's
    ParsedLinks mixed = Parse("https://new.atlassian.net/browse/A-1");
    JiraLink orphan;
    orphan.Authority = "other.atlassian.net";
    orphan.Key = "OTHERP-5";
    orphan.FromBareKey = true;
    mixed.Links.push_back(orphan);
    const GesturePlan mixedPlan = PlanGesture(mixed, removed);
    CHECK(mixedPlan.BareKeysDropped == 1);
    CHECK(mixedPlan.Action == SiteAction::OfferAddSite);
    CHECK(mixedPlan.Keys == std::vector<std::string>{"A-1"});

    // a changed domain that now repeats is ambiguous, not unknown: it stays, with the link rules' dialog
    const SiteTable repeated =
        Sites("acme.atlassian.net", {Row("other.atlassian.net", true), Row("other.atlassian.net", true)});
    CHECK(PlanGesture(parsed, repeated).BareKeysDropped == 0);
}

TEST_CASE("ParseLinkText: a '.' that is the last byte of a cut text leaves the key's end unknown") {
    const std::string tail = "A-1 BLOOP-109.";
    const ParsedLinks cut = ParseLinkText(tail.data(), tail.size(), true);
    REQUIRE(cut.BareKeys.size() == 1); // BLOOP-109. might have been BLOOP-109.txt
    CHECK(cut.BareKeys[0] == "A-1");
    CHECK(ParseLinkText(tail.data(), tail.size(), false).BareKeys.size() == 2); // a whole text: a sentence end
    const std::string closed = tail + "\n";
    CHECK(ParseLinkText(closed.data(), closed.size(), true).BareKeys.size() == 2);
}

TEST_CASE("ParseLinkText: the rest of the word a URL sits in belongs to the URL") {
    CHECK(Bare("https://en.wikipedia.org/wiki/Foo_(BLOOP-1)").empty());
    CHECK(Bare("https://x.example/?q='BLOOP-1'").empty());
    CHECK(Bare("https://x.example/\xC3\xA9,BLOOP-1").empty());
    CHECK(Bare("(https://acme.atlassian.net/browse/A-1),BLOOP-1").empty());
    CHECK(Bare("(https://acme.atlassian.net/browse/A-1), BLOOP-1") == "BLOOP-1"); // the next word is free again
    CHECK(Bare("https://x.example/a'https://acme.atlassian.net/browse/A-1 B-2") == "B-2");
    const ParsedLinks nested = Parse("https://x.example/a'https://acme.atlassian.net/browse/A-1");
    CHECK(nested.Links.size() == 1); // a URL inside the word is still found
}

TEST_CASE("ParseLinkText: many URLs inside one long word cost one pass over the word") {
    std::string word;
    while (word.size() < kMaxTextBytes - 64) {
        word += "https://a(";
    }
    word += std::string(48, 'x');
    const ParsedLinks parsed = Parse(word);
    CHECK(parsed.UrlCapHit); // the URL cap, not the word length, bounds the work
    CHECK(parsed.BareKeys.empty());
    CHECK_FALSE(parsed.BareKeysOnly);
    CHECK(Bare(word + " BLOOP-1") == ""); // the word is long and unterminated by whitespace until here: skipped
}

// ---- a dragged URL arrives percent-decoded (GLFW on X11), and still reads as one URL -----------------------------

TEST_CASE("EncodeUrlTokenBreaks: exactly the bytes that end a token are encoded") {
    using smatchet::jira_links::EncodeUrlTokenBreaks;
    using smatchet::jira_links::EndsUrlToken;
    CHECK(EncodeUrlTokenBreaks("https://a.example/browse/A-1?x=1&y=%20") == "https://a.example/browse/A-1?x=1&y=%20");
    CHECK(EncodeUrlTokenBreaks("a b") == "a%20b");
    CHECK(EncodeUrlTokenBreaks("a\"b<c>d") == "a%22b%3Cc%3Ed");
    CHECK(EncodeUrlTokenBreaks("(x)[y]{z}|'`") == "%28x%29%5By%5D%7Bz%7D%7C%27%60");
    CHECK(EncodeUrlTokenBreaks("\xC3\xA9") == "%C3%A9");
    CHECK(EncodeUrlTokenBreaks("").empty());
    for (int b = 0; b < 256; ++b) {
        const std::string one(1, static_cast<char>(b));
        const std::string encoded = EncodeUrlTokenBreaks(one);
        CHECK((encoded != one) == EndsUrlToken(static_cast<char>(b)));
        for (const char c : encoded) {
            CHECK_FALSE(EndsUrlToken(c)); // what comes out never ends a token
        }
    }
}

TEST_CASE("SplitDroppedEntries then ParseLinkText: a decoded space or quote in a dragged URL does not cut it") {
    // %20 %3D %22 %27 %28 %29 and a non-ASCII byte, all decoded by the toolkit before the callback
    const std::string decoded =
        "https://lg-first.atlassian.net/issues/?jql=project = EX AND \"x\" ('y') \xC3\xA9&selectedIssue=ABC-1";
    const smatchet::droptext::DroppedEntrySplit split = smatchet::droptext::SplitDroppedEntries({decoded});
    REQUIRE(split.Paths.empty());
    REQUIRE_FALSE(split.LinkText.empty());
    const ParsedLinks parsed = Parse(split.LinkText);
    REQUIRE(parsed.Links.size() == 1);
    CHECK(parsed.Links[0].Key == "ABC-1");
    CHECK(parsed.Links[0].Authority == "lg-first.atlassian.net");
    CHECK(parsed.NotJira == 0);
    // Without the encoding the parser would have ended the URL at the first space.
    CHECK(Parse(decoded).Links.empty());

    // Two such entries stay two links, in order.
    const smatchet::droptext::DroppedEntrySplit two = smatchet::droptext::SplitDroppedEntries(
        {"https://lg-first.atlassian.net/issues/?jql=a = b&selectedIssue=ABC-1",
         "https://lg-first.atlassian.net/issues/?jql=c = d&selectedIssue=ABC-2"});
    const ParsedLinks both = Parse(two.LinkText);
    REQUIRE(both.Links.size() == 2);
    CHECK(both.Links[0].Key == "ABC-1");
    CHECK(both.Links[1].Key == "ABC-2");

    // A host that holds a decoded non-ASCII byte is still not a Jira link at all.
    const smatchet::droptext::DroppedEntrySplit idn =
        smatchet::droptext::SplitDroppedEntries({"https://acm\xC3\xA9.atlassian.net/browse/A-1"});
    const ParsedLinks rejected = Parse(idn.LinkText);
    CHECK(rejected.Links.empty());
}
