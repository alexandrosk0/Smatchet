// ConfigManager_Views — view-store JSON persistence + the `CommentTemplate` ADL
// serializers declared as friends in `ConfigManager.h`.
// Split off `ConfigManager.cpp` per `docs/plans/shipped/large-files-and-phase-2.md` § A3.
// The shared filesystem / IO / lock helpers live in `ConfigManager_PathUtils.cpp`
// behind the declarations in `ConfigManager_Internal.h`.

#include "ConfigManager.h"
#include "UiThreadAffinity.h"
#include "ConfigManager_Internal.h"
#include "Config/SavedViewsSession.h"
#include "FileIo.h"
#include "ViewColumnsPure.h"

#include "Logger.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace {

// View-disk JSON helpers (previously the public `SmatchetViewsDiskDetail::*` namespace inline in
// ConfigManager.h). They had exactly one caller (ConfigManager.cpp) but every TU that included
// the header re-parsed them; moving them to anonymous namespace here drops that parse cost
// without changing behaviour.

// Optional scalars read type-checked: `value()` throws on a wrong type (a number id, "yes" for a bool),
// and a throw drops the whole view, which the next save then deletes from disk.
std::string ReadViewString(const nlohmann::json& viewJson, const char* key, const std::string& fallback) {
    const auto it = viewJson.find(key);
    return it != viewJson.end() && it->is_string() ? it->get<std::string>() : fallback;
}

bool ReadViewBool(const nlohmann::json& viewJson, const char* key) {
    const auto it = viewJson.find(key);
    return it != viewJson.end() && it->is_boolean() && it->get<bool>();
}

// v3 "columns" array: each entry with a string key. A width that is not a number (null, a string)
// is unset rather than an error: a throw here drops this backend's views and every later one from
// the loaded file.
std::vector<ViewColumn> ReadViewColumns(const nlohmann::json& columnsJson) {
    std::vector<ViewColumn> columns;
    // SMATCHET_DEVIATION(rule=duplication; reason=filter-an-array-of-objects-by-a-string-key loop idiom shared with unrelated tracker parsing (GitHubActivityFeed); a shared reader would couple Config to Tracker for five lines; owner=orchestrator; revisit=when a shared bounded JSON array reader lands)
    for (const auto& colJson : columnsJson) {
        if (!colJson.is_object() || !colJson.contains("key") || !colJson["key"].is_string()) {
            continue;
        }
        ViewColumn col;
        col.Key = colJson["key"].get<std::string>();
        col.Width = colJson.contains("width") && colJson["width"].is_number()
                        ? SanitizeViewColumnWidth(colJson["width"].get<double>())
                        : 0.0f;
        columns.push_back(std::move(col));
    }
    return columns;
}

// Legacy v2 shape (fields + column_order + column_widths), read into locals only — ViewDefinition no
// longer carries them — and migrated by MigrateLegacyColumns, which reproduces the pre-v3
// TicketGridColumnsBuilder::Build ordering exactly so nothing visually moves on upgrade.
std::vector<ViewColumn> ReadLegacyViewColumns(const nlohmann::json& viewJson) {
    std::vector<std::string> legacyFields;
    std::vector<std::string> legacyColumnOrder;
    std::unordered_map<std::string, float> legacyWidths;
    if (viewJson.contains("fields") && viewJson["fields"].is_array()) {
        for (const auto& field : viewJson["fields"]) {
            if (field.is_string()) {
                legacyFields.push_back(field.get<std::string>());
            }
        }
    }
    if (viewJson.contains("column_order") && viewJson["column_order"].is_array()) {
        for (const auto& col : viewJson["column_order"]) {
            if (col.is_string()) {
                legacyColumnOrder.push_back(col.get<std::string>());
            }
        }
    }
    if (viewJson.contains("column_widths") && viewJson["column_widths"].is_object()) {
        for (auto it = viewJson["column_widths"].begin(); it != viewJson["column_widths"].end(); ++it) {
            if (it.value().is_number()) {
                legacyWidths[it.key()] = it.value().get<float>();
            }
        }
    }
    return MigrateLegacyColumns(legacyFields, legacyColumnOrder, legacyWidths);
}

// "sort_specs": entries with a string column and a non-zero integer direction.
std::vector<ViewSortSpec> ReadViewSortSpecs(const nlohmann::json& specsJson) {
    std::vector<ViewSortSpec> specs;
    // SMATCHET_DEVIATION(rule=duplication; reason=filter-an-array-of-objects-by-a-string-key loop idiom shared with unrelated tracker parsing (GitHubActivityFeed); a shared reader would couple Config to Tracker for five lines; owner=orchestrator; revisit=when a shared bounded JSON array reader lands)
    for (const auto& specJson : specsJson) {
        if (!specJson.is_object() || !specJson.contains("column") || !specJson["column"].is_string()) {
            continue;
        }
        ViewSortSpec spec;
        spec.ColumnKey = specJson["column"].get<std::string>();
        spec.Direction = specJson.contains("direction") && specJson["direction"].is_number_integer()
                             ? specJson["direction"].get<int>()
                             : 0;
        if (spec.Direction != 0) {
            specs.push_back(spec);
        }
    }
    return specs;
}

ViewDefinition ParseViewDefinition(const nlohmann::json& viewJson) {
    ViewDefinition view;
    view.Id = ReadViewString(viewJson, "id", std::string());
    view.Name = ReadViewString(viewJson, "name", std::string());
    view.Jql = ReadViewString(viewJson, "jql", view.Jql);

    // v3: an explicit ordered "columns" array is the source of truth when present. Otherwise
    // migrate from the legacy v2 shape. Either way NormalizeViewDefinition (below) has the final
    // say and regenerates Fields.
    if (viewJson.contains("columns") && viewJson["columns"].is_array()) {
        view.Columns = ReadViewColumns(viewJson["columns"]);
    } else {
        view.Columns = ReadLegacyViewColumns(viewJson);
    }
    if (viewJson.contains("sort_specs") && viewJson["sort_specs"].is_array()) {
        view.SortSpecs = ReadViewSortSpecs(viewJson["sort_specs"]);
    }
    view.HideParents = ReadViewBool(viewJson, "hide_parents");
    view.StoryGroupSort = ReadViewBool(viewJson, "story_group_sort");
    if (view.Id.empty()) {
        view.Id = view.Name;
    }
    if (view.Name.empty()) {
        view.Name = view.Id.empty() ? std::string("View") : view.Id;
    }
    NormalizeViewDefinition(view);
    return view;
}

ViewWorkspaceState ParseWorkspaceObject(const nlohmann::json& root) {
    ViewWorkspaceState ws;
    ws.ActiveViewId = ReadViewString(root, "active_view_id", std::string());
    if (root.contains("views") && root["views"].is_array()) {
        for (const auto& viewJson : root["views"]) {
            if (!viewJson.is_object()) {
                continue;
            }
            // One malformed view (a hand edit, a value of the wrong type) is skipped, not fatal: a throw
            // here would drop this backend and every later one from the loaded file.
            try {
                ws.Views.push_back(ParseViewDefinition(viewJson));
            } catch (const std::exception& ex) {
                LOG_WARN("ConfigManager: skipping a malformed view '%s': %s",
                         viewJson.contains("id") && viewJson["id"].is_string()
                             ? viewJson["id"].get<std::string>().c_str()
                             : "?",
                         ex.what());
            }
        }
    }
    if (root.contains("toolbar_append") && root["toolbar_append"].is_array()) {
        for (const auto& btnJson : root["toolbar_append"]) {
            if (!btnJson.is_object()) {
                continue;
            }
            try {
                ws.ToolbarAppend.push_back(btnJson.get<ToolbarButton>());
            } catch (...) { // catch-all-ok: skip a malformed toolbar button, keep the rest
            }
        }
    }
    if (ws.ActiveViewId.empty() && !ws.Views.empty()) {
        ws.ActiveViewId = ws.Views.front().Id;
    }
    return ws;
}

nlohmann::json SerializeView(const ViewDefinition& view) {
    nlohmann::json viewJson;
    viewJson["id"] = view.Id;
    viewJson["name"] = view.Name;
    viewJson["jql"] = view.Jql;
    // v3 source of truth.
    viewJson["columns"] = nlohmann::json::array();
    for (const auto& col : view.Columns) {
        viewJson["columns"].push_back(nlohmann::json{{"key", col.Key}, {"width", col.Width}});
    }
    // Legacy v2 mirror, derived from Columns — kept for one release so a downgrade to a build
    // that only understands fields/column_order/column_widths does not lose the user's layout.
    // Fields is already the derived form (NormalizeViewDefinition keeps it in lock-step); the
    // other two are reconstructed here rather than stored, since Columns is now authoritative.
    viewJson["fields"] = view.Fields;
    viewJson["column_order"] = nlohmann::json::array();
    viewJson["column_widths"] = nlohmann::json::object();
    for (const auto& col : view.Columns) {
        viewJson["column_order"].push_back(col.Key);
        viewJson["column_widths"][col.Key] = col.Width;
    }
    viewJson["sort_specs"] = nlohmann::json::array();
    for (const auto& spec : view.SortSpecs) {
        if (spec.Direction != 0) {
            viewJson["sort_specs"].push_back(nlohmann::json{{"column", spec.ColumnKey}, {"direction", spec.Direction}});
        }
    }
    viewJson["hide_parents"] = view.HideParents;
    viewJson["story_group_sort"] = view.StoryGroupSort;
    return viewJson;
}

nlohmann::json SerializeWorkspace(const ViewWorkspaceState& ws) {
    nlohmann::json j = nlohmann::json::object();
    j["active_view_id"] = ws.ActiveViewId;
    j["views"] = nlohmann::json::array();
    for (const auto& view : ws.Views) {
        j["views"].push_back(SerializeView(view));
    }
    if (!ws.ToolbarAppend.empty()) {
        j["toolbar_append"] = ws.ToolbarAppend;
    }
    return j;
}

ViewWorkspaceState MakeDefaultViewWorkspaceForBackend(const std::string& backendKey, const TrackerConfig& cfg) {
    ViewWorkspaceState ws;
    // Every default view is built the same way: name each field once, then let
    // NormalizeViewDefinition turn that into a complete Columns list (with "id" prepended and
    // every width defaulted) and derive Fields back out of it. Building Columns by hand for
    // each backend (as the pre-v3 code did with a parallel ColumnOrder + ColumnWidths["id"])
    // is exactly the duplication that let the two drift; there is now one path.
    if (backendKey == "Plane") {
        ViewDefinition v;
        v.Id = "plane_default_view";
        v.Name = "Default Plane View";
        v.Jql = "";
        v.Fields = {"summary", "status", "priority", "assignee", "labels", "created", "updated"};
        v.Columns = MigrateLegacyColumns(v.Fields, {}, {});
        NormalizeViewDefinition(v);
        ws.ActiveViewId = v.Id;
        ws.Views.push_back(std::move(v));
        return ws;
    }
    if (backendKey == "GitHub") {
        // GitHub has no `priority` / `issuetype` / `description`-as-column —
        // seed only fields present in TrackerFieldCatalog for the GitHub
        // backend. Users add `pr.head` / `pr.base` / `pr.mergeable` / `pr.draft`
        // when their JQL opts into `type:pr`.
        ViewDefinition v;
        v.Id = "github_default_view";
        v.Name = "Default GitHub View";
        v.Jql = cfg.JqlQuery.empty() ? std::string("assignee=currentUser()") : cfg.JqlQuery;
        v.Fields = {"summary", "description", "status", "assignee", "labels", "author", "created", "updated"};
        v.Columns = MigrateLegacyColumns(v.Fields, {}, {});
        NormalizeViewDefinition(v);
        ws.ActiveViewId = v.Id;
        ws.Views.push_back(std::move(v));
        return ws;
    }
    if (backendKey == "Linear") {
        ViewDefinition v;
        v.Id = "linear_default_view";
        v.Name = "Default Linear View";
        v.Jql = cfg.JqlQuery.empty() ? std::string("assignee=currentUser()") : cfg.JqlQuery;
        v.Fields = {"summary",  "description", "status",  "assignee", "labels",
                    "priority", "project",     "created", "updated"};
        v.Columns = MigrateLegacyColumns(v.Fields, {}, {});
        NormalizeViewDefinition(v);
        ws.ActiveViewId = v.Id;
        ws.Views.push_back(std::move(v));
        return ws;
    }

    ViewDefinition defaultView;
    defaultView.Id = "default_view";
    defaultView.Name = "Default View";
    defaultView.Jql = cfg.JqlQuery.empty() ? std::string("assignee=currentUser()") : cfg.JqlQuery;
    defaultView.Fields = {"summary",   "assignee",    "priority", "status",
                          "issuetype", "description", "created",  "updated"};
    defaultView.Columns = MigrateLegacyColumns(defaultView.Fields, {}, {});
    NormalizeViewDefinition(defaultView);
    ws.ActiveViewId = defaultView.Id;
    ws.Views.push_back(std::move(defaultView));
    return ws;
}

ViewsStore ViewWorkspaceToViewsStoreImpl(const ViewWorkspaceState& ws) {
    ViewsStore s;
    s.Version = 2;
    s.ActiveViewId = ws.ActiveViewId;
    s.Views = ws.Views;
    // A persisted ActiveViewId that no longer names an existing view (stale on-disk state,
    // or a caller that mutated Views without going through Views::Delete's own repair) would
    // otherwise make Views::GetActiveView() return nullptr forever for this backend until
    // something explicitly Activate()s a valid id — self-heal to the first view instead of
    // propagating a dangling reference every time this backend's workspace loads.
    if (!s.Views.empty() &&
        std::none_of(s.Views.begin(), s.Views.end(), [&](const ViewDefinition& v) { return v.Id == s.ActiveViewId; })) {
        s.ActiveViewId = s.Views.front().Id;
    }
    return s;
}

void ViewsStoreToViewWorkspaceImpl(const ViewsStore& slice, ViewWorkspaceState& ws) {
    ws.ActiveViewId = slice.ActiveViewId;
    ws.Views = slice.Views;
}

} // namespace

// CommentTemplate friend serializers — declared in ConfigManager.h, defined here so the slim
// header pulls only <nlohmann/json_fwd.hpp>. Lives in the global namespace because that's where
// the friend declaration injects them; nlohmann::adl_serializer finds them via ADL at call sites.

void to_json(nlohmann::json& j, const CommentTemplate& t) {
    j = nlohmann::json{{"id", t.Id}, {"title", t.Title}, {"text", t.Text}};
    if (!t.ProjectKey.empty()) {
        j["project_key"] = t.ProjectKey;
    }
}

void from_json(const nlohmann::json& j, CommentTemplate& t) {
    t.Id = j.value("id", "");
    t.Title = j.value("title", "");
    t.Text = j.value("text", "");
    const auto pk = j.find("project_key");
    t.ProjectKey = (pk != j.end() && pk->is_string()) ? pk->get<std::string>() : std::string();
}

namespace {

// Throws on content it does not accept.
void ParsePersistentViews(const nlohmann::json& j, PersistentViewsFile& disk) {
    if (j.empty()) {
        return;
    }
    if (j.contains("backends") && j["backends"].is_object()) {
        disk.Version = j.contains("version") && j["version"].is_number_integer() ? j["version"].get<int>() : 2;
        for (auto it = j["backends"].begin(); it != j["backends"].end(); ++it) {
            if (!it.value().is_object()) {
                continue;
            }
            disk.Backends[it.key()] = ParseWorkspaceObject(it.value());
        }
        return;
    }
    // Legacy v1: top-level active_view_id + views → Jira bucket.
    disk.Backends[SmatchetDefaults::kDefaultBackendType] = ParseWorkspaceObject(j);
}

struct LayoutFileNotes {
    std::mutex Mutex;
    std::set<std::string> DamagedPaths; // reported since their last good read
    std::vector<ConfigManager::StartupConfigWarning> Pending;
    std::atomic<bool> HasPending{false}; // lets a poll with nothing pending skip the mutex
};

LayoutFileNotes& LayoutNotes() {
    static LayoutFileNotes notes;
    return notes;
}

// Caller holds notes.Mutex.
void AddLayoutWarningLocked(LayoutFileNotes& notes, const std::string& path, bool unreadable) {
    ConfigManager::StartupConfigWarning warning;
    const std::size_t slash = path.find_last_of("/\\");
    warning.FileName = slash == std::string::npos ? path : path.substr(slash + 1);
    warning.Unreadable = unreadable;
    notes.Pending.push_back(warning);
    notes.HasPending.store(true, std::memory_order_release);
}

} // namespace

namespace smatchet {
namespace config_detail {

void NoteLayoutFileDamaged(const std::string& path) {
    LayoutFileNotes& notes = LayoutNotes();
    std::lock_guard<std::mutex> lock(notes.Mutex);
    if (notes.DamagedPaths.insert(path).second) {
        AddLayoutWarningLocked(notes, path, false);
    }
}

void NoteLayoutFileGood(const std::string& path) {
    LayoutFileNotes& notes = LayoutNotes();
    std::lock_guard<std::mutex> lock(notes.Mutex);
    notes.DamagedPaths.erase(path);
}

bool WriteLayoutFile(const std::string& path, const nlohmann::json& content) {
    const std::string text = content.dump(4);
    std::lock_guard<std::mutex> lock(GetIoMutexRef());
    if (!ConfigManager::AtomicWriteTextFile(path, text)) {
        LOG_ERROR("ConfigManager: atomic write failed for '%s'", path.c_str());
        // The UI's write-failure cue (#2641). Failure only: the episode is the settings file's, so a
        // layout write that lands must not end it while settings writes keep failing.
        NoteConfigWriteOutcome(false);
        return false;
    }
    return true;
}

} // namespace config_detail
} // namespace smatchet

// ConfigManager — view-store public methods.

void ConfigManager::NoteUnreadableLayoutFile(const std::string& path) {
    LayoutFileNotes& notes = LayoutNotes();
    std::lock_guard<std::mutex> lock(notes.Mutex);
    AddLayoutWarningLocked(notes, path, true);
}

bool ConfigManager::TakeLayoutFileWarning(StartupConfigWarning& out) {
    LayoutFileNotes& notes = LayoutNotes();
    if (!notes.HasPending.load(std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(notes.Mutex);
    if (notes.Pending.empty()) {
        return false;
    }
    out = notes.Pending.front();
    notes.Pending.erase(notes.Pending.begin());
    notes.HasPending.store(!notes.Pending.empty(), std::memory_order_release);
    return true;
}

std::string ConfigManager::NormalizeViewsBackendKey(const std::string& trackerType) {
    std::string t;
    t.resize(trackerType.size());
    std::transform(trackerType.begin(), trackerType.end(), t.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (t == "jira") {
        return "Jira";
    }
    if (t == "plane") {
        return "Plane";
    }
    if (t == "github") {
        return "GitHub";
    }
    if (t == "linear") {
        return "Linear";
    }
    // Unknown tracker type collapses into the default bucket — meaning it SHARES the
    // default backend's views / tickets_v2 / pending-queue namespace, the exact
    // cross-backend collision per-backend keying exists to prevent. Warn (for a
    // non-empty type) so adding a new backend without extending this map is visible,
    // not silent — wire each new backend into this map (and KnownBackendKeys() — the
    // ConfigManagerViews test asserts the two agree) as part of its bring-up checklist.
    // An empty type is a normal pre-config transient, so default it silently. Latch the
    // warning: this normalizer is reached from per-frame render paths, so a corrupt /
    // hand-edited unmapped TrackerType must not flood the log at frame rate. The atomic
    // exchange keeps it race-free (called from the UI thread + sync workers).
    static std::atomic<bool> warned{false};
    if (!trackerType.empty() && !warned.exchange(true)) {
        LOG_WARN("NormalizeViewsBackendKey: unmapped tracker type '%s' -> default bucket '%s'; "
                 "extend the map or it shares '%s' storage.",
                 trackerType.c_str(), SmatchetDefaults::kDefaultBackendType, SmatchetDefaults::kDefaultBackendType);
    }
    return SmatchetDefaults::kDefaultBackendType;
}

const std::vector<std::string>& ConfigManager::KnownBackendKeys() {
    static const std::vector<std::string> keys = {"Jira", "Plane", "GitHub", "Linear"};
    return keys;
}

bool ConfigManager::BackendCredentialsPresent(const TrackerConfig& cfg, const std::string& backendKey) {
    if (backendKey == "Plane") {
        return !cfg.PlaneUrl.empty() && !cfg.PlaneApiKey.empty() && !cfg.PlaneWorkspaceSlug.empty();
    }
    if (backendKey == "GitHub") {
        return !cfg.GitHubPat.empty() && !cfg.GitHubOwner.empty() && !cfg.GitHubRepo.empty();
    }
    if (backendKey == "Linear") {
        return !cfg.LinearApiKey.empty() && (!cfg.LinearTeamId.empty() || !cfg.LinearTeamKey.empty());
    }
    // "Jira" and any future default backend: Domain + ApiToken required.
    return !cfg.Domain.empty() && !cfg.ApiToken.empty();
}

PersistentViewsFile ConfigManager::LoadPersistentViewsFromDisk() {
    // Pillar-2 gate (close-gate-gaps Slice 1a): blocking (lock + ScopedFileLock + sync ifstream
    // + JSON parse) — must not run on the UI render thread (#611). Warn-only for now.
    UiThreadAffinity::WarnIfOnUiThread("ConfigManager::LoadPersistentViewsFromDisk");
    // Bounded parse, 64 MiB read cap and its own locking: do NOT also take GetIoMutexRef() here, the
    // mutex is non-recursive.
    return smatchet::config_detail::LoadLayoutFile<PersistentViewsFile>(GetViewsPath(), ParsePersistentViews);
}

namespace {

// Whole-file write inside a change of the views file.
bool StorePersistentViews(const std::string& viewsPath, const PersistentViewsFile& disk) {
    if (!smatchet::config_detail::MayReplaceLayoutFile(viewsPath, disk, ParsePersistentViews)) {
        smatchet::config_detail::NoteConfigWriteOutcome(false); // as a failed write does
        return false;
    }
    nlohmann::json j;
    j["version"] = 2;
    j["backends"] = nlohmann::json::object();
    std::vector<std::string> keys;
    keys.reserve(disk.Backends.size());
    std::transform(disk.Backends.begin(), disk.Backends.end(), std::back_inserter(keys),
                   [](const auto& kv) { return kv.first; });
    std::sort(keys.begin(), keys.end());
    for (const auto& bk : keys) {
        const auto it = disk.Backends.find(bk);
        if (it == disk.Backends.end()) {
            continue;
        }
        j["backends"][bk] = SerializeWorkspace(it->second);
    }
    return smatchet::config_detail::WriteLayoutFile(viewsPath, j);
}

} // namespace

ConfigManager::ViewsUpdate
ConfigManager::UpdatePersistentViews(const std::function<bool(PersistentViewsFile&)>& change) {
    UiThreadAffinity::WarnIfOnUiThread("ConfigManager::UpdatePersistentViews");
    static std::mutex viewsMutex;
    const std::string path = GetViewsPath();
    const smatchet::config_detail::ConfigFileTransaction held(viewsMutex, path);
    if (!held.Owns()) {
        smatchet::config_detail::NoteConfigWriteOutcome(false);
        return ViewsUpdate::Failed;
    }
    PersistentViewsFile disk = smatchet::config_detail::LoadLayoutFile<PersistentViewsFile>(path, ParsePersistentViews);
    if (!disk.FromUnreadableFile && !change(disk)) {
        return ViewsUpdate::Unchanged;
    }
    return StorePersistentViews(path, disk) ? ViewsUpdate::Stored : ViewsUpdate::Failed;
}

void ConfigManager::EnsureViewBucketBootstrapped(PersistentViewsFile& disk, const std::string& backendKey,
                                                 const TrackerConfig& cfg, bool& outDirty) {
    ViewWorkspaceState& ws = disk.Backends[backendKey];
    if (!ws.Views.empty()) {
        if (ws.ActiveViewId.empty()) {
            ws.ActiveViewId = ws.Views.front().Id;
            outDirty = true;
        }
        return;
    }
    ws = MakeDefaultViewWorkspaceForBackend(backendKey, cfg);
    outDirty = true;
}

ViewsStore ConfigManager::ViewWorkspaceToViewsStore(const ViewWorkspaceState& ws) {
    return ViewWorkspaceToViewsStoreImpl(ws);
}

void ConfigManager::ViewsStoreToViewWorkspace(const ViewsStore& slice, ViewWorkspaceState& ws) {
    ViewsStoreToViewWorkspaceImpl(slice, ws);
}

const ViewDefinition* ConfigManager::FindActiveViewOrFirst(const std::vector<ViewDefinition>& views,
                                                           const std::string& activeViewId) {
    for (const ViewDefinition& view : views) {
        if (view.Id == activeViewId) {
            return &view;
        }
    }
    return views.empty() ? nullptr : &views.front();
}

ViewsStore ConfigManager::LoadViewsOrBootstrap(const TrackerConfig& cfg) {
    try {
        const std::string key = NormalizeViewsBackendKey(cfg.TrackerType);
        // A running UI has its own views in memory. The file can hold another instance's, or be lost: this must then
        // not begin it again with a default view.
        const std::shared_ptr<smatchet::SavedViewsSession> session =
            smatchet::SavedViewsSession::Current(GetViewsPath());
        ViewWorkspaceState own;
        if (session != nullptr && session->Find(key, own)) {
            return ViewWorkspaceToViewsStoreImpl(own);
        }
        PersistentViewsFile disk = LoadPersistentViewsFromDisk();
        bool dirty = false;
        EnsureViewBucketBootstrapped(disk, key, cfg, dirty);
        if (dirty && !disk.FromUnreadableFile) {
            (void)UpdatePersistentViews([&](PersistentViewsFile& stored) { // a failure is logged; the default is used
                bool changed = false;
                EnsureViewBucketBootstrapped(stored, key, cfg, changed);
                disk = stored; // another thread or instance may have made the views since the read
                return changed;
            });
        }
        return ViewWorkspaceToViewsStoreImpl(disk.Backends[key]);
    } catch (const std::exception& ex) {
        LOG_ERROR("ConfigManager: LoadViewsOrBootstrap error: %s", ex.what());
        const std::string key = NormalizeViewsBackendKey(cfg.TrackerType);
        return ViewWorkspaceToViewsStoreImpl(MakeDefaultViewWorkspaceForBackend(key, cfg));
    } catch (...) {
        LOG_ERROR("ConfigManager: LoadViewsOrBootstrap error (unknown)");
        const std::string key = NormalizeViewsBackendKey(cfg.TrackerType);
        return ViewWorkspaceToViewsStoreImpl(MakeDefaultViewWorkspaceForBackend(key, cfg));
    }
}
