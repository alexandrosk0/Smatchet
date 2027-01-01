// A Plane profile upgraded from 0.7.0 starts offline: until the field list is fetched, the cells follow the one 0.7.0
// saved (#3608). From that file through the startup restore, the grid's columns and the offline queue to the body Plane
// gets. Linked into SmatchetCommandsTests: the restore needs the real (headless) AppController and the grid model its
// ImGui code, which only the posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/FakeEditMetaDeps.h"
#include "../support/FakeFieldEditDeps.h"
#include "../support/OfflineQueueTestEnv.h"
#include "../support/PlaneCatalogV070.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "EditMetaCacheService.h"
#include "FieldEditPipelineService.h"
#include "IssueTransitionsCacheService.h"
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
std::shared_ptr<const std::vector<TrackerField>>
StartAfterUpgrade(AppController& app, const nlohmann::json& saved = smatchet_tests::v070::PlaneFields()) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "https://api.plane.so";
    cfg.PlaneWorkspaceSlug = "ws";
    {
        std::ofstream out(ConfigManager::GetUserDataDirectory() + "smatchet_field_catalog_cache.json",
                          std::ios::binary | std::ios::trunc);
        out << smatchet_tests::v070::CacheFile(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, std::string()),
                                               "Plane", "https://api.plane.so|ws", saved);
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

/// The body Plane gets when `values` are queued offline for a field of a cell that shows `shown`, or why they were not.
nlohmann::json SentAfterEdit(const TrackerField& field, const std::string& shown,
                             const std::vector<std::string>& values) {
    const auto client = std::make_shared<PlaneClient>(); // no member list yet: names are looked up in the saved field
    smatchet_tests::FakeFieldEditDeps deps;
    deps.BackendImpl = client;
    deps.BackendKeyImpl = "Plane@api.plane.so/ws";
    smatchet_tests::FakeEditMetaDeps editMetaDeps;
    editMetaDeps.BackendImpl = client;
    EditMetaCacheService editMeta(editMetaDeps);
    IssueTransitionsCacheService transitions(editMetaDeps);
    FieldEditPipelineService pipeline(deps, editMeta, transitions);
    FieldEditCommitRequest edit;
    edit.IssueId = "SMT-1";
    edit.Field = field;
    edit.Values = values;
    edit.OriginalValue = shown;
    edit.HasOriginalValue = true;
    const FieldEditCommitOutcome outcome = pipeline.QueueWithoutSending(edit);
    if (outcome.Kind != FieldEditCommitKind::QueuedOffline) {
        return nlohmann::json{{"refused", outcome.Error}};
    }
    REQUIRE(deps.Enqueued.size() == 1);
    return smatchet::plane::ToPlaneWireFields(nlohmann::json::parse(deps.Enqueued.front().FieldsPayloadJson));
}

/// The same after the user picks the person `id`. The values are those TicketFieldEditor.cpp queues: the tick-box
/// editor sends every ticked person (a pick of a ticked one unticks it), the single-choice editor the one picked.
nlohmann::json SentAfterPick(const TrackerFieldCatalogIndex& catalog, const std::string& shown, const std::string& id) {
    const TrackerField* const assignee = catalog.Find("assignee");
    REQUIRE(assignee != nullptr);
    std::vector<std::string> values;
    if (CellPlan(catalog, "assignee") == Plan::MultiSelect) {
        values = TrackerFieldValueUtils::ResolveCurrentSelectionIds(*assignee, shown);
    }
    const auto ticked = std::find(values.begin(), values.end(), id);
    if (ticked != values.end()) {
        values.erase(ticked);
    } else {
        values.push_back(id);
    }
    std::sort(values.begin(), values.end());
    return SentAfterEdit(*assignee, shown, values);
}

nlohmann::json Assignees(const std::vector<std::string>& ids) { return nlohmann::json{{"assignees", ids}}; }

} // namespace

TEST_CASE("Plane upgraded from 0.7.0: a pick in the assignee cell keeps the others before the field list is fetched "
          "(#3608)" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const std::shared_ptr<const std::vector<TrackerField>> fields = StartAfterUpgrade(app);
    const TrackerFieldCatalogIndex catalog(*fields);

    CHECK(CellPlan(catalog, "assignee") == Plan::MultiSelect);
    CHECK(SentAfterPick(catalog, "Ann Lee, Bo Ito", "u3") == Assignees({"u1", "u2", "u3"}));
    CHECK(SentAfterPick(catalog, "Ann Lee, Bo Ito", "u2") == Assignees({"u1"})); // unticked: only that person goes
    // 0.7.0 saved "Doe, Jane"; rows read by this build spell it without the comma.
    CHECK(SentAfterPick(catalog, "Ann Lee, Doe Jane", "u2") == Assignees({"u1", "u2", "u3"}));
}

TEST_CASE("Plane upgraded from 0.7.0: two people whose names differ only by a comma are not mixed up (#3608)" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    nlohmann::json saved = smatchet_tests::v070::PlaneFields();
    saved[4]["allowed_value_options"].push_back(smatchet_tests::v070::Option("u4", "Doe Jane"));
    const std::shared_ptr<const std::vector<TrackerField>> fields = StartAfterUpgrade(app, saved);
    const TrackerFieldCatalogIndex catalog(*fields);

    // A pick goes by the id, so either of them can be added.
    CHECK(SentAfterPick(catalog, "Ann Lee", "u3") == Assignees({"u1", "u3"}));
    CHECK(SentAfterPick(catalog, "Ann Lee", "u4") == Assignees({"u1", "u4"}));
    // A row that shows the name does not say which of them is assigned: the edit is refused.
    const nlohmann::json sent = SentAfterPick(catalog, "Doe Jane", "u1");
    CHECK(sent.value("refused", std::string()).find("shares a name") != std::string::npos);
}

TEST_CASE("Plane upgraded from 0.7.0: the priority cell lists what Plane takes before the field list is fetched "
          "(#3608)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    const std::shared_ptr<const std::vector<TrackerField>> fields = StartAfterUpgrade(app);
    const TrackerFieldCatalogIndex catalog(*fields);
    CHECK(CellPlan(catalog, "priority") == Plan::SingleSelect);

    const TrackerField* const priority = catalog.Find("priority");
    REQUIRE(priority != nullptr);
    std::vector<std::string> sent;
    for (const TrackerFieldOption& option : priority->AllowedValueOptions) {
        sent.push_back(SentAfterEdit(*priority, "low", {option.Id}).value("priority", std::string("refused")));
    }
    CHECK(sent == std::vector<std::string>{"none", "low", "medium", "high", "urgent"}); // Plane's own spelling
}
