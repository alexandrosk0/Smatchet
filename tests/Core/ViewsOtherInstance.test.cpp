// Two running instances share the saved views file (DAT-07). The second one is played by a direct change of the file.
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "FileIo.h"
#include "TestEnvGuard.h"
#include "Views.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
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

TEST_CASE("no two views of one instance get the same id in the file (DAT-07)") {
    Instance here;
    OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views.push_back(MakeView("mine", "project = theirs")); });
    std::string left = "project = first";
    std::string theirs = "project = theirs";
    SUBCASE("the save that named the first one apart failed") {
        smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::IoError);
        here.views.Create(MakeView("mine", "project = first"));
        smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::None);
    }
    SUBCASE("the other instance deleted the first one") {
        here.views.Create(MakeView("mine", "project = first"));
        REQUIRE(StoredQuery("mine_2") == "project = first");
        OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views.pop_back(); });
        left = "(no such view)";
    }
    SUBCASE("the file is lost") {
        here.views.Create(MakeView("mine", "project = first"));
        REQUIRE(std::remove(ConfigManager::GetViewsPath().c_str()) == 0);
        theirs = "(no such view)";
    }
    REQUIRE(here.views.Create(MakeView("mine", "project = second")));
    REQUIRE(here.views.GetStore().ActiveViewId == "mine_2");
    REQUIRE(here.views.Update("mine_2", MakeView("mine", "project = second, edited")));
    CHECK(StoredQuery("mine") == theirs);
    CHECK(StoredQuery("mine_2") == left);
    CHECK(StoredQuery("mine_2_2") == "project = second, edited");
}

TEST_CASE("a file without this instance's own views keeps the default view another one edited (DAT-07)") {
    Instance here;
    REQUIRE(here.views.Create(MakeView("default_view", "project = default")));
    OtherInstanceChanges([](ViewWorkspaceState& jira) {
        jira.Views = {MakeView("default_view", "project = theirs")};
        jira.ActiveViewId = "default_view";
    });
    REQUIRE(here.views.Activate("a"));
    CHECK(StoredQuery("default_view") == "project = theirs");
    CHECK(StoredQuery("a") == "project = a");
}

TEST_CASE("a views file that is lost and begun again does not take this instance's views along (DAT-07)") {
    Instance here;
    SUBCASE("a worker of this process asks for the views") {
        SUBCASE("lost") { REQUIRE(std::remove(ConfigManager::GetViewsPath().c_str()) == 0); }
        SUBCASE("damaged") { std::ofstream(ConfigManager::GetViewsPath()) << "{\"bro"; }
        CHECK(ConfigManager::LoadViewsOrBootstrap(here.cfg).Views.size() == 3); // those of the running UI
    }
    SUBCASE("another instance begins it with a default view") {
        OtherInstanceChanges([](ViewWorkspaceState& jira) {
            jira.Views = {MakeView("default_view", "project = default"), MakeView("new", "project = new")};
            jira.ActiveViewId = "default_view";
        });
        REQUIRE(here.views.Activate("b"));
        CHECK(StoredQuery("new") == "project = new");
        CHECK(Stored().Views.size() == 5);
    }
    REQUIRE(here.views.Activate("b"));
    CHECK(StoredQuery("a") == "project = a");
    CHECK(StoredQuery("c") == "project = c");
    CHECK(Stored().ActiveViewId == "b");
}

TEST_CASE("a default view made here does not replace the one another instance customised (DAT-07)") {
    Instance here;
    REQUIRE(ConfigManager::UpdatePersistentViews([](PersistentViewsFile& file) {
                file.Backends["Linear"].Views = {MakeView("linear_default_view", "project = theirs")};
                file.Backends["Linear"].ActiveViewId = "linear_default_view";
                return true;
            }) == ConfigManager::ViewsUpdate::Stored);
    here.cfg.TrackerType = "Linear";
    here.views.EnsureLoaded(here.cfg);
    here.views.Save();
    const ViewWorkspaceState linear = ConfigManager::LoadPersistentViewsFromDisk().Backends["Linear"];
    REQUIRE(linear.Views.size() == 1);
    CHECK(linear.Views[0].Jql == "project = theirs");
}

TEST_CASE("the running UI's views, not another instance's, are what this process works with (DAT-07)") {
    Instance here;
    OtherInstanceChanges([](ViewWorkspaceState& jira) {
        jira.Views[1].Jql = "project = theirs";
        jira.ActiveViewId = "c";
    });
    REQUIRE(here.views.Activate("a"));
    const ViewsStore used = ConfigManager::LoadViewsOrBootstrap(here.cfg);
    CHECK(used.ActiveViewId == "a");
    CHECK(used.Views[1].Jql == "project = b");
}

TEST_CASE("a views save that failed is not taken for done (DAT-07)") {
    Instance here;
    smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::IoError);
    CHECK(here.views.Update("a", MakeView("a", "project = ours")));
    smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::None);
    REQUIRE(StoredQuery("a") == "project = a");
    OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views[1].Jql = "project = theirs"; });
    REQUIRE(here.views.Activate("b"));
    CHECK(StoredQuery("a") == "project = ours");
    CHECK(StoredQuery("b") == "project = theirs");
}

TEST_CASE("the save worker merges queued views too (DAT-07)") {
    Instance here;
    smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(20));
    smatchet::config_save::Start();
    OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views.push_back(MakeView("new", "project = new")); });
    for (int i = 0; i < 20; ++i) {
        here.views.Update("a", MakeView("a", "project = " + std::to_string(i)));
    }
    smatchet::config_save::Stop();
    smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(0));
    CHECK(StoredQuery("a") == "project = 19");
    CHECK(StoredQuery("new") == "project = new");
}

TEST_CASE("a hand-edited file with two views under one id keeps both (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    OtherInstanceChanges([](ViewWorkspaceState& jira) {
        jira.Views = {MakeView("x", "project = 1"), MakeView("x", "project = 2"), MakeView("y", "project = y")};
        jira.ActiveViewId = "x";
    });
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    Views views;
    views.EnsureLoaded(cfg);
    OtherInstanceChanges([](ViewWorkspaceState& jira) { jira.Views[2].Jql = "project = theirs"; });
    REQUIRE(views.Update("x", MakeView("x", "project = ours")));
    const ViewWorkspaceState jira = Stored();
    REQUIRE(jira.Views.size() == 3);
    CHECK(jira.Views[0].Jql == "project = ours");
    CHECK(jira.Views[1].Jql == "project = 2");
    CHECK(jira.Views[2].Jql == "project = theirs");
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
