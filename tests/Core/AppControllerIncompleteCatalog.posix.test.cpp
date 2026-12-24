// AppController::RefreshFieldCatalog when Jira answers the field list but not every option list (#2933): the pane gets
// the saved options for what is missing, and the saved copy keeps them. Linked into SmatchetCommandsTests: it needs the
// real (headless) AppController, which only the posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "FieldCatalogCache.h"
#include "GridContextDepsAdapter.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

TrackerFieldCatalogResult PriorityCatalog(const std::vector<std::string>& options, bool incomplete) {
    TrackerField field;
    field.Id = "priority";
    field.Name = "Priority";
    field.Family = TrackerFieldFamily::SelectSingle;
    field.OptionsIncomplete = incomplete;
    for (const std::string& value : options) {
        TrackerFieldOption option;
        option.Id = "id-" + value;
        option.Value = value;
        field.AllowedValueOptions.push_back(option);
        field.AllowedValues.push_back(value);
    }
    TrackerFieldCatalogResult catalog;
    catalog.Fields.push_back(std::move(field));
    return catalog;
}

/// The options of the priority field; the pane's catalog also holds fields the app adds itself.
std::vector<std::string> PriorityOptions(const std::vector<TrackerField>& fields) {
    for (const TrackerField& field : fields) {
        if (field.Id == "priority") {
            return field.AllowedValues;
        }
    }
    return std::vector<std::string>();
}

bool RefreshWith(AppController& app, TrackerFieldCatalogResult catalog) {
    GridContextDepsAdapter adapter(app);
    auto backend = std::make_unique<smatchet_tests::FakeTrackerClient>();
    backend->SetFieldCatalogResult(std::move(catalog));
    adapter.SetBackend(std::move(backend));
    const bool refreshed = app.RefreshFieldCatalog(ConfigManager::Load());
    REQUIRE(app.FlushFieldCatalogSnapshotIo());
    return refreshed;
}

} // namespace

TEST_CASE("AppController::RefreshFieldCatalog keeps the saved options for a list that could not be loaded") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    REQUIRE(RefreshWith(app, PriorityCatalog({"High", "Low"}, false)));
    REQUIRE(RefreshWith(app, PriorityCatalog({}, true)));

    CHECK(PriorityOptions(*app.GetAvailableFields()) == std::vector<std::string>{"High", "Low"});

    std::vector<TrackerField> saved;
    std::vector<TrackerComponent> components;
    std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta;
    std::string error;
    REQUIRE(FieldCatalogCache::TryLoadFieldCatalogSnapshot(
        FieldCatalogCache::BuildFieldCatalogCacheKey(ConfigManager::Load(), std::string()), saved, components,
        issueTypeMeta, error));
    CHECK(PriorityOptions(saved) == std::vector<std::string>{"High", "Low"});
}
