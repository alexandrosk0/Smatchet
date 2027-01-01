#include "Sync/PaneRowRule.h"

#include "../support/LinearTestAccounts.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "Tracker/NamedIssueView.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using Ids = std::vector<std::string>;
using smatchet::sync::PaneRowRule;

namespace {

const char* const kKey = "GitHub@api.github.com/o/r";

TrackerConfig GitHubConfig(const std::string& query) {
    TrackerConfig cfg;
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "https://api.github.com";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    cfg.JqlQuery = query;
    return cfg;
}

std::string NamedQuery(const std::string& place = "github.com/o/r") {
    return smatchet::named_view::BuildNamedQuery("GitHub", {"o/r#7", "o/r#8"}, place);
}

std::vector<CachedTicket> Rows(const Ids& ids) {
    std::vector<CachedTicket> rows;
    for (const std::string& id : ids) {
        CachedTicket row;
        row.id = id;
        rows.push_back(row);
    }
    return rows;
}

Ids Kept(const PaneRowRule& rule, const Ids& ids, const std::string& cacheKey = kKey) {
    std::vector<CachedTicket> rows = Rows(ids);
    const bool removed = rule.Filter(rows, cacheKey); // on its own: it changes `rows`, which the check reads
    CHECK(removed == (rows.size() != ids.size()));
    Ids kept;
    for (const CachedTicket& row : rows) {
        kept.push_back(row.id);
    }
    return kept;
}

} // namespace

TEST_CASE("Pane row rule: an ordinary view shows any row") {
    for (const PaneRowRule& rule : {PaneRowRule(), PaneRowRule(GitHubConfig("status = Open"))}) {
        CHECK_FALSE(rule.Restricts());
        CHECK(rule.Admits("o/r#1", "any"));
        CHECK(rule.IdsToRead(kKey).empty());
        CHECK(Kept(rule, {"o/r#1", "o/r#7"}) == Ids({"o/r#1", "o/r#7"}));
    }
}

TEST_CASE("Pane row rule: a view that names its issues shows those alone") {
    PaneRowRule rule(GitHubConfig(NamedQuery()));
    CHECK(rule.Restricts());
    CHECK(rule.IdsToRead(kKey) == Ids({"o/r#7", "o/r#8"}));
    // The pane has another site's rows until the sync that was asked for starts.
    CHECK(rule.IdsToRead("GitHub@api.github.com/o/other").empty());
    CHECK(Kept(rule, {"o/r#7"}, "GitHub@api.github.com/o/other").empty());
    CHECK(Kept(rule, {"o/r#1", "O/R#8", "o/r#7"}) == Ids({"O/R#8", "o/r#7"}));
    rule.SetAbsent({"o/r#8"});
    CHECK(rule.IdsToRead(kKey) == Ids({"o/r#7"}));
    CHECK(Kept(rule, {"O/R#8", "o/r#7"}) == Ids({"o/r#7"}));
}

TEST_CASE("Pane row rule: a view of another place or with a changed query shows nothing") {
    TrackerConfig noRepository = GitHubConfig(NamedQuery());
    noRepository.GitHubRepo.clear();
    for (const TrackerConfig& cfg : {GitHubConfig(NamedQuery("git.acme.com/o/r")),
                                     GitHubConfig(NamedQuery() + " OR status = Open"), noRepository}) {
        const PaneRowRule rule(cfg);
        CHECK(rule.Restricts());
        CHECK(rule.IdsToRead(kKey).empty());
        CHECK(Kept(rule, {"o/r#7", "o/r#8"}).empty());
    }
}

TEST_CASE("Pane row rule: a Plane view belongs to the workspace in the settings") {
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "https://api.plane.so";
    cfg.PlaneWorkspaceSlug = "acme";
    cfg.JqlQuery = smatchet::named_view::BuildNamedQuery("Plane", {"WEB-7"}, "app.plane.so/acme");
    CHECK(PaneRowRule(cfg).Admits("WEB-7", "Plane@api.plane.so/acme"));
    cfg.PlaneWorkspaceSlug = "other";
    CHECK_FALSE(PaneRowRule(cfg).Admits("WEB-7", "Plane@api.plane.so/acme"));
}

TEST_CASE("Pane row rule: which rules are for the same view") {
    const PaneRowRule rule(GitHubConfig(NamedQuery()));
    PaneRowRule same(GitHubConfig(NamedQuery()));
    same.SetAbsent({"o/r#7"});
    CHECK(rule.SameView(same));
    CHECK_FALSE(rule.SameView(PaneRowRule()));
    TrackerConfig other = GitHubConfig(NamedQuery());
    other.GitHubOwner = "p";
    CHECK_FALSE(rule.SameView(PaneRowRule(other)));
    // One place, but another cache key: a rule kept from before would refuse every row of the new one.
    TrackerConfig respelled = GitHubConfig(NamedQuery());
    respelled.GitHubBaseUrl = "https://github.com";
    CHECK(PaneRowRule(respelled).Admits("o/r#7", "GitHub@github.com/o/r"));
    CHECK_FALSE(rule.SameView(PaneRowRule(respelled)));
}

TEST_CASE("Pane row rule: a Linear view belongs to the workspace of the API key") {
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearApiKey = "lin_api_first_user";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearWorkspaceUrl = "https://linear.app/acme"; // typed by hand: proves nothing
    cfg.JqlQuery = smatchet::named_view::BuildNamedQuery("Linear", {"ENG-7", "ENG-8"}, "linear.app/acme/eng");
    CHECK(smatchet::sync::ConfiguredPlace(cfg).empty());
    const PaneRowRule unknown(cfg);
    CHECK(unknown.Restricts());
    CHECK(unknown.IdsToRead(smatchet::cache_keys::TrackerCacheBackendKey(cfg)).empty());

    smatchet::linear_account::LinearAccount account =
        smatchet_tests::KnownLinearAccount("lin_api_first_user", "org-1", "user-1");
    account.WorkspaceUrlName = "Acme";
    cfg.LinearAccounts.push_back(account);
    CHECK(smatchet::sync::ConfiguredPlace(cfg) == "linear.app/acme/eng");
    const PaneRowRule rule(cfg);
    CHECK(rule.IdsToRead(smatchet::cache_keys::TrackerCacheBackendKey(cfg)) == Ids({"ENG-7", "ENG-8"}));
    CHECK(rule.IdsToRead("Linear@api.linear.app/eng").empty()); // rows that name no workspace

    cfg.LinearAccounts.back().WorkspaceUrlName = "other";
    CHECK(PaneRowRule(cfg).IdsToRead(smatchet::cache_keys::TrackerCacheBackendKey(cfg)).empty());
}
