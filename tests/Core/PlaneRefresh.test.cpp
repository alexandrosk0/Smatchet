// What a Plane view costs to refresh, and when its list may count as complete. The site below pages as Plane's
// open-source edition does (apps/api/plane/utils/paginator.py): by offset, over a list that can change in between.

#include "JiraCatalogHttpFixture.h"
#include "PlaneClient.h"
#include "PlaneProjectScope.h"
#include "TimeNowPure.h"
#include "Tracker/NamedIssueView.h"
#include "TrackerWebAddressPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <functional>
#include <string>
#include <utility>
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

    // A project OPS with the one issue OPS-7. Returns the answer that lists both.
    nlohmann::json AddSecondProject() {
        const std::string other = "22222222-aaaa-bbbb-cccc-000000000002";
        nlohmann::json projects = nlohmann::json::object();
        nlohmann::json row = nlohmann::json::object();
        row["id"] = kProject;
        row["identifier"] = "SMT";
        projects["results"].push_back(row);
        row["id"] = other;
        row["identifier"] = "OPS";
        projects["results"].push_back(row);
        Fixture.ScriptJson(kProjects, projects);
        nlohmann::json items = nlohmann::json::object();
        items["results"].push_back(Item(7, 100, 100));
        Fixture.ScriptJson(kProjects + other + "/work-items/", items);
        return projects;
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

    // Plane sends the fields asked for, and only the id of a parent that is not to be expanded.
    static nlohmann::json AsAsked(nlohmann::json item, const httplib::Request& request) {
        if (item.count("parent") != 0 && item["parent"].is_object() &&
            request.get_param_value("expand").find("parent") == std::string::npos) {
            const nlohmann::json id = item["parent"]["id"];
            item["parent"] = id;
        }
        const std::string fields = "," + request.get_param_value("fields") + ",";
        if (fields == ",,") {
            return item;
        }
        nlohmann::json sent = nlohmann::json::object();
        for (auto member = item.begin(); member != item.end(); ++member) {
            if (fields.find("," + member.key() + ",") != std::string::npos) {
                sent[member.key()] = member.value();
            }
        }
        return sent;
    }

    std::string AskedFor(std::size_t request, const std::string& parameter) const {
        const auto found = Asked.at(request).find(parameter);
        return found != Asked.at(request).end() ? found->second : std::string();
    }

    std::string ActivitiesOf(std::size_t item) const {
        return kItems + Items.at(item)["id"].get<std::string>() + "/activities/";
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
        const std::string order = request.get_param_value("order_by");
        if (KnowsOrder && !order.empty()) {
            const bool newestFirst = order == "-updated_at";
            std::stable_sort(rows.begin(), rows.end(), [newestFirst](const nlohmann::json& a, const nlohmann::json& b) {
                const int compared = a["updated_at"].get<std::string>().compare(b["updated_at"].get<std::string>());
                return newestFirst ? compared > 0 : compared < 0;
            });
        }
        nlohmann::json answer = nlohmann::json::object();
        answer["results"] = nlohmann::json::array();
        for (std::size_t i = page * size; i < rows.size() && i < (page + 1) * size; ++i) {
            answer["results"].push_back(AsAsked(rows[i], request));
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

TEST_CASE("Plane refresh: a change check stops at the first issue older than its window") {
    PlaneSite plane;
    plane.Fill(350);
    plane.Touch(3, 60);
    const auto changed = plane.Changed();
    REQUIRE(changed.has_value());
    REQUIRE(changed.value().size() == 1);
    CHECK(changed.value()[0].id == "SMT-3");
    REQUIRE(plane.Asked.size() == 2); // one page, and the issue changed longest ago
    CHECK(plane.AskedFor(0, "order_by") == "-updated_at");
    CHECK(plane.AskedFor(1, "order_by") == "updated_at");
    CHECK(plane.AskedFor(1, "per_page") == "1");
}

TEST_CASE("Plane refresh: a change check reads on until it is past its window") {
    PlaneSite plane;
    plane.Fill(350);
    for (int number = 1; number <= 130; ++number) {
        plane.Touch(number, 60);
    }
    const auto changed = plane.Changed();
    REQUIRE(changed.has_value());
    CHECK(changed.value().size() == 130);
    CHECK(plane.Asked.size() == 3);
}

TEST_CASE("Plane refresh: a server that ignores the order is read to the end") {
    PlaneSite plane;
    plane.Fill(350); // looks sorted by change on the first page, which has nothing in the window
    plane.KnowsOrder = false;
    plane.Touch(3, 60);
    SUBCASE("in its own order") {}
    SUBCASE("which gets a new issue just before it is asked for the oldest one") {
        plane.BeforePage = [&plane](std::size_t) {
            if (plane.Asked.size() == 2) {
                plane.Items.insert(plane.Items.begin(), Item(351, 1, 1));
                plane.Remove(1); // keeps the number of issues
            }
        };
    }
    const auto changed = plane.Changed();
    CHECK(plane.Asked.size() == 5);
    if (changed.has_value()) {
        REQUIRE(changed.value().size() == 1);
        CHECK(changed.value()[0].id == "SMT-3");
    } else {
        CHECK(plane.BeforePage); // the list changed between two pages, so the next check tries again
    }
}

TEST_CASE("Plane refresh: no early stop without an answer about the order") {
    PlaneSite plane;
    plane.Fill(350);
    plane.Touch(3, 60);
    int damage = 0;
    SUBCASE("no rows") { damage = 1; }
    SUBCASE("no list") { damage = 2; }
    SUBCASE("no time") { damage = 3; }
    plane.Tamper = [&plane, damage](nlohmann::json& answer) {
        if (plane.Asked.size() != 2) {
            return;
        }
        if (damage == 1) {
            answer["results"] = nlohmann::json::array();
        } else if (damage == 2) {
            answer = nlohmann::json::array();
        } else {
            answer["results"][0].erase("updated_at");
        }
    };
    const auto changed = plane.Changed();
    REQUIRE(changed.has_value());
    CHECK(changed.value().size() == 1);
    CHECK(plane.Asked.size() == 5);
}

TEST_CASE("Plane refresh: a change check of a list that changes under it is tried again") {
    PlaneSite plane;
    plane.Fill(350);
    for (int number = 1; number <= 130; ++number) {
        plane.Touch(number, 60);
    }
    plane.BeforePage = [&plane](std::size_t page) {
        if (page == 1) {
            plane.Remove(130);
        }
    };
    const auto changed = plane.Changed();
    REQUIRE_FALSE(changed.has_value());
    CHECK(changed.error().Detail == "changed-since probe returned a partial/warned fetch");
}

TEST_CASE("Plane refresh: the keys of a view") {
    PlaneSite plane;
    plane.Fill(150);
    SUBCASE("only the key is asked for") {
        const auto keys = plane.Client.FetchIssueKeysForView(plane.Config, plane.Views);
        REQUIRE(keys.has_value());
        REQUIRE(keys.value().size() == 150);
        CHECK(keys.value().front() == "SMT-150");
        CHECK(plane.AskedFor(0, "fields") == "id,sequence_id");
        CHECK(plane.AskedFor(0, "expand").empty());
        CHECK(plane.Fixture.RequestCount(kStates) == 0);
    }
    SUBCASE("a list that changes under it is no list") {
        plane.BeforePage = [&plane](std::size_t page) {
            if (page == 1) {
                plane.Remove(150);
            }
        };
        const auto keys = plane.Client.FetchIssueKeysForView(plane.Config, plane.Views);
        REQUIRE_FALSE(keys.has_value());
        CHECK(keys.error().Detail == "key list returned a partial/warned fetch");
    }
    SUBCASE("a row without its number is no key") {
        plane.Tamper = [](nlohmann::json& answer) { answer["results"][0].erase("sequence_id"); };
        CHECK_FALSE(plane.Client.FetchIssueKeysForView(plane.Config, plane.Views).has_value());
    }
    SUBCASE("a refused request keeps its kind") {
        plane.Fixture.ScriptStatus(kItems, 401);
        const auto keys = plane.Client.FetchIssueKeysForView(plane.Config, plane.Views);
        REQUIRE_FALSE(keys.has_value());
        CHECK(keys.error().Kind == TrackerErrorKind::Auth);
    }
}

TEST_CASE("Plane refresh: a list that changes while it is read is not complete") {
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
        CHECK_FALSE(grid.Full);
        CHECK(grid.Warning.find("changed while it was read") != std::string::npos);
    }
    SUBCASE("one is deleted and one is created") {
        plane.BeforePage = [&plane](std::size_t page) {
            if (page == 1) {
                plane.Items.insert(plane.Items.begin(), Item(151, 1, 1));
                plane.Remove(1);
            }
        };
        const PlaneSite::Grid grid = plane.Load();
        CHECK(CountOf(grid.Rows, "SMT-51") == 2);
        CHECK_FALSE(grid.Full);
        CHECK(grid.Warning.find("changed while it was read") != std::string::npos);
    }
    SUBCASE("nothing changes") {
        const PlaneSite::Grid grid = plane.Load();
        CHECK(grid.Rows.size() == 150);
        CHECK(grid.Full);
        CHECK(grid.Warning.empty());
    }
}

TEST_CASE("Plane refresh: the parent of an issue") {
    const char* const kOther = "22222222-aaaa-bbbb-cccc-000000000002";
    PlaneSite plane;
    plane.Fill(3);
    nlohmann::json parent = nlohmann::json::object();
    parent["id"] = plane.Items[2]["id"];
    plane.Items[2]["parent"] = nullptr;
    parent["sequence_id"] = 1;
    parent["project_id"] = kProject;
    plane.Items[1]["parent"] = parent;
    std::string expected = "SMT-1";
    bool named = true;
    int projectReads = 1; // to find the view's project
    SUBCASE("in the same project") {}
    SUBCASE("in another project") {
        nlohmann::json projects = nlohmann::json::object();
        for (const auto& project : {std::make_pair(kProject, "SMT"), std::make_pair(kOther, "OPS")}) {
            nlohmann::json row = nlohmann::json::object();
            row["id"] = project.first;
            row["identifier"] = project.second;
            row["name"] = project.second;
            projects["results"].push_back(row);
        }
        plane.Fixture.ScriptJson(kProjects, projects);
        plane.Items[0]["parent"] = plane.Items[1]["parent"] = parent;
        plane.Items[0]["parent"]["project_id"] = plane.Items[1]["parent"]["project_id"] = kOther;
        expected = "OPS-1";
        projectReads = 2; // both rows share one list
    }
    SUBCASE("in a project that is not listed") {
        plane.Items[0]["parent"] = plane.Items[1]["parent"] = parent;
        plane.Items[0]["parent"]["project_id"] = plane.Items[1]["parent"]["project_id"] = kOther;
        named = false;
        projectReads = 2;
    }
    SUBCASE("in a project with an endless identifier") {
        nlohmann::json projects = nlohmann::json::object();
        for (const auto& project : {std::make_pair(std::string(kProject), std::string("SMT")),
                                    std::make_pair(std::string(kOther), std::string(65, 'X'))}) {
            nlohmann::json row = nlohmann::json::object();
            row["id"] = project.first;
            row["identifier"] = project.second;
            projects["results"].push_back(row);
        }
        plane.Fixture.ScriptJson(kProjects, projects);
        plane.Items[1]["parent"]["project_id"] = kOther;
        named = false;
        projectReads = 2;
    }
    SUBCASE("without a usable number") {
        plane.Items[1]["parent"]["sequence_id"] = "1 - x";
        named = false;
    }
    const PlaneSite::Grid grid = plane.Load();
    REQUIRE(grid.Rows.size() == 3);
    REQUIRE(grid.Rows[1].fieldValues.count("parent") == (named ? 1 : 0)); // empty would say that there is none
    CHECK((!named || grid.Rows[1].GetFieldValue("parent") == expected));
    CHECK(grid.Rows[2].fieldValues.count("parent") == 1);
    CHECK(grid.Rows[2].GetFieldValue("parent").empty());
    for (const CachedTicket& row : grid.Rows) {
        CHECK_FALSE(row.ParentNotRead); // all was read, also when the parent cannot be named
    }
    CHECK(grid.Full);
    CHECK(plane.Fixture.RequestCount(kProjects) == projectReads);
}

TEST_CASE("Plane refresh: projects that cannot be listed keep the list from being complete") {
    PlaneSite plane;
    plane.Fill(2);
    nlohmann::json parent = nlohmann::json::object();
    parent["sequence_id"] = 1;
    parent["project_id"] = "22222222-aaaa-bbbb-cccc-000000000002";
    plane.Items[0]["parent"] = parent;
    plane.BeforePage = [&plane](std::size_t) { plane.Fixture.ScriptStatus(kProjects, 401); };
    const PlaneSite::Grid grid = plane.Load();
    REQUIRE(grid.Rows.size() == 2);
    CHECK(grid.Rows[0].ParentNotRead);
    CHECK_FALSE(grid.Rows[1].ParentNotRead);
    CHECK_FALSE(grid.Full); // a sync would drop the cached parent, which no row names
    CHECK(grid.Warning.find("project of a parent") != std::string::npos);
}

TEST_CASE("Plane refresh: two issues with one number are two rows") {
    PlaneSite plane;
    plane.Fill(3);
    plane.Items[0]["sequence_id"] = 2;
    CHECK(plane.Load().Full);
}

TEST_CASE("Plane refresh: a server that sends no total") {
    PlaneSite plane;
    plane.Fill(150);
    plane.Tamper = [](nlohmann::json& answer) { answer.erase("total_count"); };
    SUBCASE("is believed when no row comes twice") { CHECK(plane.Load().Full); }
    SUBCASE("is not when one does") {
        plane.BeforePage = [&plane](std::size_t page) {
            if (page == 1) {
                plane.Items.insert(plane.Items.begin(), Item(151, 1, 1));
            }
        };
        CHECK_FALSE(plane.Load().Full);
    }
}

TEST_CASE("Plane refresh: issues read by key") {
    PlaneSite plane;
    plane.Fill(150);
    nlohmann::json parent = nlohmann::json::object();
    parent["sequence_id"] = 9;
    parent["project_id"] = kProject;
    nlohmann::json first = Item(1, 100, 100);
    first["project"] = kProject;
    first["parent"] = parent;
    const std::string byKey = "/api/v1/workspaces/ws/work-items/";
    const auto read = [&plane](const std::vector<std::string>& keys) {
        return plane.Client.FetchIssuesForKeys(plane.Config, keys, plane.Views);
    };
    SUBCASE("one issue has its parent") {
        plane.Fixture.ScriptJson(byKey + "SMT-1/", first);
        const auto rows = read({"SMT-1"});
        REQUIRE(rows.has_value());
        REQUIRE(rows.value().size() == 1);
        CHECK(rows.value()[0].GetFieldValue("parent") == "SMT-9");
        CHECK(plane.Asked.empty());
    }
    SUBCASE("one issue whose parent's project cannot be listed says nothing about it") {
        first["parent"]["project_id"] = "22222222-aaaa-bbbb-cccc-000000000002";
        plane.Fixture.ScriptJson(byKey + "SMT-1/", first);
        plane.Fixture.ScriptStatus(kProjects, 401);
        const auto rows = read({"SMT-1"});
        REQUIRE(rows.has_value());
        REQUIRE(rows.value().size() == 1);
        CHECK(rows.value()[0].fieldValues.count("parent") == 0);
        CHECK(rows.value()[0].ParentNotRead);
    }
    SUBCASE("from a list that changes under it") {
        plane.Items.pop_back(); // SMT-1 is never served
        plane.BeforePage = [&plane](std::size_t page) {
            if (page == 1) {
                plane.Remove(150);
            }
        };
        SUBCASE("the one not met is asked for") {
            plane.Fixture.ScriptJson(byKey + "SMT-1/", first);
            const auto rows = read({"SMT-149", "SMT-1"});
            REQUIRE(rows.has_value());
            CHECK(rows.value().size() == 2);
            CHECK(CountOf(rows.value(), "SMT-1") == 1);
        }
        SUBCASE("one that is gone is told from a server without that address") {
            plane.Fixture.ScriptJson(byKey + "SMT-1/", first);
            const auto rows = read({"SMT-149", "SMT-1", "SMT-900"});
            REQUIRE(rows.has_value());
            CHECK(rows.value().size() == 2);
        }
        SUBCASE("the only one not met is gone, as an issue of the list shows") {
            nlohmann::json newest = Item(150, 100, 100);
            newest["project"] = kProject;
            plane.Fixture.ScriptJson(byKey + "SMT-150/", newest);
            const auto rows = read({"SMT-149", "SMT-900", "SMT-900"});
            REQUIRE(rows.has_value());
            REQUIRE(rows.value().size() == 1); // the issue asked for as a proof is not in the answer
            CHECK(rows.value()[0].id == "SMT-149");
            CHECK(plane.Fixture.RequestCount(byKey + "SMT-900/") == 1);
        }
        SUBCASE("a failure of that request keeps its kind") {
            plane.Fixture.ScriptStatus(byKey + "SMT-1/", 401);
            const auto rows = read({"SMT-149", "SMT-1"});
            REQUIRE_FALSE(rows.has_value());
            CHECK(rows.error().Kind == TrackerErrorKind::Auth);
        }
        SUBCASE("more than 20 are not asked for one by one") {
            std::vector<std::string> keys;
            for (int number = 900; number <= 920; ++number) {
                keys.push_back("SMT-" + std::to_string(number));
            }
            CHECK_FALSE(read(keys).has_value());
            CHECK(plane.Fixture.RequestCount(byKey + "SMT-900/") == 0);
        }
        SUBCASE("a cancel after a page ends the read") {
            const auto rows = plane.Client.FetchIssuesForKeysCancellable(
                plane.Config, {"SMT-149", "SMT-1"}, plane.Views, [&plane]() { return !plane.Asked.empty(); });
            REQUIRE_FALSE(rows.has_value());
            CHECK(rows.error().Kind == TrackerErrorKind::Cancelled);
            CHECK(plane.Asked.size() == 1);
            CHECK(plane.Fixture.RequestCount(byKey + "SMT-1/") == 0);
        }
        SUBCASE("no answer about it is an error") {
            const auto rows = read({"SMT-149", "SMT-1"});
            REQUIRE_FALSE(rows.has_value());
            CHECK(rows.error().Detail.find("SMT-1") != std::string::npos);
        }
    }
}

TEST_CASE("Plane refresh: what changed on an issue") {
    PlaneSite plane;
    plane.Fill(25);
    REQUIRE(plane.Load().Rows.size() == 25);
    const auto never = []() { return false; };
    nlohmann::json activity = nlohmann::json::object();
    activity["field"] = "state";
    activity["old_value"] = "Todo";
    activity["new_value"] = "Done";
    activity["created_at"] = "2026-12-27T10:00:00Z";
    nlohmann::json list = nlohmann::json::object();
    list["results"].push_back(activity);

    SUBCASE("the latest changes of each issue") {
        std::string asked;
        plane.Fixture.ScriptHandler(plane.ActivitiesOf(0), [&asked, list](const httplib::Request& request) {
            asked = request.get_param_value("order_by") + " " + request.get_param_value("per_page");
            return list;
        });
        plane.Fixture.ScriptStatus(plane.ActivitiesOf(1), 404);
        plane.Fixture.ScriptStatus(plane.ActivitiesOf(3), 400);
        plane.Fixture.ScriptJson(plane.ActivitiesOf(2), list);
        const auto changes =
            plane.Client.FetchIssueFieldChanges(plane.Config, {"SMT-25", "SMT-24", "SMT-22", "SMT-23"}, never);
        REQUIRE(changes.has_value());
        REQUIRE(changes.value().size() == 2); // an issue that is gone hides no other
        CHECK(changes.value()[0].issueKey == "SMT-25");
        CHECK(changes.value()[0].fieldId == "status");
        CHECK(changes.value()[1].issueKey == "SMT-23");
        CHECK(asked == "-created_at 25");
    }
    SUBCASE("a failed read is an error") {
        plane.Fixture.ScriptJson(plane.ActivitiesOf(0), list);
        plane.Fixture.ScriptStatus(plane.ActivitiesOf(1), 401);
        const auto changes = plane.Client.FetchIssueFieldChanges(plane.Config, {"SMT-25", "SMT-24"}, never);
        REQUIRE_FALSE(changes.has_value());
        CHECK(changes.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("an answer without a list is an error") {
        plane.Fixture.ScriptJson(plane.ActivitiesOf(0), nlohmann::json::object());
        const auto changes = plane.Client.FetchIssueFieldChanges(plane.Config, {"SMT-25"}, never);
        REQUIRE_FALSE(changes.has_value());
        CHECK(changes.error().Kind == TrackerErrorKind::Parse);
    }
    SUBCASE("a cancel sends nothing") {
        plane.Fixture.ScriptJson(plane.ActivitiesOf(0), list);
        const auto changes = plane.Client.FetchIssueFieldChanges(plane.Config, {"SMT-25"}, []() { return true; });
        REQUIRE_FALSE(changes.has_value());
        CHECK(changes.error().Kind == TrackerErrorKind::Cancelled);
        CHECK(plane.Fixture.RequestCount(plane.ActivitiesOf(0)) == 0);
    }
    SUBCASE("a long list of issues is read in part") {
        std::vector<std::string> keys;
        for (std::size_t item = 0; item < plane.Items.size(); ++item) {
            plane.Fixture.ScriptJson(plane.ActivitiesOf(item), list);
            keys.push_back("SMT-" + std::to_string(25 - item));
        }
        const auto changes = plane.Client.FetchIssueFieldChanges(plane.Config, keys, never);
        REQUIRE(changes.has_value());
        CHECK(changes.value().size() == 20);
        CHECK(plane.Fixture.RequestCount(plane.ActivitiesOf(20)) == 0);
    }
}

TEST_CASE("Plane refresh: a refused request for one issue does not make it gone") {
    const std::string byKey = "/api/v1/workspaces/ws/work-items/";
    for (const int status : {403, 400}) {
        // The issue looked for, and then the issue that is asked for as a proof.
        for (const std::string& refused : {std::string("SMT-1"), std::string("SMT-150")}) {
            CAPTURE(status);
            CAPTURE(refused);
            PlaneSite plane;
            plane.Fill(150);
            plane.Items.pop_back(); // SMT-1 is never served
            // The total changes between the pages, so the walk is not complete.
            plane.BeforePage = [&plane](std::size_t page) {
                if (page == 1) {
                    plane.Remove(150);
                }
            };
            // With a second project in the call, a refused list would leave out the issues of its project.
            plane.AddSecondProject();
            plane.Fixture.ScriptStatus(byKey + refused + "/", status);

            const std::string wanted = refused == "SMT-1" ? "SMT-1" : "SMT-900";
            const auto rows = plane.Client.FetchIssuesForKeys(plane.Config, {"SMT-149", wanted, "OPS-7"}, plane.Views);
            REQUIRE_FALSE(rows.has_value());
            CHECK(rows.error().Kind == TrackerErrorKind::Parse); // a sync drops an issue refused with a 400
            CHECK(plane.Fixture.RequestCount(byKey + refused + "/") == 1);
        }
    }
}

TEST_CASE("Plane refresh: only a project that may not be read is left out of a read by key") {
    PlaneSite plane;
    plane.AddSecondProject();
    httplib::Headers headers;
    SUBCASE("refused") {
        plane.Fixture.ScriptRaw(kItems, 403, "{}", "application/json", "GET", headers);
        const auto rows = plane.Client.FetchIssuesForKeys(plane.Config, {"SMT-1", "OPS-7"}, plane.Views);
        REQUIRE(rows.has_value());
        CHECK(rows.value().size() == 1);
    }
    SUBCASE("too many requests, said with the same status") {
        headers.emplace("Retry-After", "0");
        plane.Fixture.ScriptRaw(kItems, 403, "{}", "application/json", "GET", headers);
        const auto rows = plane.Client.FetchIssuesForKeys(plane.Config, {"SMT-1", "OPS-7"}, plane.Views);
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == TrackerErrorKind::RateLimited);
    }
}

TEST_CASE("Plane refresh: a read by key of nothing but projects that may not be read is an error") {
    PlaneSite plane;
    plane.AddSecondProject();
    const std::string other = kProjects + "22222222-aaaa-bbbb-cccc-000000000002/work-items/";
    plane.Fixture.ScriptStatus(kItems, 403);
    plane.Fixture.ScriptStatus(other, 403);
    const std::string byKey = "/api/v1/workspaces/ws/work-items/";
    for (const char* key : {"SMT-1", "SMT-2", "OPS-7"}) {
        plane.Fixture.ScriptStatus(byKey + key + "/", 403);
    }
    std::vector<std::string> keys;
    SUBCASE("one key") { keys = {"SMT-1"}; }
    SUBCASE("two of one project") { keys = {"SMT-1", "SMT-2"}; }
    SUBCASE("two projects") { keys = {"SMT-1", "OPS-7"}; }
    const auto rows = plane.Client.FetchIssuesForKeys(plane.Config, keys, plane.Views);
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == TrackerErrorKind::Auth);
}

TEST_CASE("Plane refresh: a list of keys without a place does not narrow a view") {
    PlaneSite plane;
    plane.Fill(3);
    plane.Config.JqlQuery = std::string(R"({"key":["SMT-1"],"project_id":")") + kProject + "\"}";
    CHECK(plane.Load().Rows.size() == 3);
    const auto keys = plane.Client.FetchIssueKeysForView(plane.Config, plane.Views);
    REQUIRE(keys.has_value());
    CHECK(keys.value().size() == 3);
}

TEST_CASE("Plane refresh: an older list of projects names some parents, but a gap in it keeps the cached issues") {
    int answers = 1000; // how often the projects can still be listed; before what the server's thread uses
    PlaneSite plane;
    plane.Fill(3);
    const nlohmann::json projects = plane.AddSecondProject();
    plane.Fixture.ScriptHandler(kProjects, [&answers, projects](const httplib::Request&) {
        return --answers >= 0 ? projects : nlohmann::json("no list");
    });
    const auto parentIn = [](const std::string& projectId) {
        nlohmann::json parent = nlohmann::json::object();
        parent["id"] = "99999999-aaaa-bbbb-cccc-000000000077";
        parent["sequence_id"] = 7;
        parent["project_id"] = projectId;
        return parent;
    };
    const std::string known = "22222222-aaaa-bbbb-cccc-000000000002";
    const std::string unknown = "33333333-aaaa-bbbb-cccc-000000000003";
    // The known project is met first, so the list was already asked for when the unknown one comes.
    plane.Items[0]["parent"] = parentIn(known);
    REQUIRE(plane.Load().Full);
    answers = 1;                              // the view finds its own project, and then the list fails
    plane.Config.PlaneApiKey = "another-key"; // the list was read with the first key, so it is asked for again

    bool complete = true;
    SUBCASE("every project is in the older list") {}
    SUBCASE("a later one is not") {
        plane.Items[1]["parent"] = parentIn(unknown);
        complete = false;
    }
    const PlaneSite::Grid grid = plane.Load();
    REQUIRE(grid.Rows.size() == 3);
    CHECK(grid.Rows[0].GetFieldValue("parent") == "OPS-7");
    CHECK_FALSE(grid.Rows[0].ParentNotRead);
    CHECK(grid.Rows[1].ParentNotRead == !complete);
    CHECK(grid.Full == complete);
    CHECK(grid.Warning.empty() == complete);
}

namespace {

const std::string kByKey = "/api/v1/workspaces/ws/work-items/";
const std::string kOtherItems = kProjects + "22222222-aaaa-bbbb-cccc-000000000002/work-items/";

struct NamedPlane : PlaneSite {
    NamedPlane() {
        Fill(3);
        AddSecondProject();
        const nlohmann::json members = nlohmann::json::array();
        Fixture.ScriptJson(kProjects + kProject + "/members/", members);
        Fixture.ScriptJson(kProjects + "22222222-aaaa-bbbb-cccc-000000000002/members/", members);
    }

    void Name(const std::vector<std::string>& keys) {
        Config.JqlQuery = smatchet::named_view::BuildNamedQuery(
            "Plane", keys, smatchet::web_address::PlanePlaceId(Config.PlaneUrl, Config.PlaneWorkspaceSlug));
        REQUIRE(smatchet::named_view::ReadNamedView("Plane", Config.JqlQuery).Kind ==
                smatchet::named_view::NamedViewKind::Named);
    }

    std::vector<std::string> Sync(TrackerIssueFetchSummary& summary) {
        std::vector<std::string> ids;
        summary = Client.FetchIssuesStreamed(
            [&ids](std::vector<CachedTicket>&& batch) {
                for (const CachedTicket& row : batch) {
                    ids.push_back(row.id);
                }
            },
            []() { return false; }, &Config, &Views);
        return ids;
    }

    int RequestsSent() const {
        return Fixture.RequestCount(kItems) + Fixture.RequestCount(kOtherItems) + Fixture.RequestCount(kProjects) +
               Fixture.RequestCount(kByKey + "SMT-1/");
    }
};

} // namespace

TEST_CASE("Plane named view: issues of two projects (#3518)") {
    NamedPlane plane;
    TrackerIssueFetchSummary summary;
    plane.Name({"OPS-7", "SMT-1", "SMT-3"});
    CHECK(plane.Sync(summary) == std::vector<std::string>{"OPS-7", "SMT-1", "SMT-3"});
    CHECK(summary.FetchError.empty());
    CHECK(summary.Warning.empty());
    CHECK(summary.UnansweredKeys.empty());
    CHECK_FALSE(summary.FullSyncCompleted);
}

TEST_CASE("Plane named view: one issue is read by its own address (#3518)") {
    NamedPlane plane;
    TrackerIssueFetchSummary summary;
    nlohmann::json item = Item(1, 100, 100);
    item["project"] = kProject;
    plane.Name({"SMT-1"});
    SUBCASE("there") {
        plane.Fixture.ScriptJson(kByKey + "SMT-1/", item);
        CHECK(plane.Sync(summary) == std::vector<std::string>{"SMT-1"});
        CHECK(plane.Asked.empty()); // no list
    }
    SUBCASE("in a project that may not be read") {
        plane.Fixture.ScriptStatus(kByKey + "SMT-1/", 403);
        CHECK(plane.Sync(summary).empty());
        CHECK(summary.FetchError.empty());
        CHECK(summary.UnansweredKeys == std::vector<std::string>{"SMT-1"});
        CHECK(plane.Asked.empty());
    }
    SUBCASE("too many requests, said with the same status") {
        plane.Fixture.ScriptRaw(kByKey + "SMT-1/", 403, "{}", "application/json", "GET", {{"Retry-After", "0"}});
        CHECK(plane.Sync(summary).empty());
        CHECK(summary.Error.Kind == TrackerErrorKind::RateLimited);
        CHECK(summary.UnansweredKeys.empty());
    }
}

TEST_CASE("Plane named view: a project that may not be read hides only its own issues (#3518)") {
    NamedPlane plane;
    TrackerIssueFetchSummary summary;
    plane.Name({"OPS-7", "SMT-1"});
    plane.Fixture.ScriptStatus(kOtherItems, 403);
    SUBCASE("one of two") {
        CHECK(plane.Sync(summary) == std::vector<std::string>{"SMT-1"});
        CHECK(summary.UnansweredKeys == std::vector<std::string>{"OPS-7"});
        CHECK_FALSE(summary.Warning.empty());
        const auto changed = plane.Changed();
        REQUIRE(changed.has_value());
        CHECK(changed.value().size() == 1);
        // The project of the issue that was read is the view's: people are looked for there.
        CHECK(plane.Client.SearchUsersByQuery(plane.Config, "x").has_value());
        CHECK(plane.Fixture.RequestCount(kProjects + kProject + "/members/") == 1);
    }
    SUBCASE("both") {
        plane.Fixture.ScriptStatus(kItems, 403);
        CHECK(plane.Sync(summary).empty());
        CHECK(summary.FetchError.empty());
        CHECK(summary.UnansweredKeys == std::vector<std::string>{"OPS-7", "SMT-1"});
        CHECK_FALSE(plane.Changed().has_value()); // the monitor learns nothing from it
    }
}

TEST_CASE("Plane named view: a write goes to the issue that was just read (#3518)") {
    NamedPlane plane; // its server has no address for a single issue
    TrackerIssueFetchSummary summary;
    plane.Name({"SMT-1", "OPS-7"});
    CHECK(plane.Sync(summary) == std::vector<std::string>{"SMT-1", "OPS-7"});
    const std::string comments = kItems + "99999999-aaaa-bbbb-cccc-000000000001/comments/";
    plane.Fixture.ScriptJson(comments, nlohmann::json{{"id", "c1"}}, "POST");
    CHECK(plane.Client.AddIssueCommentPlain(plane.Config, "SMT-1", "hello").IsOk());
    CHECK(plane.Fixture.RequestCount(comments) == 1);
}

TEST_CASE("Plane named view: only a sync that is still wanted changes the project of the view (#3518)") {
    NamedPlane plane;
    TrackerIssueFetchSummary summary;
    plane.Name({"OPS-7"});
    CHECK(plane.Sync(summary).size() == 1);
    const TrackerConfig shown = plane.Config;
    plane.Name({"SMT-1"});
    SUBCASE("not the ticket monitor") { CHECK(plane.Changed().has_value()); }
    SUBCASE("not a sync that was cancelled when its issue had arrived") {
        std::atomic<bool> cancelled{false}; // set on the thread of the server
        nlohmann::json item = Item(1, 100, 100);
        item["project"] = kProject;
        plane.Fixture.ScriptJson(kByKey + "SMT-1/", item);
        nlohmann::json projects = nlohmann::json::object();
        projects["results"] = {{{"id", kProject}, {"identifier", "SMT"}, {"name", "Smatchet"}}};
        plane.Fixture.ScriptHandler(kProjects, [&cancelled, projects](const httplib::Request&) {
            cancelled = true;
            return projects;
        });
        (void)plane.Client.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {},
                                               [&cancelled]() { return cancelled.load(); }, &plane.Config,
                                               &plane.Views);
        CHECK(cancelled.load());
    }
    CHECK(plane.Client.SearchUsersByQuery(shown, "x").has_value());
    CHECK(plane.Fixture.RequestCount(kProjects + "22222222-aaaa-bbbb-cccc-000000000002/members/") == 1);
    CHECK(plane.Fixture.RequestCount(kProjects + kProject + "/members/") == 0);
}

TEST_CASE("Plane named view: an issue that is gone is an answer (#3518)") {
    NamedPlane plane;
    TrackerIssueFetchSummary summary;
    plane.Name({"SMT-1", "SMT-99"});
    CHECK(plane.Sync(summary) == std::vector<std::string>{"SMT-1"});
    CHECK(summary.FetchError.empty());
    CHECK(summary.UnansweredKeys.empty());
}

TEST_CASE("Plane named view: a view of another place, or a changed one, sends nothing (#3518)") {
    NamedPlane plane;
    plane.Name({"SMT-1", "SMT-2"});
    SUBCASE("another workspace in the settings") { plane.Config.PlaneWorkspaceSlug = "other"; }
    SUBCASE("another path on the same host") { plane.Config.PlaneUrl += "/plane"; }
    SUBCASE("another project") {
        plane.Config.JqlQuery = PlaneProjectScope::SetProjectInQuery(plane.Config.JqlQuery, "OPS");
        const nlohmann::json query = nlohmann::json::parse(plane.Config.JqlQuery);
        CHECK(query.contains("key")); // the pill keeps both, so the view is still known as a list of issues
        CHECK(query.contains("place"));
    }
    SUBCASE("a place alone") {
        plane.Config.JqlQuery = std::string(R"({"place":"app.plane.so/ws","project_id":")") + kProject + "\"}";
    }
    TrackerIssueFetchSummary summary;
    CHECK(plane.Sync(summary).empty());
    CHECK_FALSE(summary.FetchError.empty());
    CHECK(summary.Error.RequestNotSent);
    CHECK_FALSE(plane.Changed().has_value());
    CHECK_FALSE(plane.Client.FetchIssueKeysForView(plane.Config, plane.Views).has_value());
    CHECK(plane.RequestsSent() == 0);
}

TEST_CASE("Plane named view: the ticket monitor asks for no list of keys (#3518)") {
    NamedPlane plane;
    plane.Name({"SMT-1", "SMT-2"});
    const auto keys = plane.Client.FetchIssueKeysForView(plane.Config, plane.Views);
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(keys.error().RequestNotSent);
    CHECK(plane.RequestsSent() == 0);
}
