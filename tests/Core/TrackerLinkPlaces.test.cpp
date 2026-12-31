// The places a pasted link may name, from the settings (Sync/TrackerLinkPlaces.h).

#include "../support/LinearTestAccounts.h"

#include "ConfigManager.h"
#include "Sync/TrackerLinkPlaces.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Tracker/TrackerLinkGesturePure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using namespace smatchet::tracker_links;
using smatchet::jira_links::SiteTable;
using smatchet::sync::BuildPlaces;

namespace {

TrackerConfig AllSetUp() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.GitHubPat = "pat";
    cfg.GitHubOwner = "Acme";
    cfg.GitHubRepo = "App";
    cfg.LinearApiKey = "key";
    cfg.LinearTeamKey = "ENG";
    smatchet::linear_account::LinearAccount account = smatchet_tests::KnownLinearAccount("key", "org-1", "user-1");
    account.WorkspaceUrlName = "Acme";
    cfg.LinearAccounts = {account};
    cfg.PlaneApiKey = "key";
    cfg.PlaneUrl = "https://api.plane.so";
    cfg.PlaneWorkspaceSlug = "acme";
    return cfg;
}

} // namespace

TEST_CASE("Tracker link places: one for each tracker that is set up") {
    const std::vector<Place> places = BuildPlaces(AllSetUp(), SiteTable());
    REQUIRE(places.size() == 3);
    CHECK(places[0].Kind == Tracker::GitHub);
    CHECK(places[0].Id == "github.com/acme/app");
    CHECK(places[0].Authority == "github.com");
    CHECK(places[0].KeyPrefix == "Acme/App#");
    CHECK(places[0].ApiAddress == "https://api.github.com");
    CHECK(places[1].Kind == Tracker::Linear);
    CHECK(places[1].Id == "linear.app/acme/eng");
    CHECK(places[1].Authority == "linear.app");
    CHECK(places[2].Kind == Tracker::Plane);
    CHECK(places[2].Id == "app.plane.so/acme");
    CHECK(places[2].Authority == "app.plane.so");
    for (const Place& place : places) {
        CHECK(place.Gap == PlaceGap::None);
        CHECK_FALSE(place.HostIsAlsoJira);
    }
    CHECK(BuildPlaces(TrackerConfig(), SiteTable()).empty());
}

TEST_CASE("Tracker link places: a tracker without its secret is not set up") {
    TrackerConfig cfg = AllSetUp();
    cfg.GitHubPat.clear();
    cfg.PlaneApiKey.clear();
    const std::vector<Place> places = BuildPlaces(cfg, SiteTable());
    REQUIRE(places.size() == 1);
    CHECK(places[0].Kind == Tracker::Linear);
}

TEST_CASE("Tracker link places: a setting that is missing") {
    TrackerConfig cfg = AllSetUp();
    SUBCASE("no repository") {
        cfg.GitHubRepo.clear();
        CHECK(BuildPlaces(cfg, SiteTable())[0].Gap == PlaceGap::Repository);
    }
    SUBCASE("an owner that cannot be one") {
        cfg.GitHubOwner = "acme/app";
        CHECK(BuildPlaces(cfg, SiteTable())[0].Gap == PlaceGap::Repository);
    }
    SUBCASE("an API key whose workspace Linear has not named; the typed address does not help") {
        cfg.LinearAccounts.clear();
        cfg.LinearWorkspaceUrl = "https://linear.app/acme";
        CHECK(BuildPlaces(cfg, SiteTable())[1].Gap == PlaceGap::LinearWorkspace);
        CHECK(BuildPlaces(cfg, SiteTable())[1].Id.empty());
    }
    SUBCASE("a team known by its id only") {
        cfg.LinearTeamKey.clear();
        cfg.LinearTeamId = "99999999-aaaa-bbbb-cccc-000000000001";
        CHECK(BuildPlaces(cfg, SiteTable())[1].Gap == PlaceGap::LinearTeamKey);
    }
}

TEST_CASE("Tracker link places: servers of one's own") {
    TrackerConfig cfg = AllSetUp();
    cfg.GitHubBaseUrl = "https://Git.corp.example:8443/api/v3/";
    cfg.PlaneUrl = "https://corp.example/plane/";
    std::vector<Place> places = BuildPlaces(cfg, SiteTable());
    CHECK(places[0].Authority == "git.corp.example:8443");
    CHECK(places[0].Id == "git.corp.example:8443/acme/app");
    CHECK(places[2].Authority == "corp.example");
    CHECK(places[2].Id == "corp.example/plane/acme");

    SiteTable jira;
    jira.Sites.resize(1);
    jira.Sites[0].Authority = "corp.example";
    places = BuildPlaces(cfg, jira);
    CHECK_FALSE(places[0].HostIsAlsoJira);
    CHECK(places[2].HostIsAlsoJira);

    // http, and addresses that are none: no link can be in such a place.
    for (const char* address : {"http://corp.example", "http://localhost:8080", "corp.example",
                                "https://user@corp.example", "https://corp.example/a%20b"}) {
        CAPTURE(address);
        cfg.GitHubBaseUrl = address;
        cfg.PlaneUrl = address;
        places = BuildPlaces(cfg, jira);
        REQUIRE(places.size() == 3);
        CHECK(places[0].Id.empty());
        CHECK(places[0].Authority.empty());
        CHECK(places[2].Id.empty());
        CHECK(places[2].Authority.empty());
        CHECK_FALSE(places[2].HostIsAlsoJira);
    }
}
