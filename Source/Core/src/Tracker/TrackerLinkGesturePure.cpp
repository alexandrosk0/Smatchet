#include "Tracker/TrackerLinkGesturePure.h"

#include "StringUtil.h"
#include "Tracker/GitHubClientHelpers.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Tracker/NamedIssueView.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace tracker_links {

namespace {

const char kGitHubHost[] = "github.com";
const char kPlaneHost[] = "app.plane.so";

bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsAlnum(char c) { return IsDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/// A part of a path with one reading: no escape, and not "." or "..".
bool IsPlainSegment(const std::string& segment) {
    return !segment.empty() && segment != "." && segment != ".." &&
           std::all_of(segment.begin(), segment.end(),
                       [](char c) { return IsAlnum(c) || c == '-' || c == '_' || c == '.' || c == '~'; });
}

/// 1 to 10 digits without a leading zero, as a row's id has them.
bool IsIssueNumber(const std::string& digits) {
    return !digits.empty() && digits.size() <= jira_links::kMaxKeyDigits && digits[0] != '0' &&
           std::all_of(digits.begin(), digits.end(), IsDigit);
}

/// "WEB-7" from "web-7"; empty when it is no key.
std::string ProjectKey(const std::string& segment, bool underscoreAllowed) {
    const std::size_t dash = segment.find('-');
    if (dash == std::string::npos || dash == 0 || dash > jira_links::kMaxKeyPrefixBytes ||
        !IsIssueNumber(segment.substr(dash + 1)) ||
        !std::all_of(segment.begin(), segment.begin() + static_cast<std::ptrdiff_t>(dash),
                     [underscoreAllowed](char c) { return IsAlnum(c) || (c == '_' && underscoreAllowed); })) {
        return std::string();
    }
    return ToUpperAsciiCopy(segment);
}

/// The parts of a link's path as they are, without its query, fragment and closing slash.
std::vector<std::string> PathSegments(const std::string& url) {
    std::vector<std::string> segments;
    std::size_t begin = web_address::AuthorityEnd(url, web_address::kHttpsLen);
    std::size_t end = std::min(url.find_first_of("?#", begin), url.size());
    if (end > begin && url[end - 1] == '/') {
        --end;
    }
    while (begin < end) {
        const std::size_t next = std::min(url.find('/', begin + 1), end);
        segments.push_back(url.substr(begin + 1, next - begin - 1));
        begin = next;
    }
    return segments;
}

/// An issue as its link names it.
struct NamedByLink {
    std::string PlaceId;     ///< in the form of web_address::GitHubPlaceId and its siblings
    std::string Number;      ///< GitHub: the number alone. Else the key
    bool Unreadable = false; ///< an issue link, but with a part that could lead elsewhere in a browser
};

/// https://<server>/<owner>/<repo>/issues/<n>, or /pull/<n>
bool ReadGitHubPath(const std::string& authority, const std::vector<std::string>& path, NamedByLink& out) {
    if (path.size() != 4 || (path[2] != "issues" && path[2] != "pull") || !github::IsGitHubNameSegment(path[0]) ||
        !github::IsGitHubNameSegment(path[1]) || !IsIssueNumber(path[3])) {
        return false;
    }
    out.PlaceId = authority + "/" + ToLowerAsciiCopy(path[0]) + "/" + ToLowerAsciiCopy(path[1]);
    out.Number = path[3];
    return true;
}

/// https://linear.app/<workspace>/issue/<TEAM-n>, with or without a title after it. A title with an escape or a dot
/// segment is not opened: in a browser it could name another page.
bool ReadLinearPath(const std::string& authority, const std::vector<std::string>& path, NamedByLink& out) {
    if (path.size() < 3 || path.size() > 4 || path[1] != "issue" || !IsPlainSegment(path[0])) {
        return false;
    }
    out.Number = ProjectKey(path[2], false);
    if (out.Number.empty()) {
        return false;
    }
    const std::string team = out.Number.substr(0, out.Number.find('-'));
    out.PlaceId = authority + "/" + ToLowerAsciiCopy(path[0]) + "/" + ToLowerAsciiCopy(team);
    out.Unreadable = path.size() == 4 && !IsPlainSegment(path[3]);
    return true;
}

/// https://<server>[/<path>]/<workspace>/browse/<PROJ-n>. With more plain parts after the key it is counted, not
/// opened: the Jira reader would take the server for a Jira site.
bool ReadPlanePath(const std::string& authority, const std::vector<std::string>& path, NamedByLink& out) {
    const auto afterBrowse = std::find(path.rbegin(), path.rend(), "browse").base(); // begin() when there is none
    if (afterBrowse - path.begin() < 2 || !std::all_of(path.begin(), path.end(), IsPlainSegment)) {
        return false;
    }
    const std::size_t browse = static_cast<std::size_t>(afterBrowse - path.begin()) - 1;
    if (browse + 1 == path.size() || (authority == kPlaneHost && browse != 1)) {
        return false;
    }
    out.Number = ProjectKey(path[browse + 1], true);
    if (out.Number.empty()) {
        return false;
    }
    out.PlaceId = authority;
    for (std::size_t i = 0; i + 1 < browse; ++i) {
        out.PlaceId += "/" + path[i];
    }
    out.PlaceId += "/" + ToLowerAsciiCopy(path[browse - 1]);
    out.Unreadable = browse + 2 < path.size();
    return true;
}

/// The server's own pages, or the tracker's public server: a link there is not for the server that is set up, but it is
/// still one of this tracker.
bool HostIsOf(const Place& place, const std::string& authority) {
    if (authority == place.Authority) {
        return true;
    }
    return (place.Kind == Tracker::GitHub && authority == kGitHubHost) ||
           (place.Kind == Tracker::Plane && authority == kPlaneHost);
}

bool ReadPath(Tracker kind, const std::string& authority, const std::vector<std::string>& path, NamedByLink& out) {
    switch (kind) {
    case Tracker::GitHub:
        return ReadGitHubPath(authority, path, out);
    case Tracker::Linear:
        return ReadLinearPath(authority, path, out);
    case Tracker::Plane:
        return ReadPlanePath(authority, path, out);
    }
    return false;
}

/// True when what follows an address says that its number may go on: a byte no address has, or an ellipsis, which the
/// address reader takes for the end of a sentence.
bool MayBeCutShort(const char* text, std::size_t len, const web_address::UrlSpan& span) {
    const bool foreignByte = span.Next < len && static_cast<unsigned char>(text[span.Next]) >= 0x80;
    return foreignByte || (span.End + 3 <= len && std::equal(text + span.End, text + span.End + 3, "..."));
}

/// Reads `url` as an issue link of `place`'s tracker. False when it is none, or is left to the Jira reader.
bool ReadLinkFor(const Place& place, const std::string& authority, const std::vector<std::string>& path,
                 bool unreadable, TrackerLink& out) {
    NamedByLink named;
    if (!HostIsOf(place, authority) || !ReadPath(place.Kind, authority, path, named)) {
        return false;
    }
    out.Kind = place.Kind;
    out.Key.clear();
    if (place.Gap != PlaceGap::None && authority == place.Authority) {
        out.State = LinkState::Gap;
    } else if (place.Id.empty() || named.PlaceId != place.Id) {
        out.State = LinkState::Outside;
    } else if (unreadable || named.Unreadable) {
        out.State = LinkState::Unreadable;
        return !(named.Unreadable && place.HostIsAlsoJira);
    } else {
        out.State = LinkState::InPlace;
        out.Key = place.KeyPrefix + named.Number;
        return true;
    }
    return !(place.HostIsAlsoJira && authority == place.Authority);
}

/// The number at the end of a key of one tracker: after the last '-' or '#'.
std::size_t NumberAt(const std::string& key) { return key.find_last_of("-#") + 1; }

/// By project, then by number.
bool KeyLess(const std::string& a, const std::string& b) {
    const std::size_t na = NumberAt(a);
    const std::size_t nb = NumberAt(b);
    const int project = a.compare(0, na, b, 0, nb);
    if (project != 0) {
        return project < 0;
    }
    return a.size() != b.size() ? a.size() < b.size() : a < b;
}

Choice ChoiceOf(Tracker kind) {
    switch (kind) {
    case Tracker::GitHub:
        return Choice::GitHub;
    case Tracker::Linear:
        return Choice::Linear;
    case Tracker::Plane:
        return Choice::Plane;
    }
    return Choice::None;
}

const Place* FindPlace(const std::vector<Place>& places, Tracker kind) {
    const auto it =
        std::find_if(places.begin(), places.end(), [kind](const Place& place) { return place.Kind == kind; });
    return it == places.end() ? nullptr : &*it;
}

void CountGap(PlaceGap gap, std::vector<GapCount>& gaps) {
    const auto it =
        std::find_if(gaps.begin(), gaps.end(), [gap](const GapCount& counted) { return counted.Gap == gap; });
    if (it != gaps.end()) {
        ++it->Links;
        return;
    }
    GapCount first;
    first.Gap = gap;
    first.Links = 1;
    gaps.push_back(first);
}

void AddKey(const std::string& key, std::set<std::string>& seen, TrackerPlan& plan) {
    if (!seen.insert(key).second) {
        return;
    }
    if (plan.Keys.size() >= named_view::kMaxNamedKeys) {
        ++plan.KeysOverCap;
        return;
    }
    plan.Keys.push_back(key);
}

} // namespace

const char* TrackerName(Tracker kind) {
    switch (kind) {
    case Tracker::GitHub:
        return "GitHub";
    case Tracker::Linear:
        return "Linear";
    case Tracker::Plane:
        return "Plane";
    }
    return "";
}

std::vector<TrackerLink> ReadTrackerLinks(const char* text, std::size_t len, bool truncated,
                                          const std::vector<Place>& places) {
    std::vector<TrackerLink> links;
    if (text == nullptr || places.empty()) {
        return links;
    }
    const bool cut = truncated || len > jira_links::kMaxTextBytes;
    len = std::min(len, jira_links::kMaxTextBytes);
    std::size_t urls = 0;
    std::size_t at = 0;
    while (at < len) {
        TrackerLink link;
        if (!web_address::ReadUrlSpan(text, len, cut, at, link.Span)) {
            ++at;
            continue;
        }
        if (++urls > jira_links::kMaxUrls) {
            break;
        }
        at = link.Span.Next;
        const std::size_t size = link.Span.End - link.Span.Begin;
        if (link.Span.ReachesCut || size > jira_links::kMaxUrlTokenBytes) {
            continue;
        }
        const std::string url(text + link.Span.Begin, size);
        std::string authority;
        if (!web_address::ParseHttpsAuthority(url, authority)) {
            continue;
        }
        const std::vector<std::string> path = PathSegments(url);
        const bool unreadable = MayBeCutShort(text, len, link.Span);
        for (const Place& place : places) {
            if (ReadLinkFor(place, authority, path, unreadable, link)) {
                links.push_back(std::move(link));
                break;
            }
        }
    }
    return links;
}

std::string WithoutTrackerLinks(const char* text, std::size_t len, const std::vector<TrackerLink>& links) {
    static const std::string kNoIssue = "https://x/";
    std::string out(text == nullptr ? "" : text, text == nullptr ? 0 : len);
    for (const TrackerLink& link : links) {
        for (std::size_t i = link.Span.Begin; i < link.Span.End && i < out.size(); ++i) {
            const std::size_t offset = i - link.Span.Begin;
            out[i] = offset < kNoIssue.size() ? kNoIssue[offset] : 'x';
        }
    }
    return out;
}

std::size_t FirstInPlaceOffset(const std::vector<TrackerLink>& links) {
    const auto it = std::find_if(links.begin(), links.end(),
                                 [](const TrackerLink& link) { return link.State == LinkState::InPlace; });
    return it == links.end() ? std::string::npos : it->Span.Begin;
}

Choice ChooseTracker(const std::vector<TrackerLink>& links, const std::string& focusedTracker, bool jiraOpens,
                     bool jiraIsFirst) {
    if (jiraOpens && EqualsIgnoreCaseAscii(focusedTracker, "Jira")) {
        return Choice::Jira;
    }
    Choice first = Choice::None;
    for (const TrackerLink& link : links) {
        if (link.State != LinkState::InPlace) {
            continue;
        }
        if (EqualsIgnoreCaseAscii(focusedTracker, TrackerName(link.Kind))) {
            return ChoiceOf(link.Kind);
        }
        if (first == Choice::None) {
            first = ChoiceOf(link.Kind);
        }
    }
    return jiraOpens && (jiraIsFirst || first == Choice::None) ? Choice::Jira : first;
}

TrackerPlan PlanTrackerLinks(const std::vector<TrackerLink>& links, const std::vector<Place>& places, Choice choice) {
    TrackerPlan plan;
    plan.Opens = choice;
    const Place* opened = nullptr;
    std::set<std::string> seen;
    for (const TrackerLink& link : links) {
        const Place* const place = FindPlace(places, link.Kind);
        if (place == nullptr) {
            continue;
        }
        switch (link.State) {
        case LinkState::InPlace:
            if (ChoiceOf(link.Kind) != choice) {
                ++plan.OtherTrackers;
                break;
            }
            opened = place;
            AddKey(link.Key, seen, plan);
            break;
        case LinkState::Outside:
            ++plan.Outside;
            break;
        case LinkState::Gap:
            CountGap(place->Gap, plan.Gaps);
            break;
        case LinkState::Unreadable:
            ++plan.Unreadable;
            break;
        }
    }
    if (opened == nullptr) {
        plan.Opens = choice == Choice::Jira ? Choice::Jira : Choice::None;
        return plan;
    }
    plan.PlaceId = opened->Id;
    plan.ApiAddress = opened->ApiAddress;
    std::vector<std::string> sorted = plan.Keys;
    std::sort(sorted.begin(), sorted.end(), KeyLess);
    plan.Query = named_view::BuildNamedQuery(TrackerName(opened->Kind), sorted, opened->Id);
    return plan;
}

} // namespace tracker_links
} // namespace smatchet
