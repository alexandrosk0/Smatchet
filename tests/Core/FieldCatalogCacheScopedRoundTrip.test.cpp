#include <doctest/doctest.h>

#include "ConfigManager.h"
#include "FieldCatalogCache.h"
#include "TrackerFieldSchema.h"

#include "../support/TestEnvGuard.h"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

// Regression coverage for the Fix C plumbing:
//   the Jira `components` field renders as plain text in the ticket grid because the
//   project-scoped catalog (which carries Phase-3 component options) was persisted under
//   the UNSCOPED ("") cache key and lost. The fix saves + reloads the catalog under the
//   project-scoped key. These tests pin that the scoped key is the carrier of the options
//   and that the unscoped key does NOT see them — i.e. scope actually matters.

namespace {

TrackerField MakeComponentsField(bool withOptions) {
    TrackerField f;
    f.Id = "components";
    f.Name = "Components";
    f.IsArray = true; // Jira components schema is type=array, items=component
    f.ItemsType = "component";
    f.Family = TrackerFieldFamily::SelectMulti; // classified opts-independently
    if (withOptions) {
        TrackerFieldOption opt;
        opt.Id = "10001";
        opt.Value = "Backend";
        f.AllowedValueOptions.push_back(opt);
        TrackerFieldOption opt2;
        opt2.Id = "10002";
        opt2.Value = "Frontend";
        f.AllowedValueOptions.push_back(opt2);
    }
    return f;
}

const TrackerField* FindField(const std::vector<TrackerField>& fields, const std::string& id) {
    for (const auto& f : fields) {
        if (f.Id == id) {
            return &f;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("FieldCatalogCache: a saved Jira catalog loads each status name once; another tracker's stays as saved") {
    smatchet_tests::TestEnvGuard env;

    TrackerField status;
    status.Id = "status";
    status.Family = TrackerFieldFamily::Status;
    for (const char* id : {"3", "10023"}) { // as a snapshot from before the catalog merged them holds it
        TrackerFieldOption opt;
        opt.Id = id;
        opt.Value = "In Progress";
        status.AllowedValueOptions.push_back(opt);
        status.AllowedValues.push_back(opt.Value);
    }
    const std::vector<TrackerField> fields{status};

    const auto load = [](const std::string& key) {
        std::vector<TrackerField> outFields;
        std::vector<TrackerComponent> outComponents;
        std::vector<TrackerIssueTypeCreateMeta> outMeta;
        std::string loadErr;
        REQUIRE(FieldCatalogCache::TryLoadFieldCatalogSnapshot(key, outFields, outComponents, outMeta, loadErr));
        REQUIRE(outFields.size() == 1);
        return outFields[0];
    };

    TrackerConfig jira;
    jira.TrackerType = "Jira";
    jira.Domain = "https://example.atlassian.net";
    const std::string jiraKey = FieldCatalogCache::BuildFieldCatalogCacheKey(jira, "BLOOP");
    std::string saveErr;
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(jiraKey, "Jira", jira.Domain, "BLOOP", 16, fields, {}, {},
                                                        saveErr));
    const TrackerField fromJira = load(jiraKey);
    REQUIRE(fromJira.AllowedValueOptions.size() == 1);
    CHECK(fromJira.AllowedValueOptions[0].MergedIds == std::vector<std::string>{"10023"});
    CHECK(fromJira.AllowedValues == std::vector<std::string>{"In Progress"});

    // Saved once merged, the other ids can only come back from the file itself.
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(jiraKey, "Jira", jira.Domain, "BLOOP", 16, {fromJira}, {}, {},
                                                        saveErr));
    const TrackerField reloaded = load(jiraKey);
    REQUIRE(reloaded.AllowedValueOptions.size() == 1);
    CHECK(reloaded.AllowedValueOptions[0].MergedIds == std::vector<std::string>{"10023"});

    TrackerConfig plane;
    plane.TrackerType = "Plane";
    plane.PlaneUrl = "https://plane.example";
    const std::string planeKey = FieldCatalogCache::BuildFieldCatalogCacheKey(plane, "BLOOP");
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(planeKey, "Plane", plane.PlaneUrl, "BLOOP", 16, fields, {}, {},
                                                        saveErr));
    CHECK(load(planeKey).AllowedValueOptions.size() == 2);
}

TEST_CASE("FieldCatalogCache: scoped components catalog round-trips under the project key") {
    smatchet_tests::TestEnvGuard env;

    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://example.atlassian.net";

    const std::string projectKey = "BLOOP";
    const std::string scopedKey = FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, projectKey);
    const std::string unscopedKey = FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, std::string());
    REQUIRE(scopedKey != unscopedKey);

    std::vector<TrackerField> fields;
    fields.push_back(MakeComponentsField(/*withOptions=*/true));

    std::string saveErr;
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(scopedKey, "Jira", cfg.Domain, projectKey,
                                                        /*maxProjects=*/16, fields, {}, {}, saveErr));
    CHECK(saveErr.empty());

    SUBCASE("loading under the scoped key preserves component options") {
        std::vector<TrackerField> outFields;
        std::vector<TrackerComponent> outComponents;
        std::vector<TrackerIssueTypeCreateMeta> outMeta;
        std::string loadErr;
        REQUIRE(FieldCatalogCache::TryLoadFieldCatalogSnapshot(scopedKey, outFields, outComponents, outMeta, loadErr));
        const TrackerField* comp = FindField(outFields, "components");
        REQUIRE(comp != nullptr);
        CHECK(comp->IsArray);
        CHECK(comp->ItemsType == "component");
        CHECK(comp->Family == TrackerFieldFamily::SelectMulti);
        REQUIRE(comp->AllowedValueOptions.size() == 2);
        CHECK(comp->AllowedValueOptions[0].Value == "Backend");
        CHECK(comp->AllowedValueOptions[1].Value == "Frontend");
    }

    SUBCASE("loading under the unscoped key does NOT see the scoped options (this was the bug)") {
        std::vector<TrackerField> outFields;
        std::vector<TrackerComponent> outComponents;
        std::vector<TrackerIssueTypeCreateMeta> outMeta;
        std::string loadErr;
        // No snapshot was ever saved under the unscoped key, so the load must miss — proving the
        // startup unscoped load (pre-fix) could never surface the component options.
        CHECK_FALSE(
            FieldCatalogCache::TryLoadFieldCatalogSnapshot(unscopedKey, outFields, outComponents, outMeta, loadErr));
    }
}

TEST_CASE("FieldCatalogCache: the save time is stored on save and a read does not move it") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://example.atlassian.net";
    const std::string key = FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, "SAVED");
    CHECK(FieldCatalogCache::FieldCatalogSnapshotSavedUnix(key) == 0); // nothing saved yet

    std::vector<TrackerField> fields;
    fields.push_back(MakeComponentsField(/*withOptions=*/false));
    std::string err;
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(key, "Jira", cfg.Domain, "SAVED", 16, fields, {}, {}, err));
    const std::int64_t savedAt = FieldCatalogCache::FieldCatalogSnapshotSavedUnix(key);
    CHECK(savedAt > 0);

    std::vector<TrackerField> outFields;
    std::vector<TrackerComponent> outComponents;
    std::vector<TrackerIssueTypeCreateMeta> outMeta;
    REQUIRE(FieldCatalogCache::TryLoadFieldCatalogSnapshot(key, outFields, outComponents, outMeta, err));
    CHECK(FieldCatalogCache::FieldCatalogSnapshotSavedUnix(key) == savedAt); // reading is not refreshing
}

namespace {
std::string ReadWholeFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
} // namespace

TEST_CASE("FieldCatalogCache: a load reports the save time and never writes the cache file for a fresh entry") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://example.atlassian.net";
    const std::string key = FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, "NOWRITE");
    std::vector<TrackerField> fields;
    fields.push_back(MakeComponentsField(/*withOptions=*/false));
    std::string err;
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(key, "Jira", cfg.Domain, "NOWRITE", 16, fields, {}, {}, err));
    const std::string path = ConfigManager::GetUserDataDirectory() + "smatchet_field_catalog_cache.json";
    const std::string before = ReadWholeFile(path);
    REQUIRE_FALSE(before.empty());

    std::vector<TrackerField> outFields;
    std::vector<TrackerComponent> outComponents;
    std::vector<TrackerIssueTypeCreateMeta> outMeta;
    std::int64_t savedUnix = -1;
    for (int i = 0; i < 3; ++i) {
        REQUIRE(
            FieldCatalogCache::TryLoadFieldCatalogSnapshot(key, outFields, outComponents, outMeta, err, &savedUnix));
    }

    CHECK(savedUnix == FieldCatalogCache::FieldCatalogSnapshotSavedUnix(key));
    CHECK(savedUnix > 0);
    CHECK(ReadWholeFile(path) == before); // byte-identical: the LRU touch stays in memory
    // The touch is not lost: the next save carries it and the listing already shows it.
    CHECK(FieldCatalogCache::ListCachedProjects().size() == 1);
}

TEST_CASE("FieldCatalogCache: one malformed index entry is skipped, not the whole file") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://example.atlassian.net";
    const std::string good = FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, "GOOD");
    std::vector<TrackerField> fields;
    fields.push_back(MakeComponentsField(/*withOptions=*/false));
    std::string err;
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(good, "Jira", cfg.Domain, "GOOD", 16, fields, {}, {}, err));

    // Damage a sibling index entry: wrong types for the timestamps and the key.
    const std::string path = ConfigManager::GetUserDataDirectory() + "smatchet_field_catalog_cache.json";
    nlohmann::json root = nlohmann::json::parse(ReadWholeFile(path));
    nlohmann::json bad = nlohmann::json::object();
    bad["cacheKey"] = 7;
    bad["projectKey"] = "BAD";
    bad["lastUsedUnix"] = "yesterday";
    bad["savedUnix"] = nlohmann::json::array();
    root["entries"].push_back(bad);
    nlohmann::json badTimes = nlohmann::json::object();
    badTimes["cacheKey"] = "Jira|other|X";
    badTimes["lastUsedUnix"] = "soon";
    root["entries"].push_back(badTimes);
    root["Jira|other|X"] = root[good]; // an index entry that names no snapshot is dropped, so give it one
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << root.dump();
    }

    std::vector<TrackerField> outFields;
    std::vector<TrackerComponent> outComponents;
    std::vector<TrackerIssueTypeCreateMeta> outMeta;
    std::int64_t savedUnix = 0;
    CHECK(FieldCatalogCache::TryLoadFieldCatalogSnapshot(good, outFields, outComponents, outMeta, err, &savedUnix));
    CHECK(savedUnix > 0);
    CHECK(FieldCatalogCache::FieldCatalogSnapshotSavedUnix(good) == savedUnix);
    CHECK(FieldCatalogCache::ListCachedProjects().size() >= 2); // the good entry and the readable-enough ones
}

TEST_CASE("FieldCatalogCache: TryLoadFirstFieldCatalogSnapshot loads the first candidate that has a snapshot") {
    smatchet_tests::TestEnvGuard env;

    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://example.atlassian.net";
    const std::string scopedKey = FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, "BLOOP");
    const std::string unscopedKey = FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, std::string());
    std::vector<TrackerField> fields;
    fields.push_back(MakeComponentsField(/*withOptions=*/true));
    std::string saveErr;
    // Only the unscoped snapshot exists: the project's own was never saved (or was evicted).
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(unscopedKey, "Jira", cfg.Domain, std::string(),
                                                        /*maxProjects=*/16, fields, {}, {}, saveErr));

    std::vector<TrackerField> outFields;
    std::vector<TrackerComponent> outComponents;
    std::vector<TrackerIssueTypeCreateMeta> outMeta;
    std::string loadErr;
    std::size_t loadedIndex = 99;
    std::int64_t savedUnix = 0;

    SUBCASE("the scoped miss falls through to the unscoped candidate") {
        REQUIRE(FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot({scopedKey, unscopedKey}, outFields, outComponents,
                                                                    outMeta, loadErr, loadedIndex, &savedUnix));
        CHECK(loadedIndex == 1);
        CHECK(FindField(outFields, "components") != nullptr);
        CHECK(savedUnix > 0);
    }
    SUBCASE("the first candidate wins when it has a snapshot") {
        REQUIRE(FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot({unscopedKey, scopedKey}, outFields, outComponents,
                                                                    outMeta, loadErr, loadedIndex));
        CHECK(loadedIndex == 0);
    }
    SUBCASE("no candidate has a snapshot") {
        CHECK_FALSE(FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot({scopedKey}, outFields, outComponents, outMeta,
                                                                        loadErr, loadedIndex));
        CHECK_FALSE(loadErr.empty());
        CHECK(outFields.empty());
    }
    SUBCASE("an empty candidate list loads nothing") {
        CHECK_FALSE(FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot({}, outFields, outComponents, outMeta, loadErr,
                                                                        loadedIndex));
    }
}

namespace {

std::vector<TrackerFieldOption> Roster(int count) {
    std::vector<TrackerFieldOption> users;
    for (int i = 0; i < count; ++i) {
        TrackerFieldOption user;
        user.Id = "712020:0f8fad5b-d9cb-469f-a165-" + std::to_string(100000000000LL + i);
        user.Value = "Person Number " + std::to_string(i);
        users.push_back(std::move(user));
    }
    return users;
}

TrackerField UserField(const std::string& id, const std::vector<TrackerFieldOption>& users) {
    TrackerField field;
    field.Id = id;
    field.Name = id;
    field.IsUserType = true;
    field.Family = TrackerFieldFamily::UserSingle;
    field.AllowedValueOptions = users;
    for (const TrackerFieldOption& user : users) {
        field.AllowedValues.push_back(user.Value);
    }
    return field;
}

std::string JiraKey(const std::string& project) {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "big.example";
    return FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, project);
}

bool SaveJira(const std::string& project, const std::vector<TrackerField>& fields, int maxProjects = 16) {
    std::string error;
    return FieldCatalogCache::SaveFieldCatalogSnapshot(JiraKey(project), "Jira", "big.example", project, maxProjects,
                                                       fields, {}, {}, error);
}

std::vector<TrackerField> LoadJira(const std::string& project, std::int64_t* savedUnix = nullptr) {
    std::vector<TrackerField> fields;
    std::vector<TrackerComponent> components;
    std::vector<TrackerIssueTypeCreateMeta> meta;
    std::string error;
    (void)FieldCatalogCache::TryLoadFieldCatalogSnapshot(JiraKey(project), fields, components, meta, error, savedUnix);
    return fields;
}

} // namespace

TEST_CASE("FieldCatalogCache: a site with 7,000 users and six user fields cannot be loaded again") {
    smatchet_tests::TestEnvGuard env;
    const std::vector<TrackerFieldOption> roster = Roster(7000);
    std::vector<TrackerField> fields;
    for (int i = 0; i < 6; ++i) {
        fields.push_back(UserField("user_" + std::to_string(i), roster));
    }
    REQUIRE(SaveJira("ONE", fields));
    REQUIRE(SaveJira("TWO", fields));
    const std::vector<TrackerField> loaded = LoadJira("ONE");
    CHECK(loaded.empty());
}
