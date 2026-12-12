// libFuzzer driver for the Jira link gesture's parser and planner — smatchet::jira_links
// (JiraLinkGesturePure.cpp). The input is text a user dropped or pasted, written by whoever sent
// the message it came from, and the planner's answer decides whether the saved Jira account may
// be used on the host a link names. So beyond "no crash, no hang" this target checks what must
// hold for every input: the caps, the shape of every key and host that comes out, and that the
// saved account is offered only to an Atlassian Cloud host. A broken rule traps.
#include "Tracker/JiraLinkGesturePure.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using namespace smatchet::jira_links;

void Require(bool ok) {
    if (!ok) {
        __builtin_trap();
    }
}

bool KeyShape(const std::string& key) {
    const std::size_t dash = key.find('-');
    if (dash == std::string::npos || dash == 0 || dash > kMaxKeyPrefixBytes || dash + 1 >= key.size() ||
        key.size() - dash - 1 > kMaxKeyDigits || key[0] < 'A' || key[0] > 'Z') {
        return false;
    }
    for (std::size_t i = 0; i < dash; ++i) {
        const char c = key[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    for (std::size_t i = dash + 1; i < key.size(); ++i) {
        if (key[i] < '0' || key[i] > '9') {
            return false;
        }
    }
    return true;
}

bool AuthorityShape(const std::string& authority) {
    if (authority.empty() || authority.size() > kMaxAuthorityBytes) {
        return false;
    }
    for (char c : authority) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':')) {
            return false;
        }
    }
    return true;
}

SiteRow Row(const std::string& domain, bool ownCredentials) {
    SiteRow row;
    row.Authority = ConfiguredSiteAuthority(domain);
    row.HasOwnCredentials = ownCredentials;
    return row;
}

/// One of a few configurations, picked by the first input byte.
SiteTable TableFor(std::uint8_t pick) {
    SiteTable t;
    if ((pick & 1) != 0) {
        t.Sites.push_back(Row((pick & 2) != 0 ? "acme.atlassian.net" : "jira.corp.example:8443", true));
        t.FirstSiteHasCredentials = (pick & 4) != 0;
        t.ActiveIndex = 0;
    }
    if ((pick & 8) != 0 && !t.Sites.empty()) {
        t.Sites.push_back(Row("other.atlassian.net", false));
        t.Sites.push_back(Row("jira.corp.example", (pick & 16) != 0));
        t.ActiveIndex = (pick & 32) != 0 ? 1 : 0;
    }
    return t;
}

void CheckPlan(const GesturePlan& plan, const SiteTable& sites) {
    Require(plan.Jql.size() <= kMaxJqlBytes);
    Require(plan.Jql == BuildKeyInJql(plan.Keys));
    Require(plan.OtherSiteHosts.size() <= kMaxReportedHosts);
    for (const std::string& key : plan.Keys) {
        Require(KeyShape(key));
    }
    for (const std::string& host : plan.OtherSiteHosts) {
        Require(AuthorityShape(host));
    }
    if (plan.Action == SiteAction::None) {
        Require(plan.Keys.empty() && plan.Authority.empty());
        return;
    }
    Require(AuthorityShape(plan.Authority));
    Require(!plan.Keys.empty());
    if (plan.Action == SiteAction::OfferAddSite) {
        Require(IsAtlassianCloudAuthority(plan.Authority));
        Require(plan.SiteIndex < 0);
        Require(sites.FirstSiteHasCredentials && !sites.Sites.empty() &&
                IsAtlassianCloudAuthority(sites.Sites.front().Authority));
    }
    if (plan.Action == SiteAction::OpenOnActive || plan.Action == SiteAction::SwitchToKnown) {
        Require(plan.SiteIndex >= 0 && static_cast<std::size_t>(plan.SiteIndex) < sites.Sites.size());
        const SiteRow& row = sites.Sites[static_cast<std::size_t>(plan.SiteIndex)];
        Require(row.Authority == plan.Authority);
        // The saved account is never sent to a site that is not Atlassian's unless that row has its own.
        Require(plan.Action == SiteAction::OpenOnActive || row.HasOwnCredentials ||
                (IsAtlassianCloudAuthority(row.Authority) && IsAtlassianCloudAuthority(sites.Sites.front().Authority)));
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::uint8_t pick = size > 0 ? data[0] : 0;
    const char* text = reinterpret_cast<const char*>(data);
    const ParsedLinks parsed = ParseLinkText(text, size, (pick & 64) != 0);
    Require(parsed.Links.size() + parsed.NotJira <= kMaxUrls);
    for (const JiraLink& link : parsed.Links) {
        Require(KeyShape(link.Key));
        Require(AuthorityShape(link.Authority));
        std::string again;
        Require(ParseHttpsAuthority("https://" + link.Authority + "/", again) && again == link.Authority);
    }
    const SiteTable sites = TableFor(pick);
    CheckPlan(PlanGesture(parsed, sites), sites);
    return 0;
}
