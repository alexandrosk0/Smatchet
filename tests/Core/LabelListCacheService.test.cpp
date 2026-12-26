// LabelListCacheService (Quality Pillar 6): the tracker's own label list behind the labels suggestions, cached per
// (tracker, project) or per site, saved to the lookup cache and offered offline. FakeEditMetaDeps runs launched work
// inline, so no thread, AppController, ImGui or SQLite is involved.

#include "../support/FakeEditMetaDeps.h"
#include "../support/FakeLookupCache.h"
#include "../support/FakeTrackerClient.h"

#include "LabelListCacheService.h"
#include "LookupPayloadsPure.h"
#include "OfflineFirstPure.h"

#include <doctest/doctest.h>

#include <chrono>
#include <memory>
#include <string>
#include <vector>

using smatchet::offline::DataFreshness;
using smatchet_tests::FakeEditMetaDeps;
using Names = std::vector<std::string>;

TEST_SUITE("LabelListCacheService") {
    TEST_CASE("a tracker without a label list is never asked") {
        FakeEditMetaDeps deps;
        LabelListCacheService svc(deps);
        CHECK(svc.LabelsFor("ABC").labels == nullptr);
        CHECK(svc.LabelsFor("ABC").freshness == DataFreshness::Fresh); // nothing to wait for, so no cue
        CHECK(deps.LaunchBackgroundTaskCalls == 0);
        deps.BackendImpl.reset();
        CHECK(svc.LabelsFor("ABC").labels == nullptr);
    }

    TEST_CASE("a site-wide list is fetched once and serves every project") {
        FakeEditMetaDeps deps;
        deps.Fake()->SetLabelList({"perf", "ui"}, /*perProject=*/false);
        LabelListCacheService svc(deps);
        const auto labels = svc.LabelsFor("ABC").labels;
        REQUIRE(labels != nullptr);
        CHECK(*labels == Names{"perf", "ui"});
        CHECK(svc.LabelsFor("XYZ").labels == labels);
        CHECK(svc.LabelsFor("").labels == labels);
        CHECK(deps.Fake()->FetchLabelsKeys().size() == 1);
    }

    TEST_CASE("a per-project list is fetched per project, and not before one is known") {
        FakeEditMetaDeps deps;
        deps.Fake()->SetLabelList({"bug"}, /*perProject=*/true);
        LabelListCacheService svc(deps);
        CHECK(svc.LabelsFor("").labels == nullptr);
        CHECK(svc.LabelsFor("own/a").labels != nullptr);
        CHECK(svc.LabelsFor("own/b").labels != nullptr);
        CHECK(svc.LabelsFor("own/a").labels != nullptr);
        CHECK(deps.Fake()->FetchLabelsKeys() == Names{"own/a", "own/b"});
    }

    TEST_CASE("the list belongs to one tracker instance") {
        FakeEditMetaDeps deps;
        deps.Fake()->SetLabelList({"one"}, false);
        LabelListCacheService svc(deps);
        REQUIRE(svc.LabelsFor("ABC").labels != nullptr);
        deps.CacheBackendKeyImpl = "Jira@other";
        deps.Fake()->SetLabelList({"two"}, false);
        const auto other = svc.LabelsFor("ABC").labels;
        REQUIRE(other != nullptr);
        CHECK(*other == Names{"two"});
        deps.CacheBackendKeyImpl = "Jira";
        CHECK(*svc.LabelsFor("ABC").labels == Names{"one"});
    }

    TEST_CASE("a live list is saved, and offered offline in the next session") {
        const auto store = std::make_shared<FakeLookupCache>();
        {
            FakeEditMetaDeps deps;
            deps.LookupCacheImpl = store;
            deps.Fake()->SetLabelList({"bug", "ui"}, true);
            LabelListCacheService svc(deps);
            REQUIRE(svc.LabelsFor("own/a").labels != nullptr);
        }
        FakeEditMetaDeps deps;
        deps.LookupCacheImpl = store;
        deps.ConnectivityImpl = TrackerConnectivityState::TransportDown;
        deps.Fake()->SetLabelList({"unreachable"}, true);
        LabelListCacheService svc(deps);
        const auto saved = svc.LabelsFor("own/a").labels;
        REQUIRE(saved != nullptr);
        CHECK(*saved == Names{"bug", "ui"});
        CHECK(svc.LabelsFor("own/b").labels == nullptr);
        CHECK(svc.LabelsFor("own/a").freshness == DataFreshness::CachedOffline);
        CHECK(svc.LabelsFor("own/b").freshness == DataFreshness::UnavailableNoCache);
        CHECK(deps.Fake()->FetchLabelsKeys().empty()); // offline: no request
    }

    TEST_CASE("a failed fetch keeps the saved list, backs off, and retries once the tracker is back") {
        const auto store = std::make_shared<FakeLookupCache>();
        store->UpsertLookup("Jira", smatchet::lookup::kLabelsKind, smatchet::lookup::kSiteLabelsKey,
                            smatchet::lookup::SerializeLabels({"saved"}));
        FakeEditMetaDeps deps;
        deps.LookupCacheImpl = store;
        deps.Fake()->SetLabelList({"live"}, false);
        deps.Fake()->SetLabelListError("no route");
        LabelListCacheService svc(deps);
        for (int frame = 0; frame < 3; ++frame) {
            const auto labels = svc.LabelsFor("ABC").labels;
            REQUIRE(labels != nullptr);
            CHECK(*labels == Names{"saved"});
        }
        CHECK(deps.Fake()->FetchLabelsKeys().size() == 1);
        const LabelListLookup failed = svc.LabelsFor("ABC");
        CHECK(failed.freshness == DataFreshness::CachedStale);
        CHECK(failed.lastError == "no route");

        deps.Fake()->SetLabelList({"live"}, false);
        svc.OnConnectivityRecovered();
        CHECK(*svc.LabelsFor("ABC").labels == Names{"live"});
        CHECK(svc.LabelsFor("ABC").freshness == DataFreshness::Fresh);
        CHECK(svc.LabelsFor("ABC").lastError.empty());
    }

    TEST_CASE("a failed fetch with nothing saved says so") {
        FakeEditMetaDeps deps;
        deps.Fake()->SetLabelList({}, false);
        deps.Fake()->SetLabelListError("no route");
        LabelListCacheService svc(deps);
        const LabelListLookup failed = svc.LabelsFor("ABC");
        CHECK(failed.labels == nullptr);
        CHECK(failed.freshness == DataFreshness::UnavailableNoCache);
        CHECK(failed.lastError == "no route");
    }
}

TEST_CASE("LookupPayloadsPure: labels round-trip, and an unreadable payload is refused") {
    const Names labels{"ui", u8"été", "good first issue"};
    Names back;
    REQUIRE(smatchet::lookup::ParseLabels(smatchet::lookup::SerializeLabels(labels), back));
    CHECK(back == labels);
    CHECK(smatchet::lookup::ParseLabels(R"(["a",1,""])", back));
    CHECK(back == Names{"a"});
    CHECK_FALSE(smatchet::lookup::ParseLabels("{}", back));
    CHECK_FALSE(smatchet::lookup::ParseLabels("[", back));
}
