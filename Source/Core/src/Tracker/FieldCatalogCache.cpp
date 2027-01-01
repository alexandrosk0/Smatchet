#include "FieldCatalogCache.h"

#include "FieldOptionsJsonPure.h"
#include "TimeNowPure.h"

#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "Json/BoundedJsonParse.h"
#include "JsonParseUtil.h"
#include "Tracker/GitHubNativeFieldFamilyPure.h"
#include "Tracker/StatusOptionMergePure.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_set>
#include <unordered_map>

namespace {
// FieldCatalogCache exposes free functions and reads/writes a single JSON file under the user data
// directory. An `entries` index and per-read lastUsedUnix touches exist; we serialize all
// file-modifying paths so concurrent UI/HTTP/offline-replay threads don't race on read-modify-write.
std::mutex& FieldCatalogCacheFileMutex() {
    static std::mutex m;
    return m;
}

constexpr int kFieldCatalogCacheSchemaVersion = 3;
// Root key of the user lists: { "<UserListKey>": [ id, name, id, name, ... ] }. A user field's options are the site's
// whole roster, so each list is stored once and the fields refer to it (kFromUserList) instead of holding a copy.
constexpr const char* kUserListsKey = "user_lists";
constexpr const char* kFromUserList = "options_from_user_list";
// A restore moves its snapshot up the LRU order on disk at most this often: each move rewrites the whole
// cache file, and a restore can run on the UI thread. Between those writes the touch stays in memory.
constexpr std::int64_t kLruTouchIntervalSeconds = 24 * 60 * 60;
// The base URLs Preferences fills in, and the clients use, when the configured one is empty.
constexpr const char* kGitHubDefaultBaseUrl = "https://api.github.com";
constexpr const char* kLinearDefaultBaseUrl = "https://api.linear.app/graphql";

} // namespace

namespace {

void TrimAsciiWs(std::string& s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.erase(0, 1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.pop_back();
    }
}

std::string NormalizeEndpointForCache(std::string value) {
    TrimAsciiWs(value);
    while (!value.empty() && (value.back() == '/' || value.back() == '\\')) {
        value.pop_back();
    }
    const auto scheme = value.find("://");
    if (scheme == std::string::npos) {
        return value;
    }
    const size_t hostStart = scheme + 3;
    size_t hostEnd = value.find('/', hostStart);
    if (hostEnd == std::string::npos) {
        hostEnd = value.size();
    }
    std::string host = value.substr(hostStart, hostEnd - hostStart);
    std::string portSuffix;
    const size_t colon = host.find(':');
    if (colon != std::string::npos) {
        portSuffix = host.substr(colon);
        host.resize(colon);
    }
    std::transform(host.begin(), host.end(), host.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string schemePrefix = value.substr(0, hostStart);
    if (host == "app.plane.so") {
        return schemePrefix + "api.plane.so" + portSuffix;
    }
    return schemePrefix + host + portSuffix;
}

std::string FieldCatalogCachePath() {
    const std::string& base = ConfigManager::GetUserDataDirectory();
    if (base.empty()) {
        return std::string("smatchet_field_catalog_cache.json");
    }
    return base + "smatchet_field_catalog_cache.json";
}

// Where the user list of a snapshot is stored. A Jira roster belongs to the site, so its projects share one list; the
// members of another tracker's project are that project's own.
std::string UserListKey(const std::string& cacheKey) {
    return cacheKey.rfind("Jira|", 0) == 0 ? cacheKey.substr(0, cacheKey.rfind('|')) : cacheKey;
}

// True for options that are only ids and names, which is all a stored user list keeps.
bool IsPlainUserOptions(const TrackerField& f) {
    if (!f.IsUserType || f.AllowedValueOptions.empty() || f.AllowedValues.size() != f.AllowedValueOptions.size()) {
        return false;
    }
    for (std::size_t i = 0; i < f.AllowedValueOptions.size(); ++i) {
        const TrackerFieldOption& o = f.AllowedValueOptions[i];
        if (o.Value != f.AllowedValues[i] || !o.SecondaryValue.empty() || !o.PayloadJson.empty() ||
            !o.Children.empty() || !o.MergedIds.empty() || o.Disabled) {
            return false;
        }
    }
    return true;
}

nlohmann::json UserListToJson(const std::vector<TrackerFieldOption>& users) {
    nlohmann::json list = nlohmann::json::array();
    for (const TrackerFieldOption& user : users) {
        list.push_back(user.Id);
        list.push_back(user.Value);
    }
    return list;
}

std::vector<TrackerFieldOption> UserListFromJson(const nlohmann::json& root, const std::string& cacheKey) {
    std::vector<TrackerFieldOption> users;
    const auto lists = root.find(kUserListsKey);
    if (lists == root.end() || !lists->is_object()) {
        return users;
    }
    const auto list = lists->find(UserListKey(cacheKey));
    if (list == lists->end() || !list->is_array()) {
        return users;
    }
    users.reserve(list->size() / 2);
    for (std::size_t i = 0; i + 1 < list->size(); i += 2) {
        const nlohmann::json& id = (*list)[i];
        const nlohmann::json& name = (*list)[i + 1];
        if (id.is_string() && name.is_string()) {
            TrackerFieldOption user;
            user.Id = id.get<std::string>();
            user.Value = name.get<std::string>();
            users.push_back(std::move(user));
        }
    }
    return users;
}

bool SameUsers(const std::vector<TrackerFieldOption>& a, const std::vector<TrackerFieldOption>& b) {
    const auto same = [](const TrackerFieldOption& x, const TrackerFieldOption& y) {
        return x.Id == y.Id && x.Value == y.Value;
    };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), same);
}

nlohmann::json FieldToJson(const TrackerField& f, bool optionsFromUserList) {
    nlohmann::json j = nlohmann::json::object();
    j["id"] = f.Id;
    j["name"] = f.Name;
    j["type"] = f.Type;
    j["schema_system"] = f.SchemaSystem;
    j["schema_custom"] = f.SchemaCustom;
    j["read_only"] = f.ReadOnly;
    j["is_array"] = f.IsArray;
    j["items_type"] = f.ItemsType;
    j["is_user_type"] = f.IsUserType;
    j["is_custom"] = f.IsCustom;
    j["family"] = static_cast<int>(f.Family);
    if (optionsFromUserList) {
        j[kFromUserList] = true;
        j["raw_field_definition_json"] = f.RawFieldDefinitionJson;
        return j;
    }
    j["allowed_values"] = f.AllowedValues;
    nlohmann::json opts = nlohmann::json::array();
    std::transform(f.AllowedValueOptions.begin(), f.AllowedValueOptions.end(), std::back_inserter(opts),
                   [](const auto& o) { return smatchet::fieldoptions::FieldOptionToJson(o); });
    j["allowed_value_options"] = std::move(opts);
    j["raw_field_definition_json"] = f.RawFieldDefinitionJson;
    return j;
}

bool FieldFromJson(const nlohmann::json& j, TrackerField& out) {
    if (!j.is_object()) {
        return false;
    }
    out.Id = j.value("id", std::string());
    out.Name = j.value("name", std::string());
    out.Type = j.value("type", std::string());
    out.SchemaSystem = j.value("schema_system", std::string());
    out.SchemaCustom = j.value("schema_custom", std::string());
    out.ReadOnly = j.value("read_only", false);
    out.IsArray = j.value("is_array", false);
    out.ItemsType = j.value("items_type", std::string());
    out.IsUserType = j.value("is_user_type", false);
    out.IsCustom = j.value("is_custom", false);
    const int fam = ParseJsonIntFieldLoose(j, "family");
    out.Family = static_cast<TrackerFieldFamily>(fam);
    out.AllowedValues.clear();
    const auto av = j.find("allowed_values");
    if (av != j.end() && av->is_array()) {
        for (const auto& el : *av) {
            if (el.is_string()) {
                out.AllowedValues.push_back(el.get<std::string>());
            }
        }
    }
    out.AllowedValueOptions.clear();
    const auto ao = j.find("allowed_value_options");
    if (ao != j.end() && ao->is_array()) {
        for (const auto& el : *ao) {
            TrackerFieldOption o;
            if (smatchet::fieldoptions::FieldOptionFromJson(el, o)) {
                out.AllowedValueOptions.push_back(std::move(o));
            }
        }
    }
    out.RawFieldDefinitionJson = j.value("raw_field_definition_json", std::string());
    return true;
}

nlohmann::json IssueTypeMetaToJson(const TrackerIssueTypeCreateMeta& m) {
    nlohmann::json j = nlohmann::json::object();
    j["project_key"] = m.ProjectKey;
    j["issue_type_id"] = m.IssueTypeId;
    j["issue_type_name"] = m.IssueTypeName;
    j["is_subtask"] = m.IsSubtask;
    nlohmann::json req = nlohmann::json::array();
    std::copy(m.RequiredFieldIds.begin(), m.RequiredFieldIds.end(), std::back_inserter(req));
    j["required_field_ids"] = std::move(req);
    return j;
}

bool IssueTypeMetaFromJson(const nlohmann::json& j, TrackerIssueTypeCreateMeta& out) {
    if (!j.is_object()) {
        return false;
    }
    out.ProjectKey = j.value("project_key", std::string());
    out.IssueTypeId = j.value("issue_type_id", std::string());
    out.IssueTypeName = j.value("issue_type_name", std::string());
    out.IsSubtask = j.value("is_subtask", false);
    out.RequiredFieldIds.clear();
    const auto it = j.find("required_field_ids");
    if (it != j.end() && it->is_array()) {
        for (const auto& el : *it) {
            if (el.is_string()) {
                out.RequiredFieldIds.insert(el.get<std::string>());
            }
        }
    }
    return true;
}

nlohmann::json BuildEntryJson(const std::vector<TrackerField>& fields, const std::vector<TrackerComponent>& components,
                              const std::vector<TrackerIssueTypeCreateMeta>& issueTypeMeta,
                              const std::vector<TrackerFieldOption>& userList) {
    nlohmann::json entry = nlohmann::json::object();
    nlohmann::json jf = nlohmann::json::array();
    std::transform(fields.begin(), fields.end(), std::back_inserter(jf), [&userList](const auto& f) {
        return FieldToJson(f, IsPlainUserOptions(f) && SameUsers(f.AllowedValueOptions, userList));
    });
    entry["fields"] = std::move(jf);
    nlohmann::json jc = nlohmann::json::array();
    std::transform(components.begin(), components.end(), std::back_inserter(jc),
                   [](const auto& c) { return nlohmann::json{{"id", c.Id}, {"name", c.Name}}; });
    entry["components"] = std::move(jc);
    nlohmann::json jm = nlohmann::json::array();
    std::transform(issueTypeMeta.begin(), issueTypeMeta.end(), std::back_inserter(jm),
                   [](const auto& m) { return IssueTypeMetaToJson(m); });
    entry["issue_type_meta"] = std::move(jm);
    return entry;
}

// Typed reads that fall back instead of throwing: a hand-edited or corrupt field must not make every
// later load, save, listing or Forget fail.
bool JsonBoolOr(const nlohmann::json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_boolean() && it->get<bool>();
}

bool ParseCatalogEntryObject(const nlohmann::json& entryRoot, std::vector<TrackerField>& outFields,
                             std::vector<TrackerComponent>& outComponents,
                             std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                             const std::vector<TrackerFieldOption>& userList) {
    outError.clear();
    outFields.clear();
    outComponents.clear();
    outIssueTypeMeta.clear();
    const auto jf = entryRoot.find("fields");
    if (jf == entryRoot.end() || !jf->is_array()) {
        outError = "Invalid field catalog cache entry: missing fields array.";
        return false;
    }
    for (const auto& el : *jf) {
        TrackerField f;
        if (FieldFromJson(el, f)) {
            if (JsonBoolOr(el, kFromUserList)) {
                f.AllowedValueOptions = userList;
                f.AllowedValues.reserve(userList.size());
                std::transform(userList.begin(), userList.end(), std::back_inserter(f.AllowedValues),
                               [](const TrackerFieldOption& user) { return user.Value; });
            }
            outFields.push_back(std::move(f));
        }
    }
    const auto jc = entryRoot.find("components");
    if (jc != entryRoot.end() && jc->is_array()) {
        for (const auto& el : *jc) {
            if (!el.is_object()) {
                continue;
            }
            TrackerComponent c;
            c.Id = el.value("id", std::string());
            c.Name = el.value("name", std::string());
            outComponents.push_back(std::move(c));
        }
    }
    const auto jm = entryRoot.find("issue_type_meta");
    if (jm != entryRoot.end() && jm->is_array()) {
        for (const auto& el : *jm) {
            TrackerIssueTypeCreateMeta m;
            if (IssueTypeMetaFromJson(el, m)) {
                outIssueTypeMeta.push_back(std::move(m));
            }
        }
    }
    if (outFields.empty()) {
        outError = "Field catalog cache entry contained no fields.";
        return false;
    }
    return true;
}

// Split parse/normalize of the on-disk root so Save/Load/List/Forget share migration logic.
// Schema 1: flat top-level "fields"/"components"/"issue_type_meta" (Jira only, pre-multi-backend).
// Schema 2: { "schema_version": 2, "entries": { "<cacheKey>": { fields, components, issue_type_meta } } }.
// A hand-edited or damaged index entry must cost only itself, never the whole file: read each scalar with a
// type guard (nlohmann `value()` throws on a mismatched type).
std::int64_t IntOr(const nlohmann::json& obj, const char* key, std::int64_t fallback) {
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_number_integer()) ? it->get<std::int64_t>() : fallback;
}

// SMATCHET_DEVIATION(rule=duplication; reason=file-local twin of LookupPayloadsPure StringMember (also JsonGetStringIfString); this TU is linked alone into its own test target with no TrackerFieldValueParser dependency, so a shared helper would widen that rig; owner=tracker-backend; revisit=2027-10-14)
std::string StrOr(const nlohmann::json& obj, const char* key) {
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

// "Last used" times recorded by loads. A load runs on the UI thread at startup and from the render-path error
// handler, so it rewrites the cache file at most once per kLruTouchIntervalSeconds per snapshot (or once for an
// entry re-indexed with no time); otherwise the touch waits here and reaches disk with the next save / forget.
// Guarded by FieldCatalogCacheFileMutex(). Kept per cache FILE: a touch queued against one data directory
// must never fold into another's file after the directory moves (a profile switch, a test's data-dir swap).
std::unordered_map<std::string, std::int64_t>& PendingTouches() {
    static std::unordered_map<std::string, std::unordered_map<std::string, std::int64_t>> touchesByFile;
    return touchesByFile[FieldCatalogCachePath()];
}

// Folds the pending touches into `root`'s index (and forgets them when `consume`).
void ApplyPendingTouches(nlohmann::json& root, bool consume) {
    std::unordered_map<std::string, std::int64_t>& pending = PendingTouches();
    if (pending.empty()) {
        return;
    }
    if (root.contains("entries") && root["entries"].is_array()) {
        for (nlohmann::json& e : root["entries"]) {
            if (!e.is_object()) {
                continue;
            }
            const auto it = pending.find(StrOr(e, "cacheKey"));
            if (it != pending.end() && it->second > IntOr(e, "lastUsedUnix", 0)) {
                e["lastUsedUnix"] = it->second;
            }
        }
    }
    if (consume) {
        pending.clear();
    }
}

// Schema 3: { "schema_version": 3, "entries": [ { cacheKey, projectKey, backend, endpoint, lastUsedUnix } ... ],
//             "<cacheKey>": <entry blob>, ... }.
// MigrateOnDiskRootToV3 produces a v3-shaped root (entries-array index + per-cacheKey blobs at root).
// Missing metadata (backend/endpoint/projectKey from a v1/v2 entry) is left empty in the index entry
// and populated on the next Save for that cacheKey.
// The root keys that are not snapshot blobs. An index entry naming one would let eviction or Forget erase
// the index or the schema version itself.
bool IsReservedRootKey(const std::string& key) {
    return key == "schema_version" || key == "entries" || key == kUserListsKey;
}

// One v3 index entry. A time ahead of the clock (a clock moved back, a hand edit) would pin the entry first
// in the LRU order for good: it counts as used now.
void AppendIndexEntry(nlohmann::json& indexArr, std::int64_t now, const std::string& cacheKey,
                      const std::string& projectKey, const std::string& backend, const std::string& endpoint,
                      std::int64_t lastUsed, bool kindKeyed, std::int64_t savedUnix = 0) {
    nlohmann::json e = nlohmann::json::object();
    e["cacheKey"] = cacheKey;
    e["projectKey"] = projectKey;
    e["backend"] = backend;
    e["endpoint"] = endpoint;
    e["lastUsedUnix"] = lastUsed > now ? now : lastUsed;
    e["kindKeyed"] = kindKeyed;
    if (savedUnix > 0) {
        e["savedUnix"] = savedUnix > now ? now : savedUnix;
    }
    indexArr.push_back(std::move(e));
}

// Carries a v3 root's index into `indexArr`, minus entries that name no blob, a reserved key or a key twice.
// Returns the cache keys it indexed.
std::unordered_set<std::string> CarryV3Index(const nlohmann::json& rootOnDisk, nlohmann::json& indexArr,
                                             std::int64_t now) {
    std::unordered_set<std::string> indexed;
    const auto entriesIt = rootOnDisk.find("entries");
    if (entriesIt == rootOnDisk.end() || !entriesIt->is_array())
        return indexed;
    for (const auto& idx : *entriesIt) {
        if (!idx.is_object())
            continue;
        const std::string cacheKey = JsonStringFieldOr(idx, "cacheKey");
        if (cacheKey.empty() || IsReservedRootKey(cacheKey) || !rootOnDisk.contains(cacheKey) ||
            !rootOnDisk[cacheKey].is_object() || !indexed.insert(cacheKey).second)
            continue;
        AppendIndexEntry(indexArr, now, cacheKey, JsonStringFieldOr(idx, "projectKey"),
                         JsonStringFieldOr(idx, "backend"), JsonStringFieldOr(idx, "endpoint"),
                         ParseJsonInt64FieldLoose(idx, "lastUsedUnix", now), JsonBoolOr(idx, "kindKeyed"),
                         ParseJsonInt64FieldLoose(idx, "savedUnix", 0));
    }
    return indexed;
}

nlohmann::json MigrateOnDiskRootToV3(const nlohmann::json& rootOnDisk) {
    nlohmann::json out = nlohmann::json::object();
    out["schema_version"] = kFieldCatalogCacheSchemaVersion;
    if (rootOnDisk.is_object() && rootOnDisk.contains(kUserListsKey) && rootOnDisk[kUserListsKey].is_object()) {
        out[kUserListsKey] = rootOnDisk[kUserListsKey];
    }
    nlohmann::json indexArr = nlohmann::json::array();

    const std::int64_t oldVer = rootOnDisk.is_object() ? ParseJsonInt64FieldLoose(rootOnDisk, "schema_version", 0) : 0;
    const std::int64_t now = TimeNowPure::NowUnixSeconds();

    auto appendIndexEntry = [&](const std::string& cacheKey, const std::string& projectKey, const std::string& backend,
                                const std::string& endpoint, std::int64_t lastUsed, bool kindKeyed) {
        AppendIndexEntry(indexArr, now, cacheKey, projectKey, backend, endpoint, lastUsed, kindKeyed);
    };

    // Preserves per-cacheKey blobs at root (every object but the reserved keys) not already in `out`. A
    // blob the index does not name (earlier builds dropped the index on every load, so no blob was ever
    // evicted) is indexed with no metadata and lastUsedUnix 0: the LRU cap evicts it first, and a save
    // under its key fills the metadata in. The blob's own kindKeyed survives a lost index.
    auto keepRootBlobs = [&](std::unordered_set<std::string>& indexed) {
        for (auto it = rootOnDisk.begin(); it != rootOnDisk.end(); ++it) {
            if (IsReservedRootKey(it.key()) || !it.value().is_object() || out.contains(it.key()))
                continue;
            out[it.key()] = it.value();
            if (indexed.insert(it.key()).second) {
                appendIndexEntry(it.key(), std::string(), std::string(), std::string(), std::int64_t{0},
                                 JsonBoolOr(it.value(), "kindKeyed"));
            }
        }
    };

    const bool v2 = oldVer == 2 && rootOnDisk.contains("entries") && rootOnDisk["entries"].is_object();
    const bool v1 = !v2 && rootOnDisk.is_object() && rootOnDisk.contains("fields") && rootOnDisk["fields"].is_array();
    if (rootOnDisk.is_object() && !v1 && !v2) {
        // v3 → v3: preserve the index, minus entries that name no blob, a reserved key or a key twice. A
        // root whose index or schema version is damaged still keeps its blobs (indexed as below).
        std::unordered_set<std::string> indexed = CarryV3Index(rootOnDisk, indexArr, now);
        keepRootBlobs(indexed);
        out["entries"] = std::move(indexArr);
        return out;
    }

    if (v2) {
        // v2 → v3: hoist each cacheKey blob from entries-object to root, add an index entry per blob
        // with empty backend/endpoint/projectKey (next Save backfills them). lastUsedUnix = now so a
        // newly-upgraded cache doesn't evict good entries on the first write. A v3 file damaged into
        // this shape (schema_version 2, an object index) keeps the blobs it holds at root.
        std::unordered_set<std::string> indexed;
        for (auto it = rootOnDisk["entries"].begin(); it != rootOnDisk["entries"].end(); ++it) {
            const std::string& cacheKey = it.key();
            if (!it.value().is_object())
                continue;
            if (IsReservedRootKey(cacheKey))
                continue;
            out[cacheKey] = it.value();
            indexed.insert(cacheKey);
            appendIndexEntry(cacheKey, std::string(), std::string(), std::string(), now, false);
        }
        keepRootBlobs(indexed);
        out["entries"] = std::move(indexArr);
        return out;
    }

    if (v1) {
        // v1 → v3: legacy flat layout was Jira-only; store under the historical "Jira_legacy_v1" key
        // (TryLoadFieldCatalogSnapshot below substitutes this when a "Jira|..." key isn't found).
        nlohmann::json legacyEntry = nlohmann::json::object();
        legacyEntry["fields"] = rootOnDisk["fields"];
        legacyEntry["components"] =
            rootOnDisk.contains("components") ? rootOnDisk["components"] : nlohmann::json::array();
        legacyEntry["issue_type_meta"] =
            rootOnDisk.contains("issue_type_meta") ? rootOnDisk["issue_type_meta"] : nlohmann::json::array();
        out["Jira_legacy_v1"] = std::move(legacyEntry);
        appendIndexEntry("Jira_legacy_v1", std::string(), "Jira", std::string(), now, false);
    }

    out["entries"] = std::move(indexArr);
    return out;
}

// Load the on-disk JSON, migrate to v3 in memory. On parse failure returns a fresh empty v3 root
// and logs a WARN — matches the corrupt-cache wipe pattern.
nlohmann::json LoadAndMigrateRootLocked() {
    const std::string path = FieldCatalogCachePath();
    nlohmann::json rootOnDisk = nlohmann::json::object();
    std::ifstream inf(path, std::ios::binary);
    if (inf) {
        std::string text((std::istreambuf_iterator<char>(inf)), std::istreambuf_iterator<char>());
        if (!text.empty()) {
            std::string parseErr;
            rootOnDisk = smatchet::json_safe::ParseBounded(text, parseErr);
            if (!parseErr.empty()) {
                LOG_WARN("FieldCatalogCache: ignoring unreadable cache, wiping to fresh v%d: %s",
                         kFieldCatalogCacheSchemaVersion, parseErr.c_str());
                rootOnDisk = nlohmann::json::object();
            }
        }
    }
    return MigrateOnDiskRootToV3(rootOnDisk);
}

// Locate the index array entry for `cacheKey`. Returns end() if not found.
nlohmann::json::iterator FindIndexEntry(nlohmann::json& indexArr, const std::string& cacheKey) {
    for (auto it = indexArr.begin(); it != indexArr.end(); ++it) {
        if (it->is_object() && StrOr(*it, "cacheKey") == cacheKey) {
            return it;
        }
    }
    return indexArr.end();
}

// Drops the user lists no indexed snapshot can refer to any more.
void DropUnusedUserLists(nlohmann::json& root) {
    const auto lists = root.find(kUserListsKey);
    if (lists == root.end() || !lists->is_object()) {
        return;
    }
    std::unordered_set<std::string> used;
    for (const nlohmann::json& e : root["entries"]) {
        used.insert(UserListKey(StrOr(e, "cacheKey")));
    }
    for (auto it = lists->begin(); it != lists->end();) {
        it = used.count(it.key()) != 0 ? std::next(it) : lists->erase(it);
    }
}

// Sort the index array by lastUsedUnix descending and drop everything past `cap`, also freeing the
// per-cacheKey blobs at root. cap is clamped to a minimum of 1. `keepKey` (the entry just saved) sorts
// first: entries saved within the same second tie on lastUsedUnix, and it must never be the victim.
void EvictLeastRecentlyUsedIfOverCap(nlohmann::json& root, int cap, const std::string& keepKey) {
    if (cap < 1)
        cap = 1;
    if (!root.contains("entries") || !root["entries"].is_array())
        return;
    nlohmann::json& indexArr = root["entries"];
    std::stable_sort(indexArr.begin(), indexArr.end(), [&keepKey](const nlohmann::json& a, const nlohmann::json& b) {
        const bool aKept = StrOr(a, "cacheKey") == keepKey;
        const bool bKept = StrOr(b, "cacheKey") == keepKey;
        if (aKept != bKept) {
            return aKept;
        }
        return IntOr(a, "lastUsedUnix", 0) > IntOr(b, "lastUsedUnix", 0);
    });
    while (static_cast<int>(indexArr.size()) > cap) {
        const nlohmann::json& victim = indexArr.back();
        const std::string victimKey = StrOr(victim, "cacheKey");
        const std::string victimProject = StrOr(victim, "projectKey");
        const std::int64_t victimLast = IntOr(victim, "lastUsedUnix", 0);
        if (!victimKey.empty() && root.contains(victimKey)) {
            root.erase(victimKey);
        }
        LOG_INFO("FieldCatalogCache LRU evicted project='%s' (cap=%d, lastUsed=%lld)", victimProject.c_str(), cap,
                 static_cast<long long>(victimLast));
        indexArr.erase(indexArr.end() - 1);
    }
    DropUnusedUserLists(root);
}

// True when a later load would take this text: LoadAndMigrateRootLocked discards the whole file otherwise.
bool LoaderAccepts(const std::string& text) {
    std::string refusal;
    (void)smatchet::json_safe::ParseBounded(text, refusal);
    return refusal.empty();
}

// Evicts the least recently used snapshots until a later load would take the file. False when `keepKey`'s own is too
// large by itself.
bool FitToLoaderLimits(nlohmann::json& root, const std::string& keepKey) {
    while (!LoaderAccepts(root.dump())) {
        const int count = static_cast<int>(root["entries"].size());
        if (count <= 1) {
            return false;
        }
        EvictLeastRecentlyUsedIfOverCap(root, count - 1, keepKey);
    }
    return true;
}

bool PersistRootLocked(const nlohmann::json& root, std::string& outError) {
    try {
        const std::string path = FieldCatalogCachePath();
        const std::string text = root.dump();
        if (!ConfigManager::AtomicWriteTextFile(path, text)) {
            outError = "Failed to write field catalog cache file.";
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        outError = ex.what();
        return false;
    } catch (...) {
        LOG_ERROR("FieldCatalogCache::PersistFieldCatalog: unknown exception");
        outError = "Unknown error while persisting field catalog cache.";
        return false;
    }
}

// True when `fields` lacks options that could not be loaded now but are in the saved copy: saving would lose them.
bool WouldLoseSavedOptions(const nlohmann::json& root, const std::string& cacheKey,
                           const std::vector<TrackerField>& fields) {
    const auto blob = root.find(cacheKey);
    std::vector<TrackerField> saved;
    std::vector<TrackerComponent> components;
    std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta;
    std::string error;
    if (blob == root.end() || !blob->is_object() ||
        !ParseCatalogEntryObject(*blob, saved, components, issueTypeMeta, error, UserListFromJson(root, cacheKey))) {
        return false;
    }
    std::unordered_set<std::string> savedWithOptions;
    for (const TrackerField& field : saved) {
        if (!field.AllowedValueOptions.empty()) {
            savedWithOptions.insert(field.Id);
        }
    }
    return std::any_of(fields.begin(), fields.end(), [&savedWithOptions](const TrackerField& field) {
        return field.OptionsIncomplete && field.AllowedValueOptions.empty() && savedWithOptions.count(field.Id) != 0;
    });
}

// True when a field of this snapshot refers to a user list the file no longer has: an older build drops that key. Its
// user pickers would be empty, so the snapshot must not pass for a fresh one.
bool LacksItsUserList(const nlohmann::json& root, const std::string& cacheKey) {
    const auto blob = root.find(cacheKey);
    if (blob == root.end() || !blob->is_object()) {
        return false;
    }
    const auto fields = blob->find("fields");
    return fields != blob->end() && fields->is_array() &&
           std::any_of(fields->begin(), fields->end(),
                       [](const nlohmann::json& f) { return f.is_object() && JsonBoolOr(f, kFromUserList); }) &&
           UserListFromJson(root, cacheKey).empty();
}

std::string EffectiveGitHubBaseUrl(const TrackerConfig& cfg) {
    return cfg.GitHubBaseUrl.empty() ? std::string(kGitHubDefaultBaseUrl) : cfg.GitHubBaseUrl;
}

std::string EffectiveLinearBaseUrl(const TrackerConfig& cfg) {
    return cfg.LinearBaseUrl.empty() ? std::string(kLinearDefaultBaseUrl) : cfg.LinearBaseUrl;
}

} // namespace

namespace FieldCatalogCache {

namespace {
/// The team id and, once it is known, the account: another workspace can have a team with the same key (#3421), and
/// each user has their own lists (ADR 0028).
std::string LinearCatalogTeam(const TrackerConfig& cfg) {
    const std::string site = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    const std::string::size_type workspace = site.find('#');
    return workspace == std::string::npos ? cfg.LinearTeamId : cfg.LinearTeamId + site.substr(workspace);
}
} // namespace

std::string BuildFieldCatalogCacheKey(const TrackerConfig& cfg, const std::string& projectKey) {
    const std::string bk = ConfigManager::NormalizeViewsBackendKey(cfg.TrackerType);
    if (bk == "Plane") {
        return std::string("Plane|") + NormalizeEndpointForCache(cfg.PlaneUrl) + "|" + cfg.PlaneWorkspaceSlug + "|" +
               projectKey;
    }
    if (bk == "GitHub") {
        return std::string("GitHub|") + NormalizeEndpointForCache(EffectiveGitHubBaseUrl(cfg)) + "|" + cfg.GitHubOwner +
               "/" + cfg.GitHubRepo + "|" + projectKey;
    }
    if (bk == "Linear") {
        return std::string("Linear|") + NormalizeEndpointForCache(EffectiveLinearBaseUrl(cfg)) + "|" +
               LinearCatalogTeam(cfg) + "|" + projectKey;
    }
    return std::string("Jira|") + NormalizeEndpointForCache(cfg.Domain) + "|" + projectKey;
}

FieldCatalogIndexIdentity BuildFieldCatalogIndexIdentity(const TrackerConfig& cfg) {
    FieldCatalogIndexIdentity id;
    id.backend = ConfigManager::NormalizeViewsBackendKey(cfg.TrackerType);
    if (id.backend == "Plane") {
        id.endpoint = cfg.PlaneUrl + "|" + cfg.PlaneWorkspaceSlug;
    } else if (id.backend == "GitHub") {
        id.endpoint = EffectiveGitHubBaseUrl(cfg) + "|" + cfg.GitHubOwner + "/" + cfg.GitHubRepo;
    } else if (id.backend == "Linear") {
        id.endpoint = EffectiveLinearBaseUrl(cfg) + "|" + LinearCatalogTeam(cfg);
    } else {
        id.endpoint = cfg.Domain;
    }
    return id;
}

bool SaveFieldCatalogSnapshot(const std::string& cacheKey, const std::string& backend, const std::string& endpoint,
                              const std::string& projectKey, int maxProjects, const std::vector<TrackerField>& fields,
                              const std::vector<TrackerComponent>& components,
                              const std::vector<TrackerIssueTypeCreateMeta>& issueTypeMeta, std::string& outError) {
    outError.clear();
    if (cacheKey.empty() || IsReservedRootKey(cacheKey)) {
        outError = "Invalid field catalog cache key.";
        return false;
    }
    try {
        std::lock_guard<std::mutex> lk(FieldCatalogCacheFileMutex());
        nlohmann::json root = LoadAndMigrateRootLocked();
        const bool incomplete =
            std::any_of(fields.begin(), fields.end(), [](const TrackerField& f) { return f.OptionsIncomplete; });
        if (incomplete && WouldLoseSavedOptions(root, cacheKey, fields)) {
            LOG_INFO("FieldCatalogCache: the catalog for project '%s' is incomplete; its saved copy is kept.",
                     projectKey.c_str());
            return true;
        }
        const bool replacedLacksUsers = LacksItsUserList(root, cacheKey);
        const auto userField = std::find_if(fields.begin(), fields.end(), IsPlainUserOptions);
        const std::vector<TrackerFieldOption> userList =
            userField != fields.end() ? userField->AllowedValueOptions : std::vector<TrackerFieldOption>();
        root[cacheKey] = BuildEntryJson(fields, components, issueTypeMeta, userList);
        if (!userList.empty()) {
            root[kUserListsKey][UserListKey(cacheKey)] = UserListToJson(userList);
        }
        // The blob carries the flag too, so a damaged index cannot make this build's own snapshot read as
        // an older build's.
        root[cacheKey]["kindKeyed"] = true;

        // Upsert the index entry — backfills (backend, endpoint, projectKey) for entries that came
        // from v2/v1 migration with empty metadata.
        if (!root.contains("entries") || !root["entries"].is_array()) {
            root["entries"] = nlohmann::json::array();
        }
        nlohmann::json& indexArr = root["entries"];
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        auto it = FindIndexEntry(indexArr, cacheKey);
        // When the catalog was fetched; lastUsedUnix also moves on a read. An incomplete one keeps the time of the last
        // complete one (0: none), so it never passes for a fresh copy that saves the next live fetch.
        const std::int64_t savedUnix =
            !incomplete ? now
                        : (it == indexArr.end() || replacedLacksUsers ? std::int64_t{0} : IntOr(*it, "savedUnix", 0));
        if (it == indexArr.end()) {
            nlohmann::json e = nlohmann::json::object();
            e["cacheKey"] = cacheKey;
            e["projectKey"] = projectKey;
            e["backend"] = backend;
            e["endpoint"] = endpoint;
            e["lastUsedUnix"] = now;
            e["kindKeyed"] = true;
            e["savedUnix"] = savedUnix;
            indexArr.push_back(std::move(e));
        } else {
            (*it)["projectKey"] = projectKey;
            (*it)["backend"] = backend;
            (*it)["endpoint"] = endpoint;
            (*it)["lastUsedUnix"] = now;
            (*it)["kindKeyed"] = true;
            (*it)["savedUnix"] = savedUnix;
        }

        ApplyPendingTouches(root, /*consume=*/false); // the write is happening anyway: loads' touches ride along
        // The fallback default lives in one place: TrackerConfig.
        const int cap = maxProjects > 0 ? maxProjects : TrackerConfig().FieldCatalogCacheMaxProjects;
        EvictLeastRecentlyUsedIfOverCap(root, cap, cacheKey);
        if (!FitToLoaderLimits(root, cacheKey)) {
            outError = "The field catalog is too large to save.";
            return false;
        }

        const bool persisted = PersistRootLocked(root, outError);
        if (persisted) {
            PendingTouches().clear(); // dropped only once the write lands: a failed write keeps them queued
        }
        return persisted;
    } catch (const std::exception& ex) {
        outError = ex.what();
        LOG_ERROR("FieldCatalogCache::SaveFieldCatalogSnapshot failed: %s", ex.what());
        return false;
    } catch (...) {
        outError = "Unknown error while saving field catalog cache.";
        LOG_ERROR("FieldCatalogCache::SaveFieldCatalogSnapshot failed: unknown exception");
        return false;
    }
}

namespace {

// Builds before per-tracker keys saved a GitHub pane's catalog under the Jira site's key, with the pane's
// project: none, or the repository's "owner/repo". A Jira key of that shape saved by such a build may
// hold GitHub's catalog, so it is not restored; one this build saved (kindKeyed) is Jira's.
bool IsAmbiguousLegacyJiraKey(const std::string& cacheKey) {
    if (cacheKey.rfind("Jira|", 0) != 0) {
        return false;
    }
    const std::string project = cacheKey.substr(cacheKey.rfind('|') + 1);
    return project.empty() || project.find('/') != std::string::npos;
}

// A snapshot under an ambiguous older-build Jira key that this build never saved: neither its index entry
// nor its blob carries kindKeyed. It is neither restored nor listed as a recent project.
bool IsUnclaimedLegacyJiraSnapshot(const nlohmann::json& root, const nlohmann::json& indexEntry,
                                   const std::string& cacheKey) {
    if (!IsAmbiguousLegacyJiraKey(cacheKey) || (indexEntry.is_object() && JsonBoolOr(indexEntry, "kindKeyed"))) {
        return false;
    }
    const auto blob = root.find(cacheKey);
    return blob == root.end() || !blob->is_object() || !JsonBoolOr(*blob, "kindKeyed");
}

// Whether a load of this blob would succeed: a damaged blob (no fields, a non-object) is not listed as a
// recent project, since picking it would only fail.
bool SnapshotBlobLoads(const nlohmann::json& root, const std::string& cacheKey) {
    const auto blob = root.find(cacheKey);
    if (blob == root.end() || !blob->is_object()) {
        return false;
    }
    std::vector<TrackerField> fields;
    std::vector<TrackerComponent> components;
    std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta;
    std::string error;
    return ParseCatalogEntryObject(*blob, fields, components, issueTypeMeta, error, std::vector<TrackerFieldOption>());
}

} // namespace

namespace {

// One snapshot load against an already-parsed file (the caller holds the file mutex). Fills the outputs and records
// the read for the LRU order; may rewrite the file when the entry's last-used stamp is stale. Throws on a damaged
// file; the callers decide what that means.
bool LoadSnapshotFromRootLocked(nlohmann::json& root, const std::string& cacheKey, std::vector<TrackerField>& outFields,
                                std::vector<TrackerComponent>& outComponents,
                                std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                                std::int64_t* outSavedUnix) {
    // Resolve the blob: prefer exact cacheKey match; fall back to "Jira_legacy_v1" for Jira keys
    // (mirrors the previous v2 behavior so a fresh upgrade keeps reading the v1 snapshot).
    std::string resolvedKey = cacheKey;
    if (!root.contains(resolvedKey) || !root[resolvedKey].is_object()) {
        if (cacheKey.rfind("Jira|", 0) == 0 && root.contains("Jira_legacy_v1") && root["Jira_legacy_v1"].is_object()) {
            resolvedKey = "Jira_legacy_v1";
        } else {
            outError = "No field catalog cache entry for this tracker context.";
            return false;
        }
    }
    nlohmann::json& indexArr = root["entries"]; // the migration always leaves an array here
    const auto indexIt = FindIndexEntry(indexArr, resolvedKey);
    if (resolvedKey == cacheKey &&
        IsUnclaimedLegacyJiraSnapshot(root, indexIt == indexArr.end() ? nlohmann::json() : *indexIt, cacheKey)) {
        outError = "The cached field catalog for this tracker context predates per-tracker keys.";
        return false;
    }
    const bool ok = ParseCatalogEntryObject(root[resolvedKey], outFields, outComponents, outIssueTypeMeta, outError,
                                            UserListFromJson(root, resolvedKey));
    if (!ok) {
        return false;
    }
    // A snapshot saved before the catalog merged same-name Jira statuses still lists each one.
    if (resolvedKey.rfind("Jira", 0) == 0) {
        for (TrackerField& field : outFields) {
            if (field.Id == "status") {
                smatchet::statusoptions::MergeSameNameStatusOptions(field);
            }
        }
    }

    // A snapshot saved before the built-in GitHub fields had a family would keep refusing offline edits until the
    // next catalog fetch, which a machine that starts offline does not make.
    if (resolvedKey.rfind("GitHub", 0) == 0) {
        for (TrackerField& field : outFields) {
            if (field.Family == TrackerFieldFamily::Unknown) {
                field.Family = smatchet::github::NativeFieldFamily(field.Id);
            }
        }
    }

    // v0.7.0 saved a Plane assignee as one person. The cell holds all of them, so a pick from a single-choice list
    // would replace them until the next catalog fetch.
    if (resolvedKey.rfind("Plane", 0) == 0) {
        for (TrackerField& field : outFields) {
            if (field.Id == "assignee" && field.Family == TrackerFieldFamily::UserSingle) {
                field.Family = TrackerFieldFamily::UserMulti;
            }
        }
    }

    // Record the read for the LRU order and report the save time, both from this one parse. The touch stays in
    // memory (PendingTouches) and reaches disk with the next save; only an entry unused for a whole interval
    // (or re-indexed with no time) is rewritten here, so the file is not rewritten on every load.
    if (indexIt != indexArr.end()) {
        const std::int64_t now = TimeNowPure::NowUnixSeconds();
        if (outSavedUnix != nullptr) {
            // 0 for an entry saved before the stamp existed
            *outSavedUnix = LacksItsUserList(root, resolvedKey) ? 0 : IntOr(*indexIt, "savedUnix", 0);
        }
        if (IntOr(*indexIt, "lastUsedUnix", 0) <= now - kLruTouchIntervalSeconds) {
            (*indexIt)["lastUsedUnix"] = now;
            ApplyPendingTouches(root, /*consume=*/false); // dropped only once the write lands
            std::string writeErr;
            if (PersistRootLocked(root, writeErr)) {
                PendingTouches().clear();
            } else {
                // Best-effort: the caller still gets the loaded data; the cache is a snapshot, not the source
                // of truth. The touches stay queued for the next write, this load's own included.
                PendingTouches()[resolvedKey] = now;
                LOG_WARN("FieldCatalogCache::TryLoadFieldCatalogSnapshot: failed to touch LRU index: %s",
                         writeErr.c_str());
            }
        } else {
            PendingTouches()[resolvedKey] = now;
        }
    }
    return true;
}

void ResetSnapshotOutputs(std::vector<TrackerField>& outFields, std::vector<TrackerComponent>& outComponents,
                          std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                          std::int64_t* outSavedUnix) {
    outError.clear();
    if (outSavedUnix != nullptr) {
        *outSavedUnix = 0;
    }
    outFields.clear();
    outComponents.clear();
    outIssueTypeMeta.clear();
}

} // namespace

bool TryLoadFieldCatalogSnapshot(const std::string& cacheKey, std::vector<TrackerField>& outFields,
                                 std::vector<TrackerComponent>& outComponents,
                                 std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                                 std::int64_t* outSavedUnix) {
    ResetSnapshotOutputs(outFields, outComponents, outIssueTypeMeta, outError, outSavedUnix);
    try {
        std::lock_guard<std::mutex> lk(FieldCatalogCacheFileMutex());
        nlohmann::json root = LoadAndMigrateRootLocked();
        return LoadSnapshotFromRootLocked(root, cacheKey, outFields, outComponents, outIssueTypeMeta, outError,
                                          outSavedUnix);
    } catch (const std::exception& ex) {
        outError = ex.what();
        LOG_ERROR("FieldCatalogCache::TryLoadFieldCatalogSnapshot parse failed: %s", ex.what());
        return false;
    } catch (...) {
        outError = "Unknown parse error for field catalog cache.";
        LOG_ERROR("FieldCatalogCache::TryLoadFieldCatalogSnapshot parse failed: unknown exception");
        return false;
    }
}

bool TryLoadFirstFieldCatalogSnapshot(const std::vector<std::string>& cacheKeys, std::vector<TrackerField>& outFields,
                                      std::vector<TrackerComponent>& outComponents,
                                      std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                                      std::size_t& outLoadedIndex, std::int64_t* outSavedUnix) {
    ResetSnapshotOutputs(outFields, outComponents, outIssueTypeMeta, outError, outSavedUnix);
    outLoadedIndex = 0;
    try {
        std::lock_guard<std::mutex> lk(FieldCatalogCacheFileMutex());
        nlohmann::json root = LoadAndMigrateRootLocked(); // the one parse of the file, whatever the candidate count
        for (std::size_t i = 0; i < cacheKeys.size(); ++i) {
            ResetSnapshotOutputs(outFields, outComponents, outIssueTypeMeta, outError, outSavedUnix);
            try {
                if (LoadSnapshotFromRootLocked(root, cacheKeys[i], outFields, outComponents, outIssueTypeMeta, outError,
                                               outSavedUnix)) {
                    outLoadedIndex = i;
                    return true;
                }
            } catch (const std::exception& ex) {
                // A damaged entry costs only itself: the next candidate may still load.
                outError = ex.what();
                LOG_ERROR("FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot candidate %zu failed: %s", i, ex.what());
            }
        }
        return false;
    } catch (const std::exception& ex) {
        outError = ex.what();
        LOG_ERROR("FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot parse failed: %s", ex.what());
        return false;
    } catch (...) {
        outError = "Unknown parse error for field catalog cache.";
        LOG_ERROR("FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot parse failed: unknown exception");
        return false;
    }
}

namespace {

// Adds the saved options whose id `field` does not have yet.
void AddMissingOptions(const TrackerField& saved, TrackerField& field) {
    std::unordered_set<std::string> ids;
    for (const TrackerFieldOption& option : field.AllowedValueOptions) {
        ids.insert(option.Id);
    }
    for (const TrackerFieldOption& option : saved.AllowedValueOptions) {
        if (!ids.insert(option.Id).second) {
            continue;
        }
        field.AllowedValueOptions.push_back(option);
        if (std::find(field.AllowedValues.begin(), field.AllowedValues.end(), option.Value) ==
            field.AllowedValues.end()) {
            field.AllowedValues.push_back(option.Value);
        }
    }
}

// Gives every field whose options could not be loaded the ones `saved` holds for it; with none there it keeps its own.
// Sprints and components load in several requests, so what did load is newer than the saved list and stays.
void FillIncompleteOptions(std::vector<TrackerField>& saved, std::vector<TrackerField>& fields) {
    std::unordered_map<std::string, TrackerField*> savedById;
    for (TrackerField& field : saved) {
        if (!field.AllowedValueOptions.empty()) {
            savedById[field.Id] = &field;
        }
    }
    for (TrackerField& field : fields) {
        const auto previous = savedById.find(field.Id);
        if (!field.OptionsIncomplete || previous == savedById.end()) {
            continue;
        }
        const bool loadsInParts = field.Family == TrackerFieldFamily::Sprint || field.Id == "components";
        if (loadsInParts && !field.AllowedValueOptions.empty()) {
            AddMissingOptions(*previous->second, field);
        } else {
            field.AllowedValues = std::move(previous->second->AllowedValues);
            field.AllowedValueOptions = std::move(previous->second->AllowedValueOptions);
        }
        field.Family = previous->second->Family;
    }
}

} // namespace

void FillIncompleteOptionsFromSnapshot(const TrackerConfig& cfg, const std::string& projectKey,
                                       TrackerFieldCatalogResult& catalog) {
    if (std::none_of(catalog.Fields.begin(), catalog.Fields.end(),
                     [](const TrackerField& f) { return f.OptionsIncomplete; })) {
        return;
    }
    std::vector<std::string> cacheKeys;
    if (!projectKey.empty()) {
        cacheKeys.push_back(BuildFieldCatalogCacheKey(cfg, projectKey));
    }
    cacheKeys.push_back(BuildFieldCatalogCacheKey(cfg, std::string()));
    std::vector<TrackerField> fields;
    std::vector<TrackerComponent> components;
    std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta;
    std::string error;
    std::size_t loadedIndex = 0;
    if (TryLoadFirstFieldCatalogSnapshot(cacheKeys, fields, components, issueTypeMeta, error, loadedIndex)) {
        FillIncompleteOptions(fields, catalog.Fields);
        const bool componentsIncomplete =
            std::any_of(catalog.Fields.begin(), catalog.Fields.end(),
                        [](const TrackerField& f) { return f.OptionsIncomplete && f.Id == "components"; });
        if (componentsIncomplete) {
            std::unordered_set<std::string> ids;
            for (const TrackerComponent& component : catalog.Components) {
                ids.insert(component.Id);
            }
            std::copy_if(components.begin(), components.end(), std::back_inserter(catalog.Components),
                         [&ids](const TrackerComponent& component) { return ids.insert(component.Id).second; });
        }
        if (catalog.IssueTypeMeta.empty()) {
            std::copy_if(issueTypeMeta.begin(), issueTypeMeta.end(), std::back_inserter(catalog.IssueTypeMeta),
                         [&projectKey](const TrackerIssueTypeCreateMeta& meta) {
                             return EqualsIgnoreCaseAscii(meta.ProjectKey, projectKey);
                         });
        }
    }
    LOG_WARN("FieldCatalogCache: some field options could not be loaded; %s.",
             error.empty() ? "the saved ones stand in for them" : "there is no saved copy to fill them from");
    if (catalog.Warning.empty()) {
        catalog.Warning = "Some field options could not be loaded. Refresh the fields to try again.";
    }
}

std::int64_t FieldCatalogSnapshotSavedUnix(const std::string& cacheKey) {
    try {
        std::lock_guard<std::mutex> lk(FieldCatalogCacheFileMutex());
        const nlohmann::json root = LoadAndMigrateRootLocked();
        if (!root.contains("entries") || !root["entries"].is_array()) {
            return 0;
        }
        for (const auto& e : root["entries"]) {
            if (e.is_object() && StrOr(e, "cacheKey") == cacheKey) {
                // 0 for an entry saved before the stamp existed
                return LacksItsUserList(root, cacheKey) ? 0 : IntOr(e, "savedUnix", 0);
            }
        }
    } catch (const std::exception& ex) {
        LOG_WARN("FieldCatalogCache::FieldCatalogSnapshotSavedUnix failed: %s", ex.what());
    } catch (...) { // catch-all-ok: logged; an unknown age means the caller fetches live
        LOG_WARN("FieldCatalogCache::FieldCatalogSnapshotSavedUnix failed: unknown exception");
    }
    return 0;
}

std::vector<CachedProjectEntry> ListCachedProjects() {
    std::vector<CachedProjectEntry> out;
    try {
        std::lock_guard<std::mutex> lk(FieldCatalogCacheFileMutex());
        nlohmann::json root = LoadAndMigrateRootLocked();
        if (!root.contains("entries") || !root["entries"].is_array()) {
            return out;
        }
        ApplyPendingTouches(root, /*consume=*/false); // reads since the last write count for the order shown
        for (const auto& e : root["entries"]) {
            if (!e.is_object())
                continue;
            const std::string cacheKey = JsonStringFieldOr(e, "cacheKey");
            if (IsUnclaimedLegacyJiraSnapshot(root, e, cacheKey) || !SnapshotBlobLoads(root, cacheKey))
                continue;
            CachedProjectEntry cpe;
            cpe.projectKey = StrOr(e, "projectKey");
            cpe.backend = StrOr(e, "backend");
            cpe.endpoint = StrOr(e, "endpoint");
            cpe.lastUsedUnix = IntOr(e, "lastUsedUnix", 0);
            out.push_back(std::move(cpe));
        }
        std::sort(out.begin(), out.end(), [](const CachedProjectEntry& a, const CachedProjectEntry& b) {
            return a.lastUsedUnix > b.lastUsedUnix;
        });
    } catch (const std::exception& ex) {
        LOG_WARN("FieldCatalogCache::ListCachedProjects failed: %s", ex.what());
    } catch (...) {
        LOG_WARN("FieldCatalogCache::ListCachedProjects failed: unknown exception");
    }
    return out;
}

bool ForgetProject(const std::string& projectKey, const std::string& backend, const std::string& endpoint) {
    try {
        std::lock_guard<std::mutex> lk(FieldCatalogCacheFileMutex());
        nlohmann::json root = LoadAndMigrateRootLocked();
        if (!root.contains("entries") || !root["entries"].is_array()) {
            return true;
        }
        nlohmann::json& indexArr = root["entries"];
        bool removed = false;
        for (auto it = indexArr.begin(); it != indexArr.end();) {
            const bool matches = it->is_object() && StrOr(*it, "projectKey") == projectKey &&
                                 StrOr(*it, "backend") == backend && StrOr(*it, "endpoint") == endpoint;
            if (matches) {
                const std::string victimKey = StrOr(*it, "cacheKey");
                if (!victimKey.empty() && root.contains(victimKey)) {
                    root.erase(victimKey);
                }
                it = indexArr.erase(it);
                removed = true;
            } else {
                ++it;
            }
        }
        if (!removed) {
            return true; // Not-found is success — caller doesn't need to distinguish.
        }
        DropUnusedUserLists(root);
        ApplyPendingTouches(root, /*consume=*/false);
        std::string writeErr;
        const bool ok = PersistRootLocked(root, writeErr);
        if (ok) {
            PendingTouches().clear(); // dropped only once the write lands
        } else {
            LOG_WARN("FieldCatalogCache::ForgetProject: persist failed: %s", writeErr.c_str());
        }
        return ok;
    } catch (const std::exception& ex) {
        LOG_WARN("FieldCatalogCache::ForgetProject failed: %s", ex.what());
        return false;
    } catch (...) {
        LOG_WARN("FieldCatalogCache::ForgetProject failed: unknown exception");
        return false;
    }
}

} // namespace FieldCatalogCache
