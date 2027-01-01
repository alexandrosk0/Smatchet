#pragma once

// CacheBackendKeyPure — the key that namespaces the local cache (tickets, saved lookups and the offline
// write queues) by tracker site and account (Quality Pillar 6, #2268). Pure: no I/O, no Logger.h.
//
// Key shape: `<Kind>@<site>`, readable in logs and never carrying a secret or an email address:
//   Jira    Jira@<host>#<acct>              acct = first 12 hex of SHA-256 of the lower-cased account email
//   Plane   Plane@<host>/<workspace>
//   GitHub  GitHub@<host>/<owner>/<repo>
//   Linear  Linear@<host>/<team>#<ws>.<user>  first 12 hex of the digests of the two ids (LinearAccount.h)
//           Linear@<host>/<team>#k<key>       an API key whose account is not known yet; key = 12 hex of its digest
//           Linear@<host>/<team>              the API key the settings of an older version held, until it is known
// Two Linear workspaces can have the same team key and issue keys, so only a key that names the workspace proves
// where a row is from (#3421). The user is in it because each user keeps their own saved rows (ADR 0028). Without a
// team the "/<team>" is left out.
// A tracker whose identity is not configured keeps the bare kind ("Jira", "Plane", ...), which is also
// the legacy key shape, so an unconfigured tracker and the fixture backends are unaffected.

#include "ConfigManager.h"

#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace cache_keys {

/// The cache key for the tracker `cfg` currently points at (its TrackerType and live site fields).
std::string TrackerCacheBackendKey(const TrackerConfig& cfg);

/// The key of the Jira site `domain` (any spelling; an empty or unparsable domain gives the bare "Jira") as
/// `cfg` uses it: "Jira@<host>#<acct>", whatever tracker is active. The account is the live email, else that
/// site's instance email, else the first instance's (the same rule TrackerCacheBackendKey applies to the active
/// site). For data that belongs to a Jira site even while another tracker is showing, such as a downloaded
/// attachment: it is keyed by site and account, so another account on the same site never reuses the file.
std::string JiraSiteCacheKey(const TrackerConfig& cfg, const std::string& domain);

/// The host of the Linear API `cfg` names; the public one when it names none.
std::string LinearApiHost(const TrackerConfig& cfg);

/// The Linear key of `cfg` without its account: "Linear@<host>/<team>", or "Linear" without a team. Rows of older
/// versions are under it, and nothing says which workspace they are from or who read them.
std::string UnprovenLinearCacheKey(const TrackerConfig& cfg);
/// The key for rows of a cache file that names no site: `resolvedKey`, but for Linear the unproven one, since nothing
/// tells which workspace they were read from.
std::string CacheKeyForUnstampedRows(const TrackerConfig& cfg, const std::string& resolvedKey);

/// The Linear key of an API key whose workspace was not known when its rows were written: only that API key wrote
/// under it. `keyHash` is linear_account::KeyHashOf(API key).
std::string UnidentifiedLinearCacheKey(const TrackerConfig& cfg, const std::string& keyHash);

/// The start of the web address of every issue of the workspace whose Linear key `cfg` holds; "" while it is not known.
std::string LinearIssueUrlPrefix(const TrackerConfig& cfg);

/// True when `key` is any Linear key of the host and team `cfg` names, whatever its account part says.
bool IsSameLinearTeam(const TrackerConfig& cfg, const std::string& key);

/// True when `newKey` is what `cfg` names now and `oldKey` is the same Linear team of the same user before their
/// account was known, so that a move from one to the other is no change of site: the undo history, the field list, the
/// rows on screen and the edits not sent yet stay valid. An `oldKey` that names no API key is an older version's: it is
/// this user's only when that version's settings held a key of theirs and no key of anybody else, or of an unknown
/// account, is known for this host.
bool IsSameLinearSiteIdentified(const TrackerConfig& cfg, const std::string& oldKey, const std::string& newKey);

/// Whose Linear rows may be shown. Shows none until it is filled in.
struct ShownLinearRows {
    std::vector<std::string> Owners; ///< account parts of the keys of the current user
    bool OlderVersions = false;      ///< the rows of an older version, which name no account
    /// In a list of every site only the older rows whose web address starts with this, when the user is known.
    std::string OlderUrlPrefix;
    bool UserIsKnown = false;

    bool operator==(const ShownLinearRows& other) const {
        return Owners == other.Owners && OlderVersions == other.OlderVersions &&
               OlderUrlPrefix == other.OlderUrlPrefix && UserIsKnown == other.UserIsKnown;
    }
};
ShownLinearRows LinearRowsToShow(const TrackerConfig& cfg);
/// Whether a pane under the cache key `key` may show its rows; always true for the other trackers.
bool ShowsRowsOf(const ShownLinearRows& shown, const std::string& key);
/// The same for one row of a list that holds the rows of every site. `browseUrl` is the row's web address.
bool ListsRowOf(const ShownLinearRows& shown, const std::string& key, const std::string& browseUrl);
/// True when `now` is for an API key that is not known to be of the user `before` was for.
bool IsAnotherLinearUser(const ShownLinearRows& before, const ShownLinearRows& now);

/// The one-time move from the legacy kind keys ("Jira", "Jira:<host>", "Plane", "GitHub", "Linear") to the
/// site keys `cfg` gives them, as (legacy key, site key) pairs. Covers every configured tracker, not only the
/// active one. A legacy key whose tracker has no configured identity maps to itself and is left out.
std::vector<std::pair<std::string, std::string>> LegacyCacheKeyRekeys(const TrackerConfig& cfg);

/// The cache key a pane running tracker `paneKey` ("Jira", "Plane", ...) reads and writes under, resolved against
/// `cfg`: the kind is given the site and account `cfg` names for it. A key that already names a site (it holds '@' or
/// ':') and an empty key are returned as they are.
std::string ResolvePaneCacheKey(const TrackerConfig& cfg, const std::string& paneKey);

/// True when `cfg` still names the site `key` was built for, so an answer fetched with `cfg` may be saved under `key`.
/// The site fields are what counts, not which tracker is active. A key without a site (a bare kind, or empty) names
/// none to disagree with, except the bare "Linear" once the workspace of the API key is known.
bool ConfigNamesCacheKeySite(const TrackerConfig& cfg, const std::string& key);

/// Whether a read with `cfg` answers for the site `key` names. A Jira client reads the site it was built for whatever
/// `cfg` says; the other clients read the site `cfg` names, which may have changed since the key was latched.
bool ReadAnswersForCacheKey(const TrackerConfig& cfg, const std::string& key);

/// Whose a queued write is: "a1:<workspace>:<user>" (hashes) for a known Linear account, else the hash of the API key,
/// "none" without an API key. Never the key or an id. Stored with the write, because issue ENG-1 can exist in two
/// workspaces. Empty for every other tracker. Take it from the config the write was submitted with.
std::string QueuedAccountMark(const TrackerConfig& cfg, const std::string& key);

/// Why a queued write has to wait.
enum class QueuedHold {
    None, ///< it may be sent
    OtherSite,
    NoApiKey,
    NotIdentifiedYet, ///< Linear was not asked yet whose API key the settings hold
    OtherWorkspace,
    UnknownAccount, ///< nothing proves whose it is; only the user can say
    OtherUser,
};

/// Whether a write queued under `key` with the mark `storedMark` may be sent with `cfg`. The Plane, GitHub and Linear
/// clients send to whatever site the settings name at that moment, so a write waits while `cfg` names another one than
/// `key` does; a Jira client keeps to its own site. A GitHub issue key and create name their repo, so only the host
/// counts there, and for a Projects v2 field (`fieldId`, field edits only) the owner of the project as well. A Linear
/// write also needs the same workspace and user.
QueuedHold ClassifyQueuedWrite(const TrackerConfig& cfg, const std::string& key, const std::string& storedMark,
                               const std::string& fieldId = std::string());

/// ClassifyQueuedWrite for the user to read; empty when it may be sent.
std::string QueuedWriteHoldReason(const TrackerConfig& cfg, const std::string& key, const std::string& storedMark,
                                  const std::string& fieldId = std::string());

/// Whether a write made under `key` with `mark` must be queued instead of sent now, because `cfg` names another account
/// by the time it is its turn.
bool HoldsLiveWrite(const TrackerConfig& cfg, const std::string& key, const std::string& mark);

/// Whether two marks name one account, as far as the accounts in `cfg` tell.
bool SameQueuedAccount(const TrackerConfig& cfg, const std::string& markA, const std::string& markB);

/// The site half of QueuedWriteHoldReason; the workspace and user of a Linear write are the other half. A replay loop
/// asks for the whole of it.
std::string QueuedSiteHoldReason(const TrackerConfig& cfg, const std::string& key,
                                 const std::string& fieldId = std::string());

/// True when `key` names a GitHub server and `cfg` names another one. The repository may differ: an issue key holds its
/// own. For a write made now, which GitHubClient would send to the server of `cfg`. Also true when the address in `cfg`
/// is not plain (it holds a login, for example), so nothing is sent until it is corrected.
bool ConfigNamesOtherGitHubServer(const TrackerConfig& cfg, const std::string& key);

/// Every cache key the configuration can still reach: the active tracker's key, the site key of every configured
/// tracker (all Jira sites, Plane, GitHub, Linear) together with its legacy kind key, and the key each of `paneKeys`
/// (the tracker kinds of the saved panes) resolves to. Deliberately over-inclusive and free of duplicates and empty
/// keys, in first-seen order: a key in this set is never aged out of the cache.
std::vector<std::string> ConfiguredCacheBackendKeys(const TrackerConfig& cfg, const std::vector<std::string>& paneKeys);

/// The tracker kind a cache key belongs to ("Jira" for "Jira@acme.atlassian.net#...", "Jira:host" or "Jira").
std::string CacheBackendKeyKind(const std::string& key);

/// True when input started under `startedKey` belongs to the tracker keyed `nowKey`: the same site, or the first one
/// set up since. An empty `startedKey` (no tracker) takes any site; a bare kind (a tracker without a configured site)
/// takes the first site of that kind.
bool StartedKeyCoversKey(const std::string& startedKey, const std::string& nowKey);
/// The same, and also true when `nowKey` only says who the Linear user of `startedKey` is (IsSameLinearSiteIdentified).
bool StartedKeyCoversKey(const TrackerConfig& cfg, const std::string& startedKey, const std::string& nowKey);

/// A label for showing a cache key to the user: "Jira · acme.atlassian.net", "Plane · host/workspace". The
/// account hash is never shown. A bare kind returns the kind.
std::string DescribeCacheBackendKey(const std::string& key);

/// True when `link` (a pasted URL) points at another host than the site `key` names, or at another Plane workspace, so
/// an issue key read from it is not an issue of that site; so is a link without a plain host. A key without a site (a
/// bare kind, or empty) names none to disagree with.
bool LinkIsOnAnotherSite(const std::string& link, const std::string& key);

/// True when a queued row keyed `rowKey` matches none of the live contexts' keys: replay holds it, so it is
/// never sent to another site. An empty key matches nothing (replay never sends such a row either).
bool IsHeldCacheKey(const std::string& rowKey, const std::vector<std::string>& liveKeys);

/// The Jira domain `cfg` is live on: `Domain`, else `ActiveJiraDomain`, else the first configured site's. Empty when
/// no Jira site is configured.
std::string LiveJiraDomain(const TrackerConfig& cfg);

/// The key of the active Jira site `cfg` names (`LiveJiraDomain`), whatever tracker is active: the site a sync started
/// now would use. A Jira client built for another site keeps sending its writes there (`JiraClient::SiteConfig`).
std::string ActiveJiraSiteCacheKey(const TrackerConfig& cfg);

/// True when a pane keyed `paneKey` is a Jira pane on another site (or account) than `activeJiraKey`
/// (ActiveJiraSiteCacheKey). Its rows came from that other site while its writes would reach the active one, so it
/// must sync again before it is used (#2446). A non-Jira key and an empty key are never off the active site.
bool IsOffActiveJiraSite(const std::string& paneKey, const std::string& activeJiraKey);

/// The same for a Jira or a Linear pane: it is on another site, account or workspace than `cfg` names for its tracker.
bool IsOffActiveSite(const TrackerConfig& cfg, const std::string& paneKey);

/// True when the tracker `key` belongs to has no token only because its stored one was saved for another site
/// (`TrackerConfig::ApiTokenWithheld`). Queued writes wait then: sending them would only collect refusals.
bool WaitsForWithheldToken(const TrackerConfig& cfg, const std::string& key);

} // namespace cache_keys
} // namespace smatchet
