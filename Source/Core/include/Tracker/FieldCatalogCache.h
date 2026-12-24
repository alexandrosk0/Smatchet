#pragma once

#include "TrackerFieldSchema.h"

#include <cstdint>
#include <string>
#include <vector>

struct TrackerConfig;

/** JSON snapshot under ConfigManager::GetUserDataDirectory() (see .cpp for filename). */
namespace FieldCatalogCache {

/** Stable key for `schema_version` 3 entries: `Jira|<domain>|<project>`, `Plane|<url>|<ws>|<project>`,
 *  `GitHub|<baseUrl>|<owner>/<repo>|<project>` or `Linear|<baseUrl>|<teamId>|<project>`. Each tracker
 *  kind has its own prefix, so one kind's catalog is never read back as another's. `projectKey` is the
 *  per-operation project (Jira key, e.g. "PROJ", Plane project UUID, or Linear team key). Confines the
 *  per-project axis to an explicit parameter so the global `cfg.ProjectKey` can be dropped without
 *  touching this signature. */
std::string BuildFieldCatalogCacheKey(const TrackerConfig& cfg, const std::string& projectKey);

/** The (backend, endpoint) pair a snapshot saved for `cfg` is indexed under: the tracker kind and its
 *  site, in the form Preferences' "Recently used projects" list filters by. */
struct FieldCatalogIndexIdentity {
    std::string backend;
    std::string endpoint;
};
FieldCatalogIndexIdentity BuildFieldCatalogIndexIdentity(const TrackerConfig& cfg);

/** Index entry tracking which (backend, endpoint, projectKey) tuples have a cached catalog
 *  on disk, plus an LRU timestamp. The Preferences readout consumes ListCachedProjects(). */
struct CachedProjectEntry {
    std::string projectKey;
    std::string backend;  // "Jira", "Plane", "GitHub" or "Linear"
    std::string endpoint; // Jira domain, Plane URL|workspace, GitHub base URL|owner/repo, or Linear base URL|team id.
    std::int64_t lastUsedUnix = 0;
};

/** Save signature: extra (backend, endpoint, projectKey, maxProjects) so the per-disk `entries`
 *  index can be upserted and LRU-capped in one round-trip. `maxProjects` <= 0 means "use default 16".
 *  An incomplete catalog (a field with OptionsIncomplete) keeps the save time of the copy it replaces (none: 0), so it
 *  never counts as fresh, and is not saved at all when it would lose options the saved copy has. Older snapshots are
 * evicted when the file would otherwise grow past what a load accepts. */
bool SaveFieldCatalogSnapshot(const std::string& cacheKey, const std::string& backend, const std::string& endpoint,
                              const std::string& projectKey, int maxProjects, const std::vector<TrackerField>& fields,
                              const std::vector<TrackerComponent>& components,
                              const std::vector<TrackerIssueTypeCreateMeta>& issueTypeMeta, std::string& outError);

/** Loads the snapshot under `cacheKey`. Refuses a Jira snapshot an older build saved with no project or an
 *  "owner/repo" one: those builds saved a GitHub pane's catalog under the Jira site's key. A load rewrites the cache
 *  file at most once a day per snapshot, or once for an entry re-indexed with no "last used" time (the LRU touch is
 *  otherwise kept in memory and reaches disk with the next save). `outSavedUnix`, when given, receives when the
 *  catalog was last saved from a live fetch (see FieldCatalogSnapshotSavedUnix), so a caller needs no second parse
 *  of the file. */
bool TryLoadFieldCatalogSnapshot(const std::string& cacheKey, std::vector<TrackerField>& outFields,
                                 std::vector<TrackerComponent>& outComponents,
                                 std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                                 std::int64_t* outSavedUnix = nullptr);

/** TryLoadFieldCatalogSnapshot for a list of candidate keys (most specific first): parses the cache file ONCE and loads
 *  the first candidate that has a usable snapshot. `outLoadedIndex` is the index of the candidate that loaded;
 *  `outError` is the last failure when none did. A caller with a scoped key and an unscoped fallback no longer
 *  re-reads the whole file for the second. */
bool TryLoadFirstFieldCatalogSnapshot(const std::vector<std::string>& cacheKeys, std::vector<TrackerField>& outFields,
                                      std::vector<TrackerComponent>& outComponents,
                                      std::vector<TrackerIssueTypeCreateMeta>& outIssueTypeMeta, std::string& outError,
                                      std::size_t& outLoadedIndex, std::int64_t* outSavedUnix = nullptr);

/** Completes a catalog fetched for `projectKey` whose optional requests failed, from the project's snapshot or else the
 *  unscoped one: fields marked OptionsIncomplete get the saved options (a list that loads in parts, sprints and
 *  components, keeps what did load), missing issue types come from the same project, and `catalog.Warning` says so.
 *  Reads nothing for a complete catalog. Worker threads only (it reads the cache file). */
void FillIncompleteOptionsFromSnapshot(const TrackerConfig& cfg, const std::string& projectKey,
                                       TrackerFieldCatalogResult& catalog);

/** When the catalog under `cacheKey` was last saved from a live fetch (epoch seconds); 0 when unknown (no entry,
 *  or an entry saved before the stamp existed). A read does not move it. */
std::int64_t FieldCatalogSnapshotSavedUnix(const std::string& cacheKey);

/** Sorted by lastUsedUnix descending (most-recent first). Used by the Preferences readout. */
std::vector<CachedProjectEntry> ListCachedProjects();

/** Drops the matching entry (and its blob) from the on-disk cache. Returns true on success
 *  (including "not found" — caller doesn't need to distinguish). Wired to a "Forget" button. */
bool ForgetProject(const std::string& projectKey, const std::string& backend, const std::string& endpoint);

} // namespace FieldCatalogCache
