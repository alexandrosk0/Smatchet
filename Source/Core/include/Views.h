#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include "ConfigManager.h"

namespace smatchet {
namespace views_merge {

/// DR13a — fold out-of-band ToolbarAppend writes back into a to-be-written snapshot.
/// The SmatchetToolbarUi tracker-scope save worker rewrites ONLY
/// `ViewWorkspaceState::ToolbarAppend` for a backend, straight to disk, bypassing the
/// Views wrapper. Before Views::Save rewrites the whole file from its boot-time snapshot
/// it must re-read the file and merge those toolbar writes, or they are reverted (toolbar
/// buttons vanish on the next restart / backend swap). Ownership split: the Views wrapper
/// owns each backend's Views / ActiveViewId; the toolbar worker owns ToolbarAppend. A
/// backend present only on disk (created out of band) is preserved whole. Pure — no I/O,
/// bucket-A testable.
inline void MergePersistentViewsToolbarAppend(PersistentViewsFile& target, const PersistentViewsFile& fresh) {
    for (const auto& kv : fresh.Backends) {
        auto it = target.Backends.find(kv.first);
        if (it == target.Backends.end()) {
            target.Backends[kv.first] = kv.second;
        } else {
            it->second.ToolbarAppend = kv.second.ToolbarAppend;
        }
    }
}

/// DR13b — pick the new active-view index after erasing the active view at `erasedIndex`
/// from a list that now has `remainingCount` entries (caller guarantees >= 1). Keeps the
/// same slot when it still exists (deleting the last view lands on the new last), matching
/// the neighbour-select UX. Pure — bucket-A testable.
inline std::size_t PickActiveViewIndexAfterErase(std::size_t erasedIndex, std::size_t remainingCount) {
    return (erasedIndex < remainingCount) ? erasedIndex : (remainingCount - 1);
}

} // namespace views_merge
} // namespace smatchet

/// Manages the set of ticket-grid views (filter / field-set / sort presets) for one tracker backend.
/// Implementation in Source/Core/src/Views.cpp (§4.8 item 45 — header-only anti-pattern resolved).
class Views {
  public:
    void EnsureLoaded(const TrackerConfig& cfg);

    const ViewsStore& GetStore() const { return Slice_; }
    ViewsStore& GetStoreMutable() { return Slice_; }

    const std::unordered_map<std::string, ViewWorkspaceState>& GetDiskBackends() const { return Disk.Backends; }

    const ViewDefinition* GetActiveView() const;
    ViewDefinition* GetActiveViewMutable();
    /// Look up any view by id, active or not — for a command/writeback path that names its
    /// target explicitly instead of implicitly meaning "whatever is globally active" (the
    /// wrong-view-write class of bug this replaces: a strip Save that always targeted the
    /// active view could write a different pane's edits onto it).
    const ViewDefinition* Find(const std::string& id) const;

    /// Puts `query` on the active view as an edit the user has not confirmed yet (a grid search). The grid shows it,
    /// but every save of the store, whoever asks for it, writes the query the view had before the edit until
    /// ConfirmQuery. A second edit keeps that query; one that puts it back ends the edit. Making another view active
    /// (Activate, Create) or another backend's views current drops the edit. This class is the only record of it: the
    /// "not saved" strip follows HasUnconfirmedQuery. Bumps the revision; does not save. No-op without an active view.
    void SetUnconfirmedQuery(const std::string& query);
    /// The query the view holds now is the one to save. Does not save.
    void ConfirmQuery();
    /// Puts the confirmed query back on its view and saves, which also repairs a file that holds another one.
    void DiscardUnconfirmedQuery();
    /// True for an edit of the active view; no other view can have one.
    bool HasUnconfirmedQuery() const { return !UnconfirmedViewId_.empty(); }

    bool Activate(const std::string& viewId);
    /// The query a save writes for `view`, which must be one of this store's.
    const std::string& SavedQueryOf(const ViewDefinition& view) const {
        return view.Id == UnconfirmedViewId_ ? ConfirmedQuery_ : view.Jql;
    }
    bool Create(const ViewDefinition& prototype);
    /// Create without making the new view active. Returns its id. Invalidates every ViewDefinition* like Create.
    std::string CreateInactive(const ViewDefinition& prototype);
    /// Adds `prototype` to the views bucket `backendKey` WITHOUT activating it, or returns the id of the first view
    /// there whose Jql and HideParents equal the prototype's (outCreated = false; a view that hides parents is not
    /// reused for one that shows them). The id is made unique in that bucket as Create
    /// does. Bootstraps an absent bucket from `cfg`. Active bucket: pushes into the slice, so it RESIZES store.Views:
    /// call only at the top of Draw. Other bucket: writes Disk.Backends[backendKey]. Persists and bumps the revision.
    std::string AddOrFindInBucket(const std::string& backendKey, const ViewDefinition& prototype,
                                  const TrackerConfig& cfg, bool& outCreated);
    /// The slice for the active bucket, Disk for another; nullptr when absent. Valid until the next store mutation.
    const ViewDefinition* FindInBucket(const std::string& backendKey, const std::string& id) const;
    bool UpdateActive(const ViewDefinition& updated);
    /// Update the view named by `id` in place (pointer-stable — no resize, so it's exempt
    /// from the Create/DeleteActive deferral-latch rule in Ui/AGENTS.md), whether or not it
    /// is the active view. `UpdateActive` delegates here.
    bool Update(const std::string& id, const ViewDefinition& updated);
    bool DeleteActive();
    /// Delete the view with `id` regardless of whether it is the active view (DR13b —
    /// right-click Delete on a non-active row). Refuses to delete the last remaining view
    /// or an unknown id. When the active view is the one removed, a neighbour is selected
    /// as the new active view (same rule as DeleteActive, which now delegates here).
    bool Delete(const std::string& id);
    void Save();

    /// Monotonic counter bumped on every state mutation (Activate / Create /
    /// UpdateActive / DeleteActive / backend swap / explicit BumpRevision).
    /// Consumers cache view-derived data should include this in their cache
    /// key so in-place edits to the active view invalidate cleanly even when
    /// the active view id is unchanged.
    std::uint64_t GetRevision() const { return Revision_.load(); }

    /// External signal for paths that mutate via GetStoreMutable() /
    /// GetActiveViewMutable() — they must call this after their edit, since
    /// Views can't observe direct slice mutations.
    void BumpRevision() { Revision_.fetch_add(1); }

    /// True when smatchet_views.json could not be read, so these views are defaults and are not saved this session.
    bool IsFromUnreadableFile() const { return Disk.FromUnreadableFile; }

  private:
    /// Ends an unconfirmed query edit by putting the confirmed query back on its view.
    void RevertUnconfirmedQuery();
    void SaveBootstrap();
    void ApplyTrackerFromConfig(const TrackerConfig& cfg);
    static std::string BuildIdFromName(const std::string& name);
    static bool Exists(const std::vector<ViewDefinition>& views, const std::string& id);
    static std::string BuildUniqueId(const std::vector<ViewDefinition>& views, const std::string& base);
    /// The view Create would store for `prototype` in `views`: id and name filled, id unique in `views`, columns
    /// migrated and normalised. Does not modify `views`.
    static ViewDefinition PrepareNewView(const ViewDefinition& prototype, const std::vector<ViewDefinition>& views);
    std::string AddOrFindInOtherBucket(const std::string& key, const ViewDefinition& prototype,
                                       const TrackerConfig& cfg, bool& outCreated);

    bool Loaded = false;
    bool HasActiveBackend = false;
    std::string ActiveBackendKey;
    PersistentViewsFile Disk;
    ViewsStore Slice_;
    /// The view that shows a query the user has not confirmed (empty: none), and the query to save for it.
    std::string UnconfirmedViewId_;
    std::string ConfirmedQuery_;
    std::atomic<std::uint64_t> Revision_{0};
};
