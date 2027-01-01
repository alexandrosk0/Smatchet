#pragma once

// GridPane is the persistent, dockable-window unit of the multi-grid foundation
// (ADR-0018, plan multi-grid-tabs Slice 2 / plan items 7 + 10): one grid window's
// identity {id, title, backendKey, viewId} — persisted in smatchet_panes.json via
// ConfigManager::LoadPanesOrBootstrap — plus its per-pane UI runtime (grid edit
// state, sort/filter projection caches, cached ticket snapshot). The runtime block
// was migrated out of the UiDrawSession singleton fields so the grid render is
// re-entrant: SmatchetUI::drawActiveProjectWindow takes a GridPane& and renders
// once per visible pane window per frame, each pane reusing ITS OWN sort/filter
// cache (a steady-state re-render is an O(1) cache hit; a shared/global cache
// would thrash across panes — rejected, see plan § Performance).
// SLICE-2 BOUNDARY (ADR-0018): exactly ONE GridLiveContext is live. The FOCUSED
// pane drives it (sync, edits, catalog); non-focused panes render from their
// cached `ticketsSnapshot` until Slice 3 attaches a live context to every
// visible pane. Dock geometry is NOT stored here — it rides ImGui's .ini.

#include "CachedTicketTypes.h"
#include "SpreadsheetState.h"
#include "TicketGridModel.h"
#include "Tracker/QueryFacetClausesPure.h"
#include "Ui/GridSearchBoxPure.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <unordered_set>

/// A run of its view's query that a pane owes: a command gave it the view, or asked for a refresh, before the pane had
/// the focus. `Full` downloads every ticket again.
enum class PaneViewRun { None, Changed, Full };

/// Deferred pane-creation request (pane-backend-picker Slice 1, ADR-0018 extension).
/// Latched by the "+" UI / pane commands and applied AFTER the pane loop by
/// ApplyPaneAddAndCloseRequestsCore — never mid-frame. sourceId.empty() is the
/// "no request" sentinel; targetBackendKey.empty() = duplicate the source pane's
/// backend (today's behaviour, bytes-identical). targetViewId.empty() = resolve
/// the backend's default / active view via ResolveNewPaneView.
struct PaneAddRequest {
    std::string sourceId;         ///< Focused pane to duplicate; empty = no request.
    std::string targetBackendKey; ///< Backend for the new pane; empty = same as source.
    std::string targetViewId;     ///< View for the new pane; empty = backend default.
    /// Jira site the host makes active before the new pane opens (#2444); empty = no site switch.
    /// The site is one global setting, so a switch moves every Jira pane; the new pane never
    /// inherits the source pane's rows, which belong to the previous site.
    std::string targetJiraDomain;
    /// Tab label for the new pane; empty = derive it from the view as usual. Set by `pane.reopen` so a
    /// tab the user renamed keeps its label. Applied with `titleOverridden`, like `pane.rename`.
    std::string targetTitle;
    /// Not None: a command picked `targetViewId` after the pane was requested, and the new pane runs its query this
    /// way.
    PaneViewRun targetViewRun = PaneViewRun::None;
    /// The pane is opened for one view (dropped issue links), so a view command does not change which. A posted
    /// command can run after the request is made and before the panes are drawn, in one frame.
    bool viewIsFixed = false;
};

/// What a closed pane leaves behind so `pane.reopen` can bring it back: its identity (backend and view)
/// and its tab label, not its rows, scroll position or selection. Plain strings, so this header stays free
/// of ImGui and the stack that holds these is testable without a UI loop.
struct ClosedPaneDescriptor {
    std::string backendKey;
    std::string viewId;
    std::string title;
    bool titleOverridden = false; ///< true when the label was pinned by `pane.rename`
};

/// How many closed panes `pane.reopen` can step back through.
constexpr std::size_t kClosedPaneStackCap = 5;

/// How many ImGui frames after it was posted a keyboard request left on a pane is still acted on.
constexpr int kGridKeyRequestLifeFrames = 3;

/// True while a request posted in frame `requestFrame` (-1 = none) is still to be acted on in `currentFrame`, so a
/// request for a pane that is not drawing expires instead of firing when the pane next shows.
inline bool GridKeyRequestLive(int requestFrame, int currentFrame) {
    return requestFrame >= 0 && currentFrame - requestFrame <= kGridKeyRequestLifeFrames;
}

/// What a grid.column.* command asks of a pane's grid table.
struct GridColumnRequest {
    enum class Op { MoveLeft, MoveRight, Narrow, Widen };
    Op Kind = Op::MoveLeft;
    std::string Column; ///< Column key; empty = the active cell's column, taken only while the grid has the keyboard.
    int Frame = -1;     ///< ImGui frame the command ran in; -1 = no request.
};

/// Search-box capacity, in bytes.
/// Plain `constexpr` — the posix/Android portability gate compiles this header at C++14.
constexpr std::size_t kGridSearchBufSize = 512;

struct GridPane {
    // ---- Identity (persisted, ordered, in smatchet_panes.json) ----
    std::string id;         ///< Stable pane id ("main" for the bootstrap pane).
    std::string title;      ///< Window-tab label (backend tag + view name).
    std::string backendKey; ///< ConfigManager::NormalizeViewsBackendKey output.
    std::string viewId;     ///< Saved-view id inside that backend's views bucket.

    // ---- UI runtime (per-pane, never persisted) ----
    bool focused = false; ///< Mirrors UiDrawSession::focusedPaneId — set by the pane-window host.
    bool open = true;     ///< ImGui close-X writes false; the host enforces the min-1-pane invariant.

    /// Set by the `pane.rename` command: the user pinned a custom tab label, so the
    /// steady-state pane↔active-view lockstep (syncFocusedPaneWithActiveView) must STOP
    /// re-deriving `title` from the active view name. Session-scoped (not serialized to
    /// smatchet_panes.json): the custom label is written to disk via the `title` field
    /// but is reset to the view-derived name on the next launch's first focus sync.
    /// viewId/backendKey still track the live context — only the label is pinned.
    bool titleOverridden = false;

    /// Session-scoped. The pane-window host runs it on its next frame, whichever pane has the focus by then.
    PaneViewRun viewRunOwed = PaneViewRun::None;

    /// False while the loaded views bucket belongs to another tracker than this pane. View ids are unique only within
    /// one tracker's bucket, so an id match says nothing then. Set by SmatchetUI::resolvePaneView on every draw.
    bool viewBucketIsOwn = true;

    SpreadsheetState gridState; ///< Active issue, cell edit state, rectangular selection.
    /// Grid-header search box: words/keys filter the loaded rows as typed, a structured query
    /// commits on Enter (GridSearchInputClassifier routes it; see GridSearchFiltersRows).
    char gridSearchBuf[kGridSearchBufSize] = {};
    /// Set by the `grid.search.focus` command (Ctrl+F or /): the next header draw puts the caret
    /// in this pane's search box and clears it. The host counts it down once per frame, so a
    /// request for a pane whose header is not drawing (hidden tab, closed window) expires instead
    /// of taking the keyboard later.
    int gridSearchFocusFramesLeft = 0;
    /// ImGui id of this pane's search box, recorded after it draws (an ImGuiID; kept as a plain
    /// unsigned so this header stays free of ImGui). Lets the next frame tell whether an Esc was
    /// aimed at this box before the box draws.
    unsigned int gridSearchInputId = 0;
    /// The search box's validation memo: the text last validated, with what that validation read (the pane's backend
    /// key and its field-catalog revision), and its verdict. Re-validated only when one of the three changes
    /// (GridSearchValidationStale), never once a frame.
    std::string gridSearchCheckedText;
    std::string gridSearchCheckedBackend;
    std::uint64_t gridSearchCheckedCatalogRev = 0;
    TrackerParseExplain::ParseMessage gridSearchTyped;
    /// The tracker's refusal of the last query applied from the box (QueryRejectedByTracker), shown under it until
    /// the next edit, the next apply or a view switch; and the watch that waits for that answer in the pane's own
    /// sync stats.
    TrackerParseExplain::ParseMessage gridSearchRejection;
    /// Its ViewId outlives the answer, so a view switch can clear the rejection it left.
    smatchet::gridsearch::QueryRejectWatch gridSearchRejectWatch;
    /// The query the box's last Enter put on the view gridSearchAppliedViewId, as an unsaved edit. Clear and Esc take
    /// it back while it is still the view's query (gridsearch::ClearTakesBackQuery).
    std::string gridSearchAppliedQuery;
    std::string gridSearchAppliedViewId;
    /// RAW box text the cached projection was built from — raw, not the effective filter, so
    /// a classification flip alone still invalidates it.
    char lastSearchBuf[kGridSearchBufSize] = {};

    // Sort + filter projection cache (per-pane so N panes don't thrash one cache).
    std::vector<size_t> cachedSortedIndices;
    std::vector<size_t> filteredIndices;
    /// Bumped each time `filteredIndices` is rebuilt (a sort, filter or search change): the grid compares it to the
    /// revision its selection and active cell were last expressed in, because a search that narrows the rows changes
    /// the shown order without touching the sort signature.
    std::uint64_t filteredRowsRevision = 0;
    /// True when the last projection showed rows only through the title search's letters-in-order fallback (no row
    /// held every word as typed). The search box then says it is showing close matches.
    bool gridFilterCloseMatches = false;
    /// The facet chips' parse of this pane's own view query (SmatchetGridFacetChipsUi.cpp), redone only when that
    /// view's id, its query, the pane's backend (which decides the dialect) or the roster size changes, so the chip
    /// row parses nothing per frame. `facetChipText` holds one button label per facetParse.Clauses entry (with its
    /// "###" id), `facetOtherText` the tooltip of the "more conditions" or "Custom query" chip.
    bool facetParsed = false;
    /// True when the last chip-row draw read the memo from the live views store (the focused view, or a pane on the
    /// same tracker), false when it read the pane's kick-time resolved snapshot, which keeps the saved query through an
    /// unsaved apply and so is no sign that the view's query changed.
    bool facetFromLiveView = false;
    std::string facetSource;
    std::string facetViewId;
    std::string facetBackend;
    std::size_t facetRosterSize = 0;
    /// SmatchetLocalization::LanguageGeneration() the chip text was built under: a language switch re-builds it.
    std::uint64_t facetLanguageGeneration = 0;
    query_facets::FacetParse facetParse;
    std::vector<std::string> facetChipText;
    std::string facetOtherText;
    std::string facetOtherLabel; ///< that chip's button label, with its "###" id
    /// Where the focus goes after a chip was removed, so that the next Delete does not reach the grid's cells (#2913):
    /// the chip that takes its place, or the "+ Filter" button when none is left. The grid gets no Delete meanwhile.
    struct FacetRemoval {
        int WaitUntilFrame = -1;     ///< until this ImGui frame the query without the chip is awaited; -1 = no wait
        int ChipIndex = -1;          ///< the removed chip
        std::size_t ChipsBefore = 0; ///< chips drawn when it was removed
        bool OnAddButton = false;    ///< the focus went to "+ Filter", which keeps Delete until the user moves on
        std::string ViewId;          ///< the view and the active cell at that moment: others mean the user moved on
        std::string ActiveIssueId;
        std::string ActiveFieldId;
    };
    FacetRemoval facetRemoval;
    /// Frames left to open this pane's "+ Filter" menu (the grid.search.add_filter command); consumed by the chip row.
    int gridFacetMenuFramesLeft = 0;
    /// Set by grid.sort.edit: the ImGui frame it ran in, so the header opens its Sort By popup (GridKeyRequestLive);
    /// -1 = no request.
    int sortPopupRequestFrame = -1;
    /// Row of the Sort By popup's rule list that ui.list.* act on, -1 for none.
    int selectedSortRule = -1;
    /// Row of that list that takes the keyboard cursor on the next frame (after a move or a removal), -1 for none.
    int pendingSortRuleFocus = -1;
    /// A grid.column.* request waiting for this pane's grid table.
    GridColumnRequest columnRequest;
    /// Parent-issue hierarchy projection (populated only when the view's StoryGroupSort is on;
    /// empty otherwise so the row draw stays branch-free on the common path).
    std::vector<int> cachedDepths;                   ///< indexed by ticket index → nesting depth
    std::unordered_set<std::string> cachedParentIds; ///< ids of rows that are a present parent
    std::string cachedSortFingerprint;
    std::uint64_t cachedSortTicketsRevision = 0;
    std::uint64_t cachedSortCatalogRevision = 0;
    bool cachedSortValid = false;
    bool forceApplySortSpecs = false;
    /// The view and query the open new-issue draft belongs to; a change closes the draft. The view's columns are not
    /// part of it (moving a column keeps the draft).
    std::string draftContextViewId;
    std::string draftContextQuery;
    std::string draftContextBackendKey; ///< `backendKey` when the two were taken
    bool draftContextKnown = false;
    std::chrono::steady_clock::time_point lastGridSortAt{};

    // View-switch / grid-context-change bookkeeping (formerly UiDrawSession fields).
    // NOTE: lastViewsBackendKey stayed SESSION-level (UiDrawSession) — the backend-change
    // session reset guards session-scoped state (catalog, initial sync, live context),
    // so a per-pane delta goes blind on A→B→A pane-focus hops (review HIGH-4).
    std::string lastGridActiveViewId;
    std::string lastGridContextSignature;

    // Wheel-routing hysteresis for the grid table (per-pane — each table scrolls alone).
    int gridBottomHorizontalWheelSwallowsRemaining = 0;
    int gridTopHorizontalWheelSwallowsRemaining = 0;

    /// Ticket snapshot this pane renders. The focused pane refreshes it every frame from
    /// the single live context (cheap shared_ptr copy — no allocation); non-focused panes
    /// keep rendering the cached snapshot (Slice-2 boundary, see header comment).
    std::shared_ptr<const std::vector<CachedTicket>> ticketsSnapshot;
    /// ActiveTickets revision captured when ticketsSnapshot was taken. The sort cache keys
    /// on THIS (not the live revision) so a non-focused pane's frozen snapshot doesn't
    /// re-sort on every background sync tick.
    std::uint64_t snapshotRevision = 0;
    /// The cache key (site and account) ticketsSnapshot is from. Set with it, by smatchet::ui::TakePaneRows.
    std::string snapshotCacheKey;

    /// Comments-cell lazy-tooltip fetch dedup (UI-thread-only). Issue ids whose one-shot
    /// FetchIssueComments was kicked for THIS pane's current snapshot — in-flight, done, or
    /// failed. Per-pane (ids are only unique within one backend's snapshot, and a sibling
    /// pane's hover must not reset this pane's guard) and keyed on the
    /// (backendKey, snapshotRevision) PAIR — never a snapshot address (allocator reuse would
    /// ABA-match a genuinely new snapshot), and never the revision alone (each context's
    /// counter starts at 0, so a backend switch can land on an equal value). Cleared by the
    /// comments cell whenever either component of the pair moves.
    std::unordered_set<std::string> CommentsTooltipFetchKicked;
    std::uint64_t CommentsTooltipFetchRevision = 0;
    std::string CommentsTooltipFetchBackendKey;

    /// Per-pane column-set cache for panes whose viewId differs from the shared per-frame
    /// GridFrameContext (which is built for the focused/active view). Rebuilt only when
    /// catalog/views revisions or the pane's view change — never per frame.
    std::vector<TicketGridColumn> cachedColumns;
    std::uint64_t cachedColumnsCatalogRevision = 0;
    std::uint64_t cachedColumnsViewsRevision = 0;
    std::string cachedColumnsViewId;
    bool cachedColumnsValid = false;
    /// Whether that build read the pane's own catalog, or the focused tracker's while its own was still loading. The
    /// two count their revisions apart, so the revision alone does not tell them apart.
    bool cachedColumnsFromOwnCatalog = false;
    /// Column KEY SEQUENCE this pane's ImGui table was last drawn with — compared against the
    /// current frame's columns[] right after BeginTable so a change resets the table's
    /// DisplayOrder to identity (the double-permutation fix; see
    /// ResetTableDisplayOrderIfColumnsChanged in SmatchetActiveProjectGridTable.cpp). Distinct
    /// from cachedColumnsViewsRevision: that invalidates on ANY views-store revision bump
    /// (including a pure width or sort edit, or an unrelated catalog change), which must NOT
    /// discard an in-progress or just-settled header drag.
    std::vector<std::string> lastDrawnColumnKeys;
    /// Key of the column whose header last opened ImGui's table context menu, latched on the open.
    /// The menu's Remove action targets this key and not ImGui's column index, because an index
    /// names a different column as soon as the column set changes under the open menu.
    std::string headerMenuColumnKey;
    /// Field id of that same column, latched with it: an in-progress cell edit is keyed by field id,
    /// so Remove ends only an edit of the removed field.
    std::string headerMenuColumnFieldId;

    /// Per-pane field-catalog index for read routing (per-pane-catalog-value-read-routing).
    /// A non-focused cross-backend pane resolves its cell option labels / display names
    /// against ITS OWN context catalog rather than the focused catalog. Built ONCE per pane
    /// (SmatchetUI::resolvePaneCatalog) and rebuilt only when the pane's OWN context catalog
    /// revision changes — never per cell (Pillar 1).
    /// LIFETIME: TrackerFieldCatalogIndex stores raw `const TrackerField*` INTO the fields
    /// vector it was built from (see TicketGridModel.cpp ctor). GetPaneAvailableFields returns an
    /// immutable catalog snapshot (a catalog fetch swaps in a new one off-thread rather than
    /// rewriting it). So the pane must OWN that snapshot alongside the index: cachedPaneCatalogFields holds the backing
    /// vector, cachedPaneCatalogIndex points into it. Both are shared_ptr<const> (NOT
    /// unique_ptr): GridPane is value-COPIED (pane duplicate, vector push_back in
    /// UiDrawSession::focusedPane), and shared_ptr keeps the fields alive for any transient copy
    /// so the index pointers never dangle. Immutable once built — resolvePaneCatalog REPLACES
    /// both pointers together on a revision change, never mutates in place. Null until the pane
    /// first routes to its own catalog; a focused / unpopulated pane reads the shared index.
    std::shared_ptr<const std::vector<TrackerField>> cachedPaneCatalogFields;
    std::shared_ptr<const TrackerFieldCatalogIndex> cachedPaneCatalogIndex;
    /// Project cachedPaneCatalogFields was fetched for ("" = unscoped), read with it under one lock and replaced only
    /// with it: the components cells compare their row's project against this, never against the live context.
    std::string cachedPaneCatalogProjectKey;
    /// Per-context catalog revision the cached index was built from (staleness invalidation:
    /// a same-backend re-seed / a fetch bumps the context revision → the index rebuilds).
    std::uint64_t cachedPaneCatalogRevision = 0;
    /// True while cachedPaneCatalogIndex is the live route for this pane (used to detect a
    /// focus flip back to the shared index without tearing the cache down eagerly).
    bool cachedPaneCatalogValid = false;
    /// The catalog cue this pane showed last frame (ChooseGridCatalogCue): None unless every cell is read-only
    /// because of the field catalog. UI thread only; kept so the grid logs each change once instead of every frame.
    GridCatalogCue catalogCue = GridCatalogCue::None;
    /// The fetch error the last "not available" WARN named, so the same error repeating offline logs at INFO.
    std::string catalogCueLoggedError;

    /// Table column a single-column auto-fit was requested for last frame (border double-click,
    /// "Size column to fit"), latched after layout: this frame's BeginTable applies the fit, and the
    /// width sync must not push the view's stored width back over it. -1 when none.
    int pendingAutoFitColumn = -1;

    /// Cached ImGui window name ("<title>###GridPane:<id>") rebuilt only when
    /// title/id change — avoids a per-frame std::string build per pane.
    std::string cachedWindowName;
    std::string cachedWindowNameTitle; ///< Title the cached name was built from.

    /// Dock placement hand-off — "+" opens the new pane as a TAB next to its source.
    /// Dock GEOMETRY still rides ImGui's .ini (see the file header): these are runtime-only,
    /// never persisted to smatchet_panes.json, and hold an ImGuiID by value so this header
    /// (and the pure pane core) stay ImGui-free.
    /// lastDockId: node this pane's window was docked in on its last drawn frame (0 =
    ///   floating), refreshed right after ImGui::Begin.
    /// pendingDockId: node a freshly created pane must dock into, copied from its source
    ///   pane's lastDockId. Consumed ONCE by the first Begin and then cleared — after that
    ///   the user owns the placement and re-forcing would fight a tab drag.
    unsigned int lastDockId = 0;
    unsigned int pendingDockId = 0;
    /// Frames left to force this pane's tab selected + focused. Docking a window into a node
    /// does NOT select its tab (imgui #2304), so a new pane would land BEHIND its source and
    /// read as "+ did nothing". Counted down over several frames because the dock node's tab
    /// bar does not exist yet on the frame the window first docks.
    int selectTabFrames = 0;

    /// The unsaved query this pane last asked for on its own, to catch up with its view. Asked once: a query the
    /// tracker refuses is not sent again with every retry of the sync. Empty while the view is saved. Runtime-only.
    std::string caughtUpQuery;

    /// Which pane had the keyboard more recently: the larger number wins, 0 = never. Closing the focused pane
    /// hands focus to the largest one left. Runtime-only.
    std::uint64_t keyboardOrder = 0;
};

/// Linear pane lookup (pane counts are single-digit; no map needed). Returns
/// nullptr when absent. Inline + pure so bucket-A tests cover it without
/// linking the UI session TU.
inline GridPane* FindGridPaneById(std::vector<GridPane>& panes, const std::string& paneId) {
    for (auto& pane : panes) {
        if (pane.id == paneId) {
            return &pane;
        }
    }
    return nullptr;
}

inline const GridPane* FindGridPaneById(const std::vector<GridPane>& panes, const std::string& paneId) {
    for (const auto& pane : panes) {
        if (pane.id == paneId) {
            return &pane;
        }
    }
    return nullptr;
}
