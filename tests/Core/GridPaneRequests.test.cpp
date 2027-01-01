// GridPaneRequests.test.cpp — bucket-A coverage of the pure pane-request core
// (SmatchetGridPaneWindows_detail.cpp), covering the pane-request review fixes:
//
//   * HIGH-2 — closing the FOCUSED pane reassigns focus to the survivor AND
//     reports FocusReassigned so the host replays it as a real focus switch
//     (activating the survivor's saved view); the survivor's own identity
//     (viewId / backendKey) is never touched by the sweep.
//   * HIGH-1 — PaneViewSelfRepairAllowed: a cross-backend pane's dangling
//     viewId must NOT be self-repaired (rebound) to the focused backend's
//     active view; same-backend (and pre-bootstrap empty-key) panes may.
//   * "+" duplicate request reassigns focus to the new pane and reports it.
//   * Min-1 invariant: a close request against the last pane is ignored and
//     the pane is re-armed open.
//
// Pure data-level tests — no ImGui, no UiDrawSession, no UI loop.

#include "GridPane.h"
#include "SmatchetGridPaneWindows.h"

#include <doctest/doctest.h>

#include <string>
#include <unordered_map>
#include <vector>

namespace {

GridPane MakePane(const std::string& id, const std::string& backendKey, const std::string& viewId) {
    GridPane pane;
    pane.id = id;
    pane.title = id;
    pane.backendKey = backendKey;
    pane.viewId = viewId;
    return pane;
}

} // namespace

TEST_CASE("Pane requests: closing the focused pane reassigns focus + reports it; survivor identity untouched") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "jira_view_a"));
    panes.push_back(MakePane("pane-2", "Jira", "jira_view_b"));
    std::string focusedPaneId = "pane-2";
    PaneAddRequest addRequest;
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;

    panes[1].open = false; // tab X on the focused pane

    const auto outcome = SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId,
                                                                                           addRequest, emptyBuckets);

    CHECK(outcome.Changed);
    CHECK(outcome.FocusReassigned); // HIGH-2: host must replay as a focus switch
    REQUIRE(panes.size() == 1);
    CHECK(focusedPaneId == "main");
    // Survivor keeps ITS OWN saved view — the sweep never rebinds identity.
    CHECK(panes[0].viewId == "jira_view_a");
    CHECK(panes[0].backendKey == "Jira");
    CHECK(panes[0].open);
}

TEST_CASE("Pane requests: closing a NON-focused pane does not report a focus reassignment") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "jira_view_a"));
    panes.push_back(MakePane("pane-2", "Plane", "plane_view"));
    std::string focusedPaneId = "main";
    PaneAddRequest addRequest;
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;

    panes[1].open = false;

    const auto outcome = SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId,
                                                                                           addRequest, emptyBuckets);

    CHECK(outcome.Changed);
    CHECK_FALSE(outcome.FocusReassigned);
    REQUIRE(panes.size() == 1);
    CHECK(focusedPaneId == "main");
}

TEST_CASE("Pane requests: min-1 invariant — last pane survives a close request and re-arms open") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "jira_view_a"));
    std::string focusedPaneId = "main";
    PaneAddRequest addRequest;
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;

    panes[0].open = false;

    const auto outcome = SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId,
                                                                                           addRequest, emptyBuckets);

    CHECK_FALSE(outcome.Changed);
    CHECK_FALSE(outcome.FocusReassigned);
    REQUIRE(panes.size() == 1);
    CHECK(panes[0].open);
    CHECK(focusedPaneId == "main");
}

TEST_CASE("Pane requests: '+' duplicate consumes the request, focuses the new pane, reports reassignment") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "jira_view_a"));
    std::string focusedPaneId = "main";
    PaneAddRequest addRequest;
    addRequest.sourceId = "main";
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;

    const auto outcome = SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId,
                                                                                           addRequest, emptyBuckets);

    CHECK(outcome.Changed);
    CHECK(outcome.FocusReassigned);
    CHECK(addRequest.sourceId.empty()); // consume-once
    REQUIRE(panes.size() == 2);
    CHECK(panes[1].id == "pane-2");
    CHECK(panes[1].viewId == "jira_view_a"); // dup shares the source's view
    CHECK(panes[1].backendKey == "Jira");
    CHECK(focusedPaneId == "pane-2");
}

TEST_CASE("Pane requests: closing the focused pane of three with no keyboard history focuses the first pane") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "v_a"));
    panes.push_back(MakePane("pane-2", "Jira", "v_b"));
    panes.push_back(MakePane("pane-3", "Jira", "v_c"));
    std::string focusedPaneId = "pane-2";
    PaneAddRequest addRequest;
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;

    panes[1].open = false;

    const auto outcome = SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId,
                                                                                           addRequest, emptyBuckets);

    CHECK(outcome.FocusReassigned);
    REQUIRE(panes.size() == 2);
    CHECK(focusedPaneId == "main");
}

TEST_CASE("Pane requests: closing the focused pane focuses the one that had the keyboard before it") {
    using SmatchetGridPaneWindows::detail::NotePaneKeyboard;
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "v_a"));
    panes.push_back(MakePane("pane-2", "Jira", "v_b"));
    panes.push_back(MakePane("pane-3", "Jira", "v_c"));
    panes.push_back(MakePane("pane-4", "Jira", "v_d"));
    NotePaneKeyboard(panes, "main");
    NotePaneKeyboard(panes, "pane-3");
    NotePaneKeyboard(panes, "pane-2");
    NotePaneKeyboard(panes, "pane-2"); // held over frames: the order does not change
    PaneAddRequest addRequest;
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;
    std::string focusedPaneId = "pane-2";

    panes[1].open = false;
    SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId, addRequest, emptyBuckets);
    CHECK(focusedPaneId == "pane-3");

    // Closing that one walks further back.
    panes[1].open = false;
    SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId, addRequest, emptyBuckets);
    CHECK(focusedPaneId == "main");
}

TEST_CASE("Pane requests: the keyboard order ignores an unknown pane id") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "v_a"));
    panes.push_back(MakePane("pane-2", "Jira", "v_b"));

    SmatchetGridPaneWindows::detail::NotePaneKeyboard(panes, "gone");

    CHECK(panes[0].keyboardOrder == 0);
    CHECK(panes[1].keyboardOrder == 0);
}

TEST_CASE("Pane cycling: NextPaneId / PrevPaneId wrap around the render order (Slice 4)") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "v_a"));
    panes.push_back(MakePane("pane-2", "Jira", "v_b"));
    panes.push_back(MakePane("pane-3", "Jira", "v_c"));

    // Forward steps + wrap past the last back to the first.
    CHECK(SmatchetGridPaneWindows::NextPaneId(panes, "main") == "pane-2");
    CHECK(SmatchetGridPaneWindows::NextPaneId(panes, "pane-2") == "pane-3");
    CHECK(SmatchetGridPaneWindows::NextPaneId(panes, "pane-3") == "main");

    // Backward steps + wrap past the front round to the last.
    CHECK(SmatchetGridPaneWindows::PrevPaneId(panes, "pane-3") == "pane-2");
    CHECK(SmatchetGridPaneWindows::PrevPaneId(panes, "pane-2") == "main");
    CHECK(SmatchetGridPaneWindows::PrevPaneId(panes, "main") == "pane-3");
}

TEST_CASE("Pane cycling: single pane next/prev resolve to itself; unknown current → first pane") {
    std::vector<GridPane> one;
    one.push_back(MakePane("main", "Jira", "v_a"));
    CHECK(SmatchetGridPaneWindows::NextPaneId(one, "main") == "main");
    CHECK(SmatchetGridPaneWindows::PrevPaneId(one, "main") == "main");

    std::vector<GridPane> two;
    two.push_back(MakePane("main", "Jira", "v_a"));
    two.push_back(MakePane("pane-2", "Jira", "v_b"));
    // An unknown current id falls back to the first pane (safe focus fallback).
    CHECK(SmatchetGridPaneWindows::NextPaneId(two, "ghost") == "main");
    CHECK(SmatchetGridPaneWindows::PrevPaneId(two, "ghost") == "main");

    // Empty pane set → empty string (no crash).
    std::vector<GridPane> none;
    CHECK(SmatchetGridPaneWindows::NextPaneId(none, "main").empty());
    CHECK(SmatchetGridPaneWindows::PrevPaneId(none, "main").empty());
}

TEST_CASE("Pane columns source: own active view renders the shared build (and captures it)") {
    using SmatchetGridPaneWindows::detail::ChoosePaneColumnsSource;
    using SmatchetGridPaneWindows::detail::PaneColumnsSource;
    // Focused pane steady state: pane.viewId == resolved == active.
    CHECK(ChoosePaneColumnsSource("v1", "v1", "v1", /*cachedColumnsValid=*/false, "") ==
          PaneColumnsSource::SharedActive);
}

TEST_CASE("Pane columns source: own non-active view uses the per-pane build (same-backend unfocused pane)") {
    using SmatchetGridPaneWindows::detail::ChoosePaneColumnsSource;
    using SmatchetGridPaneWindows::detail::PaneColumnsSource;
    // Unfocused same-backend pane: its view resolved from the loaded bucket, but a
    // different view is active.
    CHECK(ChoosePaneColumnsSource("v1", "v1", "v2", /*cachedColumnsValid=*/true, "v1") ==
          PaneColumnsSource::OwnViewBuild);
}

TEST_CASE("Pane columns source: fallback-resolved view never leaks the focused field set (user defect)") {
    using SmatchetGridPaneWindows::detail::ChoosePaneColumnsSource;
    using SmatchetGridPaneWindows::detail::PaneColumnsSource;
    // Cross-backend unfocused pane: its viewId is unresolvable in the loaded bucket,
    // so resolvePaneView handed back the ACTIVE view ("v2") as a render fallback.
    // With a bind-time capture for the pane's own view, the frozen capture wins —
    // the pane must NOT render v2's columns.
    CHECK(ChoosePaneColumnsSource("plane_v1", "v2", "v2", /*cachedColumnsValid=*/true, "plane_v1") ==
          PaneColumnsSource::CachedFrozen);

    // A stale capture for a DIFFERENT view does not qualify — fall back to shared.
    CHECK(ChoosePaneColumnsSource("plane_v1", "v2", "v2", /*cachedColumnsValid=*/true, "plane_v0") ==
          PaneColumnsSource::SharedFallback);

    // Cold start (restored from disk, never focused, nothing captured): shared fallback.
    CHECK(ChoosePaneColumnsSource("plane_v1", "v2", "v2", /*cachedColumnsValid=*/false, "") ==
          PaneColumnsSource::SharedFallback);

    // No view resolvable at all (empty bucket) but a capture exists: keep the capture.
    CHECK(ChoosePaneColumnsSource("plane_v1", "", "", /*cachedColumnsValid=*/true, "plane_v1") ==
          PaneColumnsSource::CachedFrozen);
}

TEST_CASE("Pane columns source: empty pane viewId never claims ownership or a capture") {
    using SmatchetGridPaneWindows::detail::ChoosePaneColumnsSource;
    using SmatchetGridPaneWindows::detail::PaneColumnsSource;
    // Pre-bootstrap placeholder pane (empty viewId, nothing resolved/active yet).
    CHECK(ChoosePaneColumnsSource("", "", "", /*cachedColumnsValid=*/false, "") == PaneColumnsSource::SharedFallback);
    // Even a (bogus) valid cache with an empty key must not match an empty pane id.
    CHECK(ChoosePaneColumnsSource("", "v1", "v1", /*cachedColumnsValid=*/true, "") ==
          PaneColumnsSource::SharedFallback);
}

TEST_CASE("Cold-start upgrade: a pane's OWN context-resolved view rebuilds its columns past SharedFallback (Slice 4)") {
    using SmatchetGridPaneWindows::detail::PaneColumnsSource;
    using SmatchetGridPaneWindows::detail::ShouldBuildColumnsFromOwnResolvedView;
    // The user defect this closes: after a restart a cross-backend pane has no session
    // capture (SharedFallback) and would render the focused view's columns. Its context's
    // own resolved view ("plane_v1", published by the first-sync worker) matches the
    // pane's own viewId → rebuild from the pane's REAL view, not the fallback.
    CHECK(ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource::SharedFallback, "plane_v1", "plane_v1"));
    // A context-resolved view that is NOT the pane's own must never drive the build.
    CHECK_FALSE(ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource::SharedFallback, "plane_v1", "jira_v2"));
    // Only the fallback path upgrades — an own/active or already-frozen source is left alone.
    CHECK_FALSE(ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource::SharedActive, "plane_v1", "plane_v1"));
    CHECK_FALSE(ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource::CachedFrozen, "plane_v1", "plane_v1"));
    CHECK_FALSE(ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource::OwnViewBuild, "plane_v1", "plane_v1"));
    // Empty pane id never owns a resolved view (pre-bootstrap placeholder).
    CHECK_FALSE(ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource::SharedFallback, "", ""));
}

TEST_CASE("Pane view self-repair: cross-backend pane viewId is never rebound (HIGH-1)") {
    // A Plane pane rendered while Jira is the focused backend: its viewId is valid
    // in the Plane bucket — the loaded Jira slice simply can't see it. Repair must
    // be refused so the identity survives any number of frames + persists intact.
    CHECK_FALSE(SmatchetGridPaneWindows::detail::PaneViewSelfRepairAllowed("Plane", "Jira"));

    // Same-backend pane with a genuinely deleted view: repair allowed (Pillar 3).
    CHECK(SmatchetGridPaneWindows::detail::PaneViewSelfRepairAllowed("Jira", "Jira"));

    // Pre-bootstrap placeholder pane (empty key): repair allowed.
    CHECK(SmatchetGridPaneWindows::detail::PaneViewSelfRepairAllowed("", "Jira"));
}

TEST_CASE("Pane add: the new pane inherits the source pane's live dock node + a tab-select arm") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "jira_view_a"));
    panes[0].lastDockId = 0x1234u; // where the source window was docked last frame
    std::string focusedPaneId = "main";
    PaneAddRequest addRequest;
    addRequest.sourceId = "main";
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;

    const auto outcome = SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId,
                                                                                           addRequest, emptyBuckets);

    CHECK(outcome.Changed);
    REQUIRE(panes.size() == 2);
    // The defect this closes: "+" opened a pane that never joined the source's tab bar.
    CHECK(panes[1].pendingDockId == 0x1234u);
    CHECK(panes[1].selectTabFrames > 0); // docking alone leaves the tab unselected (imgui #2304)
    // The hand-off is one-directional — the source's own placement is untouched.
    CHECK(panes[0].lastDockId == 0x1234u);
    CHECK(panes[0].pendingDockId == 0u);
}

TEST_CASE("Pane add: a floating source hands off no dock node (nothing to tab into)") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "Jira", "jira_view_a")); // lastDockId stays 0 = floating
    std::string focusedPaneId = "main";
    PaneAddRequest addRequest;
    addRequest.sourceId = "main";
    addRequest.targetBackendKey = "Plane"; // cross-backend add inherits placement the same way
    const std::unordered_map<std::string, ViewWorkspaceState> emptyBuckets;

    SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focusedPaneId, addRequest, emptyBuckets);

    REQUIRE(panes.size() == 2);
    CHECK(panes[1].pendingDockId == 0u); // ImGui cannot dock into a node that does not exist
}

// --- ResolveExtraPaneDockTarget (issue #2082) ------------------------------------------
// Reset Layout used to leave every extra pane floating and centred: an extra pane's
// "###GridPane:<id>" window is in neither the default-layout ini nor the layout-key table,
// so both of the reset's re-dock triggers miss it. The policy core sends it back to the
// central node for the whole settle window.

TEST_CASE("Extra pane dock: a settling layout reset forces the central node every frame") {
    unsigned int pendingDockId = 0u;

    // Re-forced on EVERY settle frame (the rebuilt node is not live yet on the reset frame,
    // so ImGui silently drops a single write) — never consumed into a one-shot.
    for (int frame = 0; frame < 3; ++frame) {
        CHECK(SmatchetGridPaneWindows::detail::ResolveExtraPaneDockTarget(pendingDockId, 0x00000002u,
                                                                          /*layoutResetSettling=*/true) == 0x2u);
    }
    CHECK(pendingDockId == 0u);
}

TEST_CASE("Extra pane dock: a settling reset supersedes and consumes a stale '+' hand-off") {
    unsigned int pendingDockId = 0x1234u; // source node from a "+" — gone after the tree rebuild

    CHECK(SmatchetGridPaneWindows::detail::ResolveExtraPaneDockTarget(pendingDockId, 0x00000002u,
                                                                      /*layoutResetSettling=*/true) == 0x2u);
    CHECK(pendingDockId == 0u);
}

TEST_CASE("Extra pane dock: no forced write while the rebuilt central node is not live yet") {
    unsigned int pendingDockId = 0x1234u;

    // liveCentralNodeId == 0 = EnsureDockSlotAlive rejected the node this frame. Nothing is
    // forced; the stale "+" node must NOT stand in for it (docking into a dead id mints an
    // orphan root node), so it is dropped and the caller re-asks on the next settle frame.
    CHECK(SmatchetGridPaneWindows::detail::ResolveExtraPaneDockTarget(pendingDockId, 0u,
                                                                      /*layoutResetSettling=*/true) == 0u);
    CHECK(pendingDockId == 0u);
    CHECK(SmatchetGridPaneWindows::detail::ResolveExtraPaneDockTarget(pendingDockId, 0x00000002u,
                                                                      /*layoutResetSettling=*/true) == 0x2u);
}

TEST_CASE("Extra pane dock: outside a reset the '+' hand-off applies exactly once") {
    unsigned int pendingDockId = 0x1234u;

    CHECK(SmatchetGridPaneWindows::detail::ResolveExtraPaneDockTarget(pendingDockId, 0u,
                                                                      /*layoutResetSettling=*/false) == 0x1234u);
    CHECK(pendingDockId == 0u);
    // Re-forcing after the hand-off would fight a user tab drag.
    CHECK(SmatchetGridPaneWindows::detail::ResolveExtraPaneDockTarget(pendingDockId, 0u,
                                                                      /*layoutResetSettling=*/false) == 0u);
}

TEST_CASE("Pane requests: the close sweep reports what it erased so pane.reopen can bring it back") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "jira", "v-main"));
    panes.push_back(MakePane("p2", "plane", "v-two"));
    panes[1].title = "Renamed";
    panes[1].titleOverridden = true;
    panes[1].open = false; // the tab X, or pane.close
    std::string focused = "p2";
    PaneAddRequest add;

    const SmatchetGridPaneWindows::detail::PaneRequestApplyOutcome out =
        SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focused, add, {});

    REQUIRE(out.Closed.size() == 1);
    CHECK(out.Closed[0].backendKey == "plane");
    CHECK(out.Closed[0].viewId == "v-two");
    CHECK(out.Closed[0].title == "Renamed");
    CHECK(out.Closed[0].titleOverridden);
    CHECK(panes.size() == 1);
}

TEST_CASE("Pane requests: the last pane is never reported as closed (min-1 invariant)") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "jira", "v-main"));
    panes[0].open = false;
    std::string focused = "main";
    PaneAddRequest add;

    const SmatchetGridPaneWindows::detail::PaneRequestApplyOutcome out =
        SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focused, add, {});

    CHECK(out.Closed.empty());
    CHECK(panes.size() == 1);
    CHECK(panes[0].open);
}

TEST_CASE("Pane requests: a reopened tab keeps the label the user gave it") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "jira", "v-main"));
    std::string focused = "main";
    PaneAddRequest add;
    add.sourceId = "main";
    add.targetTitle = "Triage";

    SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focused, add, {});

    REQUIRE(panes.size() == 2);
    CHECK(panes[1].title == "Triage");
    CHECK(panes[1].titleOverridden); // else the view-name sync overwrites it on the first frame
    CHECK(panes[0].title == "main");
}

TEST_CASE("Pane requests: an added pane takes the source label and no user override") {
    std::vector<GridPane> panes;
    panes.push_back(MakePane("main", "jira", "v-main"));
    std::string focused = "main";
    PaneAddRequest add;
    add.sourceId = "main";

    SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focused, add, {});

    REQUIRE(panes.size() == 2);
    CHECK(panes[1].title == panes[0].title);
    CHECK_FALSE(panes[1].titleOverridden);
}

TEST_CASE("BuildPersistedPanes keeps order and focus, and marks panes that must not be saved (#2898)") {
    std::vector<GridPane> panes(2);
    panes[0].id = "p1";
    panes[0].title = "One";
    panes[0].backendKey = "Jira";
    panes[0].viewId = "v1";
    panes[1].id = "p2";
    const PersistentPanesFile image = SmatchetGridPaneWindows::BuildPersistedPanes(panes, "p2", false, false);
    REQUIRE(image.Panes.size() == 2u);
    CHECK(image.Panes[0].Id == "p1");
    CHECK(image.Panes[0].Title == "One");
    CHECK(image.Panes[0].BackendKey == "Jira");
    CHECK(image.Panes[0].ViewId == "v1");
    CHECK(image.Panes[1].Id == "p2");
    CHECK(image.FocusedPaneId == "p2");
    CHECK_FALSE(image.FromUnreadableFile);
    CHECK(SmatchetGridPaneWindows::BuildPersistedPanes(panes, "p2", true, false).FromUnreadableFile);
    CHECK(SmatchetGridPaneWindows::BuildPersistedPanes(panes, "p2", false, true).FromUnreadableFile);
}

using SmatchetGridPaneWindows::detail::CarryPickedView;
using SmatchetGridPaneWindows::detail::GiveViewToPendingPane;
using SmatchetGridPaneWindows::detail::OweRefreshToPendingPane;
using SmatchetGridPaneWindows::detail::PendingRefresh;
using SmatchetGridPaneWindows::detail::ViewIsForRequestedPane;

TEST_CASE("A view picked before a requested pane exists goes to that pane (#3525)") {
    std::vector<GridPane> panes = {MakePane("main", "Jira", "v1"), MakePane("gh", "GitHub", "g1")};
    PaneAddRequest request;
    CHECK_FALSE(ViewIsForRequestedPane(request, "")); // no request at all
    request.sourceId = "main";
    CHECK_FALSE(ViewIsForRequestedPane(request, ""));
    CHECK(GiveViewToPendingPane(panes, "main", request, false, "v2", "Jira"));
    CHECK(request.targetViewId == "v2");
    CHECK(request.targetViewRun == PaneViewRun::Changed);
    CHECK(panes[0].viewId == "v1");
    CHECK(panes[0].viewRunOwed == PaneViewRun::None);
    CHECK(ViewIsForRequestedPane(request, "v2"));
    CHECK_FALSE(ViewIsForRequestedPane(request, "v1"));

    std::unordered_map<std::string, ViewWorkspaceState> buckets;
    for (const char* id : {"v1", "v2"}) {
        ViewDefinition view;
        view.Id = id;
        buckets["Jira"].Views.push_back(view);
    }
    std::string focused = "main";
    SmatchetGridPaneWindows::detail::ApplyPaneAddAndCloseRequestsCore(panes, focused, request, buckets);
    REQUIRE(panes.size() == 3u);
    CHECK(panes[2].viewId == "v2");
    CHECK(panes[2].viewRunOwed == PaneViewRun::Changed);
    CHECK(panes[0].viewId == "v1");
    CHECK_FALSE(ViewIsForRequestedPane(request, "v2")); // the request is used up
}

TEST_CASE("A view picked before a requested pane exists stays with its own tracker (#3525)") {
    std::vector<GridPane> panes = {MakePane("main", "Jira", "v1"), MakePane("gh", "GitHub", "g1")};
    PaneAddRequest toOther;
    toOther.sourceId = "main";
    toOther.targetBackendKey = "GitHub";
    toOther.targetViewId = "g1";
    CHECK_FALSE(GiveViewToPendingPane(panes, "main", toOther, false, "v2", "Jira"));
    CHECK(toOther.targetViewId == "g1");
    CHECK(panes[0].viewId == "v1");

    PaneAddRequest ofOther;
    ofOther.sourceId = "gh"; // the new pane is on the tracker of its source
    CHECK_FALSE(GiveViewToPendingPane(panes, "main", ofOther, false, "v2", "Jira"));
    CHECK(ofOther.targetViewId.empty());

    PaneAddRequest noSource;
    noSource.sourceId = "closed since"; // the host duplicates the first pane then
    CHECK(GiveViewToPendingPane(panes, "main", noSource, false, "v2", "Jira"));
    CHECK(noSource.targetViewId == "v2");
}

TEST_CASE("A view picked while the focus is moving goes to the pane that gets it (#3525)") {
    std::vector<GridPane> panes = {MakePane("main", "Jira", "v1"), MakePane("pane-2", "Jira", "v1"),
                                   MakePane("gh", "GitHub", "g1")};
    PaneAddRequest none;
    CHECK_FALSE(GiveViewToPendingPane(panes, "pane-2", none, false, "v2", "Jira")); // nothing is moving
    CHECK(panes[1].viewId == "v1");
    CHECK(GiveViewToPendingPane(panes, "pane-2", none, true, "v2", "Jira"));
    CHECK(panes[1].viewId == "v2");
    CHECK(panes[1].viewRunOwed == PaneViewRun::Changed);
    CHECK(panes[0].viewId == "v1");
    CHECK_FALSE(GiveViewToPendingPane(panes, "gh", none, true, "v2", "Jira")); // another tracker's pane
    CHECK(panes[2].viewId == "g1");
    CHECK_FALSE(GiveViewToPendingPane(panes, "gone", none, true, "v2", "Jira"));
    CHECK_FALSE(GiveViewToPendingPane(panes, "pane-2", none, true, "", "Jira"));
    CHECK(panes[1].viewId == "v2");
    std::vector<GridPane> empty;
    CHECK_FALSE(GiveViewToPendingPane(empty, "main", none, true, "v2", "Jira"));
}

TEST_CASE("A view of the tracker being left goes to the pane being left (#3525)") {
    std::vector<GridPane> panes = {MakePane("main", "Jira", "v1"), MakePane("gh", "GitHub", "g1")};
    panes[0].focused = true; // the last frame was drawn with it
    PaneAddRequest none;
    CHECK(GiveViewToPendingPane(panes, "gh", none, true, "v2", "Jira"));
    CHECK(panes[0].viewId == "v2");
    CHECK(panes[0].viewRunOwed == PaneViewRun::Changed);
    CHECK(panes[1].viewId == "g1");
    CHECK(panes[1].viewRunOwed == PaneViewRun::None);
}

TEST_CASE("A view command does not change the view of a pane opened for links or on another site (#3525)") {
    std::vector<GridPane> panes = {MakePane("main", "Jira", "v1"), MakePane("pane-2", "Jira", "v1")};
    PaneAddRequest links;
    links.sourceId = "main";
    links.targetViewId = "links";
    links.viewIsFixed = true;
    PaneAddRequest site;
    site.sourceId = "main";
    site.targetViewId = "links";
    site.targetJiraDomain = "https://other.example.com";
    for (PaneAddRequest* const request : {&links, &site}) {
        CHECK_FALSE(GiveViewToPendingPane(panes, "main", *request, false, "v2", "Jira"));
        CHECK(request->targetViewId == "links");
        CHECK(request->targetViewRun == PaneViewRun::None);
        CHECK(panes[0].viewId == "v1");
    }
    // With the focus moving as well, the pane that gets it first takes the view.
    CHECK(GiveViewToPendingPane(panes, "pane-2", links, true, "v2", "Jira"));
    CHECK(links.targetViewId == "links");
    CHECK(panes[1].viewId == "v2");
}

TEST_CASE("A refresh asked for while the focus is moving goes to the pane that shows the view (#3525)") {
    std::vector<GridPane> panes = {MakePane("main", "Jira", "v1"), MakePane("pane-2", "Jira", "v2")};
    panes[0].focused = true;
    PaneAddRequest none;
    CHECK(OweRefreshToPendingPane(panes, "pane-2", none, false, "v2", "Jira", PaneViewRun::Full) ==
          PendingRefresh::NoPendingPane);
    CHECK(OweRefreshToPendingPane(panes, "pane-2", none, true, "v2", "Jira", PaneViewRun::Full) ==
          PendingRefresh::Owed);
    CHECK(panes[1].viewRunOwed == PaneViewRun::Full);
    CHECK(OweRefreshToPendingPane(panes, "pane-2", none, true, "v2", "Jira", PaneViewRun::Changed) ==
          PendingRefresh::Owed);
    CHECK(panes[1].viewRunOwed == PaneViewRun::Full); // a plain refresh does not weaken it
    CHECK(panes[0].viewRunOwed == PaneViewRun::None);
    CHECK(OweRefreshToPendingPane(panes, "pane-2", none, true, "v1", "Jira", PaneViewRun::Changed) ==
          PendingRefresh::Owed);
    CHECK(panes[0].viewRunOwed == PaneViewRun::Changed); // the active view is still the left pane's

    // The script picked v3 for pane-3 and moved on to pane-2 before pane-3 had the focus.
    panes.push_back(MakePane("pane-3", "Jira", "v3"));
    panes[0].viewRunOwed = PaneViewRun::None;
    panes[1].viewRunOwed = PaneViewRun::None;
    CHECK(OweRefreshToPendingPane(panes, "pane-2", none, true, "v3", "Jira", PaneViewRun::Full) ==
          PendingRefresh::Owed);
    CHECK(panes[2].viewRunOwed == PaneViewRun::Full);
    // No pane shows the view: handled all the same, so the pane being left does not run it.
    CHECK(OweRefreshToPendingPane(panes, "pane-2", none, true, "v4", "Jira", PaneViewRun::Changed) ==
          PendingRefresh::NotShown);
    CHECK(OweRefreshToPendingPane(panes, "pane-2", none, true, "v2", "GitHub", PaneViewRun::Changed) ==
          PendingRefresh::NotShown);
    CHECK(panes[0].viewRunOwed == PaneViewRun::None);
    CHECK(panes[1].viewRunOwed == PaneViewRun::None);
    // The focus was set to the pane that has it already: a plain sync reaches it.
    CHECK(OweRefreshToPendingPane(panes, "main", none, true, "v1", "Jira", PaneViewRun::Changed) ==
          PendingRefresh::NoPendingPane);

    PaneAddRequest request;
    request.sourceId = "main";
    CHECK(OweRefreshToPendingPane(panes, "main", request, false, "v1", "Jira", PaneViewRun::Full) ==
          PendingRefresh::NoPendingPane);
    CHECK(GiveViewToPendingPane(panes, "main", request, false, "v3", "Jira"));
    CHECK(OweRefreshToPendingPane(panes, "main", request, false, "v3", "Jira", PaneViewRun::Full) ==
          PendingRefresh::Owed);
    CHECK(request.targetViewRun == PaneViewRun::Full);
}

TEST_CASE("A second pane request keeps the view picked for the first (#3525)") {
    std::vector<GridPane> panes = {MakePane("main", "Jira", "v1"), MakePane("gh", "GitHub", "g1")};
    PaneAddRequest pending;
    pending.sourceId = "main";
    PaneAddRequest next = pending;
    CarryPickedView(panes, "main", pending, next); // nothing was picked
    CHECK(next.targetViewId.empty());
    REQUIRE(GiveViewToPendingPane(panes, "main", pending, false, "v2", "Jira"));
    CarryPickedView(panes, "main", pending, next);
    CHECK(next.targetViewId == "v2");
    CHECK(next.targetViewRun == PaneViewRun::Changed);
    CHECK(panes[0].viewId == "v1");

    // The next pane has a view or a tracker of its own: the focused pane follows the active view, with its rows.
    PaneAddRequest ownView;
    ownView.sourceId = "main";
    ownView.targetViewId = "v3";
    CarryPickedView(panes, "main", pending, ownView);
    CHECK(ownView.targetViewId == "v3");
    CHECK(ownView.targetViewRun == PaneViewRun::None);
    CHECK(panes[0].viewId == "v2");
    CHECK(panes[0].viewRunOwed == PaneViewRun::Changed);

    panes[0] = MakePane("main", "Jira", "v1");
    PaneAddRequest otherTracker;
    otherTracker.sourceId = "main";
    otherTracker.targetBackendKey = "GitHub";
    CarryPickedView(panes, "main", pending, otherTracker);
    CHECK(otherTracker.targetViewId.empty());
    CHECK(panes[0].viewId == "v2");
    CHECK(panes[0].viewRunOwed == PaneViewRun::Changed);
}
