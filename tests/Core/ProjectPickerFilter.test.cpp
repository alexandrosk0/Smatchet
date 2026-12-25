#include <doctest/doctest.h>

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "Ui/SmatchetProjectPicker_detail.h"

#include <cstdint>
#include <string>
#include <vector>

using SmatchetProjectPicker::detail::AllProjectKey;
using SmatchetProjectPicker::detail::AllProjectPasses;
using SmatchetProjectPicker::detail::BuildProjectRows;
using SmatchetProjectPicker::detail::ContainsCi;
using SmatchetProjectPicker::detail::IdentityForCacheKey;
using SmatchetProjectPicker::detail::MakeRowLabel;
using SmatchetProjectPicker::detail::RecentEntryPasses;
using SmatchetProjectPicker::detail::RecentSeedKeys;

namespace {

FieldCatalogCache::CachedProjectEntry MakeEntry(const std::string& key, const std::string& backend,
                                                const std::string& endpoint) {
    FieldCatalogCache::CachedProjectEntry e;
    e.projectKey = key;
    e.backend = backend;
    e.endpoint = endpoint;
    return e;
}

RemoteProject MakeProject(const std::string& id, const std::string& key, const std::string& displayName) {
    RemoteProject p;
    p.id = id;
    p.key = key;
    p.displayName = displayName;
    return p;
}

} // namespace

TEST_CASE("ContainsCi is case-insensitive and empty-needle matches" * doctest::test_suite("[ui]")) {
    CHECK(ContainsCi("HelloWorld", "world"));
    CHECK(ContainsCi("HelloWorld", "HELLO"));
    CHECK(ContainsCi("anything", ""));
    CHECK_FALSE(ContainsCi("abc", "xyz"));
    CHECK(ContainsCi("\xCE\xA0\xCF\x81\xCF\x8C\xCE\xB3\xCF\x81\xCE\xB1\xCE\xBC\xCE\xBC\xCE\xB1",
                     "\xCE\xA0\xCE\xA1\xCE\x8C")); // Πρόγραμμα / ΠΡΌ
    CHECK(ContainsCi("\xD0\x9F\xD1\x80\xD0\xBE\xD0\xB5\xD0\xBA\xD1\x82", "\xD0\xBF\xD0\xA0\xD0\x9E")); // Проект / пРО
}

TEST_CASE("RecentEntryPasses rejects empty key" * doctest::test_suite("[ui]")) {
    CHECK_FALSE(RecentEntryPasses(MakeEntry("", "Jira", "ep"), "Jira", "ep", ""));
}

TEST_CASE("RecentEntryPasses filters on backend mismatch" * doctest::test_suite("[ui]")) {
    CHECK_FALSE(RecentEntryPasses(MakeEntry("PROJ", "Plane", "ep"), "Jira", "ep", ""));
    CHECK(RecentEntryPasses(MakeEntry("PROJ", "Jira", "ep"), "Jira", "ep", ""));
}

TEST_CASE("RecentEntryPasses treats empty entry backend/endpoint as wildcard" * doctest::test_suite("[ui]")) {
    CHECK(RecentEntryPasses(MakeEntry("PROJ", "", ""), "Jira", "ep", ""));
}

TEST_CASE("RecentEntryPasses empty filter backend/endpoint disables that filter" * doctest::test_suite("[ui]")) {
    CHECK(RecentEntryPasses(MakeEntry("PROJ", "Plane", "other"), "", "", ""));
}

TEST_CASE("RecentEntryPasses filters on endpoint mismatch" * doctest::test_suite("[ui]")) {
    CHECK_FALSE(RecentEntryPasses(MakeEntry("PROJ", "Jira", "epA"), "Jira", "epB", ""));
}

TEST_CASE("RecentEntryPasses filters on search text" * doctest::test_suite("[ui]")) {
    CHECK_FALSE(RecentEntryPasses(MakeEntry("PROJ", "Jira", "ep"), "Jira", "ep", "zzz"));
    CHECK(RecentEntryPasses(MakeEntry("PROJ", "Jira", "ep"), "Jira", "ep", "pro"));
}

TEST_CASE("RecentSeedKeys: this tracker's listed saved-catalog projects, most recently used first, capped" *
          doctest::test_suite("[ui]")) {
    std::vector<FieldCatalogCache::CachedProjectEntry> entries;
    const auto add = [&entries](const char* key, const char* backend, const char* endpoint, std::int64_t used) {
        FieldCatalogCache::CachedProjectEntry e = MakeEntry(key, backend, endpoint);
        e.lastUsedUnix = used;
        entries.push_back(e);
    };
    add("OLD", "Jira", "ep", 10);
    add("NEW", "Jira", "ep", 40);
    add("OTHER", "Plane", "ep", 50); // another tracker kind
    add("ELSE", "Jira", "epB", 60);  // another instance
    add("MID", "Jira", "ep", 30);
    add("NEW", "Jira", "ep", 20); // the same key again: listed once, at its newest use
    add("", "Jira", "ep", 70);    // no key

    const std::vector<std::string> listed{"OLD", "MID", "NEW", "ELSE", "OTHER", "UNSAVED"};
    CHECK(RecentSeedKeys(entries, "Jira", "ep", listed, 5) == std::vector<std::string>{"NEW", "MID", "OLD"});
    CHECK(RecentSeedKeys(entries, "Jira", "ep", listed, 2) == std::vector<std::string>{"NEW", "MID"});
    CHECK(RecentSeedKeys(entries, "Jira", "ep", listed, 0).empty());
    CHECK(RecentSeedKeys({}, "Jira", "ep", listed, 5).empty());
    // A saved-catalog project the tracker's own list does not hold is never taken, and does not use up the cap.
    CHECK(RecentSeedKeys(entries, "Jira", "ep", {"OLD", "MID"}, 1) == std::vector<std::string>{"MID"});
    CHECK(RecentSeedKeys(entries, "Jira", "ep", {}, 5).empty());
}

TEST_CASE("AllProjectKey uses id for Plane, key otherwise" * doctest::test_suite("[ui]")) {
    CHECK(AllProjectKey(MakeProject("uuid-1", "KEY", "Name"), "Plane") == "uuid-1");
    CHECK(AllProjectKey(MakeProject("uuid-1", "KEY", "Name"), "Jira") == "KEY");
}

TEST_CASE("AllProjectPasses rejects empty key" * doctest::test_suite("[ui]")) {
    CHECK_FALSE(AllProjectPasses("", MakeProject("id", "", "Name"), ""));
}

TEST_CASE("AllProjectPasses matches key or display name on filter" * doctest::test_suite("[ui]")) {
    RemoteProject p = MakeProject("id", "ABC", "Widget Service");
    CHECK(AllProjectPasses("ABC", p, "abc"));
    CHECK(AllProjectPasses("ABC", p, "widget"));
    CHECK_FALSE(AllProjectPasses("ABC", p, "nomatch"));
    CHECK(AllProjectPasses("ABC", p, ""));
    // Words in any order, each in the key or the name.
    CHECK(AllProjectPasses("ABC", p, "service widget"));
    CHECK(AllProjectPasses("ABC", p, "SERVICE abc"));
    CHECK_FALSE(AllProjectPasses("ABC", p, "service nomatch"));
    CHECK(RecentEntryPasses(MakeEntry("ALPHA-BETA", "Jira", "ep"), "Jira", "ep", "beta alpha"));
}

TEST_CASE("MakeRowLabel formats Jira and Plane rows" * doctest::test_suite("[ui]")) {
    CHECK(MakeRowLabel(MakeProject("id", "PROJ", "Project X"), "Jira") == "PROJ \xE2\x80\x94 Project X");
    CHECK(MakeRowLabel(MakeProject("id", "PROJ", ""), "Jira") == "PROJ");
    CHECK(MakeRowLabel(MakeProject("id", "", "Plane Proj"), "Plane") == "Plane Proj");
    CHECK(MakeRowLabel(MakeProject("uuid-only", "", ""), "Plane") == "uuid-only");
}

TEST_CASE("IdentityForCacheKey reads the focused tracker's connection, not the active one's" *
          doctest::test_suite("[ui]")) {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "one.atlassian.net";
    cfg.Email = "me@example.com";
    cfg.PlaneUrl = "https://plane.example";
    cfg.PlaneWorkspaceSlug = "team";
    JiraBackendInstance first;
    first.Domain = "one.atlassian.net";
    JiraBackendInstance second;
    second.Domain = "https://two.atlassian.net";
    cfg.JiraBackends = {first, second};

    SUBCASE("the active tracker, and a pane without a key") {
        const std::string activeKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
        CHECK(IdentityForCacheKey(cfg, activeKey).endpoint == "one.atlassian.net");
        CHECK(IdentityForCacheKey(cfg, std::string()).backend == "Jira");
    }
    SUBCASE("a Plane pane under a Jira configuration") {
        const auto id = IdentityForCacheKey(cfg, "Plane@plane.example/team");
        CHECK(id.backend == "Plane");
        CHECK(id.endpoint == "https://plane.example|team");
    }
    SUBCASE("a pane on another Jira site: that site's domain as configured") {
        const auto id = IdentityForCacheKey(cfg, "Jira@two.atlassian.net#0123456789ab");
        CHECK(id.backend == "Jira");
        CHECK(id.endpoint == "https://two.atlassian.net");
        CHECK(IdentityForCacheKey(cfg, "Jira@two.atlassian.net").endpoint == "https://two.atlassian.net");
    }
    SUBCASE("a Plane workspace that is no longer the configured one never matches the configured one") {
        const auto id = IdentityForCacheKey(cfg, "Plane@old.example/team");
        CHECK(id.backend == "Plane");
        CHECK_FALSE(
            RecentEntryPasses(MakeEntry("PROJ", "Plane", "https://plane.example|team"), id.backend, id.endpoint, ""));
        CHECK_FALSE(IdentityForCacheKey(cfg, "Jira:two.atlassian.net").endpoint == "one.atlassian.net");
        CHECK(IdentityForCacheKey(cfg, "Jira").endpoint == "one.atlassian.net"); // no instance named
        CHECK(IdentityForCacheKey(cfg, "Plane").endpoint == "https://plane.example|team");
    }
    SUBCASE("a site no longer configured never matches the active one") {
        CHECK(IdentityForCacheKey(cfg, "Jira@gone.atlassian.net#0123456789ab").endpoint == "gone.atlassian.net");
    }
}

TEST_CASE("BuildProjectRows lists the tracker's projects, then its saved ones not listed" *
          doctest::test_suite("[ui]")) {
    const std::vector<RemoteProject> projects = {MakeProject("1", "PROJ", "Project"), MakeProject("2", "", "No key")};
    const std::vector<FieldCatalogCache::CachedProjectEntry> saved = {
        MakeEntry("PROJ", "Jira", "ep"), MakeEntry("OLD", "Jira", "ep"), MakeEntry("ELSE", "Jira", "other")};

    const auto rows = BuildProjectRows(projects, saved, "Jira", "ep");
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].Key == "PROJ");
    CHECK(rows[0].Label == MakeRowLabel(projects[0], "Jira"));
    CHECK(rows[1].Key == "OLD");

    // A Plane pane keys its rows on the id, so a project without a key is listed.
    const auto planeRows = BuildProjectRows(projects, {}, "Plane", "ep");
    REQUIRE(planeRows.size() == 2);
    CHECK(planeRows[1].Key == "2");
    CHECK(planeRows[1].Label == "No key");
}

TEST_CASE("ProjectRowCache follows every list, freshness and tracker change, and rebuilds for nothing else" *
          doctest::test_suite("[ui]")) {
    using SmatchetProjectPicker::detail::ProjectRowCache;
    using SmatchetProjectPicker::detail::Revisioned;
    Revisioned<std::vector<RemoteProject>> projects;
    Revisioned<std::vector<FieldCatalogCache::CachedProjectEntry>> saved;
    FieldCatalogCache::FieldCatalogIndexIdentity tracker;
    tracker.backend = "Jira";
    tracker.endpoint = "ep";
    ProjectRowCache cache;
    CHECK(cache.Rows(projects, saved, true, tracker).empty());

    projects.Set({MakeProject("1", "PROJ", "Project")});
    REQUIRE(cache.Rows(projects, saved, true, tracker).size() == 1);
    const auto* built = cache.Rows(projects, saved, true, tracker).data();
    CHECK(cache.Rows(projects, saved, true, tracker).data() == built); // unchanged: the same rows

    saved.Set({MakeEntry("OLD", "Jira", "ep"), MakeEntry("ELSE", "Jira", "other")});
    REQUIRE(cache.Rows(projects, saved, true, tracker).size() == 2);
    CHECK(cache.Rows(projects, saved, true, tracker)[1].Key == "OLD");

    tracker.endpoint = "other";
    CHECK(cache.Rows(projects, saved, true, tracker)[1].Key == "ELSE");

    REQUIRE(cache.Rows(projects, saved, false, tracker).size() == 1);
    CHECK(cache.Rows(projects, saved, false, tracker)[0].Key == "ELSE");

    projects.Set({MakeProject("2", "NEXT", "Next")}); // same count, other content
    CHECK(cache.Rows(projects, saved, true, tracker)[0].Key == "NEXT");
    projects.Set({});
    CHECK(cache.Rows(projects, saved, true, tracker).size() == 1);
}
