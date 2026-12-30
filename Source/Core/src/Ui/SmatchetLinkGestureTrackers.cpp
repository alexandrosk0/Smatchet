#include "Ui/SmatchetLinkGestureTrackers.h"

#include "Logger.h"
#include "SmatchetLocalization.h"
#include "Sync/TrackerLinkPlaces.h"
#include "Tracker/TrackerLinkGesturePure.h"

#include <algorithm>
#include <numeric>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace linkgesture {

namespace {

namespace jl = smatchet::jira_links;
namespace tl = smatchet::tracker_links;

/// The Jira links alone lead to a site that is set up, without a question to the user.
bool JiraOpens(const jl::ParsedLinks& parsed, const jl::SiteTable& sites) {
    const jl::SiteAction action = jl::PlanGesture(parsed, sites).Action;
    return action == jl::SiteAction::OpenOnActive || action == jl::SiteAction::SwitchToKnown;
}

const char* TrackerOf(tl::Choice choice) {
    switch (choice) {
    case tl::Choice::GitHub:
        return tl::TrackerName(tl::Tracker::GitHub);
    case tl::Choice::Linear:
        return tl::TrackerName(tl::Tracker::Linear);
    case tl::Choice::Plane:
        return tl::TrackerName(tl::Tracker::Plane);
    case tl::Choice::None:
    case tl::Choice::Jira:
        break;
    }
    return nullptr;
}

void AddLine(std::string& text, const char* line) {
    if (!text.empty()) {
        text += '\n';
    }
    text += line;
}

const char* GapText(tl::PlaceGap gap, int count) {
    switch (gap) {
    case tl::PlaceGap::Repository:
        return SmatchetLocalization::Format("link_gesture.toast.gap_repository",
                                            "%d GitHub link(s) were not opened: set the owner and the repository in "
                                            "Preferences > Tracker.",
                                            count);
    case tl::PlaceGap::LinearWorkspace:
        return SmatchetLocalization::Format("link_gesture.toast.gap_workspace",
                                            "%d Linear link(s) were not opened: Smatchet does not know yet which "
                                            "workspace the API key belongs to. Refresh a Linear view while online, "
                                            "then try again.",
                                            count);
    case tl::PlaceGap::LinearTeamKey:
        return SmatchetLocalization::Format("link_gesture.toast.gap_team",
                                            "%d Linear link(s) were not opened: set the team key in Preferences > "
                                            "Tracker.",
                                            count);
    case tl::PlaceGap::None:
        break;
    }
    return "";
}

} // namespace

bool ReadGestureText(Session& s, const TrackerConfig& cfg, const std::string& focusedTracker, const std::string& text,
                     bool truncated) {
    const jl::SiteTable sites = BuildSiteTable(cfg);
    const std::vector<tl::Place> places = sync::BuildPlaces(cfg, sites);
    const std::vector<tl::TrackerLink> links = tl::ReadTrackerLinks(text.data(), text.size(), truncated, places);
    if (links.empty()) {
        s.parsed = jl::ParseLinkText(text.data(), text.size(), truncated);
        return false;
    }
    const std::string rest = tl::WithoutTrackerLinks(text.data(), text.size(), links);
    s.parsed = jl::ParseLinkText(rest.data(), rest.size(), truncated);
    s.claimedLinks = links.size();
    const bool jiraOpens = JiraOpens(s.parsed, sites);
    const std::size_t before = std::min(tl::FirstInPlaceOffset(links), rest.size());
    const bool jiraIsFirst = jiraOpens && JiraOpens(jl::ParseLinkText(rest.data(), before, false), sites);
    s.trackers = tl::PlanTrackerLinks(links, places, tl::ChooseTracker(links, focusedTracker, jiraOpens, jiraIsFirst));
    const char* const tracker = TrackerOf(s.trackers.Opens);
    LOG_INFO("link gesture: %zu link(s) of other trackers, opens %s with %zu key(s); outside %zu, no setting %zu, "
             "unreadable %zu",
             links.size(), tracker == nullptr ? "none of them" : tracker, s.trackers.Keys.size(), s.trackers.Outside,
             std::accumulate(s.trackers.Gaps.begin(), s.trackers.Gaps.end(), std::size_t(0),
                             [](std::size_t sum, const tl::GapCount& gap) { return sum + gap.Links; }),
             s.trackers.Unreadable);
    if (tracker == nullptr) {
        return false;
    }
    s.opened.BackendKey = tracker;
    s.opened.Query = s.trackers.Query;
    s.opened.Label = s.trackers.PlaceId;
    s.opened.PlaceId = s.trackers.PlaceId;
    s.opened.ApiAddress = s.trackers.ApiAddress;
    s.opened.Keys = s.trackers.Keys;
    return true;
}

bool PlaceStillSet(const OpenedView& view, const TrackerConfig& cfg) {
    const std::vector<tl::Place> places = sync::BuildPlaces(cfg, BuildSiteTable(cfg));
    return std::any_of(places.begin(), places.end(), [&view](const tl::Place& place) {
        return view.BackendKey == tl::TrackerName(place.Kind) && !place.Id.empty() && place.Id == view.PlaceId &&
               place.ApiAddress == view.ApiAddress;
    });
}

const char* GestureToastTitle(const std::string& backendKey) {
    return backendKey == "Jira" ? SmatchetLocalization::T("link_gesture.toast.title", "Jira links")
                                : SmatchetLocalization::T("link_gesture.toast.title_any", "Issue links");
}

const char* PlaceChangedText() {
    return SmatchetLocalization::T("link_gesture.toast.place_changed",
                                   "The tracker settings changed in the meantime, so the links were not opened. Try "
                                   "again.");
}

std::string LeftOutTrackerLines(const Session& s) {
    const tl::TrackerPlan& p = s.trackers;
    std::string text;
    // The Jira links count here only when another tracker opens; the Jira stages report them otherwise.
    const std::size_t others = p.OtherTrackers + (TrackerOf(p.Opens) == nullptr ? 0 : s.parsed.Links.size());
    if (others > 0) {
        AddLine(text, SmatchetLocalization::Format("link_gesture.toast.other_trackers",
                                                   "%d link(s) of another tracker were not opened. To open them, click "
                                                   "a pane of that tracker and paste again.",
                                                   static_cast<int>(others)));
    }
    if (p.Outside > 0) {
        AddLine(text, SmatchetLocalization::Format("link_gesture.toast.outside",
                                                   "%d link(s) were not opened: they are for another server, "
                                                   "repository, workspace or team than the one in Preferences > "
                                                   "Tracker.",
                                                   static_cast<int>(p.Outside)));
    }
    for (const tl::GapCount& gap : p.Gaps) {
        AddLine(text, GapText(gap.Gap, static_cast<int>(gap.Links)));
    }
    if (p.Unreadable > 0) {
        AddLine(text, SmatchetLocalization::Format("link_gesture.toast.unreadable",
                                                   "%d link(s) could not be read as an issue link.",
                                                   static_cast<int>(p.Unreadable)));
    }
    return text;
}

std::size_t OtherWebLinks(const Session& s) { return s.parsed.NotJira - std::min(s.parsed.NotJira, s.claimedLinks); }

ToastText OpenedTrackerText(const Session& s) {
    ToastText out;
    out.Text = SmatchetLocalization::Format("link_gesture.toast.opened", "Opened %d issue link(s) on %s.",
                                            static_cast<int>(s.opened.Keys.size()), s.opened.Label.c_str());
    if (s.viewReused) {
        AddLine(out.Text,
                SmatchetLocalization::T("link_gesture.toast.reused", "Reused the saved view for these links."));
    }
    const std::size_t complete = out.Text.size();
    if (s.trackers.KeysOverCap > 0) {
        AddLine(out.Text, SmatchetLocalization::Format("link_gesture.toast.over_cap",
                                                       "%d more issue key(s) did not fit in one view.",
                                                       static_cast<int>(s.trackers.KeysOverCap)));
    }
    const std::string leftOut = LeftOutTrackerLines(s);
    if (!leftOut.empty()) {
        AddLine(out.Text, leftOut.c_str());
    }
    const std::size_t webLinks = OtherWebLinks(s);
    if (webLinks > 0) {
        AddLine(out.Text,
                SmatchetLocalization::Format("link_gesture.toast.not_issue", "%d link(s) were not links of an issue.",
                                             static_cast<int>(webLinks)));
    }
    if (s.parsed.TextTruncated) {
        AddLine(out.Text,
                SmatchetLocalization::T("link_gesture.toast.truncated", "Only the first 64 KiB of the text was read."));
    }
    if (s.parsed.UrlCapHit) {
        AddLine(out.Text, SmatchetLocalization::T("link_gesture.toast.url_cap", "Only the first 200 links were read."));
    }
    out.LeftOut = out.Text.size() > complete;
    return out;
}

std::string FirstAnswerText(const FirstFetchWatch& w, FirstFetch answer, const sync::SyncSessionStats& stats) {
    if (answer == FirstFetch::AuthRejected) {
        return SmatchetLocalization::Format("link_gesture.toast.account_rejected",
                                            "%s did not accept the saved account, so the issues could not be read. "
                                            "Check it in Preferences > Tracker.",
                                            w.BackendKey.c_str());
    }
    // The count of the answer, not of the pane: a saved row can still show for an issue the tracker did not return.
    // Completed: there was an answer for each issue, and at least one came. Only then is another known to be missing.
    if (answer != FirstFetch::Answered || !stats.Completed || stats.BodiesFetched >= w.Keys.size()) {
        return std::string();
    }
    const int came = static_cast<int>(stats.BodiesFetched);
    LOG_INFO("link gesture: first answer held %d of %zu key(s)", came, w.Keys.size());
    return SmatchetLocalization::Format("link_gesture.toast.found_named",
                                        "%s returned %d of the %d issues asked for. The others do not exist there, or "
                                        "this account may not see them.",
                                        w.BackendKey.c_str(), came, static_cast<int>(w.Keys.size()));
}

} // namespace linkgesture
} // namespace smatchet
