// Two running instances share the saved views file (DAT-07). The second one is played by a direct change of the file.
#include "ConfigManager.h"
#include "TestEnvGuard.h"
#include "Views.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace {

ViewDefinition MakeView(const std::string& id, const std::string& query) {
    ViewDefinition view;
    view.Id = id;
    view.Name = id;
    view.Jql = query;
    view.Fields = {"summary"};
    return view;
}

void OtherInstanceChanges(const std::function<void(ViewWorkspaceState&)>& change) {
    REQUIRE(ConfigManager::UpdatePersistentViews([&change](PersistentViewsFile& file) {
                change(file.Backends["Jira"]);
                return true;
            }) == ConfigManager::ViewsUpdate::Stored);
}

ViewWorkspaceState Stored() { return ConfigManager::LoadPersistentViewsFromDisk().Backends["Jira"]; }

const ViewDefinition* StoredView(const ViewWorkspaceState& jira, const std::string& id) {
    const auto it =
        std::find_if(jira.Views.begin(), jira.Views.end(), [&id](const ViewDefinition& v) { return v.Id == id; });
    return it != jira.Views.end() ? &*it : nullptr;
}

std::string StoredQuery(const std::string& id) {
    const ViewWorkspaceState jira = Stored();
    const ViewDefinition* const view = StoredView(jira, id);
    return view != nullptr ? view->Jql : "(no such view)";
}

// An instance with the views "a", "b" and "c", of which "a" is active.
struct Instance {
    Instance() {
        OtherInstanceChanges([](ViewWorkspaceState& jira) {
            jira.ActiveViewId = "a";
            for (const char* const id : {"a", "b", "c"}) {
                jira.Views.push_back(MakeView(id, std::string("project = ") + id));
            }
        });
        cfg.TrackerType = "Jira";
        views.EnsureLoaded(cfg);
        REQUIRE(views.GetStore().Views.size() == 3);
    }
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    Views views;
};

} // namespace

TEST_CASE("a view switch keeps what another instance did to the saved views (DAT-07)") {
    Instance here;
    SUBCASE("a view it added") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views.push_back(MakeView("new", "project = new")); });
        REQUIRE(here.views.Activate("b"));
        CHECK(StoredQuery("new") == "project = new");
    }
    SUBCASE("a view it changed, also on the second save") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views[2].Jql = "project = changed"; });
        REQUIRE(here.views.Activate("b"));
        REQUIRE(here.views.Activate("a"));
        CHECK(StoredQuery("c") == "project = changed");
    }
    SUBCASE("a view it deleted") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views.pop_back(); });
        REQUIRE(here.views.Activate("b"));
        CHECK(StoredQuery("c") == "(no such view)");
    }
    CHECK(Stored().ActiveViewId != "c");
    CHECK(StoredQuery("a") == "project = a");
}

TEST_CASE("a change of one view keeps another instance's change of the next one (DAT-07)") {
    Instance here;
    OtherInstanceChanges([](ViewWorkspaceState& jira) {
        jira.Views[1].Jql = "project = theirs";
        jira.ActiveViewId = "b";
    });
    REQUIRE(here.views.Update("a", MakeView("a", "project = ours")));
    CHECK(StoredQuery("a") == "project = ours");
    CHECK(StoredQuery("b") == "project = theirs");
    CHECK(Stored().ActiveViewId == "b"); // not switched here
}

TEST_CASE("two views added under one name by two instances stay two views (DAT-07)") {
    Instance here;
    Views there; // the other instance, played by a second owner of views
    there.EnsureLoaded(here.cfg);
    REQUIRE(there.Create(MakeView("mine", "project = same")));
    REQUIRE(here.views.Create(MakeView("mine", "project = same")));
    CHECK(Stored().Views.size() == 5);
    SUBCASE("each edits its own") {
        REQUIRE(here.views.Update("mine", MakeView("mine", "project = ours")));
        REQUIRE(there.Update("mine", MakeView("mine", "project = theirs")));
        REQUIRE(here.views.Update("mine", MakeView("mine", "project = ours, again")));
        CHECK(StoredQuery("mine") == "project = theirs");
        CHECK(StoredQuery("mine_2") == "project = ours, again");
        CHECK(Stored().ActiveViewId == "mine_2");
        CHECK(here.views.GetStore().ActiveViewId == "mine"); // what this instance calls it
    }
    SUBCASE("one deletes its own") {
        REQUIRE(here.views.Delete("mine"));
        CHECK(StoredQuery("mine") == "project = same");
        CHECK(StoredQuery("mine_2") == "(no such view)");
    }
    SUBCASE("a third one") {
        REQUIRE(here.views.Create(MakeView("mine", "project = third")));
        CHECK(here.views.GetStore().ActiveViewId == "mine_2");
        CHECK(StoredQuery("mine_2") == "project = same");
        CHECK(StoredQuery("mine_2_2") == "project = third");
    }
    CHECK(StoredQuery("a") == "project = a");
}

TEST_CASE("the views this instance changed are stored as it has them (DAT-07)") {
    Instance here;
    SUBCASE("one instance alone: order, active view and a deletion") {
        REQUIRE(here.views.Create(MakeView("d", "project = d")));
        REQUIRE(here.views.Delete("b"));
        const ViewWorkspaceState jira = Stored();
        CHECK(jira.Views == here.views.GetStore().Views);
        CHECK(jira.ActiveViewId == "d");
    }
    SUBCASE("both changed the same view: the later save") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views[0].Jql = "project = theirs"; });
        REQUIRE(here.views.Update("a", MakeView("a", "project = ours")));
        CHECK(StoredQuery("a") == "project = ours");
    }
    SUBCASE("a view changed here and deleted there is kept") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views.pop_back(); });
        REQUIRE(here.views.Update("c", MakeView("c", "project = ours")));
        CHECK(StoredQuery("c") == "project = ours");
    }
    SUBCASE("a view deleted here and changed there is gone") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views[2].Jql = "project = theirs"; });
        REQUIRE(here.views.Delete("c"));
        CHECK(StoredQuery("c") == "(no such view)");
    }
    SUBCASE("a lost file is written in full") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira = ViewWorkspaceState(); });
        REQUIRE(here.views.Activate("b"));
        CHECK(Stored().Views.size() == 3);
    }
}

TEST_CASE("two instances that each delete another view never leave none (DAT-07)") {
    Instance here;
    REQUIRE(here.views.Delete("a"));
    OtherInstanceChanges([](ViewWorkspaceState& jira) {
        jira.Views = {*StoredView(jira, "b")};
        jira.ActiveViewId = "b";
    });
    REQUIRE(here.views.Delete("b"));
    const ViewWorkspaceState jira = Stored();
    REQUIRE(jira.Views.size() == 1);
    CHECK(jira.ActiveViewId == jira.Views[0].Id);
}
