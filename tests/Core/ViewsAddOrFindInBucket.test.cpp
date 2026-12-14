// Views::AddOrFindInBucket / FindInBucket — the non-activating insert behind a pasted or dropped
// Jira link (design C5 of docs/work/items/02-jira-link-drop-paste-view/2-design.md).
//
// Pins: reuse by exact query, ids unique per bucket, the active view never changes, another
// backend's bucket is written on Disk without touching the active slice, and the revision moves
// only when a view is created.
//
// Views persists through ConfigManager statics, so each case runs under a TestEnvGuard-redirected
// user-data dir; ViewsFileCleanup removes the views file the guard itself doesn't own.

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "Views.h"

#include <doctest/doctest.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

/// Removes smatchet_views.json while the TestEnvGuard redirect is still active.
/// Declare AFTER the guard so this dtor runs first (reverse declaration order).
struct ViewsFileCleanup {
    ~ViewsFileCleanup() { std::remove(ConfigManager::GetViewsPath().c_str()); }
};

TrackerConfig MakeCfg(const std::string& trackerType) {
    TrackerConfig cfg;
    cfg.TrackerType = trackerType;
    return cfg;
}

ViewDefinition MakeLinkProto(const std::string& name, const std::string& jql) {
    ViewDefinition proto;
    proto.Name = name;
    proto.Jql = jql;
    return proto;
}

bool HasViewWithId(const std::vector<ViewDefinition>& views, const std::string& id) {
    for (const ViewDefinition& v : views) {
        if (v.Id == id) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("Views::AddOrFindInBucket adds to the active bucket without activating the new view") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Jira");
    Views views;
    views.EnsureLoaded(cfg);
    const std::string activeBefore = views.GetStore().ActiveViewId;
    const std::size_t countBefore = views.GetStore().Views.size();
    const std::uint64_t revBefore = views.GetRevision();

    bool created = false;
    const std::string id =
        views.AddOrFindInBucket("jira", MakeLinkProto("Links: ABC-1", "key in (ABC-1)"), cfg, created);
    CHECK(created);
    CHECK_FALSE(id.empty());
    CHECK(id != activeBefore);
    CHECK(views.GetStore().ActiveViewId == activeBefore);
    CHECK(views.GetStore().Views.size() == countBefore + 1);
    CHECK(views.GetRevision() > revBefore);
    REQUIRE(views.Find(id) != nullptr);
    CHECK(views.Find(id)->Jql == "key in (ABC-1)");
    CHECK(views.Find(id)->Name == "Links: ABC-1");
    REQUIRE(views.GetDiskBackends().count("Jira") == 1);
    CHECK(HasViewWithId(views.GetDiskBackends().at("Jira").Views, id));
    CHECK(views.GetDiskBackends().at("Jira").ActiveViewId == activeBefore);
}

TEST_CASE("Views::AddOrFindInBucket reuses a view with the same query and changes nothing") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Jira");
    Views views;
    views.EnsureLoaded(cfg);

    bool created = false;
    const std::string first =
        views.AddOrFindInBucket("Jira", MakeLinkProto("Links: ABC-1", "key in (ABC-1)"), cfg, created);
    REQUIRE(created);
    const std::size_t countAfterFirst = views.GetStore().Views.size();
    const std::uint64_t revAfterFirst = views.GetRevision();

    bool createdAgain = true;
    const std::string second =
        views.AddOrFindInBucket("Jira", MakeLinkProto("Another name", "key in (ABC-1)"), cfg, createdAgain);
    CHECK_FALSE(createdAgain);
    CHECK(second == first);
    CHECK(views.GetStore().Views.size() == countAfterFirst);
    CHECK(views.GetRevision() == revAfterFirst);
}

TEST_CASE("Views::AddOrFindInBucket does not reuse a view that hides parents for a prototype that shows them") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Jira");
    Views views;
    views.EnsureLoaded(cfg);

    // A view the user made by hand with the same query, hiding parents: an epic pasted with its story would vanish.
    ViewDefinition hiding = MakeLinkProto("Mine", "key in (ABC-1)");
    hiding.HideParents = true;
    bool created = false;
    const std::string hidingId = views.AddOrFindInBucket("Jira", hiding, cfg, created);
    REQUIRE(created);

    ViewDefinition showing = MakeLinkProto("Links: ABC-1", "key in (ABC-1)");
    showing.HideParents = false;
    bool createdShowing = false;
    const std::string showingId = views.AddOrFindInBucket("Jira", showing, cfg, createdShowing);
    CHECK(createdShowing);
    CHECK(showingId != hidingId);
    REQUIRE(views.Find(showingId) != nullptr);
    CHECK_FALSE(views.Find(showingId)->HideParents);
    REQUIRE(views.Find(hidingId) != nullptr);
    CHECK(views.Find(hidingId)->HideParents); // the user's own view is untouched

    // The next paste reuses the view that shows them, and a hiding prototype still reuses the hiding one.
    bool again = true;
    CHECK(views.AddOrFindInBucket("Jira", showing, cfg, again) == showingId);
    CHECK_FALSE(again);
    CHECK(views.AddOrFindInBucket("Jira", hiding, cfg, again) == hidingId);
    CHECK_FALSE(again);
}

TEST_CASE("Views::AddOrFindInBucket keeps the same rule for another backend's bucket") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Plane");
    Views views;
    views.EnsureLoaded(cfg);
    ViewDefinition hiding = MakeLinkProto("Mine", "key in (ABC-1)");
    hiding.HideParents = true;
    bool created = false;
    const std::string hidingId = views.AddOrFindInBucket("Jira", hiding, cfg, created);
    REQUIRE(created);
    ViewDefinition showing = MakeLinkProto("Links: ABC-1", "key in (ABC-1)");
    showing.HideParents = false;
    const std::string showingId = views.AddOrFindInBucket("Jira", showing, cfg, created);
    CHECK(created);
    CHECK(showingId != hidingId);
    bool again = true;
    CHECK(views.AddOrFindInBucket("Jira", showing, cfg, again) == showingId);
    CHECK_FALSE(again);
}

TEST_CASE("Views::AddOrFindInBucket gives same-named views with different queries distinct ids") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Jira");
    Views views;
    views.EnsureLoaded(cfg);

    bool createdA = false;
    bool createdB = false;
    const std::string a = views.AddOrFindInBucket("Jira", MakeLinkProto("Links", "key in (ABC-1)"), cfg, createdA);
    const std::string b = views.AddOrFindInBucket("Jira", MakeLinkProto("Links", "key in (ABC-2)"), cfg, createdB);
    CHECK(createdA);
    CHECK(createdB);
    CHECK(a == "links");
    CHECK(b == "links_2");
    CHECK(a != b);
}

TEST_CASE("Views::AddOrFindInBucket writes another backend's bucket and leaves the active slice untouched" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Plane");
    Views views;
    views.EnsureLoaded(cfg);
    const ViewsStore sliceBefore = views.GetStore();
    const std::uint64_t revBefore = views.GetRevision();

    bool created = false;
    const std::string id =
        views.AddOrFindInBucket("Jira", MakeLinkProto("Links: ABC-1", "key in (ABC-1)"), cfg, created);
    CHECK(created);
    CHECK(views.GetRevision() > revBefore);
    CHECK(views.GetStore().ActiveViewId == sliceBefore.ActiveViewId);
    REQUIRE(views.GetStore().Views.size() == sliceBefore.Views.size());
    CHECK(views.GetStore().Views == sliceBefore.Views);
    CHECK(views.Find(id) == nullptr);

    REQUIRE(views.GetDiskBackends().count("Jira") == 1);
    const ViewWorkspaceState& jira = views.GetDiskBackends().at("Jira");
    CHECK(HasViewWithId(jira.Views, id));
    CHECK(jira.Views.size() >= 2);
    CHECK(jira.ActiveViewId != id);
    CHECK_FALSE(jira.ActiveViewId.empty());

    const std::uint64_t revAfterCreate = views.GetRevision();
    const std::size_t jiraViewCount = jira.Views.size(); // `jira` refers to the live bucket: count it before the call
    bool createdAgain = true;
    const std::string again =
        views.AddOrFindInBucket("Jira", MakeLinkProto("Links: ABC-1", "key in (ABC-1)"), cfg, createdAgain);
    CHECK_FALSE(createdAgain);
    CHECK(again == id);
    CHECK(views.GetRevision() == revAfterCreate);
    CHECK(views.GetDiskBackends().at("Jira").Views.size() == jiraViewCount);
}

TEST_CASE("Views::FindInBucket resolves the active slice and other buckets, nullptr when absent") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Plane");
    Views views;
    views.EnsureLoaded(cfg);

    bool created = false;
    const std::string planeId = views.AddOrFindInBucket("Plane", MakeLinkProto("Plane links", "id = 1"), cfg, created);
    REQUIRE(created);
    const std::string jiraId =
        views.AddOrFindInBucket("Jira", MakeLinkProto("Links: ABC-1", "key in (ABC-1)"), cfg, created);
    REQUIRE(created);

    const ViewDefinition* planeView = views.FindInBucket("Plane", planeId);
    REQUIRE(planeView != nullptr);
    CHECK(planeView->Jql == "id = 1");
    CHECK(planeView == views.Find(planeId));

    const ViewDefinition* jiraView = views.FindInBucket("jira", jiraId);
    REQUIRE(jiraView != nullptr);
    CHECK(jiraView->Jql == "key in (ABC-1)");

    CHECK(views.FindInBucket("Plane", jiraId) == nullptr);
    CHECK(views.FindInBucket("Jira", "no_such_view") == nullptr);
    CHECK(views.FindInBucket("Linear", jiraId) == nullptr);
}

TEST_CASE("Views::AddOrFindInBucket keeps the prototype's columns through normalisation") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    const TrackerConfig cfg = MakeCfg("Jira");
    Views views;
    views.EnsureLoaded(cfg);

    ViewDefinition proto = MakeLinkProto("Links: ABC-1", "key in (ABC-1)");
    proto.Columns = {{"id", 90.0f}, {"field:summary", 321.0f}, {"field:status", 0.0f}};
    proto.Id = "should_be_kept_as_base";

    bool created = false;
    const std::string id = views.AddOrFindInBucket("Jira", proto, cfg, created);
    REQUIRE(created);
    CHECK(id == "should_be_kept_as_base");
    const ViewDefinition* view = views.FindInBucket("Jira", id);
    REQUIRE(view != nullptr);
    REQUIRE(view->Columns.size() == 3);
    CHECK(view->Columns[0].Key == "id");
    CHECK(view->Columns[0].Width == doctest::Approx(90.0f));
    CHECK(view->Columns[1].Key == "field:summary");
    CHECK(view->Columns[1].Width == doctest::Approx(321.0f));
    CHECK(view->Columns[2].Key == "field:status");
    CHECK(view->Columns[2].Width > 0.0f);
}

TEST_CASE("Views::AddOrFindInBucket loads the store first when EnsureLoaded has not run") {
    smatchet_tests::TestEnvGuard env;
    ViewsFileCleanup cleanup;

    Views views;
    bool created = false;
    const std::string id =
        views.AddOrFindInBucket("Jira", MakeLinkProto("Links: ABC-1", "key in (ABC-1)"), MakeCfg("Jira"), created);
    CHECK(created);
    REQUIRE(views.Find(id) != nullptr);
    CHECK(views.GetStore().ActiveViewId == "default_view");
}
