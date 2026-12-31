// libFuzzer driver for the reader of GitHub, Linear and Plane links (Tracker/TrackerLinkGesturePure.h). The input is
// text a user dropped or pasted, written by whoever sent it. Beyond "no crash, no hang" it checks what must hold for
// every input: a link opens nothing but issues of a place that is set up, the query of a plan is one the clients read
// back as exactly those issues, and the Jira reader sees none of the links that were taken. A broken rule traps.
#include "Tracker/JiraLinkGesturePure.h"
#include "Tracker/NamedIssueView.h"
#include "Tracker/TrackerLinkGesturePure.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace smatchet::tracker_links;
namespace named_view = smatchet::named_view;

void Require(bool ok) {
    if (!ok) {
        __builtin_trap();
    }
}

Place MakePlace(Tracker kind, const std::string& authority, const std::string& path, PlaceGap gap, bool jiraToo) {
    Place place;
    place.Kind = kind;
    place.Authority = authority;
    place.Id = gap == PlaceGap::None && !authority.empty() ? authority + path : std::string();
    place.ApiAddress = "https://api.example";
    place.KeyPrefix = kind == Tracker::GitHub ? "Acme/App#" : "";
    place.Gap = gap;
    place.HostIsAlsoJira = jiraToo;
    return place;
}

/// One of a few setups, picked by the first input byte.
std::vector<Place> PlacesFor(std::uint8_t pick) {
    std::vector<Place> places;
    if ((pick & 1) != 0) {
        places.push_back(MakePlace(Tracker::GitHub, (pick & 2) != 0 ? "github.com" : "corp.example:8443", "/acme/app",
                                   (pick & 4) != 0 ? PlaceGap::Repository : PlaceGap::None, false));
    }
    if ((pick & 8) != 0) {
        places.push_back(MakePlace(Tracker::Linear, "linear.app", "/acme/eng",
                                   (pick & 4) != 0 ? PlaceGap::LinearTeamKey : PlaceGap::None, false));
    }
    if ((pick & 16) != 0) {
        places.push_back(MakePlace(Tracker::Plane, (pick & 32) != 0 ? "app.plane.so" : "corp.example",
                                   (pick & 32) != 0 ? "/acme" : "/plane/acme", PlaceGap::None, (pick & 64) != 0));
    }
    return places;
}

const Place* PlaceOf(const std::vector<Place>& places, Tracker kind) {
    for (const Place& place : places) {
        if (place.Kind == kind) {
            return &place;
        }
    }
    return nullptr;
}

void CheckLinks(const std::vector<TrackerLink>& links, const std::vector<Place>& places, std::size_t len) {
    Require(links.size() <= smatchet::jira_links::kMaxUrls);
    std::size_t last = 0;
    for (const TrackerLink& link : links) {
        const Place* const place = PlaceOf(places, link.Kind);
        Require(place != nullptr);
        Require(link.Span.Begin >= last && link.Span.Begin < link.Span.End && link.Span.End <= link.Span.Next &&
                link.Span.Next <= len);
        last = link.Span.Next;
        Require(link.Key.empty() == (link.State != LinkState::InPlace));
        Require(link.State != LinkState::InPlace || (place->Gap == PlaceGap::None && !place->Id.empty()));
    }
}

void CheckPlan(const TrackerPlan& plan, const std::vector<TrackerLink>& links, const std::vector<Place>& places,
               Choice choice) {
    Require(plan.Opens == choice || plan.Opens == Choice::None);
    std::size_t inGap = 0;
    for (const GapCount& gap : plan.Gaps) {
        Require(gap.Gap != PlaceGap::None && gap.Links > 0);
        inGap += gap.Links;
    }
    Require(plan.Outside + plan.Unreadable + inGap + plan.OtherTrackers + plan.Keys.size() + plan.KeysOverCap <=
            links.size());
    if (plan.Opens == Choice::None || plan.Opens == Choice::Jira) {
        Require(plan.Keys.empty() && plan.Query.empty() && plan.PlaceId.empty());
        return;
    }
    const Tracker kind = plan.Opens == Choice::GitHub
                             ? Tracker::GitHub
                             : (plan.Opens == Choice::Linear ? Tracker::Linear : Tracker::Plane);
    const Place* const place = PlaceOf(places, kind);
    Require(place != nullptr && !place->Id.empty() && plan.PlaceId == place->Id);
    Require(!plan.Keys.empty() && plan.Keys.size() <= named_view::kMaxNamedKeys);
    const named_view::NamedView view = named_view::ReadNamedView(TrackerName(kind), plan.Query);
    Require(named_view::CheckNamedView(view, place->Id).IsOk());
    Require(view.Kind == named_view::NamedViewKind::Named);
    std::vector<std::string> keys = plan.Keys;
    std::vector<std::string> named = view.Keys;
    std::sort(keys.begin(), keys.end());
    std::sort(named.begin(), named.end());
    Require(keys == named);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 2) {
        return 0;
    }
    const std::vector<Place> places = PlacesFor(data[0]);
    const std::uint8_t pick = data[1];
    const char* const text = reinterpret_cast<const char*>(data + 2);
    const std::size_t len = size - 2;

    const std::vector<TrackerLink> links = ReadTrackerLinks(text, len, (pick & 1) != 0, places);
    CheckLinks(links, places, len);

    const std::string rest = WithoutTrackerLinks(text, len, links);
    Require(rest.size() == len);
    for (const TrackerLink& link : ReadTrackerLinks(rest.data(), rest.size(), (pick & 1) != 0, places)) {
        Require(link.Span.Begin >= smatchet::jira_links::kMaxTextBytes); // none is left
    }
    // The Jira reader sees each of them as an ordinary web address, and all else as before.
    const smatchet::jira_links::ParsedLinks before = smatchet::jira_links::ParseLinkText(text, len, (pick & 1) != 0);
    const smatchet::jira_links::ParsedLinks after =
        smatchet::jira_links::ParseLinkText(rest.data(), rest.size(), (pick & 1) != 0);
    Require(after.BareKeys == before.BareKeys);
    Require(after.NotJira >= links.size() && after.Links.size() <= before.Links.size());
    Require(after.Links.size() + after.NotJira == before.Links.size() + before.NotJira);
    for (const Choice choice : {Choice::None, Choice::Jira, Choice::GitHub, Choice::Linear, Choice::Plane}) {
        const TrackerPlan plan = PlanTrackerLinks(links, places, choice);
        CheckPlan(plan, links, places, choice);
        const TrackerPlan reversed =
            PlanTrackerLinks(std::vector<TrackerLink>(links.rbegin(), links.rend()), places, choice);
        Require(reversed.KeysOverCap == plan.KeysOverCap);
        Require(plan.KeysOverCap > 0 || reversed.Query == plan.Query);
    }
    static const char* const kFocused[] = {"Jira", "GitHub", "Linear", "Plane"};
    const bool jiraOpens = (pick & 8) != 0;
    const Choice chosen = ChooseTracker(links, kFocused[(pick >> 1) & 3], jiraOpens, (pick & 16) != 0);
    Require(chosen != Choice::Jira || jiraOpens);
    // What is chosen always opens something.
    Require(PlanTrackerLinks(links, places, chosen).Opens == chosen);
    return 0;
}
