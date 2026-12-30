#ifndef SMATCHET_TESTS_NAMED_VIEW_FAKE_CLIENT_H
#define SMATCHET_TESTS_NAMED_VIEW_FAKE_CLIENT_H

// NamedViewFakeClient — the FakeTrackerClient that stands for GitHub, Linear and Plane in an app that boots on a Jira
// fixture (ScriptedTrackerBackendFactory). It answers a view that names its issues (Tracker/NamedIssueView.h) as the
// real clients do: one row per key, nothing for an issue it does not have, a refusal for another place. Every other
// call is the plain fake's.

#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "RequestedDomainLog.h"

#include "ConfigManager.h"
#include "Sync/PaneRowRule.h"
#include "Tracker/NamedIssueView.h"

#include <string>
#include <utility>

namespace smatchet_tests {

/// An issue with this number does not exist on the fake tracker.
constexpr const char* kNamedViewMissingNumber = "404";
/// The fake tracker refuses this token.
constexpr const char* kNamedViewRefusedToken = "refused-ui-test-token";

class NamedViewFakeClient : public FakeTrackerClient {
  public:
    explicit NamedViewFakeClient(std::string trackerType) : FakeTrackerClient(std::move(trackerType)) {}

    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* configOverride,
                                                 const ViewsStore* viewsOverride) override {
        namespace nv = smatchet::named_view;
        const nv::NamedView view =
            configOverride == nullptr ? nv::NamedView() : nv::ReadNamedView(GetTrackerType(), configOverride->JqlQuery);
        if (view.Kind == nv::NamedViewKind::NotNamed) {
            return FakeTrackerClient::FetchIssuesStreamed(onBatch, shouldCancel, configOverride, viewsOverride);
        }
        TrackerIssueFetchSummary summary;
        nv::PublishNamedIssues(view.Keys, Read(*configOverride, view), onBatch, summary);
        return summary;
    }

    Result<std::vector<std::string>, TrackerError> FetchIssueKeysForView(const TrackerConfig& cfg,
                                                                         const ViewsStore& views) override {
        namespace nv = smatchet::named_view;
        return nv::ReadNamedView(GetTrackerType(), cfg.JqlQuery).Kind == nv::NamedViewKind::NotNamed
                   ? FakeTrackerClient::FetchIssueKeysForView(cfg, views)
                   : Result<std::vector<std::string>, TrackerError>::Err(nv::FixedListError());
    }

    /// The settings hold the Jira site too, which this tracker is never asked for.
    std::string AskedServer(const TrackerConfig&) const override { return GetTrackerType(); }

  private:
    using ReadResult = Result<smatchet::named_view::NamedIssueRead, TrackerError>;

    ReadResult Read(const TrackerConfig& cfg, const smatchet::named_view::NamedView& view) const {
        const TrackerError refused = smatchet::named_view::CheckNamedView(view, smatchet::sync::ConfiguredPlace(cfg));
        if (!refused.IsOk()) {
            return ReadResult::Err(refused);
        }
        RequestedDomainLog::Record(smatchet::sync::ConfiguredPlace(cfg)); // where a real client would send the read
        if (GlobalFakeNetwork().IsDown()) {
            GlobalFakeNetwork().NoteCallWhileDown();
            return ReadResult::Err(GlobalFakeNetwork().MakeError());
        }
        if (cfg.GitHubPat == kNamedViewRefusedToken) {
            return ReadResult::Err(TrackerErrorAuth("fake tracker: bad credentials"));
        }
        smatchet::named_view::NamedIssueRead read;
        for (const std::string& key : view.Keys) {
            const std::string number = key.substr(key.find_last_of("#-") + 1);
            if (number == kNamedViewMissingNumber) {
                continue;
            }
            CachedTicket row;
            row.id = key;
            row.fieldValues["summary"] = "Issue " + key;
            row.fieldValues["status"] = "Open";
            if (GetTrackerType() == "Linear") {
                // "linear.app/<workspace>/<team>": a Linear row has its web address, which proves its workspace.
                row.fieldValues["url"] =
                    "https://" + view.Place.substr(0, view.Place.find_last_of('/')) + "/issue/" + key;
            }
            read.Rows.push_back(std::move(row));
        }
        return ReadResult::Ok(std::move(read));
    }
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_NAMED_VIEW_FAKE_CLIENT_H
