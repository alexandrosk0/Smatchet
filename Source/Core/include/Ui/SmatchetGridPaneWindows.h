#pragma once

// Pane-window host helpers (multi-grid-tabs Slice 2, plan item 15, ADR-0018).
// The drawing entry point is SmatchetUI::drawGridPaneWindows (declared in
// SmatchetUI.h, defined in SmatchetGridPaneWindows.cpp — it needs SmatchetUI
// members: ViewState, gridFrameCtx_, the re-entrant drawActiveProjectWindow).
// This header exposes the deterministic, ImGui-free pane-management helpers so
// bucket-A tests can cover bootstrap/persist/add/close without a UI loop.
// Slice 3 (plan item 17): EVERY VISIBLE pane is live — drawActiveProjectWindow
// stamps visibility into AppController::EnsurePaneContextLive per pane per frame,
// non-focused visible panes kick their own (config, views) sync, and hidden panes'
// contexts retire after a grace window (AppController::TickAllContexts). The host
// still routes the FOCUSED pane's view/backend swap through the existing sync
// chokepoint (focused-context delegators, ADR-0018).

#include "ConfigManager.h"
#include "GridPane.h"

#include <string>
#include <unordered_map>
#include <vector>

class AppController;
class Views;
struct UiDrawSession;

namespace SmatchetGridPaneWindows {

/// One-time bootstrap of d.gridPanes from smatchet_panes.json (via
/// ConfigManager::LoadPanesOrBootstrap). No-op until d.cfgInitialized; idempotent.
void EnsurePanesLoaded(UiDrawSession& d);

/// Serialize d.gridPanes + d.focusedPaneId back to smatchet_panes.json.
/// Queues the save. `viewsFromUnreadableFile` is Views::IsFromUnreadableFile of the session's views.
void PersistPanes(const UiDrawSession& d, bool viewsFromUnreadableFile);

/// The file image PersistPanes saves. It is marked as never to be written when the panes, or the views they name, are
/// defaults because their file could not be read (#2898): panes rebound to default views would replace the user's.
PersistentPanesFile BuildPersistedPanes(const std::vector<GridPane>& panes, const std::string& focusedPaneId,
                                        bool panesFromUnreadableFile, bool viewsFromUnreadableFile);

/// Arm the debounced panes save (mirrors MarkPrefsDirty — ~500 ms window).
void MarkPanesDirty(UiDrawSession& d);

/// Flush the debounced save when due. Called once per frame by the host.
void DrainPanesSaveIfDue(UiDrawSession& d, bool viewsFromUnreadableFile);

/// Writes a panes save that is still waiting for its window, at exit. Does nothing when none is pending. Never throws.
void FlushPanesSave(UiDrawSession& d, bool viewsFromUnreadableFile);

/// "pane-N" id not colliding with any existing pane id.
std::string GenerateUniquePaneId(const std::vector<GridPane>& panes);

/// Next pane id after `currentId` in render order, wrapping past the end (multi-grid
/// Slice 4 — drives `pane.next`). Empty panes → empty string; `currentId` not found →
/// the first pane's id (a safe focus fallback). Pure so bucket-A covers the wrap.
std::string NextPaneId(const std::vector<GridPane>& panes, const std::string& currentId);

/// Previous pane id before `currentId` in render order, wrapping past the front
/// (drives `pane.prev`). Same empty / not-found semantics as NextPaneId.
std::string PrevPaneId(const std::vector<GridPane>& panes, const std::string& currentId);

/// Apply the deferred "+" (duplicate source pane) and close-X requests AFTER the
/// window loop — never mutates gridPanes mid-iteration; at least one pane always
/// survives a close sweep. Returns true when the pane set changed. Sets
/// d.gridPaneFocusReassigned when it moved focusedPaneId (review HIGH-2: the host
/// must replay the reassignment as a real focus switch next frame so the new
/// focused pane's saved view gets activated).
bool ApplyPaneAddAndCloseRequests(AppController& app, UiDrawSession& d,
                                  const std::unordered_map<std::string, ViewWorkspaceState>& viewBuckets);

// Pure, ImGui-free request-application core (SmatchetGridPaneWindows_detail.cpp)
// so bucket-A tests cover the close/add/focus-reassignment invariants without a
// UI loop (mirrors the SmatchetGridHeaderUi_detail pattern).
namespace detail {

struct PaneRequestApplyOutcome {
    bool Changed = false;         ///< Pane set mutated (close applied or pane added).
    bool FocusReassigned = false; ///< focusedPaneId moved by the host (not by window focus).
    /// Id of the pane minted by this call, empty when none was. Reported because pane ids are
    /// RECYCLED (`GenerateUniquePaneId` returns the lowest unused id), so a new pane can inherit
    /// a closed pane's owned-ticket-id tombstone and be denied its cold-start seed. The wrapper
    /// clears that history; the core stays pure and just names the pane.
    std::string CreatedPaneId;
    /// The panes the close sweep erased this call, in sweep order, for the host's reopen stack.
    std::vector<ClosedPaneDescriptor> Closed;
};

/// Resolve the view id for a new pane on `backendKey`. Resolution order:
/// requestedViewId (if valid in the bucket) → backend ActiveViewId → first view
/// in bucket → empty string (caller falls back to steady-state view resolve).
/// Pure — takes already-loaded buckets; no disk I/O or ConfigManager calls.
std::string ResolveNewPaneView(const std::string& backendKey, const std::string& requestedViewId,
                               const std::unordered_map<std::string, ViewWorkspaceState>& viewBuckets);

/// The body of ApplyPaneAddAndCloseRequests on bare data: close sweep (min-1
/// invariant, survivor keeps ITS OWN identity — the focus hand-over is reported,
/// never resolved here) + the "+" duplicate request (consumes addRequest.sourceId).
/// viewBuckets is used to resolve the new pane's view when targetBackendKey is
/// non-empty (cross-backend create); pass an empty map when targetBackendKey is
/// always empty (Slice 1 write sites; Slice 2 threads the real buckets through).
PaneRequestApplyOutcome
ApplyPaneAddAndCloseRequestsCore(std::vector<GridPane>& panes, std::string& focusedPaneId, PaneAddRequest& addRequest,
                                 const std::unordered_map<std::string, ViewWorkspaceState>& viewBuckets);

/// True when `viewId` is meant for the pane `addRequest` is about to open, so the focused pane keeps its own view.
/// Pure.
bool ViewIsForRequestedPane(const PaneAddRequest& addRequest, const std::string& viewId);

/// A view was picked while the focus is on its way to another pane: a pane is requested and not made yet
/// (`addRequest`), or the focus was moved and the host has not replayed it (`focusReassigned`). The pane that is about
/// to have the focus takes the view and owes a run of it, because the replay activates that pane's own view and would
/// drop the pick (#3525). When it shows another tracker than `viewsBackendKey`, whose view this is, the pane being left
/// takes the view instead. True when a pane took it, so the caller must not sync. False when nothing is pending, or
/// only a request that cannot take the view: the focused pane follows the active view then, as always. Pure.
bool GiveViewToPendingPane(std::vector<GridPane>& panes, const std::string& focusedPaneId, PaneAddRequest& addRequest,
                           bool focusReassigned, const std::string& viewId, const std::string& viewsBackendKey);

/// What became of a refresh asked for while the focus may be moving.
enum class PendingRefresh {
    NoPendingPane, ///< the focus stays where it is
    Owed,          ///< a pane runs the view's query as soon as it can
    NotShown       ///< no pane shows the view, so nothing runs
};

/// A refresh of the active view was asked for while the focus is on its way to another pane: the pane that shows
/// `viewId` owes the run, the one about to have the focus first. The caller syncs only on NoPendingPane: when no pane
/// shows the view, a sync would run its query in the pane being left. Pure.
PendingRefresh OweRefreshToPendingPane(std::vector<GridPane>& panes, const std::string& focusedPaneId,
                                       PaneAddRequest& addRequest, bool focusReassigned, const std::string& viewId,
                                       const std::string& viewsBackendKey, PaneViewRun run);

/// `next` is about to replace `pending`, a request that has not been applied. A view a command picked for the pending
/// pane goes on to the next one, unless that names its own view or another tracker: then the focused pane takes it,
/// because it follows the active view. Pure.
void CarryPickedView(std::vector<GridPane>& panes, const std::string& focusedPaneId, const PaneAddRequest& pending,
                     PaneAddRequest& next);

/// Records that `paneId`'s window has the keyboard, so it counts as the most recently used pane. An unknown id
/// changes nothing. Pure.
void NotePaneKeyboard(std::vector<GridPane>& panes, const std::string& paneId);

/// Records the panes a close sweep erased on the reopen stack (newest last), dropping the oldest entry
/// once the stack holds kClosedPaneStackCap. Pure.
void PushClosedPanes(std::vector<ClosedPaneDescriptor>& stack, const std::vector<ClosedPaneDescriptor>& closed);

/// Pops the newest closed pane into `out`; false (and `out` untouched) when the stack is empty. Pure.
bool PopClosedPane(std::vector<ClosedPaneDescriptor>& stack, ClosedPaneDescriptor& out);

/// True when a dangling pane.viewId may be self-repaired to the active view: only
/// when the pane belongs to the currently-loaded (focused) backend bucket. A
/// cross-backend pane's viewId is valid in its OWN bucket and must never be
/// rebound while another backend is focused (review HIGH-1). Empty pane key =
/// pre-bootstrap placeholder — repair allowed (Pillar 3).
bool PaneViewSelfRepairAllowed(const std::string& paneBackendKey, const std::string& cfgBackendKey);

/// Dock placement for ONE extra (non-bootstrap) pane this frame — the node id the caller must
/// force via SetNextWindowDockID, or 0 to leave the placement alone. Pure so bucket-A covers
/// the layout-reset rescue without a UI loop.
/// `layoutResetSettling` (UiDrawSession::layoutForceDefaultsFrames > 0): an extra pane's
/// "###GridPane:<id>" window is absent from both the default-layout ini and the layout-key
/// table, so the reset's two re-dock triggers miss it and it floats (#2082) — send it home to
/// `liveCentralNodeId` (the central node AFTER an EnsureDockSlotAlive check; 0 = not live yet,
/// so force nothing and the caller re-asks next frame). A reset always drops a stale "+"
/// hand-off — the rebuild destroyed that node, and docking into a dead id mints an orphan root.
/// Outside a reset the "+" hand-off applies exactly once; re-forcing would fight a tab drag.
unsigned int ResolveExtraPaneDockTarget(unsigned int& pendingDockId, unsigned int liveCentralNodeId,
                                        bool layoutResetSettling);

/// Column-set source for one pane this frame (SmatchetUI::resolvePaneColumns policy core).
enum class PaneColumnsSource {
    SharedActive,  ///< Pane's own view IS the active view — shared per-frame build (captured per pane on change).
    OwnViewBuild,  ///< Own view resolved but not active — per-pane build, rebuilt on revision change only.
    CachedFrozen,  ///< Own view unresolvable (cross-backend bucket not loaded) — keep the bind-time capture.
    SharedFallback ///< No own view AND no capture (cold start / pre-bootstrap) — shared columns.
};

/// Pure column-source policy: only a view that IS the pane's own (strict id match —
/// the same per-pane discipline as the sort-mirror gate) may drive the pane's column
/// set. A fallback-resolved view (the focused backend's active view standing in for a
/// cross-backend pane whose views bucket isn't loaded) must NEVER leak its field set
/// into this pane — user defect: focusing pane B changed unfocused pane A's columns.
PaneColumnsSource ChoosePaneColumnsSource(const std::string& paneViewId, const std::string& resolvedViewId,
                                          const std::string& activeViewId, bool cachedColumnsValid,
                                          const std::string& cachedColumnsViewId);

/// Cold-start upgrade decision (Slice 4): when ChoosePaneColumnsSource yields
/// SharedFallback (no session capture — e.g. a cross-backend pane after restart), the
/// pane context's own resolved view (published by its first-sync worker) can still build
/// the pane's REAL column set, closing the cold-start leak. True only when the source is
/// the fallback AND the context-published view IS the pane's own (strict id match, empty
/// pane id never owns) — so a fallback/foreign view can never drive the build.
bool ShouldBuildColumnsFromOwnResolvedView(PaneColumnsSource source, const std::string& paneViewId,
                                           const std::string& ownResolvedViewId);

/// Catalog source for one pane this frame (SmatchetUI::resolvePaneCatalog policy core;
/// per-pane-catalog-value-read-routing). Decides whether a pane resolves its cell option
/// labels / display names against the shared FOCUSED catalog or its OWN context catalog.
enum class PaneCatalogSource {
    SharedFocused, ///< Focused pane OR the pane context has no populated own catalog — use the shared focused index.
    OwnContext ///< Non-focused pane whose OWN context catalog is populated (seed or fetch) — build a per-pane index.
};

/// Pure catalog-source policy. The focused pane always reads the focused catalog (it IS the
/// focused context — no divergence possible). A non-focused pane reads its OWN context
/// catalog only once that context is populated; until then it falls back to the focused
/// catalog, identical to the pre-routing shared read (never a regression — only an upgrade).
/// Deliberately NOT keyed on backend-key equality: a same-backend duplicate pane whose
/// context is seeded (and kept fresh by its own revision) legitimately reads its OWN catalog,
/// and the resolvePaneCatalog cache keys on the per-context revision so it never goes stale.
PaneCatalogSource ChoosePaneCatalogSource(bool paneFocused, bool paneCatalogPopulated);

} // namespace detail

} // namespace SmatchetGridPaneWindows
