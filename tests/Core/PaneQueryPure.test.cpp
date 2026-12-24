#include <doctest/doctest.h>

#include "Sync/PaneQueryPure.h"

#include <string>

using smatchet::sync::AdoptPaneViewQuery;
using smatchet::sync::PaneSyncConfig;

namespace {

ViewDefinition View(const std::string& id, const std::string& jql) {
    ViewDefinition v;
    v.Id = id;
    v.Jql = jql;
    v.Fields = {"summary", id};
    return v;
}

TrackerConfig Focused() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.JqlQuery = "project = ABC";
    cfg.SelectedFields = {"focused"};
    return cfg;
}

} // namespace

TEST_CASE("PaneSyncConfig: only a pane on the focused tracker keeps the focused query") {
    CHECK(PaneSyncConfig(Focused(), "Jira").JqlQuery == "project = ABC");
    CHECK(PaneSyncConfig(Focused(), "").TrackerType == "Jira");
    const TrackerConfig other = PaneSyncConfig(Focused(), "GitHub");
    CHECK(other.TrackerType == "GitHub");
    CHECK(other.JqlQuery.empty());
}

TEST_CASE("AdoptPaneViewQuery: a pane runs its own view, and the tracker's active one when that is gone") {
    ViewsStore views;
    views.Views = {View("v1", "is:open"), View("v2", "is:closed")};
    views.ActiveViewId = "v2";

    TrackerConfig cfg = Focused();
    CHECK(AdoptPaneViewQuery(views, "v1", false, cfg) == "v1");
    CHECK(cfg.JqlQuery == "is:open");
    CHECK(cfg.SelectedFields == View("v1", "").Fields);
    CHECK(views.ActiveViewId == "v1");

    // Deleted while another pane showed it: never the focused pane's query (#3152).
    views.ActiveViewId = "v2";
    cfg = Focused();
    CHECK(AdoptPaneViewQuery(views, "deleted", false, cfg) == "v2");
    CHECK(cfg.JqlQuery == "is:closed");
    views.ActiveViewId = "deleted";
    CHECK(AdoptPaneViewQuery(views, "deleted", false, cfg) == "v1");

    // The focused pane's view was made a moment ago and is not on disk yet: its query is already in the config.
    cfg = Focused();
    CHECK(AdoptPaneViewQuery(views, "just-made", true, cfg).empty());
    CHECK(cfg.JqlQuery == "project = ABC");

    // No saved view: the focused query stays, and a pane of another tracker (query dropped) takes its own active view.
    CHECK(AdoptPaneViewQuery(views, "", false, cfg).empty());
    CHECK(cfg.JqlQuery == "project = ABC");
    views.ActiveViewId = "v2";
    cfg.JqlQuery.clear();
    CHECK(AdoptPaneViewQuery(views, "", false, cfg) == "v2");
    CHECK(cfg.JqlQuery == "is:closed");

    ViewsStore none;
    cfg.JqlQuery.clear();
    CHECK(AdoptPaneViewQuery(none, "gone", false, cfg).empty());
}
