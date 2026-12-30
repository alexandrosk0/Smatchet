// PlaneClient's read of a view that names its issues (Tracker/NamedIssueView.h). Plane's list has no filter for a key,
// so such a view is read by key and never as a list.

#include "PlaneClient.h"
#include "PlaneClient_Internal.h"

#include "ConfigManager.h"
#include "Logger.h"
#include "PlaneIssueMappingPure.h"
#include "Tracker/NamedIssueView.h"
#include "TrackerWebAddressPure.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace named_view = smatchet::named_view;

Result<named_view::NamedIssueRead, TrackerError> PlaneClient::ReadNamedIssues(const TrackerConfig& cfg,
                                                                              const named_view::NamedView& view,
                                                                              const CancelCallback& shouldCancel) {
    using ReadResult = Result<named_view::NamedIssueRead, TrackerError>;
    TrackerError refused = CheckSite(cfg);
    if (refused.IsOk()) {
        refused =
            named_view::CheckNamedView(view, smatchet::web_address::PlanePlaceId(cfg.PlaneUrl, cfg.PlaneWorkspaceSlug));
    }
    if (refused.IsOk() && cfg.PlaneApiKey.empty()) {
        refused = TrackerErrorInvalidRequest("Plane API key is missing. Set it in Preferences → Tracker.");
    }
    if (!refused.IsOk()) {
        return ReadResult::Err(std::move(refused));
    }
    named_view::NamedIssueRead read;
    Result<std::vector<CachedTicket>, TrackerError> rows =
        ReadIssuesByKey(cfg, view.Keys, shouldCancel, &read.Unanswered);
    if (!rows) {
        return ReadResult::Err(rows.error());
    }
    read.Rows = std::move(rows.value());
    return ReadResult::Ok(std::move(read));
}

void PlaneClient::AdoptProjectOfNamedView(const TrackerConfig& cfg, const std::vector<std::string>& keys,
                                          const std::vector<CachedTicket>& rows, const CancelCallback& shouldCancel) {
    const auto answered = std::find_if(keys.begin(), keys.end(), [&rows](const std::string& key) {
        return std::any_of(rows.begin(), rows.end(), [&key](const CachedTicket& row) { return row.id == key; });
    });
    if (answered == keys.end()) {
        return;
    }
    const std::string identifier = smatchet::plane::PlaneProjectIdentifierOfKey(*answered);
    const Result<ProjectRef, TrackerError> project = ResolveProject(cfg, identifier, shouldCancel);
    if (shouldCancel && shouldCancel()) {
        return; // another view may be shown by now
    }
    if (!project) {
        // The issues were read, so the view is shown. The search for people then asks for a project by the query.
        LOG_WARN("PlaneClient: the project '%s' of a view of named issues was not found (error kind %d).",
                 identifier.c_str(), static_cast<int>(project.error().Kind));
        return;
    }
    // The ids of the issues stay: the read has just stored them, each with its own project.
    std::lock_guard<std::recursive_mutex> lock(planeCacheMutex_);
    planeProjectId_ = project.value().Id;
    planeProjectIdentifier_ = project.value().Identifier;
}
