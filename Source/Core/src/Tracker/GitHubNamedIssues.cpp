// GitHubClient's reads of issues by key, and of a view that names its issues (Tracker/NamedIssueView.h). Such a view is
// never a search: GitHub has no qualifier for an issue's key.

#include "GitHubClient.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GitHubClientHelpers.h"
#include "GitHubIssueHierarchy.h"
#include "GitHubIssueSearch.h"
#include "Tracker/NamedIssueView.h"
#include "TrackerWebAddressPure.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace named_view = smatchet::named_view;

Result<std::vector<CachedTicket>, TrackerError>
GitHubClient::ReadIssuesByKey(const smatchet::github::GitHubRequestAuth& auth, const TrackerConfig& cfg,
                              const std::vector<std::string>& issueKeys, const CancelCallback& shouldCancel,
                              std::vector<std::string>* outMoved) const {
    using KeysResult = Result<std::vector<CachedTicket>, TrackerError>;
    // Several issues (the parents a view does not hold) are read together, a single one by its own address.
    smatchet::github::KeyedIssues issues;
    issues.Unread = issueKeys;
    if (issueKeys.size() > 1) {
        auto together = smatchet::github::FetchIssuesTogether(auth, issueKeys, shouldCancel);
        if (!together) {
            return KeysResult::Err(together.error());
        }
        issues = std::move(together.value());
    }
    std::vector<CachedTicket>& rows = issues.Rows;
    TrackerError skipped = TrackerError::Ok();
    auto single = smatchet::github::FetchIssuesForKeysViaRestApi(auth.BaseUrl, auth.Pat, issues.Unread, shouldCancel,
                                                                 &skipped, outMoved);
    if (!single) {
        // The look-up stopped at one key. The ones after it would look gone, so the rows already read are no answer.
        return KeysResult::Err(single.error());
    }
    smatchet::github::AddParentTitles(auth, single.value(), shouldCancel);
    rows.insert(rows.end(), std::make_move_iterator(single.value().begin()),
                std::make_move_iterator(single.value().end()));
    if (rows.empty() && !skipped.IsOk() && outMoved == nullptr) {
        return KeysResult::Err(std::move(skipped));
    }
    // An offline edit of a board field is compared with this answer when it is sent (#2935). A board that cannot be
    // read must not hide the issue: a save of its assignees reads it first. The rows then have no board field,
    // which keeps the cached values and makes the offline queue wait.
    (void)AddProjectV2Values(auth, cfg, rows, shouldCancel);
    return KeysResult::Ok(std::move(rows));
}

Result<named_view::NamedIssueRead, TrackerError>
GitHubClient::ReadNamedIssues(const TrackerConfig& cfg, const named_view::NamedView& view,
                              const CancelCallback& shouldCancel) const {
    using ReadResult = Result<named_view::NamedIssueRead, TrackerError>;
    if (view.Kind == named_view::NamedViewKind::Malformed) {
        return ReadResult::Err(named_view::CheckNamedView(view, std::string()));
    }
    // As for a write: the token goes to the server this client belongs to, or nowhere.
    const Result<smatchet::github::GitHubRequestAuth, TrackerError> auth = WriteAuth(cfg);
    if (!auth) {
        return ReadResult::Err(auth.error());
    }
    // The place of the address the requests go to, which the settings alone do not always say.
    TrackerError refused = named_view::CheckNamedView(
        view, smatchet::web_address::GitHubPlaceId(auth.value().BaseUrl, cfg.GitHubOwner, cfg.GitHubRepo));
    if (!refused.IsOk()) {
        return ReadResult::Err(std::move(refused));
    }
    named_view::NamedIssueRead read;
    Result<std::vector<CachedTicket>, TrackerError> rows =
        ReadIssuesByKey(auth.value(), cfg, view.Keys, shouldCancel, &read.Unanswered);
    if (!rows) {
        return ReadResult::Err(rows.error());
    }
    read.Rows = std::move(rows.value());
    const bool allAsked = std::all_of(read.Rows.begin(), read.Rows.end(), [&view](const CachedTicket& row) {
        return named_view::HasKey(view.Keys, row.id);
    });
    if (!allAsked) {
        return ReadResult::Err(TrackerErrorParse("GitHub answered with an issue that was not asked for."));
    }
    return ReadResult::Ok(std::move(read));
}
