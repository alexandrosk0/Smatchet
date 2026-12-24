#include "Views.h"

#include "ConfigSaveWorker.h"
#include "UiThreadAffinity.h"
#include "ViewColumnsPure.h"

#include <algorithm>
#include <cctype>
#include <utility>

void Views::EnsureLoaded(const TrackerConfig& cfg) {
    if (!Loaded) {
        // PILLAR2_INLINE // est-latency: ~0.5ms (estimated by analogy — NOT measured here; the
        // sibling smatchet_config.json hydrate in AnnotateAnalysisUi_Config.cpp measured 0.54 ms
        // for the same shape of read). One-shot per process (the `Loaded` latch): a single
        // small-JSON read+parse of smatchet_views.json on first use. Per the documented
        // inline-vs-async hydration policy (docs/plans/shipped/annotate-async-config-hydrate.md
        // § Approach), a sub-millisecond one-shot read stays synchronous: every caller consumes
        // the store in the same frame, and an async hydrate would force a not-yet-loaded state
        // through the whole views/pane surface for no frame-time win. The REPEATING I/O this file
        // used to do — the read-modify-write in `Save()` below, which fired on every view
        // activation, i.e. every pane show/hide (#2026) — is what moved off-thread.
        // The guard tells the runtime Pillar-2 gate (UiThreadAffinity) this read is the reviewed
        // inline one, so it does not log a violation at every startup.
        const UiThreadAffinity::ScopedAllowInlineRead allowInlineRead;
        Disk = ConfigManager::LoadPersistentViewsFromDisk();
        if (Disk.FromUnreadableFile) {
            ConfigManager::NoteUnreadableLayoutFile(ConfigManager::GetViewsPath());
        }
        Loaded = true;
    }
    ApplyTrackerFromConfig(cfg);
}

const ViewDefinition* Views::GetActiveView() const {
    const auto it = std::find_if(Slice_.Views.begin(), Slice_.Views.end(),
                                 [&](const ViewDefinition& view) { return view.Id == Slice_.ActiveViewId; });
    return it != Slice_.Views.end() ? &*it : nullptr;
}

ViewDefinition* Views::GetActiveViewMutable() {
    auto it = std::find_if(Slice_.Views.begin(), Slice_.Views.end(),
                           [&](const ViewDefinition& view) { return view.Id == Slice_.ActiveViewId; });
    return it != Slice_.Views.end() ? &*it : nullptr;
}

const ViewDefinition* Views::Find(const std::string& id) const {
    const auto it =
        std::find_if(Slice_.Views.begin(), Slice_.Views.end(), [&](const ViewDefinition& v) { return v.Id == id; });
    return it != Slice_.Views.end() ? &*it : nullptr;
}

void Views::SetUnconfirmedQuery(const std::string& query) {
    ViewDefinition* const active = GetActiveViewMutable();
    if (active == nullptr) {
        return;
    }
    if (UnconfirmedViewId_ != active->Id) {
        UnconfirmedViewId_ = active->Id;
        ConfirmedQuery_ = active->Jql;
    }
    active->Jql = query;
    if (query == ConfirmedQuery_) {
        ConfirmQuery();
    }
    Revision_.fetch_add(1);
}

void Views::ConfirmQuery() {
    UnconfirmedViewId_.clear();
    ConfirmedQuery_.clear();
}

void Views::RevertUnconfirmedQuery() {
    if (!HasUnconfirmedQuery()) {
        return;
    }
    const auto it = std::find_if(Slice_.Views.begin(), Slice_.Views.end(),
                                 [&](const ViewDefinition& v) { return v.Id == UnconfirmedViewId_; });
    if (it != Slice_.Views.end()) {
        it->Jql = std::move(ConfirmedQuery_);
    }
    ConfirmQuery();
}

void Views::DiscardUnconfirmedQuery() {
    RevertUnconfirmedQuery();
    Revision_.fetch_add(1);
    Save();
}

bool Views::Activate(const std::string& viewId) {
    auto it =
        std::find_if(Slice_.Views.begin(), Slice_.Views.end(), [&](const ViewDefinition& v) { return v.Id == viewId; });
    if (it == Slice_.Views.end()) {
        return false;
    }
    if (viewId != UnconfirmedViewId_) {
        RevertUnconfirmedQuery();
    }
    Slice_.ActiveViewId = viewId;
    Revision_.fetch_add(1);
    Save();
    return true;
}

bool Views::Create(const ViewDefinition& prototype) {
    RevertUnconfirmedQuery();
    Slice_.Views.push_back(PrepareNewView(prototype, Slice_.Views));
    Slice_.ActiveViewId = Slice_.Views.back().Id;
    Revision_.fetch_add(1);
    Save();
    return true;
}

std::string Views::CreateInactive(const ViewDefinition& prototype) {
    Slice_.Views.push_back(PrepareNewView(prototype, Slice_.Views));
    Revision_.fetch_add(1);
    Save();
    return Slice_.Views.back().Id;
}

namespace {

const ViewDefinition* FindViewBy(const std::vector<ViewDefinition>& views, const std::string& value,
                                 std::string ViewDefinition::*member) {
    const auto it =
        std::find_if(views.begin(), views.end(), [&](const ViewDefinition& v) { return v.*member == value; });
    return it != views.end() ? &*it : nullptr;
}

/// The view `prototype` may reuse: the same query, and the same HideParents. A view that hides parents would hide an
/// epic pasted together with one of its stories, so it is not reused for a prototype that shows them. Nor is
/// `searchedViewId`, whose query is an unsaved search.
const ViewDefinition* FindReusableView(const std::vector<ViewDefinition>& views, const ViewDefinition& prototype,
                                       const std::string& searchedViewId = std::string()) {
    const auto it = std::find_if(views.begin(), views.end(), [&](const ViewDefinition& v) {
        return v.Id != searchedViewId && v.Jql == prototype.Jql && v.HideParents == prototype.HideParents;
    });
    return it != views.end() ? &*it : nullptr;
}

} // namespace

std::string Views::AddOrFindInBucket(const std::string& backendKey, const ViewDefinition& prototype,
                                     const TrackerConfig& cfg, bool& outCreated) {
    outCreated = false;
    if (!Loaded) {
        EnsureLoaded(cfg);
    }
    const std::string key = ConfigManager::NormalizeViewsBackendKey(backendKey);
    if (!HasActiveBackend || key != ActiveBackendKey) {
        return AddOrFindInOtherBucket(key, prototype, cfg, outCreated);
    }
    if (const ViewDefinition* existing = FindReusableView(Slice_.Views, prototype, UnconfirmedViewId_)) {
        return existing->Id;
    }
    Slice_.Views.push_back(PrepareNewView(prototype, Slice_.Views));
    outCreated = true;
    Revision_.fetch_add(1);
    Save();
    return Slice_.Views.back().Id;
}

std::string Views::AddOrFindInOtherBucket(const std::string& key, const ViewDefinition& prototype,
                                          const TrackerConfig& cfg, bool& outCreated) {
    // The bootstrap reads the bucket's own tracker type, as a first load of that backend would.
    TrackerConfig bucketCfg = cfg;
    bucketCfg.TrackerType = key;
    bool dirty = false;
    ConfigManager::EnsureViewBucketBootstrapped(Disk, key, bucketCfg, dirty);
    ViewWorkspaceState& bucket = Disk.Backends[key];
    if (const ViewDefinition* existing = FindReusableView(bucket.Views, prototype)) {
        if (dirty) {
            Save();
        }
        return existing->Id;
    }
    const bool hadViews = !bucket.Views.empty();
    bucket.Views.push_back(PrepareNewView(prototype, bucket.Views));
    const std::string id = bucket.Views.back().Id;
    if (!hadViews) {
        bucket.ActiveViewId = id;
    }
    outCreated = true;
    Revision_.fetch_add(1);
    Save();
    return id;
}

const ViewDefinition* Views::FindInBucket(const std::string& backendKey, const std::string& id) const {
    const std::string key = ConfigManager::NormalizeViewsBackendKey(backendKey);
    if (HasActiveBackend && key == ActiveBackendKey) {
        return FindViewBy(Slice_.Views, id, &ViewDefinition::Id);
    }
    const auto it = Disk.Backends.find(key);
    return it != Disk.Backends.end() ? FindViewBy(it->second.Views, id, &ViewDefinition::Id) : nullptr;
}

bool Views::UpdateActive(const ViewDefinition& updated) { return Update(Slice_.ActiveViewId, updated); }

bool Views::Update(const std::string& id, const ViewDefinition& updated) {
    const auto it =
        std::find_if(Slice_.Views.begin(), Slice_.Views.end(), [&](const ViewDefinition& v) { return v.Id == id; });
    if (it == Slice_.Views.end()) {
        return false;
    }
    const std::string preservedId = it->Id;
    if (preservedId == UnconfirmedViewId_ && updated.Jql != it->Jql) {
        ConfirmQuery(); // the caller sets a query of its own, which replaces the unconfirmed one
    }
    *it = updated;
    it->Id = preservedId;
    if (it->Name.empty()) {
        it->Name = it->Id;
    }
    NormalizeViewDefinition(*it);
    Revision_.fetch_add(1);
    Save();
    return true;
}

bool Views::DeleteActive() { return Delete(Slice_.ActiveViewId); }

bool Views::Delete(const std::string& id) {
    if (Slice_.Views.size() <= 1) {
        return false;
    }
    const auto it =
        std::find_if(Slice_.Views.begin(), Slice_.Views.end(), [&](const ViewDefinition& v) { return v.Id == id; });
    if (it == Slice_.Views.end()) {
        return false;
    }
    // Capture the erased index BEFORE erase so we can pick the neighbour as the new active view
    // (UX nit: deleting the last view used to jump back to the first).
    const bool wasActive = (id == Slice_.ActiveViewId);
    const std::size_t erasedIndex = static_cast<std::size_t>(it - Slice_.Views.begin());
    if (id == UnconfirmedViewId_) {
        ConfirmQuery();
    }
    Slice_.Views.erase(it);
    if (wasActive) {
        if (!Slice_.Views.empty()) {
            const std::size_t pickIndex =
                smatchet::views_merge::PickActiveViewIndexAfterErase(erasedIndex, Slice_.Views.size());
            Slice_.ActiveViewId = Slice_.Views[pickIndex].Id;
        } else {
            Slice_.ActiveViewId.clear();
        }
    }
    Revision_.fetch_add(1);
    Save();
    return true;
}

void Views::Save() {
    if (!Loaded || !HasActiveBackend) {
        return;
    }
    ViewWorkspaceState& bucket = Disk.Backends[ActiveBackendKey];
    ConfigManager::ViewsStoreToViewWorkspace(Slice_, bucket);
    if (HasUnconfirmedQuery()) {
        const auto it = std::find_if(bucket.Views.begin(), bucket.Views.end(),
                                     [&](const ViewDefinition& v) { return v.Id == UnconfirmedViewId_; });
        if (it != bucket.Views.end()) {
            it->Jql = ConfirmedQuery_;
        }
    }
    // Pillar 2 (#2026): this used to re-read smatchet_views.json (DR13a out-of-band ToolbarAppend
    // merge) and atomically rewrite it INLINE — on the frame thread, on every Activate / Create /
    // UpdateActive / Delete, i.e. on every pane show/hide, which is what produced the logged
    // `LoadPersistentViewsFromDisk` + write violation pair per toggle. The whole read-merge-write
    // now runs on the coalescing `smatchet::config_save` worker (started in AppController::
    // Initialize, flushed + joined in ~AppController before the ConfigManager statics tear down —
    // no capture of `this` or any UI state, only this by-value whole-file snapshot).
    smatchet::config_save::EnqueuePersistentViews(Disk);
}

void Views::SaveBootstrap() {
    // Defaults standing in for an unreadable file would be refused, with a failure notice for a change the user did
    // not make (#2898).
    if (!Disk.FromUnreadableFile) {
        smatchet::config_save::EnqueuePersistentViews(Disk); // off the frame thread — see Save() above
    }
}

void Views::ApplyTrackerFromConfig(const TrackerConfig& cfg) {
    const std::string newKey = ConfigManager::NormalizeViewsBackendKey(cfg.TrackerType);
    if (HasActiveBackend && newKey == ActiveBackendKey) {
        if (Slice_.Views.empty()) {
            bool dirty = false;
            ConfigManager::EnsureViewBucketBootstrapped(Disk, ActiveBackendKey, cfg, dirty);
            if (dirty) {
                Slice_ = ConfigManager::ViewWorkspaceToViewsStore(Disk.Backends[ActiveBackendKey]);
                Revision_.fetch_add(1);
                SaveBootstrap();
            }
        }
        return;
    }
    if (HasActiveBackend && newKey != ActiveBackendKey) {
        RevertUnconfirmedQuery();
        ConfigManager::ViewsStoreToViewWorkspace(Slice_, Disk.Backends[ActiveBackendKey]);
    }
    ActiveBackendKey = newKey;
    HasActiveBackend = true;
    bool dirty = false;
    ConfigManager::EnsureViewBucketBootstrapped(Disk, ActiveBackendKey, cfg, dirty);
    if (dirty) {
        SaveBootstrap();
    }
    Slice_ = ConfigManager::ViewWorkspaceToViewsStore(Disk.Backends[ActiveBackendKey]);
    Revision_.fetch_add(1);
}

std::string Views::BuildIdFromName(const std::string& name) {
    std::string id;
    id.reserve(name.size());
    for (char ch : name) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
            id.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        } else if (ch == ' ' || ch == '-' || ch == '_') {
            id.push_back('_');
        }
    }
    if (id.empty()) {
        id = "view";
    }
    return id;
}

bool Views::Exists(const std::vector<ViewDefinition>& views, const std::string& id) {
    return FindViewBy(views, id, &ViewDefinition::Id) != nullptr;
}

std::string Views::BuildUniqueId(const std::vector<ViewDefinition>& views, const std::string& base) {
    int suffix = 2;
    std::string candidate = base;
    while (Exists(views, candidate)) {
        candidate = base + "_" + std::to_string(suffix++);
    }
    return candidate;
}

ViewDefinition Views::PrepareNewView(const ViewDefinition& prototype, const std::vector<ViewDefinition>& views) {
    ViewDefinition created = prototype;
    if (created.Id.empty()) {
        created.Id = BuildIdFromName(created.Name.empty() ? std::string("View") : created.Name);
    }
    if (created.Name.empty()) {
        created.Name = created.Id;
    }
    created.Id = BuildUniqueId(views, created.Id);
    // Normalize builds Columns from Fields when the prototype didn't carry an explicit
    // Columns list (the ad-hoc "if ColumnOrder is empty, build id + field keys" fill this
    // replaces) and regenerates Fields from Columns either way, so the two can't drift.
    if (created.Columns.empty()) {
        created.Columns = MigrateLegacyColumns(created.Fields, {}, {});
    }
    NormalizeViewDefinition(created);
    return created;
}
