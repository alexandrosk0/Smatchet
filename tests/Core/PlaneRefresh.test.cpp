// What a Plane view costs to refresh, and when its list may count as complete. The site below pages as Plane's
// open-source edition does (apps/api/plane/utils/paginator.py): by offset, over a list that can change in between.

#include "JiraCatalogHttpFixture.h"
#include "PlaneClient.h"
#include "TimeNowPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

namespace {

const char* const kProject = "11111111-aaaa-bbbb-cccc-000000000001";
const std::string kProjects = "/api/v1/workspaces/ws/projects/";
const std::string kStates = kProjects + kProject + "/states/";
const std::string kItems = kProjects + kProject + "/work-items/";

// `secondsAgo` as Plane writes a time for a user whose time zone is two hours ahead of UTC.
std::string Ago(long long secondsAgo) {
    const std::time_t at = static_cast<std::time_t>(TimeNowPure::NowUnixSeconds() - secondsAgo + 7200);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &at);
#else
    gmtime_r(&at, &parts);
#endif
    char text[40];
    std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%S.123456+02:00", &parts);
    return text;
}

nlohmann::json Item(int number, long long createdAgo, long long updatedAgo) {
    char id[40];
    std::snprintf(id, sizeof id, "99999999-aaaa-bbbb-cccc-%012d", number);
    nlohmann::json item = nlohmann::json::object();
    item["id"] = id;
    item["sequence_id"] = number;
    item["name"] = "Issue " + std::to_string(number);
    item["created_at"] = Ago(createdAgo);
    item["updated_at"] = Ago(updatedAgo);
    return item;
}

std::size_t CountOf(const std::vector<CachedTicket>& rows, const std::string& key) {
    return static_cast<std::size_t>(
        std::count_if(rows.begin(), rows.end(), [&key](const CachedTicket& row) { return row.id == key; }));
}

struct PlaneSite {
    TrackerConfig Config;
    ViewsStore Views;
    std::vector<nlohmann::json> Items;                  // newest first, the server's own order
    bool KnowsOrder = true;                             // false: a server that ignores order_by
    std::function<void(std::size_t page)> BeforePage;   // may change Items
    std::vector<httplib::Params> Asked;                 // one per page read
    std::function<void(nlohmann::json& answer)> Tamper; // the last word on an answer
    JiraCatalogHttpFixture Fixture;                     // after what its thread uses, so it stops first
    PlaneClient Client;

    PlaneSite() {
        Config.TrackerType = "Plane";
        Config.PlaneUrl = "http://127.0.0.1:" + std::to_string(Fixture.Port());
        Config.PlaneWorkspaceSlug = "ws";
        Config.PlaneApiKey = "fixture-key";
        Config.JqlQuery = std::string(R"({"project_id":")") + kProject + "\"}";
        nlohmann::json project = nlohmann::json::object();
        project["id"] = kProject;
        project["identifier"] = "SMT";
        project["name"] = "Smatchet";
        nlohmann::json projects = nlohmann::json::object();
        projects["results"].push_back(project);
        Fixture.ScriptJson(kProjects, projects);
        nlohmann::json states = nlohmann::json::object();
        states["results"] = nlohmann::json::array();
        Fixture.ScriptJson(kStates, states);
        Fixture.ScriptHandler(kItems, [this](const httplib::Request& request) { return Page(request); });
    }

    // Issues 1 to `count`, issue `count` the newest. None changed after it was created.
    void Fill(int count) {
        for (int number = count; number >= 1; --number) {
            const long long age = 100000LL + (count - number) * 60LL;
            Items.push_back(Item(number, age, age));
        }
    }

    void Touch(int number, long long updatedAgo) {
        for (nlohmann::json& item : Items) {
            if (item["sequence_id"] == number) {
                item["updated_at"] = Ago(updatedAgo);
            }
        }
    }

    void Remove(int number) {
        Items.erase(std::remove_if(Items.begin(), Items.end(),
                                   [number](const nlohmann::json& item) { return item["sequence_id"] == number; }),
                    Items.end());
    }

    nlohmann::json Page(const httplib::Request& request) {
        Asked.push_back(request.params);
        const std::string cursor = request.get_param_value("cursor");
        const std::size_t page = cursor.empty() ? 0 : std::stoul(cursor.substr(cursor.find(':') + 1));
        const std::size_t size = std::stoul(request.get_param_value("per_page"));
        if (BeforePage) {
            BeforePage(page);
        }
        std::vector<nlohmann::json> rows = Items;
        if (KnowsOrder && request.get_param_value("order_by") == "-updated_at") {
            std::stable_sort(rows.begin(), rows.end(), [](const nlohmann::json& a, const nlohmann::json& b) {
                return a["updated_at"].get<std::string>() > b["updated_at"].get<std::string>();
            });
        }
        nlohmann::json answer = nlohmann::json::object();
        answer["results"] = nlohmann::json::array();
        for (std::size_t i = page * size; i < rows.size() && i < (page + 1) * size; ++i) {
            answer["results"].push_back(rows[i]);
        }
        answer["total_count"] = rows.size();
        answer["next_page_results"] = (page + 1) * size < rows.size();
        answer["next_cursor"] = std::to_string(size) + ":" + std::to_string(page + 1) + ":0";
        if (Tamper) {
            Tamper(answer);
        }
        return answer;
    }

    Result<std::vector<CachedTicket>, TrackerError> Changed() {
        return Client.FetchIssuesChangedSince(Config, Views, std::chrono::seconds(300), {});
    }

    struct Grid {
        std::vector<CachedTicket> Rows;
        bool Full = false;
        std::string Warning;
    };
    Grid Load() {
        Grid grid;
        std::string error;
        grid.Rows = Client.FetchIssues(&grid.Full, &Config, &Views, &error, &grid.Warning);
        CHECK(error.empty());
        return grid;
    }
};

} // namespace

TEST_CASE("Plane refresh: the change check") {
    PlaneSite plane;
    plane.Fill(350);
    plane.Touch(3, 60);
    const auto changed = plane.Changed();
    REQUIRE(changed.has_value());
    CHECK(changed.value().size() == 350);
    CHECK(plane.Asked.size() == 4); // the whole project
}

TEST_CASE("Plane refresh: the keys of a view") {
    PlaneSite plane;
    plane.Fill(150);
    const auto keys = plane.Client.FetchIssueKeysForView(plane.Config, plane.Views);
    REQUIRE(keys.has_value());
    CHECK(keys.value().size() == 150);
    CHECK(plane.Asked.front().count("fields") == 0); // every field of every issue
    CHECK(plane.Fixture.RequestCount(kStates) == 1);
}

TEST_CASE("Plane refresh: a list that changes while it is read") {
    PlaneSite plane;
    plane.Fill(150);
    SUBCASE("an issue is deleted") {
        plane.BeforePage = [&plane](std::size_t page) {
            if (page == 1) {
                plane.Remove(150);
            }
        };
        const PlaneSite::Grid grid = plane.Load();
        CHECK(grid.Rows.size() == 149);
        CHECK(CountOf(grid.Rows, "SMT-50") == 0); // it moved to the page read before
        CHECK(grid.Full);
        CHECK(grid.Warning.empty());
    }
    SUBCASE("one is deleted and one is created") {
        plane.BeforePage = [&plane](std::size_t page) {
            if (page == 1) {
                plane.Items.insert(plane.Items.begin(), Item(151, 1, 1));
                plane.Remove(1);
            }
        };
        const PlaneSite::Grid grid = plane.Load();
        CHECK(grid.Rows.size() == 150);
        CHECK(CountOf(grid.Rows, "SMT-51") == 2);
        CHECK(CountOf(grid.Rows, "SMT-151") == 0);
        CHECK(grid.Full);
        CHECK(grid.Warning.empty());
    }
}

TEST_CASE("Plane refresh: the parent of an issue") {
    PlaneSite plane;
    plane.Fill(2);
    nlohmann::json parent = nlohmann::json::object();
    parent["id"] = plane.Items[1]["id"];
    parent["sequence_id"] = 1;
    parent["project_id"] = kProject;
    plane.Items[0]["parent"] = parent;
    const PlaneSite::Grid grid = plane.Load();
    REQUIRE(grid.Rows.size() == 2);
    CHECK(plane.Asked.front().find("expand")->second == "assignees,labels,state");
    CHECK(grid.Rows[0].GetFieldValue("parent").empty()); // not read
}

TEST_CASE("Plane refresh: what changed on an issue") {
    PlaneSite plane;
    plane.Fill(1);
    REQUIRE(plane.Load().Rows.size() == 1);
    const std::string activities = kItems + plane.Items[0]["id"].get<std::string>() + "/activities/";
    plane.Fixture.ScriptStatus(activities, 500);
    const auto changes = plane.Client.FetchIssueFieldChanges(plane.Config, {"SMT-1"}, []() { return false; });
    REQUIRE(changes.has_value());
    CHECK(changes.value().empty()); // Plane is not asked
    CHECK(plane.Fixture.RequestCount(activities) == 0);
}
