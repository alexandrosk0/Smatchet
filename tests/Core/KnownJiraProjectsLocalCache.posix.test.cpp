// KnownJiraProjects over the real local cache (work item 02, design C10.3). The fakes test proves the reader's rules;
// this proves the keys line up: the ticket ids and the saved project list are found under the cache key
// `cache_keys::JiraSiteCacheKey` gives each configured site, which is the key sync and the project picker write under.

#include "Config/CacheBackendKeyPure.h"
#include "KnownJiraProjects.h"
#include "LocalCacheManager.h"
#include "LookupPayloadsPure.h"
#include "../support/SqliteMemFixture.h"

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

namespace {

TrackerConfig TwoSiteConfig() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "acme.atlassian.net";
    cfg.Email = "me@example.invalid";
    cfg.ApiToken = "tok";
    JiraBackendInstance first;
    first.Domain = "acme.atlassian.net";
    first.Email = "me@example.invalid";
    first.ApiToken = "tok";
    JiraBackendInstance second;
    second.Domain = "other.atlassian.net";
    second.Email = "other@example.invalid";
    second.ApiToken = "tok2";
    cfg.JiraBackends = {first, second};
    cfg.ActiveJiraDomain = "acme.atlassian.net";
    return cfg;
}

std::shared_ptr<LocalCacheManager> Borrow(smatchet_tests::SqliteMemFixture& fx) {
    return std::shared_ptr<LocalCacheManager>(fx.Get(), [](LocalCacheManager*) {}); // the fixture owns it
}

std::vector<std::string> ProjectsOf(const smatchet::known_projects::Job& job, const std::string& authority) {
    for (const smatchet::jira_links::SiteProjects& entry : job.Sites) {
        if (entry.Authority == authority) {
            return entry.Projects;
        }
    }
    return {"<no entry>"};
}

smatchet::known_projects::Request RequestFor(const TrackerConfig& cfg, const std::shared_ptr<LocalCacheManager>& cache,
                                             const std::vector<std::string>& projects) {
    smatchet::known_projects::Request request;
    for (const JiraBackendInstance& site : cfg.JiraBackends) {
        smatchet::known_projects::SiteRef ref;
        ref.Authority = smatchet::jira_links::ConfiguredSiteAuthority(site.Domain);
        ref.CacheBackendKey = smatchet::cache_keys::JiraSiteCacheKey(cfg, site.Domain);
        ref.Active = site.Domain == cfg.ActiveJiraDomain;
        request.Sites.push_back(ref);
    }
    request.Projects = projects;
    request.Lookups = cache;
    request.Tickets = cache;
    return request;
}

} // namespace

TEST_SUITE("KnownJiraProjectsLocalCache") {

    TEST_CASE("cached tickets and the saved project list are found under each site's own cache key") {
        smatchet_tests::SqliteMemFixture fx;
        const std::shared_ptr<LocalCacheManager> cache = Borrow(fx);
        const TrackerConfig cfg = TwoSiteConfig();
        const std::string firstKey = smatchet::cache_keys::JiraSiteCacheKey(cfg, "acme.atlassian.net");
        const std::string secondKey = smatchet::cache_keys::JiraSiteCacheKey(cfg, "other.atlassian.net");
        REQUIRE(firstKey != secondKey);

        CachedTicket ticket;
        ticket.id = "BLOOP-12";
        cache->SaveTicket(firstKey, ticket);
        RemoteProject saved;
        saved.id = "1";
        saved.key = "OTHERP";
        saved.displayName = "Other project";
        REQUIRE(cache->UpsertLookup(secondKey, smatchet::lookup::kProjectsKind, smatchet::lookup::kProjectsKey,
                                    smatchet::lookup::SerializeProjects({saved})));

        smatchet::known_projects::Job job;
        smatchet::known_projects::Read(RequestFor(cfg, cache, {"BLOOP", "OTHERP", "NOPE"}), job);
        CHECK(job.Done.load());
        CHECK_FALSE(job.ReadFailed);
        CHECK(ProjectsOf(job, "acme.atlassian.net") == std::vector<std::string>{"BLOOP"});
        CHECK(ProjectsOf(job, "other.atlassian.net") == std::vector<std::string>{"OTHERP"});
    }

    TEST_CASE("offline, the same local data decides and nothing is requested") {
        smatchet_tests::SqliteMemFixture fx;
        const std::shared_ptr<LocalCacheManager> cache = Borrow(fx);
        const TrackerConfig cfg = TwoSiteConfig();
        CachedTicket ticket;
        ticket.id = "BLOOP-1";
        cache->SaveTicket(smatchet::cache_keys::JiraSiteCacheKey(cfg, "acme.atlassian.net"), ticket);

        smatchet::known_projects::Request request = RequestFor(cfg, cache, {"BLOOP"});
        request.Offline = true;
        smatchet::known_projects::Job job;
        smatchet::known_projects::Read(request, job);
        CHECK(job.Offline);
        CHECK_FALSE(job.LiveAsked.load());
        CHECK(ProjectsOf(job, "acme.atlassian.net") == std::vector<std::string>{"BLOOP"});
    }

    TEST_CASE("a ticket cached under another account of the same site does not count") {
        smatchet_tests::SqliteMemFixture fx;
        const std::shared_ptr<LocalCacheManager> cache = Borrow(fx);
        TrackerConfig cfg = TwoSiteConfig();
        const std::string wrongAccount = smatchet::cache_keys::JiraSiteCacheKey(cfg, "acme.atlassian.net");
        cfg.Email = "someone.else@example.invalid"; // the live account is another one now
        cfg.JiraBackends[0].Email = "someone.else@example.invalid";
        REQUIRE(smatchet::cache_keys::JiraSiteCacheKey(cfg, "acme.atlassian.net") != wrongAccount);
        CachedTicket ticket;
        ticket.id = "BLOOP-1";
        cache->SaveTicket(wrongAccount, ticket);

        smatchet::known_projects::Job job;
        smatchet::known_projects::Read(RequestFor(cfg, cache, {"BLOOP"}), job);
        CHECK(ProjectsOf(job, "acme.atlassian.net").empty());
    }

} // TEST_SUITE
