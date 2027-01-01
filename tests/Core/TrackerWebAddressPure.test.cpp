// The place a named view belongs to: what counts as the same server, and which settings give no place at all.

#include "TrackerWebAddressPure.h"

#include <doctest/doctest.h>

#include <string>

using namespace smatchet::web_address;

TEST_CASE("Web address: the pages of a GitHub and a Plane server") {
    CHECK(GitHubWebHost("https://api.github.com") == "https://github.com");
    CHECK(GitHubWebHost("https://git.acme.com/api/v3") == "https://git.acme.com");
    CHECK(GitHubWebHost("https://git.acme.com") == "https://git.acme.com");
    CHECK(NormalizePlaneWebBase(" https://api.plane.so/ ") == "https://app.plane.so");
    CHECK(NormalizePlaneWebBase("https://APP.plane.so:443/acme/projects") == "https://app.plane.so:443");
    CHECK(NormalizePlaneWebBase("https://plane.acme.com/base//") == "https://plane.acme.com/base");
    CHECK(NormalizePlaneWebBase("plane.acme.com") == "plane.acme.com");
    CHECK(NormalizePlaneWebBase("").empty());
}

TEST_CASE("Web address: a GitHub server with data residency has its API on a host of its own (#3587)") {
    CHECK(GitHubWebHost("https://api.octo.ghe.com") == "https://octo.ghe.com");
    CHECK(GitHubWebHost("https://API.Octo.GHE.com") == "https://octo.ghe.com");
    CHECK(GitHubPlaceId("https://api.octo.ghe.com/", "acme", "app") == "octo.ghe.com/acme/app");
    // The address decides which links are the user's own, so no other host may be taken for one.
    for (const char* address :
         {"https://api.ghe.com", "https://api..ghe.com", "https://api.a.b.ghe.com", "https://apix.octo.ghe.com",
          "https://octo.ghe.com", "https://api.octoghe.com", "https://api.octo.ghe.com.evil.example",
          "https://api.octo.ghe.com:8443", "https://api.octo.ghe.com/x", "https://evil@api.octo.ghe.com",
          "https://api.ev/il.ghe.com", "https://api.ev@il.ghe.com", "https://api.ev?il.ghe.com",
          "http://api.octo.ghe.com", "api.octo.ghe.com"}) {
        CAPTURE(address);
        CHECK(GitHubWebHost(address) == address);
    }
}

TEST_CASE("Web address: a repository as a place") {
    CHECK(GitHubPlaceId("https://api.github.com", "Acme", "App.js") == "github.com/acme/app.js");
    CHECK(GitHubPlaceId("https://API.github.com/", "acme", "app") == "github.com/acme/app");
    CHECK(GitHubPlaceId("https://Git.acme.com:8443/api/v3", "acme", "app") == "git.acme.com:8443/acme/app");
    CHECK(GitHubPlaceId("http://127.0.0.1:81", "o", "r") == "127.0.0.1:81/o/r");
    for (const char* address : {"", "api.github.com", "ftp://git.acme.com", "https://", "https://user@git.acme.com",
                                "https://git.acme.com?x=1", "https://git.acme.com#x", "https://git%2eacme.com",
                                "https://git.acme.com/a//b", "https://git.acme.com/../b", "https://git.acme.com/a?b",
                                "https://git.acme.com\\x", "https://git.acme.com."}) {
        CAPTURE(address);
        CHECK(GitHubPlaceId(address, "acme", "app").empty());
    }
    for (const char* name : {"", ".", "..", "a/b", "a b", "a%2f", "a\"b", "\xC3\xA9"}) {
        CAPTURE(name);
        CHECK(GitHubPlaceId("https://api.github.com", name, "app").empty());
        CHECK(GitHubPlaceId("https://api.github.com", "acme", name).empty());
    }
}

TEST_CASE("Web address: a Plane workspace as a place") {
    CHECK(PlanePlaceId("https://api.plane.so", "Acme") == "app.plane.so/acme");
    CHECK(PlanePlaceId("https://app.plane.so/acme/projects", "acme") == "app.plane.so/acme");
    CHECK(PlanePlaceId("https://plane.acme.com:81/Plane/", "acme") == "plane.acme.com:81/Plane/acme");
    // The case of a path can matter on a server, so two spellings are two places.
    CHECK(PlanePlaceId("https://plane.acme.com/plane", "a") != PlanePlaceId("https://plane.acme.com/Plane", "a"));
    CHECK(PlanePlaceId("https://plane.acme.com/plane", "a") != PlanePlaceId("https://plane.acme.com/planes", "a"));
    CHECK(PlanePlaceId("https://plane.acme.com", "").empty());
    CHECK(PlanePlaceId("https://plane.acme.com", "a/b").empty());
    CHECK(PlanePlaceId("https://plane.acme.com", "a.b").empty());
    CHECK(PlanePlaceId("", "acme").empty());
}

TEST_CASE("Web address: a Linear team as a place") {
    CHECK(LinearPlaceId("https://linear.app/Acme/", "ENG") == "linear.app/acme/eng");
    CHECK(LinearPlaceId("https://linear.app/acme", "eng") == "linear.app/acme/eng");
    for (const char* address : {"", "https://linear.app/", "https://linear.app/acme/team/ENG", "https://evil.app/acme/",
                                "https://api.linear.app/acme/", "linear.app/acme"}) {
        CAPTURE(address);
        CHECK(LinearPlaceId(address, "ENG").empty());
    }
    for (const char* team : {"", "E/G", "E G", "ENG-1", "E.G"}) {
        CAPTURE(team);
        CHECK(LinearPlaceId("https://linear.app/acme/", team).empty());
    }
}
