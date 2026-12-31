#pragma once

// The part of the link gesture that is for GitHub, Linear and Plane links (work item 04): which tracker a text opens,
// whether the settings still name the place it was planned for, and the texts. The stages stay in
// SmatchetLinkGestureUi.cpp and the poll of the first answer in SmatchetGridPaneWindows.cpp. No ImGui, no I/O; no text
// of a link that is not opened gets into a message. Doctested by tests/Core/LinkGestureTrackers.test.cpp.

#include "Ui/LinkGestureSession.h"

#include <string>

namespace smatchet {
namespace linkgesture {

/// Reads a dropped or pasted text into `s`: the links of the other trackers first, then what is left as Jira text into
/// `s.parsed`. `focusedTracker` is the tracker of the focused pane. True when the gesture opens links of GitHub, Linear
/// or Plane; `s.opened` then says which view. False: the Jira stages decide.
bool ReadGestureText(Session& s, const TrackerConfig& cfg, const std::string& focusedTracker, const std::string& text,
                     bool truncated);

/// False when the settings now name another server, repository, workspace or team than `view` was planned for.
bool PlaceStillSet(const OpenedView& view, const TrackerConfig& cfg);

/// The title of the gesture's messages for a view of this tracker; neutral for any other than Jira, "" included.
const char* GestureToastTitle(const std::string& backendKey);

const char* PlaceChangedText();

/// One line for each reason why links of a tracker other than Jira were left out; empty when none were.
std::string LeftOutTrackerLines(const Session& s);

/// How many addresses are left that were no issue link at all.
std::size_t OtherWebLinks(const Session& s);

struct ToastText {
    std::string Text;
    bool LeftOut = false; ///< some link was not opened: show it as a warning
};
/// The message of a completed gesture that opened a view of GitHub, Linear or Plane.
ToastText OpenedTrackerText(const Session& s);

/// What to say about the first answer to such a view; empty when all issues came. Also empty for a refused view, a
/// failed read, and an answer without any issue or with an unanswered one: the sync has its own message for each.
std::string FirstAnswerText(const FirstFetchWatch& w, FirstFetch answer, const sync::SyncSessionStats& stats);

} // namespace linkgesture
} // namespace smatchet
