// LinearClient's read of a view that names its issues (Tracker/NamedIssueView.h): by key, never as a list of the team.

#include "LinearClient.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "LinearIssueSearch.h"
#include "Tracker/NamedIssueView.h"
#include "TrackerWebAddressPure.h"

#include <string>
#include <utility>
#include <vector>

namespace named_view = smatchet::named_view;

Result<named_view::NamedIssueRead, TrackerError>
LinearClient::ReadNamedIssues(const smatchet::linear::LinearRequestAuth& auth, const TrackerConfig& cfg,
                              const named_view::NamedView& view, const CancelCallback& shouldCancel) {
    using ReadResult = Result<named_view::NamedIssueRead, TrackerError>;
    // An issue key names no workspace. The one of the API key is known once Linear has named it, and stays the same
    // for that key, so the rows need no check of their own.
    const std::string workspace = smatchet::cache_keys::LinearIssueUrlPrefix(cfg);
    TrackerError refused =
        named_view::CheckNamedView(view, smatchet::web_address::LinearPlaceId(workspace, cfg.LinearTeamKey));
    if (workspace.empty() && view.Kind == named_view::NamedViewKind::Named) {
        refused = TrackerErrorTransportNotSent(
            "Linear has not said yet which workspace the API key belongs to. Nothing was sent.");
    }
    if (!refused.IsOk()) {
        return ReadResult::Err(std::move(refused));
    }
    Result<std::vector<CachedTicket>, TrackerError> rows =
        smatchet::linear::FetchIssuesForKeysViaGraphQl(auth, view.Keys, shouldCancel);
    if (!rows) {
        return ReadResult::Err(rows.error());
    }
    named_view::NamedIssueRead read;
    read.Rows = std::move(rows.value());
    return ReadResult::Ok(std::move(read));
}
