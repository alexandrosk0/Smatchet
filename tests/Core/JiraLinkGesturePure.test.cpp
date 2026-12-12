// JiraLinkGesturePure.test.cpp — bucket-A coverage for the pure half of the Jira link gesture
// (Tracker/JiraLinkGesturePure.h; docs/work/items/02-jira-link-drop-paste-view).
//
// Dropped and pasted text is untrusted, so the tables here are the proof of the trust rules: which strings are
// a Jira link at all, which host may be offered the saved account, which site one gesture opens, and that every
// cap holds.

#include "Tracker/JiraLinkGesturePure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::jira_links::BuildKeyInJql;
using smatchet::jira_links::BuildViewName;
using smatchet::jira_links::ConfiguredSiteAuthority;
using smatchet::jira_links::GesturePlan;
using smatchet::jira_links::IsAtlassianCloudAuthority;
using smatchet::jira_links::JiraLink;
using smatchet::jira_links::kMaxJqlBytes;
using smatchet::jira_links::kMaxTextBytes;
using smatchet::jira_links::kMaxUrls;
using smatchet::jira_links::kMaxUrlTokenBytes;
using smatchet::jira_links::ParsedLinks;
using smatchet::jira_links::ParseHttpsAuthority;
using smatchet::jira_links::ParseLinkText;
using smatchet::jira_links::PlanGesture;
using smatchet::jira_links::PreferencesReason;
using smatchet::jira_links::SiteAction;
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
