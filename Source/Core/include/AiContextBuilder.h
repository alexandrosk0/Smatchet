#ifndef SMATCHET_AI_CONTEXT_BUILDER_H
#define SMATCHET_AI_CONTEXT_BUILDER_H

#include "AiTypes.h"
#include "CachedTicketTypes.h"

#include <cstddef>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct ViewDefinition;

/// Snapshot-builder for the 5 auto-context blocks injected into the AI system prompt.
/// Threading: **UI-thread only**. Reads from the focused pane's `ticketsSnapshot`,
/// `SpreadsheetState::RectSel.Rows`, `SpreadsheetState::ActiveIssueId`, the pane's shown-row
/// order, and the active view definition. These all live on UI-owned state. The
/// builder takes a const snapshot once and hands the resulting `std::vector<AiContextBlock>`
/// to the worker via the controller's queue, which is the threading-safe hand-off
/// (Phase B's existing `Submit` contract).
/// Per-block enable flags come from the 5 `cfg.AssistantContextBlock*` toggles already
/// shipped in Phase A'. The builder skips disabled blocks (empty body) but still emits
/// the entry so the caller can inspect by `AiContextBlockKind` if needed.
namespace AiContextBuilder {

/// Selection / VisibleRows cap. Default N=50 (limits::Get().AiContextRowsMax).
std::size_t RowsCap();
/// AuditTrail cap. Default N=20 (limits::Get().AiContextAuditMax).
std::size_t AuditCap();

/// Sentinel body inserted into the AuditTrail block when the UI-thread caller
/// asks BuildAll to defer the actual SQLite + filesystem read to a worker
/// thread (see `Inputs::DeferAuditTrailFetch`). The worker (today:
/// `AiAssistantController::RunRequest`) recognises this exact string and
/// rewrites the block body with the result of `BuildAuditTrailBody` before
/// the request is sent. Chosen to be highly unlikely to collide with any
/// real audit-trail content.
constexpr const char* kDeferredAuditTrailSentinel = "__SMATCHET_DEFERRED__";

struct Inputs {
    /// The snapshot the row indices below refer to (the grid pane's `ticketsSnapshot`). May be null in
    /// pure-logic tests — the builder degrades gracefully and emits empty bodies for
    /// ticket-dependent blocks when the snapshot is unavailable.
    std::shared_ptr<const std::vector<CachedTicket>> Tickets;
    /// The rows the grid shows, in order, as indices into `Tickets` (the pane's `filteredIndices`). The
    /// Selection block maps `RectSel.Rows` through it. Not the pane's `cachedSortedIndices`: that still
    /// holds the rows the search box and hide-parents dropped, so a selected row would name another ticket.
    const std::vector<std::size_t>* SortedIndices = nullptr;
    /// Whole-row selection set from the grid. Shown-row indices: positions in `SortedIndices`.
    const std::set<int>* SelectedRows = nullptr;
    /// Currently-active ticket id (one of the `CachedTicket::id` values). Empty means
    /// "no ticket focused" — the ActiveTicket block emits an empty body in that case.
    std::string ActiveIssueId;
    /// Optional pre-resolved active ticket. When non-null the ActiveTicket block uses
    /// it directly, skipping the O(n) linear scan of `Tickets` by `ActiveIssueId`. The
    /// UI caller can populate this from its existing id→index map (IdIndex) in O(1);
    /// when null the builder falls back to the linear scan over `Tickets`. Must point
    /// into a snapshot that outlives the BuildAll/MergeEnabled call.
    const CachedTicket* PreResolvedActiveTicket = nullptr;
    /// Snapshot of the currently-active view. May be null when no view is active.
    const ViewDefinition* ActiveView = nullptr;
    /// Rows for the VisibleRows block, as indices into `Tickets`. Pass the same vector as
    /// `SortedIndices` for the rows shown from the top; the builder caps at `RowsCap()` rows.
    const std::vector<std::size_t>* VisibleRows = nullptr;
    /// Per-block enable flags (mirrors the 5 `cfg.AssistantContextBlock*` bools).
    bool EnableSelection = true;
    bool EnableVisibleRows = true;
    bool EnableActiveTicket = true;
    bool EnableActiveView = true;
    bool EnableAuditTrail = true;
    /// When true, the AuditTrail block body is set to `kDeferredAuditTrailSentinel`
    /// instead of the full audit dump — the caller commits to fetching + replacing
    /// the body on a worker thread before the request is dispatched. UI-thread
    /// callers MUST pass `true` to honour UX pillar 2 (no synchronous filesystem
    /// / SQLite read reaches the UI frame). Pure-logic tests default to `false`
    /// for backwards compatibility with the Phase C test rig.
    bool DeferAuditTrailFetch = false;
};

/// Build all 5 blocks. Disabled blocks have empty Body (kind + name still set).
/// Block order in result vector matches `AiContextBlockKind` ordinal: Selection (0),
/// VisibleRows (1), ActiveTicket (2), ActiveView (3), AuditTrail (4).
std::vector<AiContextBlock> BuildAll(const Inputs& in);

/// Convenience: BuildAll + concatenate enabled non-empty bodies with section separators
/// into one string. Empty if no block has content. Format per block:
///     <smatchet_context block="<name>">
///     <body>
///     </smatchet_context>
/// Sections are joined with single `\n` between closing/opening tags.
std::string MergeEnabled(const Inputs& in);

// ---- Pure helpers exposed for tests (no AppController coupling) ----------

/// Render a single block's body for the Selection block: at most `RowsCap()` rows,
/// dereferenced via the provided tickets list + shown-row indices.
std::string BuildSelectionBody(const std::vector<CachedTicket>& tickets, const std::vector<std::size_t>& sortedIndices,
                               const std::set<int>& selectedRows);

/// Render the VisibleRows block body.
std::string BuildVisibleRowsBody(const std::vector<CachedTicket>& tickets, const std::vector<std::size_t>& visibleRows);

/// Render the ActiveTicket block body. Empty `activeIssueId` returns empty string.
/// This overload performs an O(n) linear scan of `tickets` for `activeIssueId`.
std::string BuildActiveTicketBody(const std::vector<CachedTicket>& tickets, const std::string& activeIssueId);

/// Render the ActiveTicket block body from an already-resolved ticket pointer
/// (O(1) — no scan). Null pointer returns empty string. Used when the caller
/// resolved the active ticket via its id→index map.
std::string BuildActiveTicketBody(const CachedTicket* activeTicket);

/// Render the ActiveView block body. Null view returns empty string.
std::string BuildActiveViewBody(const ViewDefinition* view);

/// Render the AuditTrail block body from a pre-collected JSON-event list (each
/// element is the JSON-encoded payload from `BackendAuditTrail::ReadRecentEvents`).
std::string BuildAuditTrailBody(const std::vector<std::string>& recentJsonLines);

} // namespace AiContextBuilder

#endif
