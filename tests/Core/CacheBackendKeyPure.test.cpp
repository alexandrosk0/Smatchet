// CacheBackendKeyPure — the local cache is namespaced by tracker site and account (#2268): a Jira host or
// account change, another Plane workspace, GitHub repo or Linear team gets its own namespace, and the
// legacy kind keys move to the configured site once.

#include "../support/LinearTestAccounts.h"

#include "CacheBackendKeyPure.h"
#include "JiraBackendInstancesPure.h"
#include "PaneSyncKickPolicy.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using smatchet::cache_keys::ActiveJiraSiteCacheKey;
using smatchet::cache_keys::CacheBackendKeyKind;
using smatchet::cache_keys::ConfiguredCacheBackendKeys;
using smatchet::cache_keys::DescribeCacheBackendKey;
using smatchet::cache_keys::IsHeldCacheKey;
using smatchet::cache_keys::IsOffActiveJiraSite;
using smatchet::cache_keys::JiraSiteCacheKey;
using smatchet::cache_keys::LegacyCacheKeyRekeys;
using smatchet::cache_keys::ResolvePaneCacheKey;
using smatchet::cache_keys::TrackerCacheBackendKey;
using smatchet::cache_keys::WaitsForWithheldToken;
using smatchet::jira_backends::AddExtra;
using smatchet::jira_backends::ApplyActiveLiveFields;
using smatchet::jira_backends::EnsureHydrated;
using smatchet::jira_backends::ReplaceExtras;
using smatchet::jira_backends::SelectActive;

namespace {

// Expected account suffixes: the first 12 hex digits of SHA-256 of the lower-cased email.
const char* const kHashA = "08168cd80dfd"; // a@example.com
const char* const kHashB = "e8f39b3e1382"; // b@example.com

TrackerConfig JiraConfig(const std::string& domain, const std::string& email) {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = domain;
    cfg.Email = email;
    EnsureHydrated(cfg);
    return cfg;
}

std::string RekeyTo(const std::vector<std::pair<std::string, std::string>>& rekeys, const std::string& from) {
    for (const std::pair<std::string, std::string>& r : rekeys) {
        if (r.first == from) {
            return r.second;
        }
    }
    return std::string();
}

} // namespace

TEST_CASE("TrackerCacheBackendKey names the Jira site and a hash of the account") {
    CHECK(TrackerCacheBackendKey(JiraConfig("https://First.Atlassian.Net/", "a@example.com")) ==
          std::string("Jira@first.atlassian.net#") + kHashA);
    // Case and surrounding whitespace in the email do not change the account.
    CHECK(TrackerCacheBackendKey(JiraConfig("first.atlassian.net", "  A@Example.COM ")) ==
          std::string("Jira@first.atlassian.net#") + kHashA);
    // Another account on the same site is another namespace.
    CHECK(TrackerCacheBackendKey(JiraConfig("first.atlassian.net", "b@example.com")) ==
          std::string("Jira@first.atlassian.net#") + kHashB);
    // No email configured: the site alone.
    CHECK(TrackerCacheBackendKey(JiraConfig("first.atlassian.net", "")) == "Jira@first.atlassian.net");
    // Nothing configured (or a fixture backend): the bare kind, as before.
    CHECK(TrackerCacheBackendKey(JiraConfig("", "")) == "Jira");
}

TEST_CASE("TrackerCacheBackendKey never carries the email address") {
    const std::string key = TrackerCacheBackendKey(JiraConfig("first.atlassian.net", "secret.person@example.com"));
    CHECK(key.find("secret") == std::string::npos);
    CHECK(key.find("example.com") == std::string::npos);
    CHECK(std::count(key.begin(), key.end(), '@') == 1); // the only '@' is the kind separator
}

TEST_CASE("TrackerCacheBackendKey keys an extra Jira site by its host and inherited account") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    JiraBackendInstance extra;
    extra.Domain = "Second.Atlassian.Net";
    REQUIRE(AddExtra(cfg, extra));
    REQUIRE(SelectActive(cfg, "second.atlassian.net"));
    ApplyActiveLiveFields(cfg);
    CHECK(TrackerCacheBackendKey(cfg) == std::string("Jira@second.atlassian.net#") + kHashA);

    extra.Domain = "[2001:db8::2]";
    extra.Email = "b@example.com";
    REQUIRE(AddExtra(cfg, extra));
    REQUIRE(SelectActive(cfg, "[2001:db8::2]"));
    ApplyActiveLiveFields(cfg);
    CHECK(TrackerCacheBackendKey(cfg) == std::string("Jira@[2001:db8::2]#") + kHashB);
}

TEST_CASE("TrackerCacheBackendKey falls back to the instance email when the live email is empty") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    cfg.Email.clear();
    CHECK(TrackerCacheBackendKey(cfg) == std::string("Jira@first.atlassian.net#") + kHashA);
}

TEST_CASE("TrackerCacheBackendKey names the Plane workspace, GitHub repo and Linear team") {
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    CHECK(TrackerCacheBackendKey(cfg) == "Plane");
    cfg.PlaneUrl = "https://app.plane.so";
    cfg.PlaneWorkspaceSlug = "My-Space";
    // The web-app alias maps to the API host PlaneClient actually talks to.
    CHECK(TrackerCacheBackendKey(cfg) == "Plane@api.plane.so/my-space");
    cfg.PlaneUrl = "https://plane.internal:8443/";
    CHECK(TrackerCacheBackendKey(cfg) == "Plane@plane.internal/my-space");

    cfg.TrackerType = "GitHub";
    CHECK(TrackerCacheBackendKey(cfg) == "GitHub");
    cfg.GitHubOwner = "AlexK";
    cfg.GitHubRepo = "Smatchet";
    CHECK(TrackerCacheBackendKey(cfg) == "GitHub@api.github.com/alexk/smatchet");
    cfg.GitHubBaseUrl = "https://ghe.example.com/api/v3";
    CHECK(TrackerCacheBackendKey(cfg) == "GitHub@ghe.example.com/alexk/smatchet");

    cfg.TrackerType = "Linear";
    CHECK(TrackerCacheBackendKey(cfg) == "Linear");
    cfg.LinearTeamKey = "ENG";
    CHECK(TrackerCacheBackendKey(cfg) == "Linear@api.linear.app/eng");
    // The team id wins over the key: it survives a team rename.
    cfg.LinearTeamId = "0F1E2D3C-UUID";
    CHECK(TrackerCacheBackendKey(cfg) == "Linear@api.linear.app/0f1e2d3c-uuid");
    cfg.LinearBaseUrl.clear();
    CHECK(TrackerCacheBackendKey(cfg) == "Linear@api.linear.app/0f1e2d3c-uuid");
}

TEST_CASE("LegacyCacheKeyRekeys moves every legacy kind key to its configured site") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    JiraBackendInstance extra;
    extra.Domain = "https://Second.Atlassian.Net";
    REQUIRE(AddExtra(cfg, extra));
    cfg.PlaneUrl = "https://api.plane.so";
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    // Whichever tracker is active, every configured one migrates.
    cfg.TrackerType = "Plane";

    const std::vector<std::pair<std::string, std::string>> rekeys = LegacyCacheKeyRekeys(cfg);
    CHECK(RekeyTo(rekeys, "Jira") == std::string("Jira@first.atlassian.net#") + kHashA);
    CHECK(RekeyTo(rekeys, "Jira:second.atlassian.net") == std::string("Jira@second.atlassian.net#") + kHashA);
    CHECK(RekeyTo(rekeys, "Plane") == "Plane@api.plane.so/ws");
    CHECK(RekeyTo(rekeys, "GitHub") == "GitHub@api.github.com/o/r");
    // Linear is not configured: its rows keep the legacy key, which is also its current key.
    CHECK(RekeyTo(rekeys, "Linear").empty());
    CHECK(rekeys.size() == 4);
}

TEST_CASE("LegacyCacheKeyRekeys agrees with TrackerCacheBackendKey after the move") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    CHECK(RekeyTo(LegacyCacheKeyRekeys(cfg), "Jira") == TrackerCacheBackendKey(cfg));
}

TEST_CASE("LegacyCacheKeyRekeys is empty when nothing is configured") {
    TrackerConfig cfg;
    CHECK(LegacyCacheKeyRekeys(cfg).empty());
}

TEST_CASE("CacheBackendKeyKind and DescribeCacheBackendKey read site and legacy keys") {
    const std::string jira = std::string("Jira@acme.atlassian.net#") + kHashA;
    CHECK(CacheBackendKeyKind(jira) == "Jira");
    CHECK(CacheBackendKeyKind("Jira:acme.atlassian.net") == "Jira");
    CHECK(CacheBackendKeyKind("Plane") == "Plane");
    CHECK(DescribeCacheBackendKey(jira) == "Jira \xC2\xB7 acme.atlassian.net");
    CHECK(DescribeCacheBackendKey("Jira:acme.atlassian.net") == "Jira \xC2\xB7 acme.atlassian.net");
    CHECK(DescribeCacheBackendKey("Plane@api.plane.so/ws") == "Plane \xC2\xB7 api.plane.so/ws");
    CHECK(DescribeCacheBackendKey("GitHub") == "GitHub");
    CHECK(DescribeCacheBackendKey("").empty());
}

TEST_CASE("WaitsForWithheldToken: only the tracker whose stored token was withheld, until one is there") {
    TrackerConfig cfg;
    CHECK_FALSE(WaitsForWithheldToken(cfg, "Jira@a.example.com#08168cd80dfd")); // no token, but none withheld
    cfg.ApiTokenWithheld = true;
    CHECK(WaitsForWithheldToken(cfg, "Jira@a.example.com#08168cd80dfd"));
    CHECK(WaitsForWithheldToken(cfg, "Jira"));
    for (const char* key : {"Plane@api.plane.so/ws", "GitHub@api.github.com/o/r", "Linear", ""}) {
        CAPTURE(key);
        CHECK_FALSE(WaitsForWithheldToken(cfg, key));
    }
    cfg.ApiToken = "entered"; // or an active extra site's own token
    CHECK_FALSE(WaitsForWithheldToken(cfg, "Jira"));

    cfg.PlaneApiKeyWithheld = true;
    CHECK(WaitsForWithheldToken(cfg, "Plane@api.plane.so/ws"));
    cfg.PlaneApiKey = "entered";
    CHECK_FALSE(WaitsForWithheldToken(cfg, "Plane@api.plane.so/ws"));
}

TEST_CASE("IsHeldCacheKey holds a row whose site no live pane uses") {
    const std::vector<std::string> live{"Jira@a.atlassian.net#08168cd80dfd", "Plane@api.plane.so/ws"};
    CHECK_FALSE(IsHeldCacheKey("Jira@a.atlassian.net#08168cd80dfd", live));
    CHECK_FALSE(IsHeldCacheKey("Plane@api.plane.so/ws", live));
    CHECK(IsHeldCacheKey("Jira@a.atlassian.net#e8f39b3e1382", live)); // same site, another account
    CHECK(IsHeldCacheKey("Jira", live));
    CHECK(IsHeldCacheKey("", live));
    CHECK(IsHeldCacheKey("Jira@a.atlassian.net#08168cd80dfd", std::vector<std::string>()));
}

TEST_CASE("JiraSiteCacheKey uses each site's own account, not the active one's (#3014)") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    JiraBackendInstance extra;
    extra.Domain = "second.atlassian.net";
    extra.Email = "b@example.com";
    REQUIRE(AddExtra(cfg, extra));
    JiraBackendInstance inherits;
    inherits.Domain = "third.atlassian.net";
    REQUIRE(AddExtra(cfg, inherits));
    std::vector<std::string> keys;
    for (const char* domain : {"first.atlassian.net", "second.atlassian.net", "third.atlassian.net"}) {
        TrackerConfig active = cfg;
        REQUIRE(SelectActive(active, domain));
        keys.push_back(ActiveJiraSiteCacheKey(active)); // what the site's rows are stored under
    }
    CHECK(keys[0] != keys[1]);
    for (const char* active : {"first.atlassian.net", "second.atlassian.net", "third.atlassian.net"}) {
        REQUIRE(SelectActive(cfg, active));
        CHECK(JiraSiteCacheKey(cfg, "first.atlassian.net") == keys[0]);
        CHECK(JiraSiteCacheKey(cfg, "https://second.atlassian.net") == keys[1]);
        CHECK(JiraSiteCacheKey(cfg, "third.atlassian.net") == keys[2]);
    }
}

TEST_CASE("ActiveJiraSiteCacheKey follows the active Jira site switch, whatever tracker is active (#2446)") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    JiraBackendInstance extra;
    extra.Domain = "second.atlassian.net";
    REQUIRE(AddExtra(cfg, extra));
    const std::string first = std::string("Jira@first.atlassian.net#") + kHashA;
    const std::string second = std::string("Jira@second.atlassian.net#") + kHashA;
    CHECK(ActiveJiraSiteCacheKey(cfg) == first);
    CHECK(ActiveJiraSiteCacheKey(cfg) == TrackerCacheBackendKey(cfg));
    REQUIRE(SelectActive(cfg, "second.atlassian.net"));
    CHECK(ActiveJiraSiteCacheKey(cfg) == second);
    // A Plane pane focused: the Jira site the Jira client talks to is still the active one.
    cfg.TrackerType = "Plane";
    CHECK(ActiveJiraSiteCacheKey(cfg) == second);
}

TEST_CASE("IsOffActiveJiraSite: a Jira pane on another site or account must sync again; other trackers never (#2446)") {
    const std::string active = std::string("Jira@second.atlassian.net#") + kHashA;
    CHECK(IsOffActiveJiraSite(std::string("Jira@first.atlassian.net#") + kHashA, active));  // the previous site
    CHECK(IsOffActiveJiraSite(std::string("Jira@second.atlassian.net#") + kHashB, active)); // same site, other account
    CHECK(IsOffActiveJiraSite("Jira", active));                     // an unconfigured legacy key
    CHECK(IsOffActiveJiraSite("Jira:first.atlassian.net", active)); // a legacy extra-site key
    CHECK_FALSE(IsOffActiveJiraSite(active, active));
    CHECK_FALSE(IsOffActiveJiraSite("Plane@api.plane.so/ws", active));
    CHECK_FALSE(IsOffActiveJiraSite("GitHub@github.com/o/r", active));
    CHECK_FALSE(IsOffActiveJiraSite("", active)); // a context that never synced
}

TEST_CASE(
    "Removing the active extra Jira site in Preferences moves the active site key, so its panes sync again (#2446)") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    JiraBackendInstance extra;
    extra.Domain = "second.atlassian.net";
    REQUIRE(AddExtra(cfg, extra));
    REQUIRE(SelectActive(cfg, "second.atlassian.net"));
    const std::string removedSite = ActiveJiraSiteCacheKey(cfg);
    // Preferences Save & Sync submits the remaining extra rows: none, the active one was deleted.
    const std::vector<JiraBackendInstance> noExtras;
    const std::vector<std::string> noPreviousHosts;
    ReplaceExtras(cfg, noExtras, &noPreviousHosts);
    ApplyActiveLiveFields(cfg);
    const std::string firstSite = std::string("Jira@first.atlassian.net#") + kHashA;
    CHECK(ActiveJiraSiteCacheKey(cfg) == firstSite);
    CHECK(ActiveJiraSiteCacheKey(cfg) != removedSite);
    CHECK(IsOffActiveJiraSite(removedSite, ActiveJiraSiteCacheKey(cfg)));
    CHECK_FALSE(IsOffActiveJiraSite(firstSite, ActiveJiraSiteCacheKey(cfg)));
}

TEST_CASE("JiraSiteCacheKey keys the Jira site and account whatever tracker is active") {
    TrackerConfig cfg = JiraConfig("first.atlassian.net", "a@example.com");
    const std::string jiraKey = TrackerCacheBackendKey(cfg);
    // The same key the Jira context uses, spelled however the URL arrives.
    CHECK(JiraSiteCacheKey(cfg, "first.atlassian.net") == jiraKey);
    CHECK(JiraSiteCacheKey(cfg, "https://First.Atlassian.Net/") == jiraKey);

    // With another tracker showing, the active key changes but the Jira site key does not.
    cfg.TrackerType = "Plane";
    CHECK(TrackerCacheBackendKey(cfg) != jiraKey);
    CHECK(JiraSiteCacheKey(cfg, "first.atlassian.net") == jiraKey);
    cfg.TrackerType = "GitHub";
    CHECK(JiraSiteCacheKey(cfg, "first.atlassian.net") == jiraKey);
}

TEST_CASE("JiraSiteCacheKey separates accounts on one site and inherits the account for an extra site") {
    TrackerConfig a = JiraConfig("first.atlassian.net", "a@example.com");
    TrackerConfig b = JiraConfig("first.atlassian.net", "b@example.com");
    CHECK(JiraSiteCacheKey(a, "first.atlassian.net") == std::string("Jira@first.atlassian.net#") + kHashA);
    CHECK(JiraSiteCacheKey(b, "first.atlassian.net") == std::string("Jira@first.atlassian.net#") + kHashB);

    JiraBackendInstance extra;
    extra.Domain = "second.atlassian.net";
    REQUIRE(AddExtra(a, extra));
    CHECK(JiraSiteCacheKey(a, "second.atlassian.net") == std::string("Jira@second.atlassian.net#") + kHashA);

    // No account configured: the bare site, no hash.
    TrackerConfig noAccount = JiraConfig("first.atlassian.net", "");
    CHECK(JiraSiteCacheKey(noAccount, "first.atlassian.net") == "Jira@first.atlassian.net");
    // No site: the bare kind.
    CHECK(JiraSiteCacheKey(a, "") == "Jira");
}

TEST_CASE("ResolvePaneCacheKey gives a pane's tracker kind the site `cfg` names for it, and keeps site keys") {
    TrackerConfig cfg = JiraConfig("acme.atlassian.net", "a@example.com");
    cfg.PlaneUrl = "https://plane.internal";
    cfg.PlaneWorkspaceSlug = "ws";
    // The active tracker is Jira, yet a Plane pane resolves to its own site.
    CHECK(ResolvePaneCacheKey(cfg, "Plane") == "Plane@plane.internal/ws");
    CHECK(ResolvePaneCacheKey(cfg, "Jira") == std::string("Jira@acme.atlassian.net#") + kHashA);
    CHECK(ResolvePaneCacheKey(cfg, "Jira@other.example#abc") == "Jira@other.example#abc"); // already a site key
    CHECK(ResolvePaneCacheKey(cfg, "Jira:host") == "Jira:host");
    CHECK(ResolvePaneCacheKey(cfg, "").empty());
    CHECK(cfg.TrackerType == "Jira"); // the caller's config is untouched
}

TEST_CASE("ConfiguredCacheBackendKeys is the over-inclusive set of keys the configuration still reaches") {
    TrackerConfig cfg = JiraConfig("acme.atlassian.net", "a@example.com");
    cfg.PlaneUrl = "https://plane.internal";
    cfg.PlaneWorkspaceSlug = "ws";
    const std::string jira = std::string("Jira@acme.atlassian.net#") + kHashA;

    const std::vector<std::string> keys =
        ConfiguredCacheBackendKeys(cfg, {"Plane", "Jira", "GitHub", "Jira@gone.example#zz"});
    const auto has = [&keys](const std::string& k) { return std::find(keys.begin(), keys.end(), k) != keys.end(); };
    CHECK(has(jira));
    CHECK(has("Jira")); // the legacy kind key of a configured tracker
    CHECK(has("Plane@plane.internal/ws"));
    CHECK(has("Jira@gone.example#zz")); // a pane's own site key is kept as it is
    CHECK(has("GitHub"));               // an unconfigured tracker keeps its bare kind
    CHECK_FALSE(has("Jira@unrelated.example#00"));
    CHECK(keys.front() == jira); // the active tracker first
    for (const std::string& k : keys) {
        CHECK_FALSE(k.empty());
        CHECK(std::count(keys.begin(), keys.end(), k) == 1); // no duplicates
    }
    CHECK(ConfiguredCacheBackendKeys(cfg, {}).size() >= 1u);
}

TEST_CASE("Jira site switch: a kick prepared before a re-arm is superseded (A -> B -> A)") {
    using smatchet::PaneSyncKickEpochCurrent;
    std::uint64_t epoch = 0;
    const std::uint64_t kickForB = ++epoch;                 // switch A -> B re-arms, then the B kick captures the epoch
    const std::uint64_t kickForA = ++epoch;                 // switch B -> A re-arms before the B kick lands
    CHECK_FALSE(PaneSyncKickEpochCurrent(kickForB, epoch)); // the stale B kick is dropped, whichever lands first
    CHECK(PaneSyncKickEpochCurrent(kickForA, epoch));
    CHECK(PaneSyncKickEpochCurrent(0, 0)); // no switch at all: every kick applies as before
}

TEST_CASE("Jira site switch: a pane catalog fetch waits while the pane still runs another site") {
    using smatchet::PaneCatalogKickMustPark;
    const std::string siteA = "Jira@a.atlassian.net#0123abcd";
    const std::string siteB = "Jira@b.atlassian.net#0123abcd";
    CHECK(PaneCatalogKickMustPark(siteA, siteB));       // the sync moving the pane to B is still queued
    CHECK_FALSE(PaneCatalogKickMustPark(siteB, siteB)); // the requested site is installed
    CHECK_FALSE(PaneCatalogKickMustPark("", siteB));    // no key stamped yet: the first fetch starts as before
    CHECK_FALSE(PaneCatalogKickMustPark(siteA, ""));
}

TEST_CASE("Jira site switch: a pane's cache seed is published only under the site it was read for") {
    using smatchet::PaneSeedMatchesInstalledSite;
    const std::string siteA = "Jira@a.atlassian.net#0123abcd";
    const std::string siteB = "Jira@b.atlassian.net#0123abcd";
    CHECK_FALSE(PaneSeedMatchesInstalledSite(siteA, siteB)); // B's sync still queued behind A's session
    CHECK(PaneSeedMatchesInstalledSite(siteB, siteB));
    CHECK(PaneSeedMatchesInstalledSite("", siteB)); // a fresh pane: its first sync installs the seed's site
}

TEST_CASE("Jira site switch: a catalog request or kick key for another Jira site counts as off the active site") {
    using smatchet::cache_keys::IsOffActiveJiraSite;
    const std::string siteA = "Jira@a.atlassian.net#0123abcd";
    const std::string siteB = "Jira@b.atlassian.net#0123abcd";
    CHECK(IsOffActiveJiraSite(siteB, siteA)); // a parked or in-flight site-B request on a pane switching back to A
    CHECK_FALSE(IsOffActiveJiraSite(siteA, siteA));
    CHECK_FALSE(IsOffActiveJiraSite("", siteA));      // no request, or no kick yet
    CHECK_FALSE(IsOffActiveJiraSite("Plane", siteA)); // another tracker's request is never superseded
}

TEST_CASE("StartedKeyCoversKey: a tracker set up after the start is the one started for") {
    CHECK(smatchet::cache_keys::StartedKeyCoversKey("", "Jira@acme.atlassian.net#0123456789ab"));
    CHECK(smatchet::cache_keys::StartedKeyCoversKey("Jira", "Jira@acme.atlassian.net#0123456789ab"));
    CHECK(smatchet::cache_keys::StartedKeyCoversKey("Jira@acme.atlassian.net", "Jira@acme.atlassian.net"));
    CHECK_FALSE(smatchet::cache_keys::StartedKeyCoversKey("Jira", "GitHub@api.github.com/o/r"));
    CHECK_FALSE(smatchet::cache_keys::StartedKeyCoversKey("Jira@acme.atlassian.net", "Jira@other.atlassian.net"));
    CHECK_FALSE(smatchet::cache_keys::StartedKeyCoversKey("Jira@acme.atlassian.net", "Jira"));
    CHECK_FALSE(smatchet::cache_keys::StartedKeyCoversKey("Jira", ""));
}

TEST_CASE("ConfigNamesOtherGitHubServer: only the server counts, not the repository") {
    using smatchet::cache_keys::ConfigNamesOtherGitHubServer;
    TrackerConfig cfg;
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "https://git.example.com:8443/api/v3";
    cfg.GitHubOwner = "Octo";
    cfg.GitHubRepo = "One";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    CHECK_FALSE(ConfigNamesOtherGitHubServer(cfg, key));
    cfg.GitHubOwner = "other";
    cfg.GitHubRepo.clear();
    CHECK_FALSE(ConfigNamesOtherGitHubServer(cfg, key));
    cfg.TrackerType = "Jira"; // another pane's tracker is active
    CHECK_FALSE(ConfigNamesOtherGitHubServer(cfg, key));
    // The host after a login part is where a request goes.
    for (const char* const login : {"https://git.example.com:x@evil.example/api/v3",
                                    "https://git.example.com:@evil.example", "https://git.example.com@evil.example",
                                    "git.example.com:x@evil.example", "https://git.example.com:1\\@evil.example",
                                    "https://git.example.com%40evil.example", "https://git.example .com"}) {
        CAPTURE(login);
        cfg.GitHubBaseUrl = login;
        CHECK(ConfigNamesOtherGitHubServer(cfg, key));
        // The client refuses it, so a queued write waits as well, even under the key this very address gives.
        TrackerConfig same = cfg;
        same.GitHubOwner = "octo";
        same.GitHubRepo = "one";
        const std::string own = smatchet::cache_keys::ResolvePaneCacheKey(same, "GitHub");
        REQUIRE(own != "GitHub");
        CHECK(ConfigNamesOtherGitHubServer(same, own));
        CHECK(smatchet::cache_keys::QueuedSiteHoldReason(same, own).find("address") != std::string::npos);
        CHECK(smatchet::cache_keys::QueuedSiteHoldReason(same, "GitHub").empty()); // the client sends these
    }
    cfg.GitHubBaseUrl = " https://git.example.com/api/v3/@x "; // no login part
    CHECK_FALSE(ConfigNamesOtherGitHubServer(cfg, key));
    cfg.GitHubBaseUrl.clear(); // github.com
    CHECK(ConfigNamesOtherGitHubServer(cfg, key));
    for (const char* const siteless : {"", "GitHub", "GitHub@", "GitHub@host", "Plane@git.example.com/one",
                                       "Linear@api.linear.app/eng", "Jira@a.example.com#0123456789ab"}) {
        CAPTURE(siteless);
        CHECK_FALSE(ConfigNamesOtherGitHubServer(cfg, siteless));
    }
}

TEST_CASE("QueuedWriteHoldReason: a GitHub write waits for its server, a Projects v2 field also for its owner") {
    using smatchet::cache_keys::QueuedSiteHoldReason;
    using smatchet::cache_keys::QueuedWriteHoldReason;
    TrackerConfig cfg;
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    // An issue key and a create name their repo, so only the host decides where they go.
    CHECK(QueuedSiteHoldReason(cfg, "GitHub@api.github.com/octo/two").empty());
    CHECK(QueuedWriteHoldReason(cfg, "GitHub@api.github.com/other/two", "", "labels").empty());
    CHECK_FALSE(QueuedSiteHoldReason(cfg, "GitHub@ghe.example.com/octo/one").empty());
    CHECK_FALSE(QueuedSiteHoldReason(cfg, "GitHub@api.github.com.example.com/octo/one").empty());
    // A Projects v2 field belongs to the project of the configured owner.
    CHECK(QueuedWriteHoldReason(cfg, "GitHub@api.github.com/octo/two", "", "pv2.sprint").empty());
    CHECK_FALSE(QueuedWriteHoldReason(cfg, "GitHub@api.github.com/other/two", "", "pv2.sprint").empty());
    CHECK_FALSE(QueuedWriteHoldReason(cfg, "GitHub@api.github.com/octo-two/one", "", "pv2.sprint").empty());
    CHECK(QueuedWriteHoldReason(cfg, "Jira@elsewhere.example.com#0123456789ab", "").empty());
    CHECK(QueuedWriteHoldReason(cfg, "Plane", "").empty());
}

TEST_CASE("QueuedSiteHoldReason: another account of the same Linear team is not another site") {
    using smatchet::cache_keys::QueuedSiteHoldReason;
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_one";
    const std::string key = TrackerCacheBackendKey(cfg);
    const std::string mark = smatchet::cache_keys::QueuedAccountMark(cfg, key);
    CHECK(QueuedSiteHoldReason(cfg, key).empty());
    CHECK_FALSE(smatchet::cache_keys::HoldsLiveWrite(cfg, key, mark));
    cfg.LinearApiKey = "lin_api_two";
    REQUIRE(TrackerCacheBackendKey(cfg) != key);
    CHECK(QueuedSiteHoldReason(cfg, key).empty());
    CHECK(smatchet::cache_keys::HoldsLiveWrite(cfg, key, mark)); // the account's half says so
    cfg.LinearTeamKey = "OPS";
    CHECK_FALSE(QueuedSiteHoldReason(cfg, key).empty());
}

TEST_CASE("ConfigNamesCacheKeySite: an answer may be saved under a key only while the settings name its site") {
    using smatchet::cache_keys::ConfigNamesCacheKeySite;
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    const std::string key = TrackerCacheBackendKey(cfg);
    CHECK(ConfigNamesCacheKeySite(cfg, key));

    cfg.TrackerType = "Jira"; // another tracker is active, but the Linear settings are the same
    CHECK(ConfigNamesCacheKeySite(cfg, key));
    cfg.LinearTeamKey = "OPS";
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, key));
    cfg.LinearTeamKey.clear();
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, key));

    cfg.PlaneUrl = "https://plane.example.com";
    cfg.PlaneWorkspaceSlug = "one";
    CHECK(ConfigNamesCacheKeySite(cfg, "Plane@plane.example.com/one"));
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, "Plane@plane.example.com/two"));

    CHECK(ConfigNamesCacheKeySite(cfg, "Linear")); // no site in the key
    CHECK(ConfigNamesCacheKeySite(cfg, ""));
}

namespace {

/// An entry of the settings list: `workspace` empty means that Linear was not asked about the API key yet.
smatchet::linear_account::LinearAccount LinearEntry(const std::string& apiKey, const std::string& workspace,
                                                    const std::string& user = "u") {
    namespace la = smatchet::linear_account;
    la::LinearAccount entry;
    entry.KeyHash = la::KeyHashOf(apiKey);
    entry.Host = "api.linear.app";
    if (!workspace.empty()) {
        entry.WorkspaceHash = la::IdHashOf("workspace", workspace);
        entry.UserHash = la::IdHashOf("user", user);
        entry.WorkspaceUrlName = workspace;
    }
    return entry;
}

TrackerConfig LinearTeam(const std::string& apiKey) {
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = apiKey;
    return cfg;
}

} // namespace

TEST_CASE("The Linear cache key names the workspace and the user of the API key (#3421)") {
    using smatchet::cache_keys::UnprovenLinearCacheKey;
    namespace la = smatchet::linear_account;
    const std::string base = "Linear@api.linear.app/eng";
    const std::string userU = la::IdHashOf("user", "u");
    const std::string acme = base + "#" + la::IdHashOf("workspace", "acme") + "." + userU;
    TrackerConfig cfg = LinearTeam("one");
    cfg.LinearAccounts = {LinearEntry("one", "acme"), LinearEntry("two", "acme", "someone else"),
                          LinearEntry("three", "globex")};
    CHECK(TrackerCacheBackendKey(cfg) == acme);
    CHECK(UnprovenLinearCacheKey(cfg) == base);
    CHECK(DescribeCacheBackendKey(acme) == DescribeCacheBackendKey(base)); // no hash is shown
    cfg.LinearApiKey = "two"; // another user of the workspace has rows of their own
    CHECK(TrackerCacheBackendKey(cfg) ==
          base + "#" + la::IdHashOf("workspace", "acme") + "." + la::IdHashOf("user", "someone else"));
    cfg.LinearAccounts.push_back(LinearEntry("renewed", "acme"));
    cfg.LinearApiKey = "renewed"; // the same user with a new API key keeps them
    CHECK(TrackerCacheBackendKey(cfg) == acme);
    cfg.LinearAccounts.pop_back();
    cfg.LinearApiKey = "three"; // the same team key in another workspace
    CHECK(TrackerCacheBackendKey(cfg) == base + "#" + la::IdHashOf("workspace", "globex") + "." + userU);

    cfg.LinearApiKey = "four"; // nobody asked about it yet
    const std::string unknown = base + "#k" + la::KeyHashOf("four");
    CHECK(TrackerCacheBackendKey(cfg) == unknown);
    CHECK(unknown.find("four") == std::string::npos);
    cfg.LinearAccounts.push_back(LinearEntry("four", "")); // the key an older version left: its rows are under `base`
    CHECK(TrackerCacheBackendKey(cfg) == base);

    cfg.LinearApiKey.clear(); // cleared or unreadable: the rows of the account used last
    CHECK(TrackerCacheBackendKey(cfg) == base + "#" + la::IdHashOf("workspace", "globex") + "." + userU);
    cfg.LinearBaseUrl = "https://linear.example.com/graphql"; // no account is known on that host
    CHECK(TrackerCacheBackendKey(cfg) == "Linear@linear.example.com/eng");

    TrackerConfig noTeam = LinearTeam("one");
    noTeam.LinearTeamKey.clear();
    CHECK(UnprovenLinearCacheKey(noTeam) == "Linear");
    CHECK(TrackerCacheBackendKey(noTeam) == "Linear@api.linear.app#k" + la::KeyHashOf("one"));
    noTeam.LinearAccounts = {LinearEntry("one", "acme")};
    CHECK(TrackerCacheBackendKey(noTeam) == "Linear@api.linear.app#" + la::IdHashOf("workspace", "acme") + "." + userU);
}

TEST_CASE("The move from the legacy Linear key claims no workspace") {
    TrackerConfig cfg = LinearTeam("one");
    cfg.LinearAccounts = {LinearEntry("one", "acme")};
    CHECK(RekeyTo(LegacyCacheKeyRekeys(cfg), "Linear") == "Linear@api.linear.app/eng");
}

TEST_CASE("ConfigNamesCacheKeySite: another Linear workspace is another site") {
    using smatchet::cache_keys::ConfigNamesCacheKeySite;
    TrackerConfig cfg = LinearTeam("one");
    CHECK(ConfigNamesCacheKeySite(cfg, "Linear")); // no team, and nobody knows the workspace
    cfg.LinearAccounts = {LinearEntry("one", "acme"), LinearEntry("two", "acme"), LinearEntry("three", "globex")};
    const std::string key = TrackerCacheBackendKey(cfg);
    cfg.LinearApiKey = "two";
    CHECK(ConfigNamesCacheKeySite(cfg, key));
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, "Linear"));
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, "Linear@api.linear.app/eng")); // rows of an older version: unproven
    cfg.LinearApiKey = "three";
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, key));
    cfg.LinearAccounts.push_back(LinearEntry("four", "acme", "someone else"));
    cfg.LinearApiKey = "four"; // another user of the workspace
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, key));
    cfg.LinearApiKey = "four";
    CHECK_FALSE(ConfigNamesCacheKeySite(cfg, key));
}

TEST_CASE("IsSameLinearSiteIdentified: a workspace that became known is no change of site") {
    using smatchet::cache_keys::IsSameLinearSiteIdentified;
    using smatchet::cache_keys::UnidentifiedLinearCacheKey;
    namespace la = smatchet::linear_account;
    const std::string base = "Linear@api.linear.app/eng";
    TrackerConfig cfg = LinearTeam("one");
    const std::string before = TrackerCacheBackendKey(cfg);
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, base, before)); // still not known
    cfg.LinearAccounts = {LinearEntry("one", "acme")};
    const std::string now = TrackerCacheBackendKey(cfg);
    CHECK(IsSameLinearSiteIdentified(cfg, before, now));
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, base, now)); // the older version may have held another key
    cfg.LinearAccounts[0].ReadOlderRows = true;
    CHECK(IsSameLinearSiteIdentified(cfg, base, now));
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, now, base));
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, "Linear@api.linear.app/ops", now));
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, "Jira@a.example.com", now));
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, "", now));
    // A window opened before stays with its pane, in that direction only.
    using smatchet::cache_keys::StartedKeyCoversKey;
    CHECK(StartedKeyCoversKey(cfg, before, now));
    CHECK(StartedKeyCoversKey(cfg, now, now));
    CHECK(StartedKeyCoversKey(cfg, "", now));
    CHECK_FALSE(StartedKeyCoversKey(before, now)); // without the settings nothing says so
    CHECK_FALSE(StartedKeyCoversKey(cfg, now, before));
    CHECK_FALSE(StartedKeyCoversKey(cfg, UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("two")), now));

    cfg.LinearAccounts.push_back(LinearEntry("two", "globex"));
    CHECK(IsSameLinearSiteIdentified(cfg, before, now));     // only API key "one" wrote there
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, base, now)); // "two" may have
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("two")), now));
    cfg.LinearAccounts.back() = LinearEntry("two", "acme"); // another key of the same user
    CHECK(IsSameLinearSiteIdentified(cfg, base, now));
    CHECK(IsSameLinearSiteIdentified(cfg, UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("two")), now));
    cfg.LinearAccounts.back() = LinearEntry("two", "acme", "someone else"); // another user of the workspace
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, base, now));
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("two")), now));
    cfg.LinearAccounts.back() = LinearEntry("two", ""); // nobody knows whose rows an older version left
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, base, now));
    cfg.LinearAccounts.back().Host = "linear.example.com"; // used with another server only
    CHECK(IsSameLinearSiteIdentified(cfg, base, now));
    cfg.LinearAccounts.back() = LinearEntry("two", "acme");
    cfg.LinearAccounts.back().Host = "linear.example.com";
    CHECK_FALSE(IsSameLinearSiteIdentified(cfg, UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("two")), now));
}

TEST_CASE("IsSameLinearTeam: the key without a site is the one of settings without a team") {
    using smatchet::cache_keys::IsSameLinearTeam;
    TrackerConfig cfg;
    cfg.LinearApiKey = "one";
    CHECK(IsSameLinearTeam(cfg, "Linear"));
    CHECK_FALSE(IsSameLinearTeam(cfg, "Linear@api.linear.app/eng"));
    CHECK_FALSE(IsSameLinearTeam(LinearTeam("one"), "Linear"));
}

TEST_CASE("CacheKeyForUnstampedRows: rows that name no site prove no Linear workspace") {
    using smatchet::cache_keys::CacheKeyForUnstampedRows;
    TrackerConfig cfg = LinearTeam("one");
    const std::string base = "Linear@api.linear.app/eng";
    CHECK(CacheKeyForUnstampedRows(cfg, TrackerCacheBackendKey(cfg)) == base); // not known yet
    cfg.LinearAccounts = {LinearEntry("one", "acme")};
    REQUIRE(TrackerCacheBackendKey(cfg) != base);
    CHECK(CacheKeyForUnstampedRows(cfg, TrackerCacheBackendKey(cfg)) == base);
    CHECK(CacheKeyForUnstampedRows(cfg, "Jira@a.example.com#0123456789ab") == "Jira@a.example.com#0123456789ab");
}

TEST_CASE("IssueUrlPrefix: the whole address of a workspace, or nothing") {
    using smatchet::linear_account::IssueUrlPrefix;
    CHECK(IssueUrlPrefix(LinearEntry("one", "acme-2")) == "https://linear.app/acme-2/");
    CHECK(IssueUrlPrefix(LinearEntry("one", "")).empty());
    for (const char* odd : {"a/b", "..", "a b", "a%2f", "\xC3\xA9"}) {
        CAPTURE(odd);
        CHECK(IssueUrlPrefix(LinearEntry("one", odd)).empty());
    }
}

TEST_CASE("ConfiguredCacheBackendKeys: rows from before the Linear workspace was known are kept only until it is") {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira"; // Linear is configured, but not the active tracker
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key";
    const std::string unproven = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
    const auto has = [&cfg](const std::string& key) {
        const std::vector<std::string> keys = ConfiguredCacheBackendKeys(cfg, {});
        return std::find(keys.begin(), keys.end(), key) != keys.end();
    };
    cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key", "", "")}; // the key of the older version
    cfg.LinearAccounts[0].WorkspaceHash.clear();
    cfg.LinearAccounts[0].UserHash.clear();
    CHECK(has(unproven));

    cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key", "org-1", "user-1")};
    CHECK_FALSE(has(unproven));
    CHECK(has(smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear")));

    // The rows of a user whose API key was replaced are kept: they are back when the user is.
    const std::string first = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    cfg.LinearAccounts.push_back(smatchet_tests::KnownLinearAccount("second", "org-1", "user-2"));
    cfg.LinearApiKey = "second";
    CHECK(has(first));
    CHECK(has(smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear")));
    cfg.LinearAccounts[0].Host = "linear.example.com";
    CHECK_FALSE(has(first));
}

TEST_CASE("QueuedAccountMark: names a Linear write's workspace and user, and never holds the API key") {
    using smatchet::cache_keys::QueuedAccountMark;
    namespace la = smatchet::linear_account;
    TrackerConfig cfg = LinearTeam(" one ");
    const std::string key = TrackerCacheBackendKey(cfg);
    CHECK(QueuedAccountMark(cfg, key) == la::KeyHashOf("one")); // not known yet: as older versions wrote it
    cfg.LinearAccounts = {LinearEntry("one", "acme"), LinearEntry("two", "acme"), LinearEntry("three", "globex")};
    const std::string mark = QueuedAccountMark(cfg, key);
    CHECK(mark == "a1:" + la::IdHashOf("workspace", "acme") + ":" + la::IdHashOf("user", "u"));
    CHECK(QueuedAccountMark(cfg, "Linear") == mark);
    cfg.LinearApiKey = "two"; // another key of the same user
    CHECK(QueuedAccountMark(cfg, key) == mark);
    cfg.LinearApiKey = "three";
    CHECK(QueuedAccountMark(cfg, key) != mark);
    cfg.LinearApiKey.clear();
    CHECK(QueuedAccountMark(cfg, key) == "none");
    CHECK(QueuedAccountMark(cfg, "Plane@plane.example.com/one").empty());
    CHECK(QueuedAccountMark(cfg, "Jira@a.example.com#0123456789ab").empty());
}

TEST_CASE("ClassifyQueuedWrite: a Linear write is sent only to its workspace as its user") {
    using smatchet::cache_keys::ClassifyQueuedWrite;
    using smatchet::cache_keys::HoldsLiveWrite;
    using smatchet::cache_keys::QueuedAccountMark;
    using smatchet::cache_keys::QueuedHold;
    using smatchet::cache_keys::QueuedWriteHoldReason;
    using smatchet::cache_keys::UnidentifiedLinearCacheKey;
    namespace la = smatchet::linear_account;
    TrackerConfig cfg = LinearTeam("one");
    SUBCASE("a team key") {}
    SUBCASE("a team id: an issue key is not enough to tell the workspace either") {
        cfg.LinearTeamId = "3f2504e0-4f89-41d3-9a0c-0305e82c3301";
    }
    const std::string unproven = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
    const std::string hashKey = UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("one"));
    const std::string oldMark = la::KeyHashOf("one");

    // Not identified: only what this very key wrote under its own cache key.
    CHECK(ClassifyQueuedWrite(cfg, hashKey, oldMark) == QueuedHold::None);
    CHECK(ClassifyQueuedWrite(cfg, hashKey, la::KeyHashOf("two")) == QueuedHold::NotIdentifiedYet);
    CHECK(ClassifyQueuedWrite(cfg, unproven, oldMark) == QueuedHold::NotIdentifiedYet);
    CHECK(ClassifyQueuedWrite(cfg, unproven, "") == QueuedHold::NotIdentifiedYet);

    cfg.LinearAccounts = {LinearEntry("one", "acme"), LinearEntry("two", "acme"),
                          LinearEntry("three", "acme", "someone else"), LinearEntry("four", "globex"),
                          LinearEntry("five", "")};
    const std::string acme = TrackerCacheBackendKey(cfg);
    const std::string mark = QueuedAccountMark(cfg, acme);
    const auto markOf = [&cfg, &acme](const char* apiKey) {
        TrackerConfig other = cfg;
        other.LinearApiKey = apiKey;
        return QueuedAccountMark(other, acme);
    };
    CHECK(ClassifyQueuedWrite(cfg, acme, mark) == QueuedHold::None);
    CHECK(ClassifyQueuedWrite(cfg, acme, oldMark) == QueuedHold::None); // looked up in the list
    CHECK(ClassifyQueuedWrite(cfg, acme, la::KeyHashOf("two")) == QueuedHold::None);
    // Not moved to the workspace yet: the pane's client would refuse it.
    CHECK(ClassifyQueuedWrite(cfg, hashKey, oldMark) == QueuedHold::NotIdentifiedYet);
    CHECK(ClassifyQueuedWrite(cfg, UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("two")), oldMark) ==
          QueuedHold::NotIdentifiedYet);
    CHECK(ClassifyQueuedWrite(cfg, acme, markOf("three")) == QueuedHold::OtherUser);
    CHECK(ClassifyQueuedWrite(cfg, acme, la::KeyHashOf("three")) == QueuedHold::OtherUser);
    TrackerConfig third = cfg;
    third.LinearApiKey = "three";
    const std::string othersKey = TrackerCacheBackendKey(third);
    CHECK(ClassifyQueuedWrite(third, othersKey, markOf("three")) == QueuedHold::None);
    CHECK(ClassifyQueuedWrite(cfg, othersKey, markOf("three")) == QueuedHold::OtherUser);
    // Written by this user on a row of the other one, while the pane had not followed the new API key yet: they are
    // asked, so that it does not wait forever.
    CHECK(ClassifyQueuedWrite(cfg, othersKey, mark) == QueuedHold::UnknownAccount);
    CHECK(ClassifyQueuedWrite(cfg, UnidentifiedLinearCacheKey(cfg, la::KeyHashOf("four")), la::KeyHashOf("four")) ==
          QueuedHold::OtherWorkspace);
    for (const std::string& unknown : {std::string(), std::string("none"), std::string("0123456789ab"),
                                       la::KeyHashOf("five"), markOf("four"), std::string("a1:"), std::string("a1::"),
                                       std::string("a1:x"), "a1:" + la::IdHashOf("workspace", "acme") + ":"}) {
        CAPTURE(unknown);
        CHECK(ClassifyQueuedWrite(cfg, acme, unknown) == QueuedHold::UnknownAccount);
    }
    // A key without a workspace proves nothing, whatever the mark says.
    CHECK(ClassifyQueuedWrite(cfg, unproven, mark) == QueuedHold::UnknownAccount);
    // It can still prove that the write is somebody else's, and then nobody is asked to send it.
    CHECK(ClassifyQueuedWrite(cfg, unproven, la::KeyHashOf("four")) == QueuedHold::OtherWorkspace);
    CHECK(ClassifyQueuedWrite(cfg, unproven, la::KeyHashOf("three")) == QueuedHold::OtherUser);
    CHECK(ClassifyQueuedWrite(cfg, UnidentifiedLinearCacheKey(cfg, "0123456789ab"), mark) ==
          QueuedHold::UnknownAccount);
    CHECK(ClassifyQueuedWrite(cfg, "Linear", mark) == QueuedHold::UnknownAccount);
    CHECK(ClassifyQueuedWrite(cfg, "Linear@api.linear.app/ops#" + la::IdHashOf("workspace", "acme"), mark) ==
          QueuedHold::OtherSite);

    CHECK_FALSE(HoldsLiveWrite(cfg, acme, mark));
    CHECK(HoldsLiveWrite(cfg, acme, markOf("three")));
    CHECK(HoldsLiveWrite(cfg, acme, ""));

    // Each hold says something of its own, without a hash or a key.
    std::vector<std::string> texts;
    for (const std::string& held : {std::string(), markOf("three")}) {
        texts.push_back(QueuedWriteHoldReason(cfg, acme, held));
    }
    TrackerConfig noKey = cfg;
    noKey.LinearApiKey.clear();
    CHECK(ClassifyQueuedWrite(noKey, acme, mark) == QueuedHold::NoApiKey);
    CHECK(HoldsLiveWrite(noKey, acme, mark));
    CHECK_FALSE(HoldsLiveWrite(noKey, acme, "none")); // the client reports the missing key
    texts.push_back(QueuedWriteHoldReason(noKey, acme, mark));
    TrackerConfig newKey = cfg;
    newKey.LinearApiKey = "six";
    CHECK(ClassifyQueuedWrite(newKey, acme, mark) == QueuedHold::NotIdentifiedYet);
    texts.push_back(QueuedWriteHoldReason(newKey, acme, mark));
    newKey.LinearApiKey = "four";
    CHECK(ClassifyQueuedWrite(newKey, acme, mark) == QueuedHold::OtherWorkspace);
    texts.push_back(QueuedWriteHoldReason(newKey, acme, mark));
    TrackerConfig otherTeam = cfg;
    otherTeam.LinearTeamId.clear();
    otherTeam.LinearTeamKey = "OPS";
    texts.push_back(QueuedWriteHoldReason(otherTeam, acme, mark));
    for (const std::string& text : texts) {
        CAPTURE(text);
        CHECK_FALSE(text.empty());
        CHECK(text.find(la::IdHashOf("workspace", "acme")) == std::string::npos);
        CHECK(std::count(texts.begin(), texts.end(), text) == 1);
    }
    CHECK(QueuedWriteHoldReason(cfg, acme, mark).empty());
}

TEST_CASE("ClassifyQueuedWrite: the other trackers wait for their site only") {
    using smatchet::cache_keys::ClassifyQueuedWrite;
    using smatchet::cache_keys::HoldsLiveWrite;
    using smatchet::cache_keys::QueuedHold;
    TrackerConfig cfg;
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    CHECK(ClassifyQueuedWrite(cfg, "GitHub@api.github.com/octo/one", "") == QueuedHold::None);
    CHECK(ClassifyQueuedWrite(cfg, "GitHub@api.github.com/octo/two", "") == QueuedHold::None); // the key names its repo
    CHECK(ClassifyQueuedWrite(cfg, "GitHub@ghe.example.com/octo/one", "") == QueuedHold::OtherSite);
    CHECK(ClassifyQueuedWrite(cfg, "GitHub@api.github.com/other/two", "", "pv2.sprint") == QueuedHold::OtherSite);
    CHECK(ClassifyQueuedWrite(cfg, "Jira@elsewhere.example.com#0123456789ab", "") == QueuedHold::None);
    CHECK(ClassifyQueuedWrite(cfg, "Plane", "") == QueuedHold::None);
    CHECK_FALSE(HoldsLiveWrite(cfg, "GitHub@api.github.com/octo/two", "")); // its client refuses by itself
    CHECK_FALSE(HoldsLiveWrite(cfg, "Jira@elsewhere.example.com#0123456789ab", ""));
}

TEST_CASE("SameQueuedAccount: two marks of one account, also when one is from before it was known") {
    using smatchet::cache_keys::QueuedAccountMark;
    using smatchet::cache_keys::SameQueuedAccount;
    namespace la = smatchet::linear_account;
    TrackerConfig cfg = LinearTeam("one");
    const std::string before = QueuedAccountMark(cfg, "Linear");
    CHECK(SameQueuedAccount(cfg, before, before));
    CHECK(SameQueuedAccount(cfg, "", "")); // the trackers without accounts
    cfg.LinearAccounts = {LinearEntry("one", "acme"), LinearEntry("two", "acme", "someone else"),
                          LinearEntry("three", "globex")};
    const std::string now = QueuedAccountMark(cfg, "Linear");
    CHECK(SameQueuedAccount(cfg, before, now));
    CHECK_FALSE(SameQueuedAccount(cfg, la::KeyHashOf("two"), now));
    CHECK_FALSE(SameQueuedAccount(cfg, la::KeyHashOf("three"), now));
    CHECK_FALSE(SameQueuedAccount(cfg, "", now));
    CHECK_FALSE(SameQueuedAccount(cfg, "0123456789ab", "none"));
}

TEST_CASE("A list of every site shows a Linear user the rows of their own account only (ADR 0028)") {
    using namespace smatchet::cache_keys;
    namespace la = smatchet::linear_account;
    const std::string older = "Linear@api.linear.app/eng";
    const auto unknown = [&](const std::string& apiKey) { return older + "#k" + la::KeyHashOf(apiKey); };
    TrackerConfig cfg = LinearTeam("one");
    const auto keyOf = [&cfg](const std::string& apiKey) {
        TrackerConfig other = cfg;
        other.LinearApiKey = apiKey;
        return TrackerCacheBackendKey(other);
    };
    CHECK(ShowsRowsOf(ShownLinearRows(), "Jira@acme.atlassian.net#0123abcd"));
    CHECK_FALSE(ShowsRowsOf(ShownLinearRows(), older));

    cfg.LinearAccounts = {LinearEntry("one", "acme"), LinearEntry("renewed", "acme")};
    // Nobody else is known, but the older version's own key may have been unreadable or gone.
    CHECK_FALSE(ShowsRowsOf(LinearRowsToShow(cfg), older));
    cfg.LinearAccounts[0].ReadOlderRows = true;
    ShownLinearRows shown = LinearRowsToShow(cfg);
    CHECK(ShowsRowsOf(shown, keyOf("one")));
    CHECK(ShowsRowsOf(shown, unknown("renewed"))); // read before that key's account was known
    CHECK(ShowsRowsOf(shown, older));              // that version held a key of this user
    CHECK_FALSE(ShowsRowsOf(shown, unknown("two")));

    cfg.LinearAccounts.push_back(LinearEntry("two", "acme", "someone else"));
    shown = LinearRowsToShow(cfg);
    CHECK(ShowsRowsOf(shown, keyOf("one")));
    CHECK_FALSE(ShowsRowsOf(shown, keyOf("two")));
    CHECK_FALSE(ShowsRowsOf(shown, unknown("two")));
    CHECK_FALSE(ShowsRowsOf(shown, older)); // could be either's
    TrackerConfig otherTeam = cfg;
    otherTeam.LinearTeamKey = "ops";
    CHECK(ShowsRowsOf(shown, TrackerCacheBackendKey(otherTeam)));

    cfg.LinearApiKey = "new";
    shown = LinearRowsToShow(cfg);
    CHECK(ShowsRowsOf(shown, unknown("new")));
    for (const std::string& key : {keyOf("one"), keyOf("two"), unknown("two"), older}) {
        CAPTURE(key);
        CHECK_FALSE(ShowsRowsOf(shown, key));
    }
}

TEST_CASE("IsAnotherLinearUser: only a key that is not known to be of the same user counts") {
    using namespace smatchet::cache_keys;
    const ShownLinearRows nobody;
    TrackerConfig cfg = LinearTeam("one");
    const ShownLinearRows before = LinearRowsToShow(cfg); // not known yet
    cfg.LinearAccounts = {LinearEntry("one", "acme"), LinearEntry("renewed", "acme"),
                          LinearEntry("two", "acme", "someone else")};
    const ShownLinearRows one = LinearRowsToShow(cfg);
    cfg.LinearApiKey = "renewed";
    const ShownLinearRows renewed = LinearRowsToShow(cfg);
    cfg.LinearApiKey = "two";
    const ShownLinearRows two = LinearRowsToShow(cfg);
    cfg.LinearApiKey = "new";
    const ShownLinearRows unknown = LinearRowsToShow(cfg);
    CHECK_FALSE(IsAnotherLinearUser(nobody, one));
    CHECK_FALSE(IsAnotherLinearUser(before, one));
    CHECK_FALSE(IsAnotherLinearUser(one, renewed));
    CHECK(IsAnotherLinearUser(one, two));
    CHECK(IsAnotherLinearUser(before, two));
    CHECK(IsAnotherLinearUser(two, unknown));
    CHECK(IsAnotherLinearUser(unknown, one));
    CHECK(IsAnotherLinearUser(one, nobody)); // the key was removed
}

// #2971: an issue key read from a pasted link means that issue only on the link's own site.
TEST_CASE("LinkIsOnAnotherSite compares the host of a pasted link with the site of the cache key") {
    using smatchet::cache_keys::LinkIsOnAnotherSite;
    const std::string jira = "Jira@acme.atlassian.net#0123abcd";
    CHECK_FALSE(LinkIsOnAnotherSite("https://acme.atlassian.net/browse/PROJ-7", jira));
    CHECK_FALSE(LinkIsOnAnotherSite("HTTPS://ACME.atlassian.net/browse/PROJ-7?focus=1", jira));
    CHECK(LinkIsOnAnotherSite("https://other.atlassian.net/browse/PROJ-7", jira));
    CHECK(LinkIsOnAnotherSite("https://acme.atlassian.net.example.com/browse/PROJ-7", jira));
    CHECK(LinkIsOnAnotherSite("https://acme.atlassian.net@example.com/browse/PROJ-7", jira));
    CHECK(LinkIsOnAnotherSite("https://acme.atlassian.net:x@evil.example/browse/PROJ-7", jira));
    CHECK(LinkIsOnAnotherSite("https:///other.atlassian.net/browse/PROJ-7", jira));
    CHECK_FALSE(LinkIsOnAnotherSite("https://acme.atlassian.net:443/browse/PROJ-7", jira));
    CHECK_FALSE(LinkIsOnAnotherSite("acme.atlassian.net/login?dest=https://other.atlassian.net/browse/PROJ-7", jira));

    CHECK_FALSE(LinkIsOnAnotherSite("https://app.plane.so/acme/browse/A-1", "Plane@api.plane.so/acme"));
    CHECK(LinkIsOnAnotherSite("https://plane.example.com/acme/browse/A-1", "Plane@api.plane.so/acme"));
    // All workspaces of a Plane server share its host.
    CHECK(LinkIsOnAnotherSite("https://app.plane.so/other/browse/A-1", "Plane@api.plane.so/acme"));
    CHECK(LinkIsOnAnotherSite("app.plane.so/other/browse/A-1/?x=/acme/browse/", "Plane@api.plane.so/acme"));
    CHECK(LinkIsOnAnotherSite("https://plane.example.com/acme-2/browse/A-1", "Plane@plane.example.com/acme"));
    CHECK_FALSE(LinkIsOnAnotherSite("https://app.plane.so/Acme/Browse/A-1/", "Plane@api.plane.so/acme"));
    CHECK_FALSE(LinkIsOnAnotherSite("https://plane.example.com/plane/acme/browse/A-1", "Plane@plane.example.com/acme"));
    // A link that names no workspace is not known to be of another one.
    CHECK_FALSE(LinkIsOnAnotherSite("https://app.plane.so/browse/A-1", "Plane@api.plane.so/acme"));
    CHECK_FALSE(LinkIsOnAnotherSite("https://app.plane.so/", "Plane@api.plane.so/acme"));

    CHECK_FALSE(LinkIsOnAnotherSite("https://other.atlassian.net/browse/PROJ-7", "Jira")); // the key names no site
    CHECK_FALSE(LinkIsOnAnotherSite("https://other.atlassian.net/browse/PROJ-7", ""));
}
