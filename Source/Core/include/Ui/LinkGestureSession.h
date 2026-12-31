// LinkGestureSession.h — the plain session data of the link gesture (work items 02 and 04) and the pure
// predicates its stages read: whether a grid has no selection (Ctrl+V may then open links), how the first fetch of
// a link-opened pane resolved, and the site table built from the live configuration.
//
// ImGui-free and I/O-free; doctested by tests/Core/LinkGestureSession.test.cpp. The SmatchetUI members that drive
// the stages live in src/Ui/SmatchetLinkGestureUi.cpp and src/Ui/SmatchetGridPaneWindows.cpp. UI thread only.

#pragma once

#include "Config/ConfigManager.h"
#include "Config/JiraBackendInstancesPure.h"
#include "SpreadsheetState.h"
#include "Sync/SyncSessionStats.h"
#include "KnownJiraProjects.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Tracker/TrackerLinkGesturePure.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace smatchet {
namespace linkgesture {

enum class Stage : std::uint8_t { Idle, AwaitProjects, AwaitEditsDrain, AwaitConsent, Commit, AwaitPane };
enum class Consent : std::uint8_t { None, AddSite, OpenPreferences, Cancel };
enum class Source : std::uint8_t { Paste, Drop };

/// The view a gesture opens. Both paths fill it, and the stages after the plan read only this.
struct OpenedView {
    std::string BackendKey; ///< the views bucket and the pane's tracker: "Jira", "GitHub", "Linear" or "Plane"
    std::string Query;
    std::string Label; ///< named in messages: the Jira site, else the place
    std::vector<std::string> Keys;
    std::string PlaceId;    ///< this and ApiAddress are compared with the settings again before the view opens;
    std::string ApiAddress; ///< both empty for Jira, which plans again instead
};

/// Waits for the first answer to a pane a gesture opened. `BaselineRequestId` is the pane's last finished session
/// when the watch is armed (`BaselineSet`), so only a later session can answer it. `NextPollAt` and `Deadline` are
/// the host's clock in seconds.
struct FirstFetchWatch {
    std::string PaneId;
    std::string BackendKey = "Jira";
    std::string ViewId;
    std::string Query;
    std::string Authority;
    std::vector<std::string> Keys;
    std::uint64_t BaselineRequestId = 0;
    bool BaselineSet = false;
    double NextPollAt = 0;
    double Deadline = 0;
    bool SiteAdded = false;
    /// The answer came with fewer rows than keys once; the count is read again on the next poll, after the rows
    /// of that answer have reached the pane.
    bool CountRecheck = false;
};

/// The site rejected the account on a link-opened pane's first fetch; the auth dialog is shown while Pending.
struct AuthNotice {
    bool Pending = false;
    std::string Authority;
    bool SiteAdded = false;
};

constexpr std::size_t kMaxWatches = 4;

/// Bare keys (spec B6.7): how long the gesture waits for the lookup, and when the "looking up" cue may show.
constexpr double kProjectWaitSeconds = 5.0;
constexpr double kProjectCueSeconds = 0.3;

struct Session {
    Stage stage = Stage::Idle;
    Source source = Source::Paste;
    /// The links read from the text, kept so Commit can plan again against the live configuration.
    jira_links::ParsedLinks parsed;
    jira_links::GesturePlan plan;
    /// What the text held for the other trackers. Its counts are reported whichever tracker opens.
    tracker_links::TrackerPlan trackers;
    std::size_t claimedLinks = 0; ///< links the Jira reader saw as other web addresses only
    OpenedView opened;
    /// Written by the site dialog, read at the top of the next Draw.
    Consent consent = Consent::None;
    /// The authority the user picked Add site for ("" when none); an offer for any other host asks again.
    std::string consentedAuthority;
    bool siteAdded = false;
    bool siteSwitched = false;
    bool viewReused = false;
    std::string viewId;
    int commitAttempts = 0;
    /// A pane request of this gesture was dropped because a tracker write appeared after the top-of-frame check.
    bool switchDeferred = false;
    double dialogOpenedAt = 0;
    double drainDeadline = 0;
    double commitDeadline = 0;
    bool pasteChordPending = false;
    bool pasteEligible = false;
    /// The bare-key lookup (stage AwaitProjects): shared with its worker, which may finish after the gesture has
    /// ended. Reset to null when the stage ends.
    std::shared_ptr<known_projects::Job> projects;
    double projectsStartedAt = 0;
    double projectsDeadline = 0;
    bool projectsCueShown = false;
    /// What the lookup left out: bare keys no usable site is known to have the project of, the first such project,
    /// and whether the answer could be incomplete (timed out, offline or a failed read), which picks the warning.
    std::size_t bareKeysNotOpened = 0;
    std::string bareKeyUnknownProject;
    bool projectsUnchecked = false;
    /// At most kMaxWatches; the oldest is dropped.
    std::vector<FirstFetchWatch> watches;
    AuthNotice auth;
};

/// No active cell, no cell range, no selected rows and no open cell editor: a paste in this grid is not a cell paste.
inline bool GridHasNoSelection(const SpreadsheetState& gs) {
    return gs.ActiveIssueId.empty() && gs.ActiveRow < 0 && !gs.RectSel.Active && gs.RectSel.Rows.empty() &&
           gs.EditingId.empty();
}

enum class ProjectWait : std::uint8_t { Waiting, Ready, TimedOut };

/// One frame of the AwaitProjects stage: Ready when the job is done, TimedOut once `now` passes the deadline
/// (a job that finishes later is ignored), else Waiting. Done wins a tie: its answer is whole.
inline ProjectWait StepProjectWait(bool jobDone, double now, double deadline) {
    if (jobDone) {
        return ProjectWait::Ready;
    }
    return now > deadline ? ProjectWait::TimedOut : ProjectWait::Waiting;
}

/// The "looking up" cue shows once, after kProjectCueSeconds, and only when a live project list is being asked for,
/// which only a text of bare keys can cause (spec B6.7).
inline bool ProjectCueDue(bool keysOnly, bool liveAsked, bool cueShown, double now, double startedAt) {
    return keysOnly && liveAsked && !cueShown && now - startedAt >= kProjectCueSeconds;
}

enum class BareKeyWarning : std::uint8_t { None, Unknown, Unchecked };

/// The one warning of spec B6.6: only for a text of bare keys only, none of which was placed. "Unchecked" when the
/// answer could be incomplete (timed out, offline or a failed read), else "unknown on every site".
inline BareKeyWarning ChooseBareKeyWarning(bool keysOnly, std::size_t placed, std::size_t notOpened, bool unchecked) {
    if (!keysOnly || placed > 0 || notOpened == 0) {
        return BareKeyWarning::None;
    }
    return unchecked ? BareKeyWarning::Unchecked : BareKeyWarning::Unknown;
}

enum class FirstFetch : std::uint8_t { Pending, Answered, AuthRejected, QueryRejected, OtherError, Transient };

/// Resolves only on a finished session newer than the baseline whose ViewId and Query equal the watch's; a watch
/// with no baseline yet, a cancelled session and any other session leave it Pending (the guard of
/// gridsearch::ResolveQueryRejectWatch). A session without an error is Answered; otherwise the error kind decides,
/// Auth before InvalidRequest before the transient flag.
inline FirstFetch ResolveFirstFetch(const FirstFetchWatch& w, const sync::SyncSessionStats& s) {
    if (!w.BaselineSet || !s.Valid || s.Cancelled || s.RequestId <= w.BaselineRequestId || s.ViewId != w.ViewId ||
        s.Query != w.Query) {
        return FirstFetch::Pending;
    }
    if (s.Error.empty()) {
        return FirstFetch::Answered;
    }
    if (s.ErrorKind == TrackerErrorKind::Auth) {
        return FirstFetch::AuthRejected;
    }
    if (s.ErrorKind == TrackerErrorKind::InvalidRequest) {
        return FirstFetch::QueryRejected;
    }
    if (s.ErrorTransient) {
        return FirstFetch::Transient;
    }
    return FirstFetch::OtherError;
}

/// The configured Jira sites as the planner sees them, read-only: one row per cfg.JiraBackends entry in order, or,
/// before the list is hydrated, one row from the live Domain / Email / ApiToken. A row has its own credentials when
/// its own e-mail and token are both set (row 0 counts its own). The active row is the one FindByHost names for
/// ActiveJiraDomain, row 0 when that is empty or unknown, -1 when there is no row.
inline jira_links::SiteTable BuildSiteTable(const TrackerConfig& cfg) {
    jira_links::SiteTable table;
    auto addRow = [&table](const std::string& domain, const std::string& email, const std::string& token) {
        jira_links::SiteRow row;
        row.Authority = jira_links::ConfiguredSiteAuthority(domain);
        row.HasOwnCredentials = !email.empty() && !token.empty();
        if (table.Sites.empty()) {
            table.FirstSiteHasCredentials = !domain.empty() && row.HasOwnCredentials;
        }
        table.Sites.push_back(row);
    };
    if (cfg.JiraBackends.empty()) {
        if (!cfg.Domain.empty()) {
            addRow(cfg.Domain, cfg.Email, cfg.ApiToken);
        }
    } else {
        for (const JiraBackendInstance& inst : cfg.JiraBackends) {
            addRow(inst.Domain, inst.Email, inst.ApiToken);
        }
    }
    if (table.Sites.empty()) {
        return table;
    }
    table.ActiveIndex = 0;
    const JiraBackendInstance* active = jira_backends::FindByHost(cfg, cfg.ActiveJiraDomain);
    if (active != nullptr) {
        table.ActiveIndex = static_cast<int>(active - cfg.JiraBackends.data());
    }
    return table;
}

} // namespace linkgesture
} // namespace smatchet
