#pragma once

// PaneRowRule - which cached rows a pane may show for the view it was asked for. Any row for an ordinary view; for a
// view that names its issues (Tracker/NamedIssueView.h) only those issues, and only while the settings point at the
// view's own place. The pane's recorded ids can still be those of the view it showed before, so every read of the
// cache into a pane passes this rule. A value: made on the UI thread, read on any.
//
// A row's id does not say which site it is from, so the caller names the cache key the rows were read under. That key
// leaves out the port and the path of a server's address: of two servers on one host, a saved row of one can be shown
// for the other until it answers, and longer when it gives no answer about that issue; an edit of such a row goes to
// the server in the settings. That holds for every view. Showing no saved rows there would leave a server on a
// port of its own without its issues while offline.

#include "CachedTicketTypes.h"
#include "NamedView.h"

#include <string>
#include <utility>
#include <vector>

struct TrackerConfig;

namespace smatchet {
namespace sync {

class PaneRowRule {
  public:
    /// The rule of an ordinary view: every row.
    PaneRowRule() = default;
    /// The rule for the view `cfg.JqlQuery` with the settings in `cfg`.
    explicit PaneRowRule(const TrackerConfig& cfg);

    /// True when the view names its issues, or did before its query was damaged.
    bool Restricts() const { return view_.Kind != named_view::NamedViewKind::NotNamed; }
    /// Whether the pane may show the row with this id, saved under `cacheKey`. While a sync waits for the one of the
    /// site before to end, the pane still has that site's key and rows.
    bool Admits(const std::string& id, const std::string& cacheKey) const;
    /// The issues to read from the cache under `cacheKey`, in the order of the query; empty for an ordinary view.
    std::vector<std::string> IdsToRead(const std::string& cacheKey) const;
    /// Takes the rows that do not pass out of `rows`, all of `cacheKey`. Returns whether there were any.
    bool Filter(std::vector<CachedTicket>& rows, const std::string& cacheKey) const;

    /// Same tracker, query, place and cache key. Two spellings of one server can have one place and two keys.
    bool SameView(const PaneRowRule& other) const;
    /// The named issues the tracker answered it does not have: the pane shows their saved rows no more.
    void SetAbsent(std::vector<std::string> ids) { absent_ = std::move(ids); }

  private:
    std::string tracker_;
    std::string query_;
    std::string place_;    ///< the place the settings point at
    std::string cacheKey_; ///< the key that place's rows are saved under
    named_view::NamedView view_;
    std::vector<std::string> absent_;
    bool readable_ = true; ///< false: no row passes
};

/// The place (web_address) the settings in `cfg` point at; empty for a tracker without named views or when a setting is
/// missing.
std::string ConfiguredPlace(const TrackerConfig& cfg);

} // namespace sync
} // namespace smatchet
