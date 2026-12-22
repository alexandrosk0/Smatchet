#pragma once

// Pure, ImGui-free decision helpers extracted from SmatchetProjectPicker::Draw so the
// filtering / key-selection / row-label logic is bucket-A testable and the draw loop stays
// under the function-size branch cap. No ImGui, no global state — referentially transparent.

#include "FieldCatalogCache.h"
#include "TrackerFieldSchema.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct TrackerConfig;

namespace SmatchetProjectPicker {
namespace detail {

/** One row of the popup: the key a pick stores and the text shown. */
struct ProjectRow {
    std::string Key;
    std::string Label;
};

/** The (backend, endpoint) pair the saved catalogs of the tracker keyed `cacheBackendKey`
 *  (AppController::FocusedCacheBackendKey) are indexed under, read from `cfg`. The focused pane's tracker need
 *  not be the one `cfg` has active, so its kind and its Jira site come from the key. An empty key takes
 *  `cfg` as it is. A key for an instance `cfg` no longer describes (the settings changed and the pane has not synced
 *  since) gets an endpoint no saved catalog has, so another instance's projects are never listed for it. */
FieldCatalogCache::FieldCatalogIndexIdentity IdentityForCacheKey(const TrackerConfig& cfg,
                                                                 const std::string& cacheBackendKey);

/** The rows of the popup: the tracker's projects, then the projects whose field catalog is saved on this
 *  machine (the ones opened before) that the tracker's list does not hold, so those stay pickable
 *  before the list loads and while offline. */
std::vector<ProjectRow> BuildProjectRows(const std::vector<RemoteProject>& projects,
                                         const std::vector<FieldCatalogCache::CachedProjectEntry>& saved,
                                         const std::string& backendKind, const std::string& endpoint);

/** A value with a revision that every change of it moves, so a copy derived from it knows when it is stale. */
template <typename T> class Revisioned {
  public:
    const T& Get() const { return value_; }
    std::uint64_t Revision() const { return revision_; }
    void Set(T value) {
        value_ = std::move(value);
        ++revision_;
    }

  private:
    T value_;
    std::uint64_t revision_ = 1; // a reader that starts at 0 has never seen this value
};

/** The popup's rows, built again only when something they are made from changed: a site can have thousands of
 *  projects, and the picker asks on every frame the popup is open. */
class ProjectRowCache {
  public:
    /** The rows for these lists; `showProjects` false leaves the tracker's own projects out (nothing to trust
     *  yet). The reference is valid until the next call. */
    const std::vector<ProjectRow>& Rows(const Revisioned<std::vector<RemoteProject>>& projects,
                                        const Revisioned<std::vector<FieldCatalogCache::CachedProjectEntry>>& saved,
                                        bool showProjects, const FieldCatalogCache::FieldCatalogIndexIdentity& tracker);

  private:
    std::vector<ProjectRow> rows_;
    std::uint64_t projectsRevision_ = 0;
    std::uint64_t savedRevision_ = 0;
    bool showProjects_ = false;
    std::string backend_;
    std::string endpoint_;
};

/** Substring test through the shared matcher's UTF-8 case fold (TextMatchPure.h). Empty needle always matches. */
bool ContainsCi(const std::string& haystack, const std::string& needle);

/** Display label for an "All projects" row. Jira / Linear (Team): "KEY — DisplayName"; Plane (or
 *  empty key): display name (or id fallback). */
std::string MakeRowLabel(const RemoteProject& p, const std::string& backendKind);

/** True iff a cached-catalog project entry survives the backend/endpoint/search filter and should
 *  be listed. Empty backendKind/endpoint disable that filter; an entry with an empty
 *  backend/endpoint is treated as a wildcard match. The search filter needs every one of its words, in
 *  any order, through the shared case fold. */
bool RecentEntryPasses(const FieldCatalogCache::CachedProjectEntry& e, const std::string& backendKind,
                       const std::string& endpoint, const std::string& filter);

/** What the Recent section starts from before any pick has been recorded: the keys of the saved-catalog
 *  projects that pass RecentEntryPasses for this tracker and are in `listedKeys` (the keys of the
 *  tracker's own project list), most recently used first, each once, at most `maxKeys`. */
std::vector<std::string> RecentSeedKeys(std::vector<FieldCatalogCache::CachedProjectEntry> entries,
                                        const std::string& backendKind, const std::string& endpoint,
                                        const std::vector<std::string>& listedKeys, std::size_t maxKeys);

/** The selection key for an "All projects" row: Plane uses the id, everything else uses the key. */
std::string AllProjectKey(const RemoteProject& p, const std::string& backendKind);

/** True iff an "All projects" row (with its computed key) survives the search filter and should
 *  render: every word of the filter occurs in the key or the display name, in any order. A row with an
 *  empty key is always rejected. */
bool AllProjectPasses(const std::string& key, const RemoteProject& p, const std::string& filter);

} // namespace detail
} // namespace SmatchetProjectPicker
