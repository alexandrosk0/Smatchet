// A Plane profile upgraded from 0.7.0 starts offline: until the field list is fetched, the cells follow the one 0.7.0
// saved (#3608). From that file through the startup restore and the grid's columns to the body of the write. Linked
// into SmatchetCommandsTests: the restore needs the real (headless) AppController and the grid model its ImGui code,
// which only the posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"
#include "../support/PlaneCatalogV070.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "TicketGridModel.h"
#include "Tracker/FieldCatalogCache.h"
#include "Tracker/PlaneClient.h"
#include "Tracker/PlaneIssueMappingPure.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Tracker/TrackerFieldValueUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using Plan = TicketGridColumn::RenderPlan;

/// The catalog a start of this build installs from the file 0.7.0 left behind.
std::shared_ptr<const std::vector<TrackerField>> StartAfterUpgrade(AppController& app) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "https://api.plane.so";
    cfg.PlaneWorkspaceSlug = "ws";
    {
        std::ofstream out(ConfigManager::GetUserDataDirectory() + "smatchet_field_catalog_cache.json",
                          std::ios::binary | std::ios::trunc);
        out << smatchet_tests::v070::CacheFile(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, std::string()),
                                               "Plane", "https://api.plane.so|ws", smatchet_tests::v070::PlaneFields());
        REQUIRE(out.good());
    }
    app.LaunchStartupCatalogRestoreForTest(cfg, "Plane");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (app.IsStartupCatalogRestorePending() && std::chrono::steady_clock::now() < deadline) {
        app.PollStartupCatalogRestore();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE_FALSE(app.IsStartupCatalogRestorePending());
    std::shared_ptr<const std::vector<TrackerField>> fields = app.GetAvailableFields();
    REQUIRE(fields != nullptr);
    REQUIRE(fields->size() == 10);
    return fields;
}

Plan CellPlan(const TrackerFieldCatalogIndex& catalog, const std::string& fieldId) {
    ViewDefinition view;
    view.Columns.resize(1);
    view.Columns.front().Key = "field:" + fieldId;
    const std::vector<TicketGridColumn> columns = TicketGridColumnsBuilder::Build(view, catalog);
    REQUIRE(columns.size() == 1);
    return columns.front().Plan;
}

/// What Plane gets when the user picks the person `id` in a cell that shows `shown`. The values are those
/// TicketFieldEditor.cpp queues: the tick-box editor sends every ticked person, the single-choice editor the one
/// picked.
nlohmann::json SentAfterPick(const TrackerFieldCatalogIndex& catalog, const std::string& shown, const std::string& id) {
    const TrackerField* const assignee = catalog.Find("assignee");
    REQUIRE(assignee != nullptr);
    std::vector<std::string> values;
    if (CellPlan(catalog, "assignee") == Plan::MultiSelect) {
        values = TrackerFieldValueUtils::ResolveCurrentSelectionIds(*assignee, shown);
    }
    values.push_back(id);
    std::sort(values.begin(), values.end());
    PlaneClient offline; // no member list yet: the names are looked up in the saved field
    const Result<nlohmann::json, TrackerError> payload = offline.BuildFieldPayload(*assignee, values);
    return payload ? smatchet::plane::ToPlaneWireFields(payload.value())
                   : nlohmann::json{{"refused", payload.error().Detail}};
}

nlohmann::json Assignees(const std::vector<std::string>& ids) { return nlohmann::json{{"assignees", ids}}; }

} // namespace

TEST_CASE("Plane upgraded from 0.7.0: a pick in the assignee cell before the field list is fetched (#3608)" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const std::shared_ptr<const std::vector<TrackerField>> fields = StartAfterUpgrade(app);
    const TrackerFieldCatalogIndex catalog(*fields);

    CHECK(CellPlan(catalog, "assignee") == Plan::SingleSelect);
    CHECK(SentAfterPick(catalog, "Ann Lee, Bo Ito", "u3") == Assignees({"u3"}));
    CHECK(SentAfterPick(catalog, "Ann Lee, Doe Jane", "u2") == Assignees({"u2"}));
}

TEST_CASE("Plane upgraded from 0.7.0: the priority cell before the field list is fetched (#3608)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const std::shared_ptr<const std::vector<TrackerField>> fields = StartAfterUpgrade(app);
    CHECK(CellPlan(TrackerFieldCatalogIndex(*fields), "priority") == Plan::TextEditor);
}
