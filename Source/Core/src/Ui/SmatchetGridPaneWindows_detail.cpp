// SmatchetGridPaneWindows_detail — pure, ImGui-free pane-management core
// (multi-grid-tabs Slice 2, ADR-0018). Split out of SmatchetGridPaneWindows.cpp
// so bucket-A tests (tests/Core/GridPaneRequests.test.cpp) cover the close/add/
// focus-reassignment invariants without linking the UI session TU — the same
// seam pattern as SmatchetGridHeaderUi_detail.cpp.

#include "SmatchetGridPaneWindows.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace SmatchetGridPaneWindows {

PersistentPanesFile BuildPersistedPanes(const std::vector<GridPane>& panes, const std::string& focusedPaneId,
                                        bool panesFromUnreadableFile, bool viewsFromUnreadableFile) {
    PersistentPanesFile disk;
    disk.FromUnreadableFile = panesFromUnreadableFile || viewsFromUnreadableFile;
    disk.FocusedPaneId = focusedPaneId;
    disk.Panes.reserve(panes.size());
    for (const auto& pane : panes) {
        GridPaneDescriptor desc;
        desc.Id = pane.id;
        desc.Title = pane.title;
        desc.BackendKey = pane.backendKey;
        desc.ViewId = pane.viewId;
        disk.Panes.push_back(std::move(desc));
    }
    return disk;
}

std::string GenerateUniquePaneId(const std::vector<GridPane>& panes) {
    for (int n = 2;; ++n) {
        const std::string candidate = "pane-" + std::to_string(n);
        bool taken = false;
        for (const auto& pane : panes) {
            if (pane.id == candidate) {
                taken = true;
                break;
            }
        }
        if (!taken) {
            return candidate;
        }
    }
}

std::string NextPaneId(const std::vector<GridPane>& panes, const std::string& currentId) {
    if (panes.empty()) {
        return std::string();
    }
    for (size_t i = 0; i < panes.size(); ++i) {
        if (panes[i].id == currentId) {
            return panes[(i + 1) % panes.size()].id;
        }
    }
    return panes.front().id; // current not found → safe fallback to the first pane.
}

std::string PrevPaneId(const std::vector<GridPane>& panes, const std::string& currentId) {
    if (panes.empty()) {
        return std::string();
    }
    for (size_t i = 0; i < panes.size(); ++i) {
        if (panes[i].id == currentId) {
            return panes[(i + panes.size() - 1) % panes.size()].id;
        }
    }
    return panes.front().id;
}

namespace detail {

namespace {

/// The pane that had the keyboard most recently; the first pane when none has had it. `panes` is not empty.
const std::string& LastUsedPaneId(const std::vector<GridPane>& panes) {
    return std::max_element(panes.begin(), panes.end(),
                            [](const GridPane& a, const GridPane& b) { return a.keyboardOrder < b.keyboardOrder; })
        ->id;
}

} // namespace

void NotePaneKeyboard(std::vector<GridPane>& panes, const std::string& paneId) {
    GridPane* holder = nullptr;
    std::uint64_t newestOther = 0;
    for (auto& pane : panes) {
        if (pane.id == paneId) {
            holder = &pane;
        } else {
            newestOther = std::max(newestOther, pane.keyboardOrder);
        }
    }
    if (holder != nullptr && holder->keyboardOrder <= newestOther) {
        holder->keyboardOrder = newestOther + 1;
    }
}

std::string ResolveNewPaneView(const std::string& backendKey, const std::string& requestedViewId,
                               const std::unordered_map<std::string, ViewWorkspaceState>& viewBuckets) {
    const auto it = viewBuckets.find(backendKey);
    if (it == viewBuckets.end() || it->second.Views.empty()) {
        return std::string();
    }
    const ViewWorkspaceState& ws = it->second;
    if (!requestedViewId.empty()) {
        const auto found = std::find_if(ws.Views.begin(), ws.Views.end(),
                                        [&](const ViewDefinition& v) { return v.Id == requestedViewId; });
        if (found != ws.Views.end()) {
            return requestedViewId;
        }
    }
    if (!ws.ActiveViewId.empty()) {
        return ws.ActiveViewId;
    }
    return ws.Views.front().Id;
}

PaneRequestApplyOutcome
ApplyPaneAddAndCloseRequestsCore(std::vector<GridPane>& panes, std::string& focusedPaneId, PaneAddRequest& addRequest,
                                 const std::unordered_map<std::string, ViewWorkspaceState>& viewBuckets) {
    PaneRequestApplyOutcome outcome;

    // Close sweep — windows whose tab X was clicked wrote pane.open = false.
    // Min-1 invariant: never let the sweep empty the vector. The survivor keeps
    // its OWN identity (viewId/backendKey untouched); the focus hand-over is
    // REPORTED via FocusReassigned so the host replays it as a real focus switch
    // (review HIGH-2 — silently moving focus left the survivor's saved view
    // inactive and the steady-state sync then rebound it to the closed pane's view).
    for (size_t i = 0; i < panes.size();) {
        if (!panes[i].open && panes.size() > 1) {
            const bool wasFocused = (panes[i].id == focusedPaneId);
            ClosedPaneDescriptor closed;
            closed.backendKey = panes[i].backendKey;
            closed.viewId = panes[i].viewId;
            closed.title = panes[i].title;
            closed.titleOverridden = panes[i].titleOverridden;
            outcome.Closed.push_back(std::move(closed));
            panes.erase(panes.begin() + static_cast<std::ptrdiff_t>(i));
            if (wasFocused) {
                focusedPaneId = LastUsedPaneId(panes);
                outcome.FocusReassigned = true;
            }
            outcome.Changed = true;
        } else {
            panes[i].open = true; // re-arm the survivor (covers the last-pane case)
            ++i;
        }
    }

    // "+" request — create a new pane from the source. Same-backend: duplicates
    // backend/view/snapshot (cheap shared_ptr copy) — unless the picker named a DIFFERENT
    // saved view of that backend, in which case the new pane opens on that view and starts
    // from an empty snapshot (a copy of the source's rows would be the wrong view's data,
    // #2170), or the request switched the Jira site (#2444). Cross-backend: sets the target
    // backend + resolves a view; NO snapshot inherit (different data).
    if (!addRequest.sourceId.empty()) {
        const GridPane* src = FindGridPaneById(panes, addRequest.sourceId);
        if (src == nullptr) {
            src = &panes.front();
        }
        GridPane dup;
        dup.id = GenerateUniquePaneId(panes);
        dup.title = src->title;
        // Inherit the source pane's LIVE dock node so the new window opens as a TAB next to
        // the pane whose "+" was clicked — following the source even after the user has
        // dragged it somewhere else. 0 (source floating / never drawn) means "no hand-off":
        // ImGui cannot tab a window into a node that does not exist, so the new pane falls
        // back to its own first-use placement. Plain ImGuiID-by-value keeps this core
        // ImGui-free. Tab selection is forced for a few frames because docking alone leaves
        // the new tab behind its sibling (imgui #2304).
        dup.pendingDockId = src->lastDockId;
        dup.selectTabFrames = 4;
        const bool crossBackend =
            !addRequest.targetBackendKey.empty() && addRequest.targetBackendKey != src->backendKey;
        if (crossBackend) {
            dup.backendKey = addRequest.targetBackendKey;
            dup.viewId = ResolveNewPaneView(addRequest.targetBackendKey, addRequest.targetViewId, viewBuckets);
        } else {
            dup.backendKey = src->backendKey;
            dup.viewId = src->viewId;
            if (!addRequest.targetViewId.empty() && addRequest.targetViewId != src->viewId) {
                // Resolve through the bucket so an id the picker offered but which has since
                // been deleted falls back the same way a cross-backend request does; an absent
                // bucket (empty result) keeps the plain duplicate.
                const std::string resolved = ResolveNewPaneView(src->backendKey, addRequest.targetViewId, viewBuckets);
                if (!resolved.empty()) {
                    dup.viewId = resolved;
                }
            }
            // A Jira site switch (#2444) leaves the source's rows on the previous site.
            if (dup.viewId == src->viewId && addRequest.targetJiraDomain.empty()) {
                dup.ticketsSnapshot = src->ticketsSnapshot;
                dup.snapshotRevision = src->snapshotRevision;
                dup.snapshotCacheKey = src->snapshotCacheKey;
            }
        }
        if (!addRequest.targetTitle.empty()) {
            // A reopened tab keeps the label the user gave it; without the flag the steady-state
            // view-name sync would overwrite it on the first frame.
            dup.title = addRequest.targetTitle;
            dup.titleOverridden = true;
        }
        dup.viewRunOwed = addRequest.targetViewRun;
        outcome.CreatedPaneId = dup.id;
        panes.push_back(dup); // invalidates `src` — done reading it above
        focusedPaneId = panes.back().id;
        outcome.FocusReassigned = true;
        addRequest = PaneAddRequest{};
        outcome.Changed = true;
    }

    return outcome;
}

bool ViewIsForRequestedPane(const PaneAddRequest& addRequest, const std::string& viewId) {
    return !addRequest.sourceId.empty() && !viewId.empty() && addRequest.targetViewId == viewId;
}

namespace {

/// The tracker the requested pane opens on. A request whose source is gone duplicates the first pane.
const std::string& RequestedBackend(const std::vector<GridPane>& panes, const PaneAddRequest& request) {
    if (!request.targetBackendKey.empty()) {
        return request.targetBackendKey;
    }
    const GridPane* const source = FindGridPaneById(panes, request.sourceId);
    return (source != nullptr ? *source : panes.front()).backendKey;
}

/// The pane the focus is leaving: the one the last frame was drawn with. Null when there is none.
GridPane* PaneBeingLeft(std::vector<GridPane>& panes, const std::string& focusedPaneId) {
    const auto it = std::find_if(panes.begin(), panes.end(), [&focusedPaneId](const GridPane& pane) {
        return pane.focused && pane.id != focusedPaneId;
    });
    return it == panes.end() ? nullptr : &*it;
}

bool TakesPickedView(const std::vector<GridPane>& panes, const PaneAddRequest& request,
                     const std::string& viewsBackendKey) {
    // A request that switches the Jira site, or opens dropped links, names the view it is for.
    return !request.sourceId.empty() && !request.viewIsFixed && request.targetJiraDomain.empty() &&
           PaneViewSelfRepairAllowed(RequestedBackend(panes, request), viewsBackendKey);
}

/// A later plain run must not weaken a full one that is still owed.
void Owe(PaneViewRun& owed, PaneViewRun run) {
    if (owed != PaneViewRun::Full) {
        owed = run;
    }
}

} // namespace

bool GiveViewToPendingPane(std::vector<GridPane>& panes, const std::string& focusedPaneId, PaneAddRequest& addRequest,
                           bool focusReassigned, const std::string& viewId, const std::string& viewsBackendKey) {
    if (panes.empty() || viewId.empty()) {
        return false;
    }
    if (TakesPickedView(panes, addRequest, viewsBackendKey)) {
        addRequest.targetViewId = viewId;
        Owe(addRequest.targetViewRun, PaneViewRun::Changed);
        return true;
    }
    if (!focusReassigned) {
        return false;
    }
    for (GridPane* const pane : {FindGridPaneById(panes, focusedPaneId), PaneBeingLeft(panes, focusedPaneId)}) {
        if (pane != nullptr && PaneViewSelfRepairAllowed(pane->backendKey, viewsBackendKey)) {
            pane->viewId = viewId;
            Owe(pane->viewRunOwed, PaneViewRun::Changed);
            return true;
        }
    }
    return false;
}

PendingRefresh OweRefreshToPendingPane(std::vector<GridPane>& panes, const std::string& focusedPaneId,
                                       PaneAddRequest& addRequest, bool focusReassigned, const std::string& viewId,
                                       const std::string& viewsBackendKey, PaneViewRun run) {
    if (addRequest.targetViewRun != PaneViewRun::None && ViewIsForRequestedPane(addRequest, viewId)) {
        Owe(addRequest.targetViewRun, run);
        return PendingRefresh::Owed;
    }
    GridPane* const left = focusReassigned ? PaneBeingLeft(panes, focusedPaneId) : nullptr;
    if (left == nullptr) {
        return PendingRefresh::NoPendingPane; // no other pane is involved: a sync reaches the pane that has the focus
    }
    std::vector<GridPane*> candidates = {FindGridPaneById(panes, focusedPaneId), left};
    for (GridPane& pane : panes) {
        candidates.push_back(&pane); // a script can have picked the view for a pane and moved on from it
    }
    for (GridPane* const pane : candidates) {
        if (pane != nullptr && pane->viewId == viewId && PaneViewSelfRepairAllowed(pane->backendKey, viewsBackendKey)) {
            Owe(pane->viewRunOwed, run);
            return PendingRefresh::Owed;
        }
    }
    return PendingRefresh::NotShown; // a sync would run its query in the pane being left
}

void CarryPickedView(std::vector<GridPane>& panes, const std::string& focusedPaneId, const PaneAddRequest& pending,
                     PaneAddRequest& next) {
    if (panes.empty() || pending.sourceId.empty() || pending.targetViewRun == PaneViewRun::None) {
        return;
    }
    const std::string& backend = RequestedBackend(panes, pending);
    if (next.targetViewId.empty() && RequestedBackend(panes, next) == backend) {
        next.targetViewId = pending.targetViewId;
        next.targetViewRun = pending.targetViewRun;
        return;
    }
    GridPane* const focused = FindGridPaneById(panes, focusedPaneId);
    if (focused != nullptr && focused->backendKey == backend) {
        focused->viewId = pending.targetViewId;
        Owe(focused->viewRunOwed, pending.targetViewRun);
    }
}

void PushClosedPanes(std::vector<ClosedPaneDescriptor>& stack, const std::vector<ClosedPaneDescriptor>& closed) {
    for (const ClosedPaneDescriptor& c : closed) {
        stack.push_back(c);
        if (stack.size() > kClosedPaneStackCap) {
            stack.erase(stack.begin());
        }
    }
}

bool PopClosedPane(std::vector<ClosedPaneDescriptor>& stack, ClosedPaneDescriptor& out) {
    if (stack.empty()) {
        return false;
    }
    out = std::move(stack.back());
    stack.pop_back();
    return true;
}

bool PaneViewSelfRepairAllowed(const std::string& paneBackendKey, const std::string& cfgBackendKey) {
    // Empty pane key = pre-bootstrap placeholder pane — repair allowed (Pillar 3).
    // Otherwise only a pane in the currently-loaded backend bucket may have its
    // viewId rebound; a cross-backend pane's viewId is valid in its own bucket
    // (review HIGH-1 — the unconditional repair clobbered it every frame and the
    // debounced persist made the loss durable).
    return paneBackendKey.empty() || paneBackendKey == cfgBackendKey;
}

unsigned int ResolveExtraPaneDockTarget(unsigned int& pendingDockId, unsigned int liveCentralNodeId,
                                        bool layoutResetSettling) {
    if (layoutResetSettling) {
        // The reset owns the placement for the whole settle window. Drop any "+" hand-off
        // unconditionally: the tree rebuild destroyed that source node, and docking into a
        // dead id mints an orphan root node rather than failing (SmatchetDockNodeIds.h).
        // Re-force the central node EVERY frame — the freshly loaded node is not
        // LastFrameAlive on the reset frame, so a single write is silently dropped by
        // ImGui's liveness guard. A 0 here (node not live yet) simply forces nothing this
        // frame; the caller re-asks next frame, still inside the settle window.
        pendingDockId = 0;
        return liveCentralNodeId;
    }
    if (pendingDockId != 0) {
        const unsigned int target = pendingDockId;
        pendingDockId = 0; // consume-once — from here the user owns the placement
        return target;
    }
    return 0;
}

PaneColumnsSource ChoosePaneColumnsSource(const std::string& paneViewId, const std::string& resolvedViewId,
                                          const std::string& activeViewId, bool cachedColumnsValid,
                                          const std::string& cachedColumnsViewId) {
    // Strict ownership: resolvePaneView may hand back the ACTIVE view as a render
    // fallback for a cross-backend pane (its own bucket isn't loaded) — that view is
    // only "the pane's own" when the ids match exactly (empty pane id never owns).
    const bool viewIsPanesOwn = !paneViewId.empty() && resolvedViewId == paneViewId;
    if (viewIsPanesOwn) {
        return (paneViewId == activeViewId) ? PaneColumnsSource::SharedActive : PaneColumnsSource::OwnViewBuild;
    }
    // Unresolvable own view: keep the column set captured while it WAS resolvable. Frozen
    // until refocus reloads the pane's bucket. The cold-start hole (no session capture after a
    // restart) is closed by the pane context's resolvedOwnView upgrade in
    // SmatchetUI::resolvePaneColumns. Per-pane catalog VALUE routing now lands via
    // ChoosePaneCatalogSource + resolvePaneCatalog (per-context catalog population fetches the
    // pane's own backend catalog into GridLiveContext::fieldCatalog); the names only a backend's
    // Reader knows are asked of the drawing pane's backend (ResolveDrawingPaneDisplayValue).
    if (cachedColumnsValid && !paneViewId.empty() && cachedColumnsViewId == paneViewId) {
        return PaneColumnsSource::CachedFrozen;
    }
    return PaneColumnsSource::SharedFallback;
}

bool ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource source, const std::string& paneViewId,
                                           const std::string& ownResolvedViewId) {
    return source == PaneColumnsSource::SharedFallback && !paneViewId.empty() && ownResolvedViewId == paneViewId;
}

PaneCatalogSource ChoosePaneCatalogSource(bool paneFocused, bool paneCatalogPopulated) {
    // Focused pane is the focused context — its catalog IS the shared focused catalog, so
    // there is nothing to route. A non-focused pane routes to its OWN catalog only once
    // populated; until then the shared focused catalog is the safe (unchanged) fallback.
    if (paneFocused || !paneCatalogPopulated) {
        return PaneCatalogSource::SharedFocused;
    }
    return PaneCatalogSource::OwnContext;
}

} // namespace detail

} // namespace SmatchetGridPaneWindows
