#pragma once

// Reads links to GitHub, Linear and Plane issues out of dropped or pasted text and decides which of them one gesture
// opens (docs/work/items/04-tracker-links-new-view). Pure: no ImGui, no I/O, no logging, no configuration type.
//
// Every input is untrusted: the text was written by whoever sent the message. So a link can only pick issues in a place
// (TrackerWebAddressPure.h) the settings already name. It never adds a server, repository, workspace or team. The host
// is read by the grammar Jira links use, the path must match as a whole, and a key is put together again from its
// checked parts. Nothing else of a link leaves this unit: the rest of a plan comes from the settings, or is a number.

#include "Tracker/HttpsAuthorityPure.h"

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace tracker_links {

enum class Tracker : unsigned char { GitHub, Linear, Plane };

/// The name of a tracker in the settings: "GitHub", "Linear" or "Plane".
const char* TrackerName(Tracker kind);

/// The setting that is missing before a link of this tracker can be opened.
enum class PlaceGap : unsigned char {
    None,
    Repository,      ///< GitHub: no owner or no repository
    LinearWorkspace, ///< Linear has not said yet which workspace the API key belongs to
    LinearTeamKey,   ///< the team is known by its id only
};

/// One tracker that is set up. Built from the settings by BuildPlaces (Sync/TrackerLinkPlaces.h).
struct Place {
    Tracker Kind = Tracker::GitHub;
    std::string Id;         ///< the place a view's query carries; empty with a gap, or when no link can be in it
    std::string ApiAddress; ///< where requests go. Compared again before a view opens; never shown
    std::string Authority;  ///< the host of its web pages, with the port; empty when that cannot be told
    std::string KeyPrefix;  ///< GitHub: "Owner/Repo#" as the settings spell it. Empty for the others
    PlaceGap Gap = PlaceGap::None;
    bool HostIsAlsoJira = false; ///< a Jira site has the same authority: only a link in the place is taken from Jira
};

enum class LinkState : unsigned char {
    InPlace,
    Outside,    ///< another server, repository, workspace or team than the one that is set up
    Gap,        ///< a setting is missing, see Place::Gap
    Unreadable, ///< a byte that no address has follows directly, so its number may be cut short, or more than an issue
                ///< follows
};

/// One link to an issue of a tracker that is set up.
struct TrackerLink {
    Tracker Kind = Tracker::GitHub;
    LinkState State = LinkState::Outside;
    std::string Key; ///< the id of the issue's row; empty unless InPlace
    web_address::UrlSpan Span;
};

/// Finds the tracker links in [text, text + len), in text order. The limits are those of jira_links::ParseLinkText: 64
/// KiB of text, 200 addresses, 8,192 bytes for one. An address that touches the end of a cut text is left out.
std::vector<TrackerLink> ReadTrackerLinks(const char* text, std::size_t len, bool truncated,
                                          const std::vector<Place>& places);

/// The text for the Jira reader: each link found is overwritten by a web address of the same length that is no issue
/// link. Some of them would read as Jira links. No other byte changes.
std::string WithoutTrackerLinks(const char* text, std::size_t len, const std::vector<TrackerLink>& links);

/// Where the first link that can be opened starts; std::string::npos when there is none.
std::size_t FirstInPlaceOffset(const std::vector<TrackerLink>& links);

enum class Choice : unsigned char { None, Jira, GitHub, Linear, Plane };

/// The one tracker a gesture opens. `focusedTracker` (the tracker of the focused pane, any case) wins when it can open
/// something, else the first link that can be opened decides. `jiraOpens`: the Jira links alone lead to a site without
/// a question to the user. `jiraIsFirst`: they still do with only the text before FirstInPlaceOffset.
Choice ChooseTracker(const std::vector<TrackerLink>& links, const std::string& focusedTracker, bool jiraOpens,
                     bool jiraIsFirst);

/// How many links were left out because of one missing setting.
struct GapCount {
    PlaceGap Gap = PlaceGap::None;
    std::size_t Links = 0;
};

struct TrackerPlan {
    Choice Opens = Choice::None;
    std::string PlaceId; ///< both are compared with the settings again before the view opens
    std::string ApiAddress;
    std::vector<std::string> Keys; ///< at most named_view::kMaxNamedKeys, no two alike, in text order
    std::string Query;             ///< the same for the same issues in any order, while they are within the limit
    std::size_t KeysOverCap = 0;   ///< issues, however often each is linked
    std::size_t OtherTrackers = 0; ///< links that could be opened, but on a tracker this gesture does not open
    std::size_t Outside = 0;
    std::size_t Unreadable = 0;
    std::vector<GapCount> Gaps; ///< one for each missing setting, in text order
};

/// What to open and what to report. For Choice::Jira and Choice::None only the counts are filled.
TrackerPlan PlanTrackerLinks(const std::vector<TrackerLink>& links, const std::vector<Place>& places, Choice choice);

} // namespace tracker_links
} // namespace smatchet
