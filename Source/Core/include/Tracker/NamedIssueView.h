#pragma once

// A named view: a saved view whose query is a fixed list of issues at one place, as a `Links: …` view is on GitHub,
// Linear and Plane. The clients read such issues by key instead of searching for them.
//
// The GitHub form is `key in ("acme/app#7","acme/app#12") AND place = "github.com/acme/app"`, and Linear's is the same
// with `"ENG-7"` and "linear.app/acme/eng". The Plane form is a JSON object with the list "key", the text "place" and
// the project of the first key as "project_id".
//
// The place says which server, repository, workspace or team the keys belong to. A client serves the view only while it
// is set up for that place (web_address::GitHubPlaceId and its siblings), since a key alone could name another issue
// after a change of the settings. Pure: no I/O, no configuration type.

#include "CachedTicketTypes.h"
#include "ITrackerIssueReader.h"
#include "NamedView.h"
#include "SmatchetResult.h"
#include "TrackerError.h"

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace named_view {

/// The most issues one view may name. Plane looks up at most 20 keys one by one, and each GitHub pull request costs a
/// request at every refresh.
constexpr std::size_t kMaxNamedKeys = 20;

/// What `query` is for the tracker `trackerType` (any case). Jira has no named views: always NotNamed.
/// On GitHub and Linear a `place` counts where a condition can start (JqlHasConditionOn), so a search for the text
/// "place = x" and a label `place` stay ordinary queries. On Plane it is a member of the object, or the word in a
/// text that is no JSON.
NamedView ReadNamedView(const std::string& trackerType, const std::string& query);

/// True for a query that has a place but not the form BuildNamedQuery writes: an edit damaged it, and it is refused.
bool IsDamagedNamedView(const std::string& trackerType, const std::string& query);

/// The query of a named view. ReadNamedView reads it back as Named when the keys are in the form of a row's id, inside
/// `place`, all different and at most kMaxNamedKeys. Empty for a tracker without named views or without keys.
std::string BuildNamedQuery(const std::string& trackerType, const std::vector<std::string>& keys,
                            const std::string& place);

/// The place of `key` in `keys` without regard to case; keys.size() when it is not there.
std::size_t IndexOfKey(const std::vector<std::string>& keys, const std::string& key);

/// True when `key` is one of `keys`, without regard to case.
bool HasKey(const std::vector<std::string>& keys, const std::string& key);

/// The error of a named view that must not be read: `view` is Malformed, or names another place than `currentPlace`.
/// Ok otherwise, also for an ordinary query. Nothing was sent.
TrackerError CheckNamedView(const NamedView& view, const std::string& currentPlace);

/// What a client read for a named view. A key that is in neither list is an issue the tracker does not have, or does
/// not show to this account.
struct NamedIssueRead {
    std::vector<CachedTicket> Rows;
    std::vector<std::string> Unanswered; ///< keys the tracker gave no answer for, such as a moved issue
};

/// Emits the rows in the order of `keys` and fills the summary. FullSyncCompleted stays false: a list of keys says
/// nothing about any other row.
void PublishNamedIssues(const std::vector<std::string>& keys, Result<NamedIssueRead, TrackerError> read,
                        const ITrackerIssueReader::BatchCallback& onBatch, TrackerIssueFetchSummary& summary);

/// The answer to "which issues of the view changed": all rows that were read, which that question allows. An error when
/// nothing but unanswered keys came back.
Result<std::vector<CachedTicket>, TrackerError> RowsForMonitor(Result<NamedIssueRead, TrackerError> read);

/// The answer to "which issues are in the view": the list is fixed, so nothing can leave it and nothing is sent.
TrackerError FixedListError();

} // namespace named_view
} // namespace smatchet
