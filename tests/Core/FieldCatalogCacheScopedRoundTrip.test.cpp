#include <doctest/doctest.h>

#include "ConfigManager.h"
#include "FieldCatalogCache.h"
#include "TrackerFieldSchema.h"

#include "../support/LinearTestAccounts.h"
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

TrackerConfig JiraConfig() {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "big.example";
    return cfg;
}

std::string JiraKey(const std::string& project) {
    return FieldCatalogCache::BuildFieldCatalogCacheKey(JiraConfig(), project);
}

nlohmann::json ReadCacheFile() {
    std::ifstream in(ConfigManager::GetUserDataDirectory() + "smatchet_field_catalog_cache.json");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return nlohmann::json::parse(text);
}

void WriteCacheFile(const nlohmann::json& root) {
    std::ofstream(ConfigManager::GetUserDataDirectory() + "smatchet_field_catalog_cache.json") << root.dump();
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

TEST_CASE("FieldCatalogCache: a site with 7,000 users and six user fields loads again for every project (#2954)") {
    smatchet_tests::TestEnvGuard env;
    const std::vector<TrackerFieldOption> roster = Roster(7000);
    std::vector<TrackerField> fields;
    for (int i = 0; i < 6; ++i) {
        fields.push_back(UserField("user_" + std::to_string(i), roster));
    }
    REQUIRE(SaveJira("ONE", fields));
    REQUIRE(SaveJira("TWO", fields));
    const std::vector<TrackerField> loaded = LoadJira("ONE");
    REQUIRE(loaded.size() == 6);
    CHECK(loaded[5].AllowedValueOptions.size() == 7000);
    CHECK(loaded[5].AllowedValueOptions[6999].Id == roster[6999].Id);
    CHECK(loaded[5].AllowedValues == fields[5].AllowedValues);
    CHECK(LoadJira("TWO").size() == 6);
}

TEST_CASE("FieldCatalogCache: only a field whose options are the saved user list refers to it") {
    smatchet_tests::TestEnvGuard env;
    const std::vector<TrackerFieldOption> roster = Roster(3);
    TrackerField reviewers = UserField("reviewers", Roster(2));
    TrackerField approver = UserField("approver", roster);
    approver.AllowedValueOptions[1].PayloadJson = "{\"accountId\":\"x\"}";
    REQUIRE(SaveJira("ONE", {UserField("assignee", roster), reviewers, approver, UserField("empty", {})}));
    const std::vector<TrackerField> loaded = LoadJira("ONE");
    REQUIRE(loaded.size() == 4);
    CHECK(loaded[0].AllowedValueOptions.size() == 3);
    CHECK(loaded[1].AllowedValueOptions.size() == 2);
    REQUIRE(loaded[2].AllowedValueOptions.size() == 3);
    CHECK(loaded[2].AllowedValueOptions[1].PayloadJson == approver.AllowedValueOptions[1].PayloadJson);
    CHECK(loaded[3].AllowedValueOptions.empty());
}

TEST_CASE("FieldCatalogCache: a user list leaves the file with the last project of its site") {
    smatchet_tests::TestEnvGuard env;
    REQUIRE(SaveJira("ONE", {UserField("assignee", Roster(3))}));
    REQUIRE(SaveJira("TWO", {UserField("assignee", Roster(3))}));
    const auto fileHoldsUsers = []() {
        std::ifstream in(ConfigManager::GetUserDataDirectory() + "smatchet_field_catalog_cache.json");
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return text.find("Person Number 1") != std::string::npos;
    };
    REQUIRE(FieldCatalogCache::ForgetProject("ONE", "Jira", "big.example"));
    CHECK(fileHoldsUsers());
    CHECK(LoadJira("TWO").at(0).AllowedValueOptions.size() == 3);
    REQUIRE(FieldCatalogCache::ForgetProject("TWO", "Jira", "big.example"));
    CHECK_FALSE(fileHoldsUsers());
}

TEST_CASE("FieldCatalogCache: a save never leaves a file that the next load would discard") {
    smatchet_tests::TestEnvGuard env;
    TrackerField big;
    big.Id = "big";
    big.RawFieldDefinitionJson.assign(1500 * 1024, 'x');
    for (const char* project : {"ONE", "TWO", "THREE"}) { // 4.5 MB together, over the loader's 4 MB
        REQUIRE(SaveJira(project, {big}));
    }
    CHECK(LoadJira("THREE").size() == 1);
    big.RawFieldDefinitionJson.assign(5 * 1024 * 1024, 'x');
    CHECK_FALSE(SaveJira("FOUR", {big})); // too large by itself: the file stays as it was
    CHECK(LoadJira("THREE").size() == 1);
}

TEST_CASE("FieldCatalogCache: an incomplete catalog keeps the saved copy and is completed from it (#2933)") {
    smatchet_tests::TestEnvGuard env;
    TrackerField priority;
    priority.Id = "priority";
    priority.Family = TrackerFieldFamily::SelectSingle;
    TrackerFieldOption high;
    high.Id = "1";
    high.Value = "High";
    priority.AllowedValueOptions = {high};
    priority.AllowedValues = {"High"};
    TrackerField missing = priority;
    missing.AllowedValueOptions.clear();
    missing.AllowedValues.clear();
    missing.Family = TrackerFieldFamily::Text;
    missing.OptionsIncomplete = true;
    TrackerField added;
    added.Id = "customfield_1";

    TrackerFieldCatalogResult fetched;
    fetched.Fields = {missing, added};
    SUBCASE("a saved copy exists") {
        REQUIRE(SaveJira("ONE", {priority}));
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        REQUIRE(fetched.Fields.size() == 2);
        CHECK(fetched.Fields[0].AllowedValues == std::vector<std::string>{"High"});
        CHECK(fetched.Fields[0].AllowedValueOptions.size() == 1);
        CHECK(fetched.Fields[0].Family == TrackerFieldFamily::SelectSingle);
        CHECK_FALSE(fetched.Warning.empty());
        nlohmann::json root = ReadCacheFile();
        root["entries"][0]["savedUnix"] = 1000; // an old copy
        WriteCacheFile(root);
        CHECK(SaveJira("ONE", fetched.Fields)); // the new field is kept, the save time stays that of the full copy
        std::int64_t after = -1;
        const std::vector<TrackerField> saved = LoadJira("ONE", &after);
        REQUIRE(saved.size() == 2);
        CHECK(saved[0].AllowedValueOptions.size() == 1);
        CHECK(after == 1000);
    }
    SUBCASE("a save that would lose the saved options is not made") {
        REQUIRE(SaveJira("ONE", {priority}));
        CHECK(SaveJira("ONE", fetched.Fields)); // not filled first
        CHECK(LoadJira("ONE").size() == 1);
    }
    SUBCASE("lists that load in parts keep what did load") {
        const auto listField = [](const std::string& id, TrackerFieldFamily family,
                                  const std::vector<std::string>& names) {
            TrackerField field;
            field.Id = id;
            field.Family = family;
            for (const std::string& name : names) {
                TrackerFieldOption option;
                option.Id = "id-" + name;
                option.Value = name;
                field.AllowedValueOptions.push_back(option);
                field.AllowedValues.push_back(name);
            }
            return field;
        };
        REQUIRE(SaveJira("ONE", {listField("sprint", TrackerFieldFamily::Sprint, {"S1", "S2"}),
                                 listField("components", TrackerFieldFamily::Unknown, {"UI"})}));
        fetched.Fields = {listField("sprint", TrackerFieldFamily::Sprint, {"S2", "S42"}),
                          listField("components", TrackerFieldFamily::Unknown, {"Core"})};
        fetched.Fields[0].OptionsIncomplete = true;
        fetched.Fields[1].OptionsIncomplete = true;
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        CHECK(fetched.Fields[0].AllowedValues == std::vector<std::string>{"S2", "S42", "S1"});
        CHECK(fetched.Fields[0].AllowedValueOptions.size() == 3);
        CHECK(fetched.Fields[1].AllowedValues == std::vector<std::string>{"Core", "UI"});
    }
    SUBCASE("none exists: it is saved, but never counts as fresh") {
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        CHECK(fetched.Fields[0].AllowedValueOptions.empty());
        CHECK(SaveJira("ONE", fetched.Fields));
        std::int64_t savedUnix = -1;
        CHECK(LoadJira("ONE", &savedUnix).size() == 2);
        CHECK(savedUnix == 0);
    }
    SUBCASE("a complete catalog is left alone") {
        fetched.Fields[0].OptionsIncomplete = false;
        REQUIRE(SaveJira("ONE", {priority}));
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        CHECK(fetched.Fields[0].AllowedValueOptions.empty());
        CHECK(fetched.Warning.empty());
    }
}

TEST_CASE("FieldCatalogCache: a snapshot whose user list is gone does not count as fresh") {
    smatchet_tests::TestEnvGuard env;
    REQUIRE(SaveJira("ONE", {UserField("assignee", Roster(3))}));
    CHECK(FieldCatalogCache::FieldCatalogSnapshotSavedUnix(JiraKey("ONE")) > 0);
    nlohmann::json root = ReadCacheFile();
    REQUIRE(root.erase("user_lists") == 1); // what an older build does to a key it does not know
    WriteCacheFile(root);
    std::int64_t savedUnix = -1;
    CHECK(LoadJira("ONE", &savedUnix).size() == 1);
    CHECK(savedUnix == 0);
    CHECK(FieldCatalogCache::FieldCatalogSnapshotSavedUnix(JiraKey("ONE")) == 0);
    // Nor does the copy that a fetch without users makes of it.
    TrackerField assignee = UserField("assignee", {});
    assignee.OptionsIncomplete = true;
    REQUIRE(SaveJira("ONE", {assignee}));
    CHECK(FieldCatalogCache::FieldCatalogSnapshotSavedUnix(JiraKey("ONE")) == 0);
}

TEST_CASE("FieldCatalogCache: saved components and issue types stand in only for the ones that did not load (#2933)") {
    smatchet_tests::TestEnvGuard env;
    const auto field = [](const std::string& id, bool incomplete) {
        TrackerField f;
        f.Id = id;
        f.OptionsIncomplete = incomplete;
        return f;
    };
    const auto issueType = [](const std::string& project, const std::string& name) {
        TrackerIssueTypeCreateMeta meta;
        meta.ProjectKey = project;
        meta.IssueTypeName = name;
        return meta;
    };
    TrackerComponent ui;
    ui.Id = "1";
    ui.Name = "UI";
    TrackerComponent core;
    core.Id = "2";
    core.Name = "Core";
    std::string error;
    REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(
        JiraKey("ONE"), "Jira", "big.example", "ONE", 16, {field("components", false), field("priority", false)},
        {ui, core}, {issueType("ONE", "Bug"), issueType("OTHER", "Task")}, error));

    TrackerFieldCatalogResult fetched;
    SUBCASE("components that loaded in part are completed") {
        fetched.Fields = {field("components", true), field("priority", false)};
        fetched.Components = {ui};
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        REQUIRE(fetched.Components.size() == 2);
        CHECK(fetched.Components[1].Name == "Core");
    }
    SUBCASE("components that loaded are left alone, also when there are none") {
        fetched.Fields = {field("components", false), field("priority", true)};
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        CHECK(fetched.Components.empty());
    }
    SUBCASE("issue types come from the same project only") {
        fetched.Fields = {field("priority", true)};
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        REQUIRE(fetched.IssueTypeMeta.size() == 1);
        CHECK(fetched.IssueTypeMeta[0].IssueTypeName == "Bug");
    }
    SUBCASE("a project key typed in lower case is the same project") {
        TrackerFieldCatalogResult lower;
        lower.Fields = {field("priority", true)};
        REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(JiraKey("one"), "Jira", "big.example", "one", 16,
                                                            {field("priority", false)}, {}, {issueType("ONE", "Bug")},
                                                            error));
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "one", lower);
        CHECK(lower.IssueTypeMeta.size() == 1);
    }
    SUBCASE("issue types that loaded are left alone") {
        fetched.Fields = {field("priority", true)};
        fetched.IssueTypeMeta = {issueType("ONE", "Story")};
        FieldCatalogCache::FillIncompleteOptionsFromSnapshot(JiraConfig(), "ONE", fetched);
        REQUIRE(fetched.IssueTypeMeta.size() == 1);
        CHECK(fetched.IssueTypeMeta[0].IssueTypeName == "Story");
    }
}

TEST_CASE("FieldCatalogCache (#3421): each Linear workspace and each of its users has a catalog of their own") {
    const auto identified = [](const std::string& apiKey, const std::string& workspace) {
        return smatchet_tests::KnownLinearAccount(apiKey, workspace, "user-1");
    };
    TrackerConfig first;
    first.TrackerType = "Linear";
    first.LinearTeamKey = "ENG";
    first.LinearApiKey = "first";
    first.LinearAccounts = {identified("first", "org-1"), identified("rotated", "org-1"), identified("second", "org-2"),
                            smatchet_tests::KnownLinearAccount("colleague", "org-1", "user-2")};
    TrackerConfig rotated = first;
    rotated.LinearApiKey = "rotated";
    TrackerConfig second = first;
    second.LinearApiKey = "second";
    TrackerConfig colleague = first; // a private team or its people must not show for another user
    colleague.LinearApiKey = "colleague";
    using FieldCatalogCache::BuildFieldCatalogCacheKey;
    using FieldCatalogCache::BuildFieldCatalogIndexIdentity;
    CHECK(BuildFieldCatalogCacheKey(first, "") == BuildFieldCatalogCacheKey(rotated, ""));
    CHECK(BuildFieldCatalogCacheKey(first, "") != BuildFieldCatalogCacheKey(second, ""));
    CHECK(BuildFieldCatalogIndexIdentity(first).endpoint == BuildFieldCatalogIndexIdentity(rotated).endpoint);
    CHECK(BuildFieldCatalogIndexIdentity(first).endpoint != BuildFieldCatalogIndexIdentity(second).endpoint);
    CHECK(BuildFieldCatalogCacheKey(first, "") != BuildFieldCatalogCacheKey(colleague, ""));
    CHECK(BuildFieldCatalogIndexIdentity(first).endpoint != BuildFieldCatalogIndexIdentity(colleague).endpoint);
}
