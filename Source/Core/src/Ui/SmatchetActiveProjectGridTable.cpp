#include "SmatchetUI.h"
#include "SmatchetActiveProjectGridIds.h"
#include "SmatchetActiveProjectGridUi_Internal.h"
#include "SmatchetGridReadOnlyCue.h"
#include "SmatchetGridColumnInteraction_detail.h"
#include "SmatchetGridPaneWindows.h" // detail::PaneViewSelfRepairAllowed (HIGH-1) + ChoosePaneColumnsSource
#include "SmatchetGridUiSupport.h"
#include "SmatchetViewsDashboardUi_detail.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=this sibling TU is a byte-identical god-file-split carve-out of SmatchetActiveProjectGridUi.cpp and needs the full AppController to drive ctx.app.* on the grid table/cell paths — same shape as the AnnotateAnalysisUi_Modals/_Window split; owner=orchestrator; revisit=when the grid draw context is narrowed to an interface)
#include "AppController.h"
#include "ConfigManager.h"
#include "GridColumnOrderPure.h"
#include "IssueDraft.h"
#include "ViewColumnsPure.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerHttpUtils.h"
#include "Logger.h"
#include "SmatchetCommentsModalUi.h"
#include "SmatchetFieldRender.h"
#include "SmatchetInputModifierBridge.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "SmatchetTheme.h"
#include "SmatchetToast.h"
#include "StringUtil.h"
#include "TicketFieldEditor.h"
#include "TicketGridFilterPure.h"
#include "TicketGridModel.h"
#include "Tracker/ParentHierarchyPure.h"
#include "Ui/ActionKeysPure.h"
#include "Ui/SmatchetTooltipWheelRouter.h"
#include "UiPerfMonitor.h"

#include "Ui/TouchInputRouter.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui
#include <ghc/filesystem.hpp>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iterator>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace {

static bool IsPersistableSortDirection(ImGuiSortDirection dir) {
    return dir == ImGuiSortDirection_Ascending || dir == ImGuiSortDirection_Descending;
}

static bool WindowBelongsToTableWheelScope(ImGuiTable* table, ImGuiWindow* window) {
    if (!table || !window) {
        return false;
    }
    ImGuiWindow* inner = table->InnerWindow;
    ImGuiWindow* outer = table->OuterWindow;
    return window == inner || window == outer || (inner && ImGui::IsWindowChildOf(window, inner, false, false)) ||
           (outer && ImGui::IsWindowChildOf(window, outer, false, false));
}

static bool TableOwnsCurrentWheelRoute(ImGuiTable* table) {
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g || !table || smatchet::ui::HasOpenScrollableTooltip()) {
        return false;
    }

    ImGuiWindow* wheelOwner = g->WheelingWindow ? g->WheelingWindow : g->HoveredWindow;
    if (!wheelOwner) {
        return false;
    }
    return WindowBelongsToTableWheelScope(table, wheelOwner);
}

/** When vertically at top/bottom (or no vertical scroll), map mouse wheel to horizontal scroll; first N wheel ticks at
 * each end ignored (configured by GridEndWheelSwallowsBeforeHorizontal). Per-pane hysteresis (Slice 2). */
static void RouteVerticalWheelToHorizontalAtTableVerticalEnds(ImGuiTable* table, UiDrawSession& d, GridPane& pane) {
    const int endWheelSwallowsBeforeHorizontal = (std::max)(0, d.cfg.GridEndWheelSwallowsBeforeHorizontal);

    if (smatchet::ui::RouteWheelToScrollableTooltip()) {
        return;
    }

    if (!table) {
        return;
    }
    ImGuiWindow* inner = table->InnerWindow;
    ImGuiWindow* outer = table->OuterWindow;
    const ImGuiIO& io = ImGui::GetIO();

    if (!inner || std::abs(io.MouseWheel) <= 0.0f || std::abs(io.MouseWheelH) >= 0.0001f ||
        inner->ScrollMax.x <= 0.0f) {
        return;
    }
    if (!TableOwnsCurrentWheelRoute(table)) {
        return;
    }

    const float eps = 1.0f;
    const bool atBottom = inner->Scroll.y >= inner->ScrollMax.y - eps;
    const bool atTop = inner->Scroll.y <= eps;
    const bool noVerticalScroll = inner->ScrollMax.y <= eps;

    if (outer) {
        const ImRect tableRect = outer->Rect();
        if (!ImGui::IsMouseHoveringRect(tableRect.Min, tableRect.Max, false)) {
            return;
        }
    }

    if (!atBottom) {
        pane.gridBottomHorizontalWheelSwallowsRemaining = 0;
    }
    if (!atTop) {
        pane.gridTopHorizontalWheelSwallowsRemaining = 0;
    }

    bool allowRoute = false;
    if (noVerticalScroll) {
        allowRoute = true;
    } else if (atBottom) {
        if (pane.gridBottomHorizontalWheelSwallowsRemaining < endWheelSwallowsBeforeHorizontal) {
            ++pane.gridBottomHorizontalWheelSwallowsRemaining;
            return;
        }
        allowRoute = true;
    } else if (atTop) {
        if (pane.gridTopHorizontalWheelSwallowsRemaining < endWheelSwallowsBeforeHorizontal) {
            ++pane.gridTopHorizontalWheelSwallowsRemaining;
            return;
        }
        allowRoute = true;
    }

    if (!allowRoute) {
        return;
    }

    const float wheelToScrollX = -io.MouseWheel * (ImGui::GetTextLineHeightWithSpacing() * 3.0f);
    float targetX = inner->Scroll.x + wheelToScrollX;
    if (targetX < 0.0f) {
        targetX = 0.0f;
    }
    if (targetX > inner->ScrollMax.x) {
        targetX = inner->ScrollMax.x;
    }
    ImGui::SetScrollX(inner, targetX);
}

// Per-view parent-issue hierarchy switches feeding the projection (ViewDefinition::StoryGroupSort /
// HideParents). Value-snapshotted by the caller so the projection never dereferences the view.
struct GridHierarchyOptions {
    bool storyGroupSort = false;
    bool hideParents = false;
};

// Snapshot the rendered view's hierarchy switches (nullptr view → both off).
static GridHierarchyOptions HierarchyOptionsForView(const ViewDefinition* view) {
    GridHierarchyOptions hierarchy;
    if (view) {
        hierarchy.storyGroupSort = view->StoryGroupSort;
        hierarchy.hideParents = view->HideParents;
    }
    return hierarchy;
}

// Projection identity key: every persistable column sort spec (`col:dir:order|`) plus the
// parent-hierarchy switches (`H` hide-parents, `G` story-group). Toggling either switch must
// rebuild the sorted/filtered indices even when the column sort specs did not move.
static std::string BuildGridSortFingerprint(const ImGuiTableSortSpecs* sortSpecs,
                                            const GridHierarchyOptions& hierarchy) {
    std::string fingerprint;
    if (sortSpecs && sortSpecs->SpecsCount > 0 && sortSpecs->Specs != nullptr) {
        fingerprint.reserve(static_cast<size_t>(sortSpecs->SpecsCount) * 48);
        for (int s = 0; s < sortSpecs->SpecsCount; ++s) {
            const ImGuiTableColumnSortSpecs& spec = sortSpecs->Specs[s];
            if (!IsPersistableSortDirection(spec.SortDirection))
                continue;
            fingerprint += std::to_string(spec.ColumnIndex);
            fingerprint.push_back(':');
            fingerprint += std::to_string(static_cast<int>(spec.SortDirection));
            fingerprint.push_back(':');
            fingerprint += std::to_string(static_cast<int>(spec.SortOrder));
            fingerprint.push_back('|');
        }
    }
    if (hierarchy.hideParents)
        fingerprint.push_back('H');
    if (hierarchy.storyGroupSort)
        fingerprint.push_back('G');
    return fingerprint;
}

// Step 2 of RebuildGridSortAndFilterProjection: `pane.cachedSortedIndices` → `pane.filteredIndices`.
// Quick-filter is the every-word full-text match (TicketMatchesGridFilterTokens), with a letters-in-order
// title fallback when nothing matches as written (TicketTitleMatchesGridFilterFuzzy), fed by the search box's
// EFFECTIVE filter (GridSearchRowFilterText) rather than the raw box text: a ticket key /
// structured query in the box is a commit-on-Enter action, and substring-matching it against
// the rows would blank the grid (most visibly right after its own Enter re-ran the view) —
// GridSearchRowFilterText returns empty for those kinds, which reads below as "match everything".
// Parent-hierarchy rules (FS parity):
//  - hideParents: a row that is a present parent of another row is dropped (leaf-only view).
//  - storyGroupSort + non-empty filter: a matched child pulls its ancestor chain back in so the
//    tree stays readable; ancestors are re-inserted at their sorted position (never hidden ones).
namespace {
// The filter's view of the grid's cell text: an option id maps to the option's name, from the pane's
// catalog. Each field's id->name map is built on first use and lives for one projection rebuild, so
// the per-ticket match stays a hash lookup.
class CatalogGridFilterDisplay final : public IGridFilterDisplay {
  public:
    explicit CatalogGridFilterDisplay(const TrackerFieldCatalogIndex& catalog) : catalog_(catalog) {}
    const std::string& Shown(const std::string& fieldId, const std::string& stored) const override {
        auto it = namesByField_.find(fieldId);
        if (it == namesByField_.end()) {
            std::unordered_map<std::string, std::string> names;
            if (const TrackerField* field = catalog_.Find(fieldId)) {
                for (const TrackerFieldOption& opt : field->AllowedValueOptions) {
                    if (!opt.Id.empty() && !opt.Value.empty() && opt.Id != opt.Value) {
                        names.emplace(opt.Id, opt.Value);
                    }
                }
            }
            it = namesByField_.emplace(fieldId, std::move(names)).first;
        }
        const auto name = it->second.find(stored);
        return name != it->second.end() ? name->second : stored;
    }

  private:
    const TrackerFieldCatalogIndex& catalog_;
    mutable std::unordered_map<std::string, std::unordered_map<std::string, std::string>> namesByField_;
};
} // namespace

static void ApplyGridFilterProjection(GridPane& pane, const TrackerConfig& cfg,
                                      const std::vector<CachedTicket>& tickets, const GridHierarchyOptions& hierarchy,
                                      const TrackerFieldCatalogIndex& catalogIndex) {
    pane.filteredIndices.clear();
    ++pane.filteredRowsRevision;
    pane.gridFilterCloseMatches = false;
    const std::string filter = GridSearchRowFilterText(pane, cfg);
    const bool filterActive = !filter.empty();
    // Split and lowercase the words once here, not once per ticket.
    const std::vector<std::string> filterWords = SplitGridFilterTokens(filter);
    const CatalogGridFilterDisplay display(catalogIndex);
    auto checkMatch = [&](size_t idx) {
        if (idx >= tickets.size())
            return false;
        return TicketMatchesGridFilterTokens(tickets[idx], filterWords, &display);
    };
    auto isPresentParent = [&](size_t idx) {
        return hierarchy.hideParents && idx < tickets.size() && pane.cachedParentIds.count(tickets[idx].id) != 0;
    };

    std::vector<char> keep(tickets.size(), 0);
    bool anyExact = false; // some row holds every word as written, shown or not (a hidden parent counts)
    for (size_t idx : pane.cachedSortedIndices) {
        if (idx < tickets.size() && checkMatch(idx)) {
            anyExact = true;
            if (!isPresentParent(idx)) {
                keep[idx] = 1;
            }
        }
    }
    // No row holds every word as written: fall back to titles that hold the words' letters in order (a typo,
    // a dropped letter), the shared matcher's exact-first rule. A filter the matcher splits into no words
    // (only no-break or other wide spaces) falls back to nothing: an empty query would match every title.
    const smatchet::textmatch::Query query =
        filterActive && !anyExact ? smatchet::textmatch::MakeQuery(filter) : smatchet::textmatch::Query();
    if (!query.Empty()) {
        smatchet::textmatch::Scratch scratch;
        for (size_t idx : pane.cachedSortedIndices) {
            if (idx < tickets.size() && !isPresentParent(idx) &&
                TicketTitleMatchesGridFilterFuzzy(tickets[idx], query, scratch)) {
                keep[idx] = 1;
                pane.gridFilterCloseMatches = true; // the box says these are close matches
            }
        }
    }
    if (filterActive && hierarchy.storyGroupSort && !hierarchy.hideParents) {
        // Ancestor re-add: walk the matched set, mark every ancestor so the tree keeps its spine.
        // Build the id index ONCE outside the loop — AncestorChain's single-arg overload rebuilds
        // it per call, which turned into an O(n^2) hash-map rebuild on every filter keystroke for
        // a large matched set (found in review of this PR).
        const ParentHierarchyPure::IdIndex idIndex = ParentHierarchyPure::BuildIdIndex(tickets);
        for (size_t idx = 0; idx < tickets.size(); ++idx) {
            if (!keep[idx])
                continue;
            for (size_t ancestor : ParentHierarchyPure::AncestorChain(tickets, idx, idIndex)) {
                keep[ancestor] = 1;
            }
        }
    }
    for (size_t idx : pane.cachedSortedIndices) {
        if (idx < tickets.size() && keep[idx]) {
            pane.filteredIndices.push_back(idx);
        }
    }
}

// Rebuild ONE PANE's cached sort-order + filter projection (`pane.cachedSortedIndices` →
// `pane.filteredIndices`). Extracted from drawActiveProjectGridSort so that helper stays
// under the function-size cap; runs only when the projection is dirty AND the streaming
// debounce permits. Per-pane caches (Slice 2) keep a steady-state re-render an O(1) hit.
static void RebuildGridSortAndFilterProjection(GridPane& pane, const TrackerConfig& cfg, ImGuiTableSortSpecs* sortSpecs,
                                               const std::vector<CachedTicket>& tickets,
                                               const std::vector<TicketGridColumn>& columns,
                                               const TrackerFieldCatalogIndex& catalogIndex,
                                               const std::string& fingerprint, std::uint64_t activeTicketsRevision,
                                               std::uint64_t catalogRevision, char* lastFilter, size_t lastFilterCap,
                                               const GridHierarchyOptions& hierarchy) {
    pane.lastGridSortAt = std::chrono::steady_clock::now();

    // 1. Run Sort Spec / Order Indices
    pane.cachedSortedIndices.resize(tickets.size());
    for (size_t i = 0; i < tickets.size(); ++i) {
        pane.cachedSortedIndices[i] = i;
    }

    if (sortSpecs && sortSpecs->SpecsCount > 0 && sortSpecs->Specs != nullptr) {
        // Resolve field meta once per sort spec outside the comparator (§3.4 item 55):
        // avoids catalogIndex.Find() on every pair comparison in O(N log N) sort.
        struct SortKey {
            const TicketGridColumn* col = nullptr;
            const TrackerField* fieldMeta = nullptr;
            int dir = 1;
        };
        std::vector<SortKey> sortKeys;
        for (int s = 0; s < sortSpecs->SpecsCount; ++s) {
            const ImGuiTableColumnSortSpecs& spec = sortSpecs->Specs[s];
            if (!IsPersistableSortDirection(spec.SortDirection))
                continue;
            const int ci = spec.ColumnIndex;
            if (ci < 0 || ci >= static_cast<int>(columns.size()))
                continue;
            SortKey sk;
            sk.col = &columns[static_cast<size_t>(ci)];
            sk.fieldMeta = catalogIndex.Find(sk.col->FieldId);
            sk.dir = (spec.SortDirection == ImGuiSortDirection_Ascending) ? 1 : -1;
            sortKeys.push_back(sk);
        }
        const std::vector<CachedTicket>* ticketsPtr = &tickets;
        std::stable_sort(pane.cachedSortedIndices.begin(), pane.cachedSortedIndices.end(),
                         [ticketsPtr, &sortKeys](size_t ia, size_t ib) {
                             const auto& tix = *ticketsPtr;
                             for (const auto& sk : sortKeys) {
                                 if (sk.col->ColumnKind == TicketGridColumn::Kind::Id) {
                                     const bool less = CompareIssueKeyNatural(tix[ia].id, tix[ib].id);
                                     if (less)
                                         return sk.dir > 0;
                                     if (!CompareIssueKeyNatural(tix[ib].id, tix[ia].id))
                                         continue;
                                     return sk.dir < 0;
                                 }
                                 // Zero-copy refs (Phase 5 pull-forward): GetFieldValueRef avoids the two
                                 // std::string copies GetFieldValue made on every comparison inside stable_sort.
                                 const std::string& aVal = tix[ia].GetFieldValueRef(sk.col->FieldId);
                                 const std::string& bVal = tix[ib].GetFieldValueRef(sk.col->FieldId);
                                 const int cmp =
                                     CompareFieldValuesForSort(sk.col->FieldId, sk.fieldMeta, aVal, bVal, sk.dir);
                                 if (cmp != 0)
                                     return (cmp * sk.dir) < 0;
                             }
                             return ia < ib;
                         });
    }

    // 1b. Parent-issue hierarchy (FS parity): regroup children directly under their parent
    // story, keeping the user's sort inside each sibling group, and cache depth + parent-id
    // sets for the row draw. Off → caches stay empty so the common path is branch-free.
    if (hierarchy.storyGroupSort) {
        pane.cachedSortedIndices = ParentHierarchyPure::StoryGroupOrder(tickets, pane.cachedSortedIndices);
        pane.cachedParentIds = ParentHierarchyPure::PresentParentIds(tickets);
        // Leaf-only view: nothing to indent against once the parents are gone, so the rows read
        // as a flat (still story-grouped) list. Depth stays empty; the tint is dropped below.
        if (hierarchy.hideParents) {
            pane.cachedDepths.clear();
        } else {
            pane.cachedDepths = ParentHierarchyPure::ComputeDepths(tickets);
        }
    } else if (hierarchy.hideParents) {
        pane.cachedDepths.clear();
        pane.cachedParentIds = ParentHierarchyPure::PresentParentIds(tickets);
    } else {
        pane.cachedDepths.clear();
        pane.cachedParentIds.clear();
    }

    pane.cachedSortFingerprint = fingerprint;
    pane.cachedSortValid = true;
    pane.cachedSortTicketsRevision = activeTicketsRevision;
    pane.cachedSortCatalogRevision = catalogRevision;

    // 2. Run Filter and rebuild pane.filteredIndices
    ApplyGridFilterProjection(pane, cfg, tickets, hierarchy, catalogIndex);
    if (hierarchy.hideParents) {
        // The parent-id set has done its job (dropping the parent rows); the row draw reads it
        // only for the tint, and a leaf-only grid must not carry parent colouring.
        pane.cachedParentIds.clear();
    }

    // snprintf guarantees null-termination and avoids the strncpy
    // truncation warning when the source fills the buffer exactly.
    std::snprintf(lastFilter, lastFilterCap, "%s", pane.gridSearchBuf);
}

// Mirror header-click sort changes back onto the active view definition — the sole sort
// write-back path (the former every-frame mirror in drawActiveProjectGridPost read stale
// SpecsCount==0 transients and could wipe a view's SortSpecs mid-cycle; deleted). Only
// touches the view when the rules actually changed (avoids a false-dirty on startup or when
// the active view is swapped). Extracted from drawActiveProjectGridSort for the cap.
// Autosaved (column-view-save-simplification): commits straight into the live view and arms
// the debounced disk-save; no dirty flag, no strip, no snapshot — a sort click is exactly the
// class of reversible, low-stakes edit CaptureHeaderDragColumnOrder's own comment already
// makes this argument for (another click cycles it right back).
static void SyncHeaderSortClicksToView(UiDrawSession& d, const GridPane& pane, ImGuiTableSortSpecs* sortSpecs,
                                       const std::vector<TicketGridColumn>& columns, ViewDefinition& activeView) {
    std::vector<ViewSortSpec> newSpecs;
    for (int s = 0; s < sortSpecs->SpecsCount; ++s) {
        const ImGuiTableColumnSortSpecs& sp = sortSpecs->Specs[s];
        if (sp.ColumnIndex >= 0 && sp.ColumnIndex < static_cast<int>(columns.size()) &&
            IsPersistableSortDirection(sp.SortDirection)) {
            ViewSortSpec vs;
            vs.ColumnKey = columns[sp.ColumnIndex].Key;
            vs.Direction = static_cast<int>(sp.SortDirection);
            newSpecs.push_back(vs);
        }
    }

    // Only commit if the sorting rules actually changed (prevent startup/view-switch no-ops).
    bool changed = (newSpecs.size() != activeView.SortSpecs.size());
    if (!changed) {
        for (size_t i = 0; i < newSpecs.size(); ++i) {
            if (newSpecs[i].ColumnKey != activeView.SortSpecs[i].ColumnKey ||
                newSpecs[i].Direction != activeView.SortSpecs[i].Direction) {
                changed = true;
                break;
            }
        }
    }

    if (changed) {
        activeView.SortSpecs = std::move(newSpecs);
        smatchet::ui::FlagSortSpecsForPanesOnSameView(d.gridPanes, pane);
        d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    }
}

// ImGui rebuilds a live table's column storage whenever the column COUNT changes (the
// "preserve widths across a spec change" path in BeginTableEx) and seeds
// DisplayOrderToIndex[n] from Columns[n].DisplayOrder -- the inverse of the order->index
// mapping that array actually holds. That seed is only correct while the display order is
// still identity. The corrective rebuild (fix the orders, then scatter
// DisplayOrderToIndex[Columns[n].DisplayOrder] = n) lives at the tail of TableLoadSettings,
// which returns on its first line for a NoSavedSettings table -- and TicketGrid is one. So
// adding or removing a grid field while a header drag-reorder is in effect leaves the map
// inverted: columns render in the wrong visual slots. Worse, the next drag walks that bad
// map to shift the neighbours it steps over, which can land two columns on one DisplayOrder
// and leave a stale slot behind -- the visual-order writeback then persists the same key
// twice into ColumnOrder.
//
// Detect the desync and reset both arrays to identity. Identity is the right answer here:
// columns[] is already built in the view's saved order, so the table's own permutation only
// ever carries a drag the user has not committed yet, and a consistent map (fresh table, or
// post-drag once ImGui rescatters) always passes this check untouched.
static void ResetTableDisplayOrderToIdentity(ImGuiTable* table) {
    for (int r = 0; r < table->ColumnsCount; ++r) {
        table->Columns[r].DisplayOrder = static_cast<ImGuiTableColumnIdx>(r);
        table->DisplayOrderToIndex[r] = static_cast<ImGuiTableColumnIdx>(r);
    }
}

static void RepairDesyncedTableDisplayOrder(ImGuiTable* table) {
    if (table == nullptr || table->ColumnsCount <= 0) {
        return;
    }
    if (table->ColumnsCount > table->DisplayOrderToIndex.size() || table->ColumnsCount > table->Columns.size()) {
        return;
    }
    const int mismatch = GridFirstDisplayOrderMismatch(
        table->ColumnsCount, [table](int n) { return static_cast<int>(table->Columns[n].DisplayOrder); },
        [table](int order) { return static_cast<int>(table->DisplayOrderToIndex[order]); });
    if (mismatch < 0) {
        return;
    }
    ResetTableDisplayOrderToIdentity(table);
}

// The double-permutation fix (column-view-save-simplification): a column-order or column-SET
// change (Save in the Views editor, or CaptureHeaderDragColumnOrder's own autosave below)
// rebuilds `columns[]` in the view's new order next frame, but ImGui's per-column DisplayOrder
// is untouched by that rebuild — it still encodes whatever permutation was live before the
// change. Composing an already-current permutation on top of an already-reordered array is
// what made columns visibly jump right after a header drag committed. RepairDesyncedTableDisplayOrder
// (above) does not catch this: a table mid-drag (or freshly settled after one) is internally
// CONSISTENT, just stale relative to the new columns[] order. Call this once, right after
// BeginTable, whenever the pane's column cache is about to rebuild (its ViewsRevision moved) —
// columns[] is already in the view's saved order at that point, so identity is always correct,
// the same argument RepairDesyncedTableDisplayOrder's own comment makes above.
static void ResetTableDisplayOrderIfColumnsChanged(ImGuiTable* table, bool columnsChangedThisFrame) {
    if (!columnsChangedThisFrame || table == nullptr || table->ColumnsCount <= 0) {
        return;
    }
    if (table->ColumnsCount > table->DisplayOrderToIndex.size() || table->ColumnsCount > table->Columns.size()) {
        return;
    }
    ResetTableDisplayOrderToIdentity(table);
}

// Capture a finished header drag-reorder into the active view's Columns, preserving each
// column's width (ReorderViewColumns), and arm the debounced disk save — autosaved like
// width/sort. Only once the drag has ENDED: committing mid-drag rebuilds columns[] in the new
// order next frame and resets the table's display order to identity, which renumbers the held
// column's index under ImGui and drops the drag after a single neighbour swap. Bumps the views
// revision so the pane's cached column array (and its ImGui table, via
// ResetTableDisplayOrderIfColumnsChanged) picks up the new order next frame.
static void CaptureHeaderDragColumnOrder(UiDrawSession& d, Views& viewState,
                                         const std::vector<TicketGridColumn>& columns, ViewDefinition& activeView) {
    ImGuiTable* table = ImGui::GetCurrentTable();
    if (table == nullptr || table->ColumnsCount <= 0 || smatchet::ui::GridHeaderDragInProgress(table)) {
        return;
    }
    std::vector<std::string> visualOrder;
    visualOrder.reserve(columns.size());
    for (int v = 0; v < table->ColumnsCount; ++v) {
        // The order->index map is an ImSpan<short> sized to ColumnsCount.
        if (v >= table->DisplayOrderToIndex.size()) {
            break;
        }
        const int logical = table->DisplayOrderToIndex[v];
        if (logical < 0 || logical >= static_cast<int>(columns.size())) {
            continue;
        }
        visualOrder.push_back(columns[static_cast<size_t>(logical)].Key);
    }
    // Persist only a true permutation of the column set: an order that comes out short, or that
    // repeats a key, means the display-order map was inconsistent this frame. Writing it would
    // bake a duplicate key into Columns, and the load-side dedupe then drops a column back to
    // the end of the grid.
    if (!GridVisualColumnOrderIsPermutation(visualOrder, columns.size())) {
        return;
    }
    // Only a drag commits: when the table shows its columns in the order they were built, nothing was
    // dragged. Comparing against the live view instead would revert an order the Views editor saved
    // earlier this frame, since columns[] was built from the view at frame start.
    bool reordered = false;
    for (size_t i = 0; i < visualOrder.size(); ++i) {
        if (visualOrder[i] != columns[i].Key) {
            reordered = true;
            break;
        }
    }
    if (!reordered) {
        return;
    }
    std::vector<std::string> currentOrder;
    currentOrder.reserve(activeView.Columns.size());
    for (const auto& col : activeView.Columns) {
        currentOrder.push_back(col.Key);
    }
    if (visualOrder == currentOrder) {
        return;
    }
    ReorderViewColumns(visualOrder, activeView);
    viewState.BumpRevision();
    d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
}

// The drawn column a grid.column.* request acts on: the one its "column" arg names, else the active cell's column
// while the grid has the keyboard and no text field is open. -1 when there is none.
static int RequestedColumnIndex(const GridPane& pane, const GridColumnRequest& request,
                                const std::vector<TicketGridColumn>& columns) {
    const SpreadsheetState& gs = pane.gridState;
    const bool named = !request.Column.empty();
    // A popup over the grid (Sort By, a header or cell menu) still counts as the grid's focus, so ask for it too:
    // a column must not change behind it.
    const ImGuiPopupFlags anyPopup = ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel;
    if (!named && (gs.ActiveIssueId.empty() || ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, anyPopup) ||
                   !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))) {
        return -1;
    }
    const GridDrawnColumnFieldIds fieldIds{columns};
    for (int i = 0; i < static_cast<int>(columns.size()); ++i) {
        if (named ? columns[static_cast<size_t>(i)].Key == request.Column : fieldIds(i) == gs.ActiveFieldId) {
            return i;
        }
    }
    return -1;
}

// The keyboard counterpart of the header drag and of the column-border drag: moves or resizes one column of the
// pane's own view as the request asks, and autosaves as those drags do. The request is dropped while a cell
// editor is open, so a column never moves from under it.
static void ApplyGridColumnRequest(UiDrawSession& d, Views& viewState, GridPane& pane,
                                   const std::vector<TicketGridColumn>& columns, ViewDefinition& activeView,
                                   float columnScale, bool phone) {
    const GridColumnRequest request = pane.columnRequest;
    pane.columnRequest.Frame = -1;
    ImGuiTable* table = ImGui::GetCurrentTable();
    SpreadsheetState& gs = pane.gridState;
    if (table == nullptr || !GridKeyRequestLive(request.Frame, ImGui::GetFrameCount()) || !gs.EditingId.empty()) {
        return;
    }
    const int index = RequestedColumnIndex(pane, request, columns);
    if (index < 0 || index >= table->ColumnsCount) {
        return;
    }
    const std::string& key = columns[static_cast<size_t>(index)].Key;
    const bool isActiveColumn =
        !gs.ActiveIssueId.empty() && GridDrawnColumnFieldIds{columns}(index) == gs.ActiveFieldId;
    int shownIndex = index;
    if (request.Kind == GridColumnRequest::Op::MoveLeft || request.Kind == GridColumnRequest::Op::MoveRight) {
        const int direction = request.Kind == GridColumnRequest::Op::MoveLeft ? -1 : 1;
        std::vector<std::string> order;
        order.reserve(columns.size());
        for (const TicketGridColumn& column : columns) {
            order.push_back(column.Key);
        }
        if (!MoveDrawnColumn(order, key, direction)) {
            return;
        }
        ReorderViewColumns(order, activeView);
        shownIndex = index + direction;
    } else {
        auto it = std::find_if(activeView.Columns.begin(), activeView.Columns.end(),
                               [&](const ViewColumn& c) { return c.Key == key; });
        if (it == activeView.Columns.end()) {
            return;
        }
        const float em = ImGui::GetFontSize();
        it->Width = ColumnWidthToStore(StepColumnWidth(smatchet::ui::GridColumnWidthBeforeCap(*table, index),
                                                       request.Kind == GridColumnRequest::Op::Narrow ? -1 : 1,
                                                       em * 2.0f, em * 3.0f),
                                       columnScale);
        if (phone) {
            it->Width = PhoneResizedWidth(it->Key, it->Width);
        }
    }
    if (isActiveColumn && gs.ActiveRow >= 0) {
        gs.ScrollToRow = gs.ActiveRow; // the column the keyboard is on stays in view
        gs.ScrollToCol = shownIndex;
    }
    viewState.BumpRevision();
    d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
}

// Take the header menu's column off the pane's own view and autosave it like a header drag. Panes
// showing the same view share its column list, so they all lose the column. The editor draft loses
// it too (draft and rebase ancestor both, so the removal reads as neither a user edit nor a change
// to adopt): rebasing alone would keep the column in a draft holding other pending column edits, and
// their Apply would bring it back.
static void RemoveHeaderMenuColumnFromPaneView(UiDrawSession& d, Views& viewState, GridPane& pane,
                                               ViewDefinition& view) {
    const std::string& key = pane.headerMenuColumnKey;
    if (!RemoveViewColumn(key, view)) {
        return;
    }
    if (d.viewDraftId == view.Id) {
        RemoveViewColumn(key, d.viewDraft);
        RemoveViewColumn(key, d.viewDraftBase);
    }
    if (view.Id == viewState.GetStore().ActiveViewId) {
        d.cfg.SelectedFields = view.Fields; // what a Fields-tab Apply leaves here for the next sync
    }
    // The rectangle addresses columns by index, and every column after the removed one shifts.
    // Every pane on this view also clears it next frame (columnKeysChanged); this pane clears it now
    // because the rest of this frame still reads it. An edit is keyed by field, so only an edit of
    // the removed field ends.
    pane.gridState.RectSel.Clear();
    if (!pane.headerMenuColumnFieldId.empty() && pane.gridState.EditingFieldId == pane.headerMenuColumnFieldId) {
        pane.gridState.ClearEditing();
    }
    viewState.BumpRevision();
    d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
}

// Appends "Remove column from view" to ImGui's default header menu (Size column to fit, Size all
// columns to fit, Reset order), which a plain right-click opens. Call right after the header row's
// TableNextRow: that is what submits the default items, so this lands below them, and the frame
// that opens the menu has not reached here yet, so ImGui's auto-resize measures the whole menu.
// Offered only on the pane's own view: a fallback-resolved pane (cross-backend, its view not in the
// loaded bucket) renders columns it cannot edit. Returns true when the item was clicked.
static bool DrawHeaderRemoveColumnMenuItem(const GridPane& pane, const ViewDefinition* paneView) {
    ImGuiTable* table = ImGui::GetCurrentTable();
    if (table == nullptr || !ImGui::TableBeginContextMenuPopup(table)) {
        return false;
    }
    bool clicked = false;
    if (PaneOwnsView(pane, paneView) && CanRemoveViewColumn(*paneView, pane.headerMenuColumnKey)) {
        ImGui::Separator();
        clicked = ImGui::MenuItem(SmatchetLocalization::T("views.remove_column", "Remove column from view"));
    }
    ImGui::EndPopup();
    return clicked;
}

} // namespace

#if defined(SMATCHET_BUILD_UI_TESTS)
extern "C" void SmatchetUiTestRouteActiveProjectGridWheelForCurrentTable(UiDrawSession* d, GridPane* pane) {
    if (!d || !pane) {
        return;
    }
    RouteVerticalWheelToHorizontalAtTableVerticalEnds(ImGui::GetCurrentTable(), *d, *pane);
}
#endif

namespace {

// ---- Grid body states (UX critique H1/H4) -------------------------------------------
// The primary workspace used to render a bare empty table whether a sync was in flight,
// the query matched nothing, or the backend was down — indistinguishable to the user.
// These helpers give each situation an explicit face. The welcome/loading/error states
// REPLACE the table (no rows are possible there — the error state also forces read-only,
// so the inline new-issue row is moot); the zero-results state draws as a strip ABOVE the
// table so the headers and the inline "+ new issue" row stay usable.

// Begin a horizontally-centered fixed-width child for a state block. Pair with EndChild.
// `phone`: the mobile shell draws this block. blockW is in desktop px and a phone's text is larger by the host
// density, so the block takes the width there is.
bool BeginCenteredGridStateBlock(const char* id, float blockW, bool phone = false) {
    if (phone) {
        blockW = ImGui::GetContentRegionAvail().x;
    }
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > blockW) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - blockW) * 0.5f);
    }
    // Vertical inset so the block sits in the upper third of the body, not glued to the top.
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (std::max)(0.0f, ImGui::GetContentRegionAvail().y * 0.18f));
    return ImGui::BeginChild(id, ImVec2((std::min)(blockW, avail), 0.0f), false, ImGuiWindowFlags_NoScrollbar);
}

// H4 — first-run orientation: the tracker gate locks the app until a backend probe
// succeeds, but the locked state had no face. One line of what Smatchet is, the backend
// choices with token deep-links, and the path forward (Preferences > Tracker).
void DrawGridWelcomeState(ActiveProjectDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (!BeginCenteredGridStateBlock("##GridWelcomeState", 560.0f, d.effectiveUiMode == EffectiveUiMode::Mobile)) {
        ImGui::EndChild();
        return;
    }
    ImGui::TextUnformatted(SmatchetLocalization::T("grid.welcome.title", "Welcome to Smatchet"));
    ImGui::Spacing();
    ImGui::TextWrapped(
        "%s", SmatchetLocalization::T("grid.welcome.blurb",
                                      "Smatchet is a fast desktop grid for your issue tracker. Connect a backend and "
                                      "your issues appear here."));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", SmatchetLocalization::T("grid.welcome.step",
                                                     "To get started, pick a backend in Preferences > Tracker and "
                                                     "paste its API credentials:"));
    ImGui::Spacing();
    struct BackendHint {
        const char* line;
        const char* linkLabel;
        const char* url;
    };
    const BackendHint kHints[] = {
        {"Jira — site URL, account email, and an API token", "Get a Jira API token",
         "https://id.atlassian.com/manage-profile/security/api-tokens"},
        {"GitHub — a personal access token with repo scope", "Get a GitHub token",
         "https://github.com/settings/tokens"},
        {"Plane — workspace URL and a personal API token", "Get a Plane API token",
         "https://docs.plane.so/api-reference/introduction"},
        {"Linear — a personal API key", "Get a Linear API key", "https://linear.app/settings/api"},
    };
    for (int i = 0; i < static_cast<int>(sizeof(kHints) / sizeof(kHints[0])); ++i) {
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextWrapped("%s", SmatchetLocalization::TranslateSource(kHints[i].line));
        ImGui::SameLine();
        ImGui::PushID(i);
        if (ImGui::SmallButton(SmatchetLocalization::TranslateSource(kHints[i].linkLabel))) {
            ctx.app.OpenUrl(kHints[i].url);
        }
        // P2-L5: external-link cue — say where the browser is about to go.
        ImGui::SetItemTooltip("Opens in your browser: %s", kHints[i].url);
        ImGui::PopID();
    }
    ImGui::Spacing();
    if (ImGui::Button(SmatchetLocalization::T("grid.welcome.open_prefs", "Open Preferences"))) {
        d.showPreferences = true;
        d.requestPreferencesFocus = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", SmatchetLocalization::T("grid.welcome.gate_note",
                                                      "The rest of the app unlocks once a connection succeeds."));
    ImGui::EndChild();
}

// H1 (loading) — a sync or catalog fetch is in flight and no rows are cached yet.
void DrawGridLoadingState() {
    if (!BeginCenteredGridStateBlock("##GridLoadingState", 320.0f)) {
        ImGui::EndChild();
        return;
    }
    const int dots = static_cast<int>(::ImGui::GetTime() * 2.0) % 4;
    char label[48];
    std::snprintf(label, sizeof(label), "%s%.*s", SmatchetLocalization::T("grid.state.loading", "Loading issues"), dots,
                  "...");
    ImGui::TextUnformatted(label);
    ImGui::TextDisabled(
        "%s", SmatchetLocalization::T("grid.state.loading.detail", "Fetching this view's issues from the backend."));
    ImGui::EndChild();
}

void RequestGridLoadRetry(UiDrawSession& d) {
    d.triggerCatalogRefetch = true;
    d.connectivityRecoveryTicketResyncPending = true;
}

// H1 (error) — the backend errored and nothing is cached: surface the connectivity
// reason (same text as the status bar / banner) plus an explicit Retry.
void DrawGridErrorState(ActiveProjectDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (!BeginCenteredGridStateBlock("##GridErrorState", 480.0f, d.effectiveUiMode == EffectiveUiMode::Mobile)) {
        ImGui::EndChild();
        return;
    }
    ImGui::TextColored(SmatchetTheme::Colors::StatusBlocked, "%s",
                       SmatchetLocalization::T("grid.state.error", "Couldn't load issues"));
    ImGui::Spacing();
    if (!ctx.trackerBanner.Message.empty()) {
        ImGui::TextWrapped("%s", ctx.trackerBanner.Message.c_str());
    }
    ImGui::Spacing();
    if (ImGui::Button(SmatchetLocalization::T("grid.state.error.retry", "Retry"))) {
        RequestGridLoadRetry(d);
    }
    ImGui::SameLine();
    if (ImGui::Button(SmatchetLocalization::T("grid.state.error.open_prefs", "Open Preferences"))) {
        d.showPreferences = true;
        d.requestPreferencesFocus = true;
    }
    ImGui::EndChild();
}

// H1 (zero results) — connected and loaded, but nothing to show: either the view's query
// matched nothing (`viewIsEmpty`), or the quick filter hides every loaded row. Drawn as a
// one-line strip ABOVE the table (headers + inline new-issue row stay usable below). The
// cause is passed explicitly — a stale filter buffer carried over from a prior view must
// not relabel a genuinely-empty view as a filter miss (Clear filter would be a no-op).
void DrawGridZeroResultsStrip(ActiveProjectDrawCtx& ctx, bool viewIsEmpty) {
    UiDrawSession& d = ctx.d;
    GridPane& pane = ctx.pane;
    const bool filterActive = !viewIsEmpty && GridSearchFiltersRows(pane);
    ImGui::AlignTextToFramePadding();
    if (filterActive) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("grid.state.filter_no_match", "No issues match the filter."));
        ImGui::SameLine();
        if (ImGui::SmallButton(SmatchetLocalization::T("grid.state.clear_filter", "Clear filter"))) {
            pane.gridSearchBuf[0] = '\0';
        }
    } else {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("grid.state.no_results", "No issues match this view."));
        ImGui::SameLine();
        if (ImGui::SmallButton(SmatchetLocalization::T("grid.state.edit_view", "Edit view..."))) {
            d.showViewsDashboard = true;
            d.requestViewsDashboardFocus = true;
        }
    }
}

// Whole-row hover highlight (default on, gated by HighlightGridRowOnHover): without it, only the
// hovered cell (e.g. the Id Selectable) tints, making it hard to tell which row a field belongs to
// at a glance. Blended on top of any status/parent tint the caller already set for RowBg0 rather
// than replacing it, so a hovered status row still reads its status colour, just brighter. Split
// out of the row loop to keep drawActiveProjectGridRows under the function-size/branch caps.
static void ApplyRowHoverHighlight(float rowHeight) {
    ImGuiTable* curTable = ImGui::GetCurrentTable();
    if (!curTable) {
        return;
    }
    // Clamped to the visible body: a row partly under the frozen header or the horizontal scrollbar
    // must not light up while the pointer is over the header / scrollbar.
    const float rowTop = ImGui::GetCursorScreenPos().y;
    const ImVec2 rowMin(curTable->InnerClipRect.Min.x, ImMax(rowTop, curTable->BgClipRect.Min.y));
    const ImVec2 rowMax(curTable->InnerClipRect.Max.x, ImMin(rowTop + rowHeight, curTable->BgClipRect.Max.y));
    if (rowMin.y >= rowMax.y) {
        return;
    }
    // IsWindowHovered() (default flags) is false while a popup/floating window covers the grid, so a
    // row under an open dropdown or tooltip doesn't stay lit — IsMouseHoveringRect alone is geometry-only.
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(rowMin, rowMax, false)) {
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ImGui::GetColorU32(ImGuiCol_HeaderHovered, 0.35f));
    }
}

// One line above the table of a pane with no rows, in place of the loading or error state while a draft keeps the table
// up: why there are no issues, and the retry.
void DrawGridNoAnswerStrip(ActiveProjectDrawCtx& ctx, bool syncLoading) {
    ImGui::AlignTextToFramePadding();
    if (syncLoading) {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("grid.state.loading", "Loading issues"));
        return;
    }
    ImGui::TextColored(SmatchetTheme::Colors::StatusBlocked, "%s",
                       SmatchetLocalization::T("grid.state.error", "Couldn't load issues"));
    if (!ctx.trackerBanner.Message.empty() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", ctx.trackerBanner.Message.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(SmatchetLocalization::T("grid.state.error.retry", "Retry"))) {
        RequestGridLoadRetry(ctx.d);
    }
}

// The grid body of a pane with no rows. True when a loading or error state was drawn in place of the table; false when
// the table is still to be drawn, under a one-line strip that says why it is empty.
bool DrawGridNoRowsState(ActiveProjectDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    // P2-M9: the session-scoped flags below only track the INITIAL sync; every pane
    // runs its own live sync, so a pane mid-first-fetch (sync live, no snapshot rows
    // published yet) must read as loading too — not "No issues match this view."
    const bool paneFirstFetchLoading = ctx.pane.snapshotRevision == 0 && ctx.app.IsPaneSyncLive(ctx.pane.id);
    const bool syncLoading = d.initialTicketSyncLoading || d.fieldCatalogLoading ||
                             ctx.app.IsFieldCatalogRestoring(ctx.pane.id) || d.connectivityRecoveryTicketFetchLoading ||
                             !d.initialTicketSyncStarted || paneFirstFetchLoading;
    const bool noAnswerYet = syncLoading || ctx.trackerBanner.Kind == TrackerConnectivityBannerForUi::Level::Error;
    // The new-issue row is the table's last row, so a draft keeps the table up in place of these states.
    const bool draftRowOpen = ctx.pane.focused && d.newIssueDraftActive && !ctx.columns.empty() &&
                              smatchet::ui::NewIssueDraftAllowed(d.cfg.ReadOnlyMode);
    if (noAnswerYet && !draftRowOpen) {
        ctx.pane.filteredIndices.clear();
        ctx.pane.gridFilterCloseMatches = false;
        ctx.pane.gridState.RectSel.ClearAll();
        if (syncLoading) {
            DrawGridLoadingState();
        } else {
            DrawGridErrorState(ctx);
        }
        return true;
    }
    if (noAnswerYet) {
        DrawGridNoAnswerStrip(ctx, syncLoading);
    } else {
        DrawGridZeroResultsStrip(ctx, /*viewIsEmpty=*/true);
    }
    return false;
}

} // namespace

// The TicketGrid BeginTable block: the five grid section helpers plus the post-layout inside-table
// click detection. Split out of drawActiveProjectWindow under the function-size cap; behaviour-
// identical (the inside-table hit flags write back through the ctx references).
void SmatchetUI::drawActiveProjectTable(ActiveProjectDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    const std::vector<TicketGridColumn>& columns = ctx.columns;

    // keyboard-equivalent: grid.column.move_left, grid.column.move_right, grid.column.narrow, grid.column.widen
    const ImGuiTableFlags tableFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                       ImGuiTableFlags_Reorderable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                       ImGuiTableFlags_Sortable | ImGuiTableFlags_SortMulti |
                                       ImGuiTableFlags_SortTristate | ImGuiTableFlags_NoSavedSettings;

    ImGui::Separator();

    (void)smatchet::ui::RouteWheelToScrollableTooltip();

    // Explicit grid body states (UX critique H1/H4): never render a bare empty table.
    // Welcome / loading / error REPLACE the table; zero-results draws a strip above it.
    // The replacing states skip drawActiveProjectGridRows — the frame-by-frame pruner of
    // stale filteredIndices (indices into a previous, larger snapshot) and the dependent
    // rect selection — so prune here too, or chrome reading them (menu Copy enablement,
    // Ctrl+C in the rect-sel key handler) sees ghosts of the previous snapshot's rows. The
    // search box's close-matches hint describes those rows, so it goes with them.
    if (!d.cfg.BackendHasBeenReachable) {
        ctx.pane.filteredIndices.clear();
        ctx.pane.gridFilterCloseMatches = false;
        ctx.pane.gridState.RectSel.ClearAll();
        DrawGridWelcomeState(ctx);
        return;
    }
    if (ctx.tickets.empty()) {
        if (DrawGridNoRowsState(ctx)) {
            return;
        }
    } else if (ctx.pane.filteredIndices.empty() && GridSearchFiltersRows(ctx.pane)) {
        // Loaded rows exist but the search box's filter hides them all (filteredIndices lags one
        // frame behind the projection rebuild inside the table — fine for a hint strip).
        DrawGridZeroResultsStrip(ctx, /*viewIsEmpty=*/false);
    }
    // Only over a table that is drawn: the welcome / loading / error states above replace it and say why already.
    NoteAndCueCatalogReadOnly(ctx.app, d, ctx.pane, columns, ctx.readOnlyMode);

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 1.0f));
    if (!columns.empty() && ImGui::BeginTable("TicketGrid", static_cast<int>(columns.size()), tableFlags)) {
        // Repair an inverted display-order map before anything reads it (see
        // RepairDesyncedTableDisplayOrder): adding or removing a grid field changes the
        // column count, which is exactly when ImGui can leave the map inconsistent for a
        // NoSavedSettings table.
        ImGuiTable* liveTable = ImGui::GetCurrentTable();
        RepairDesyncedTableDisplayOrder(liveTable);
        // The double-permutation fix (see ResetTableDisplayOrderIfColumnsChanged): detect a
        // column KEY SEQUENCE change since the pane's last draw (a Save in the Views editor,
        // or CaptureHeaderDragColumnOrder's own autosave) and reset the table's per-column
        // DisplayOrder to identity so it doesn't compose on top of the already-reordered
        // columns[] array. Keyed on the actual key sequence, not the cache-invalidation
        // revision, so an unrelated catalog change (e.g. a field label rename) that also
        // bumps the pane's column cache does NOT discard an in-progress or just-settled drag.
        std::vector<std::string> currentColumnKeys;
        currentColumnKeys.reserve(columns.size());
        for (const auto& col : columns) {
            currentColumnKeys.push_back(col.Key);
        }
        const bool columnKeysChanged = currentColumnKeys != ctx.pane.lastDrawnColumnKeys;
        ResetTableDisplayOrderIfColumnsChanged(liveTable, columnKeysChanged);
        if (columnKeysChanged) {
            // ImGui's sort state is per column INDEX too; re-derive it from the view by key so
            // the arrow and the row order stay on the column the user sorted, not its old index.
            ctx.pane.forceApplySortSpecs = true;
            // So is the rectangle selection: after a column is added, removed or moved it would
            // cover different fields, and Ctrl+C / paste would hit them. This runs for every pane
            // on the changed view, not only the one the change was made in.
            ctx.pane.gridState.RectSel.Clear();
        }
        ctx.pane.lastDrawnColumnKeys = std::move(currentColumnKeys);
        // Scenario-driven scroll: honor the target set by ScenarioRunner::Tick so automated
        // tests can drive the grid position without human input. Scenarios address "the
        // grid" — the focused pane.
        if (d.scenarioScrollActive && d.scenarioScrollTarget >= 0 && ctx.pane.focused) {
            ImGui::SetScrollY(static_cast<float>(d.scenarioScrollTarget));
        }
        // Sibling horizontal hook for interaction-injection scenarios. The table inner
        // window (current after BeginTable with ScrollX) is the X-scroll target, mirroring
        // the SetScrollY path above. Gated on the focused pane only.
        if (d.scenarioScrollTargetX >= 0 && ctx.pane.focused) {
            ImGui::SetScrollX(static_cast<float>(d.scenarioScrollTargetX));
        }
        drawActiveProjectGridSetup(ctx);

        drawActiveProjectGridSort(ctx);

        drawActiveProjectGridRows(ctx);

        drawActiveProjectGridNewIssue(ctx);

        drawActiveProjectGridPost(ctx);
        // After full table layout: union outer + inner clip so empty scroll body
        // and padding still count as "inside grid" (OuterRect alone missed H5).
        if (ImGuiContext* g = ImGui::GetCurrentContext()) {
            if (ImGuiTable* tb = g->CurrentTable) {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    ImRect hit(tb->OuterRect);
                    hit.Add(tb->InnerClipRect);
                    if (hit.Contains(ImGui::GetIO().MousePos)) {
                        ctx.ticketGridLeftClickInsideTableHit = true;
                        ctx.rectCellClickedThisFrame = true;
                    }
                }
            }
        }
        ImGui::EndTable();
        if (ctx.removeHeaderMenuColumn && ctx.activeViewForGrid != nullptr) {
            RemoveHeaderMenuColumnFromPaneView(d, ViewState, ctx.pane, *ctx.activeViewForGrid);
        }
    }
    ImGui::PopStyleVar();
}

void SmatchetUI::drawActiveProjectGridSetup(ActiveProjectDrawCtx& ctx) {
    const std::vector<TicketGridColumn>& columns = ctx.columns;
    const TrackerFieldCatalogIndex& catalogIndex = ctx.catalogIndex;
    const ViewDefinition* activeViewForGrid = ctx.activeViewForGrid;
    const bool gridSortEnvironmentChanged = ctx.gridSortEnvironmentChanged;

    SMATCHET_UI_PERF_SCOPE("activeProject:grid.setup");
    // Column WIDTHS ownership gate (Slice 4 — same strict-Id discipline as the sort-apply
    // and column-set gates): a fallback-resolved view (cross-backend unfocused pane) must
    // NOT push ITS widths onto this pane by shared column-key match — a non-owned pane uses
    // its own captured widths or the defaults, never the fallback's (review #986 class).
    const bool widthsArePanesOwn = PaneOwnsView(ctx.pane, activeViewForGrid);
    // Materialise column widths once (§3.1 item 56): avoids an EffectiveColumnWidth scan per
    // column per frame, AND is what drawActiveProjectGridPost compares its post-layout readback
    // against — see ActiveProjectDrawCtx::requestedColumnWidths.
    std::vector<float> colWidths(columns.size());
    ctx.columnScale = ctx.embedded ? ImGui::GetFontSize() / 16.0f : 1.0f;
    // What two columns can fill: the table less its scrollbar and their cell padding and borders.
    const ImGuiStyle& style = ImGui::GetStyle();
    const float phoneAvail = ColumnWidthToStore(ImGui::GetCurrentTable()->OuterRect.GetWidth() - style.ScrollbarSize -
                                                    (style.CellPadding.x * 2.0f + 1.0f) * 2.0f,
                                                ctx.columnScale);
    for (size_t ci = 0; ci < columns.size(); ++ci) {
        colWidths[ci] = widthsArePanesOwn ? EffectiveColumnWidth(*activeViewForGrid, columns[ci].Key)
                                          : DefaultColumnWidthPx(columns[ci].Key);
        if (ctx.embedded) {
            colWidths[ci] = ImTrunc(
                ColumnWidthOnScreen(PhoneColumnWidth(columns[ci].Key, colWidths[ci], phoneAvail), ctx.columnScale));
        }
    }
    for (size_t ci = 0; ci < columns.size(); ++ci) {
        ImGui::TableSetupColumn(columns[ci].Label.c_str(), ImGuiTableColumnFlags_WidthFixed, colWidths[ci]);
    }
    if (widthsArePanesOwn) {
        // Only an owned view is the width authority; a fallback-resolved pane keeps whatever the
        // user resized it to (drawActiveProjectGridPost never captures widths for it either).
        smatchet::ui::SyncGridTableColumnWidths(ImGui::GetCurrentTable(), colWidths, ctx.pane.pendingAutoFitColumn);
    }
    ctx.requestedColumnWidths = std::move(colWidths);
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    ctx.removeHeaderMenuColumn = DrawHeaderRemoveColumnMenuItem(ctx.pane, activeViewForGrid);
    for (int hci = 0; hci < static_cast<int>(columns.size()); ++hci) {
        ImGui::TableSetColumnIndex(hci);
        const TicketGridColumn& hcol = columns[static_cast<size_t>(hci)];

        // Match ImGui::TableHeadersRow(): TableHeader IDs must be unique even when labels repeat.
        ImGui::PushID(hci);
        ImGui::TableHeader(hcol.Label.c_str());
        const ImVec2 headerMin = ImGui::GetItemRectMin();
        const ImVec2 headerMax = ImGui::GetItemRectMax();
        DrawGridHeaderTooltip(hcol);
        // The same test TableHeader just used to open its context menu on this column.
        if (ImGui::IsPopupOpenRequestForItem(ImGuiPopupFlags_None, ImGui::GetItemID())) {
            ctx.pane.headerMenuColumnKey = hcol.Key;
            ctx.pane.headerMenuColumnFieldId = hcol.FieldId;
        }
        smatchet::ui::touch::MarkLastItemAsTouchDragSurface(); // finger drag reorders the column

        const TrackerField* hdrMeta =
            (hcol.ColumnKind == TicketGridColumn::Kind::Id) ? nullptr : catalogIndex.Find(hcol.FieldId);
        DrawTicketGridHeaderContextMenu(hcol, hdrMeta);
        DrawGridHeaderLock(hcol, headerMin.x, headerMin.y, headerMax.x, headerMax.y);
        ImGui::PopID();
    }

    // Apply persisted sort from the view only when the grid context changes or the Sort By popup edits it.
    // Ownership-gated (review HIGH-2): a fallback-resolved view (cross-backend unfocused
    // pane) must never push ITS SortSpecs onto this pane — shared column keys like
    // status/summary would match and re-sort the wrong grid. Same strict-Id discipline
    // as the sort WRITE mirror in drawActiveProjectGridSort.
    if (PaneOwnsView(ctx.pane, activeViewForGrid)) {
        ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
        const bool hasPersistedSort = !activeViewForGrid->SortSpecs.empty();
        const bool shouldApplyPersistedSort = specs && (gridSortEnvironmentChanged || ctx.pane.forceApplySortSpecs);
        if (shouldApplyPersistedSort) {
            // Re-applying whenever ImGui briefly reports zero specs can override a header click that is
            // cycling through tri-state sort directions.
            for (int c = 0; c < static_cast<int>(columns.size()); ++c) {
                ImGui::TableSetColumnSortDirection(c, ImGuiSortDirection_None, false);
            }
            if (hasPersistedSort) {
                int appliedSortCount = 0;
                for (const ViewSortSpec& vs : activeViewForGrid->SortSpecs) {
                    const ImGuiSortDirection direction = static_cast<ImGuiSortDirection>(vs.Direction);
                    if (!IsPersistableSortDirection(direction))
                        continue;
                    int colIndex = -1;
                    auto colIt = std::find_if(columns.begin(), columns.end(),
                                              [&](const auto& col) { return col.Key == vs.ColumnKey; });
                    if (colIt != columns.end()) {
                        colIndex = static_cast<int>(std::distance(columns.begin(), colIt));
                    }
                    if (colIndex >= 0) {
                        ImGui::TableSetColumnSortDirection(colIndex, direction, appliedSortCount > 0);
                        ++appliedSortCount;
                    }
                }
            }
        }
    }
}

void SmatchetUI::drawActiveProjectGridSort(ActiveProjectDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    GridPane& pane = ctx.pane;
    const std::vector<CachedTicket>& tickets = ctx.tickets;
    const std::vector<TicketGridColumn>& columns = ctx.columns;
    const TrackerFieldCatalogIndex& catalogIndex = ctx.catalogIndex;
    ViewDefinition* activeViewForGrid = ctx.activeViewForGrid;
    const bool gridSortEnvironmentChanged = ctx.gridSortEnvironmentChanged;
    char* lastFilter = pane.lastSearchBuf; // per-pane (was a SmatchetUI member; the filter is per-pane now)

    SMATCHET_UI_PERF_SCOPE("activeProject:grid.sort");
    ImGuiTableSortSpecs* sortSpecs = ImGui::TableGetSortSpecs();
    const bool specsCameFromView = gridSortEnvironmentChanged || pane.forceApplySortSpecs;
    if (gridSortEnvironmentChanged || pane.forceApplySortSpecs) {
        pane.cachedSortValid = false;
        pane.forceApplySortSpecs = false;
    }
    if (sortSpecs && sortSpecs->SpecsDirty) {
        pane.cachedSortValid = false;
        sortSpecs->SpecsDirty = false;

        // Sync header clicks back to View definition (focused pane only — the
        // view-definition mirror is session-level unsaved-edit state). Gate on LIVE
        // focus — this frame's window-focus report — not last frame's pane.focused:
        // a sort click into a not-yet-focused pane processes on the SAME frame ImGui
        // moves focus, and the stale flag dropped the mirror while SpecsDirty was
        // already cleared above, so the sort applied visually but never reached the
        // view (review HIGH-3). The mirror must ALSO target the pane's OWN view:
        // on that same focus-click frame a cross-backend pane renders the
        // fallback-resolved view (the other backend's active view — HIGH-1 refuses
        // the identity write but still returns the fallback), and mirroring into it
        // would durably misdirect the sort into the other pane's view definition
        // (delta-review HIGH, second-order of the live-focus widening). The strict
        // Id equality is sufficient on its own: resolvePaneView's self-repair runs
        // earlier in this same draw and rewrites every repair-eligible pane's
        // viewId to the rendered view's Id, so any pane still mismatching here is
        // exactly a repair-refused cross-backend pane (including the empty-viewId
        // one persisted from an empty bucket) — the states that must not mirror.
        const bool paneLiveFocused = pane.focused || d.paneWindowFocusedThisFrame == pane.id;
        const bool viewIsPanesOwn = PaneOwnsView(pane, activeViewForGrid);
        // Rules the view just handed to the table are not mirrored back: the table holds no key whose direction is off,
        // so the mirror would delete the row the views editor is showing.
        if (paneLiveFocused && viewIsPanesOwn && !specsCameFromView) {
            SyncHeaderSortClicksToView(d, pane, sortSpecs, columns, *activeViewForGrid);
        }
    }
    // Keyed on the PANE's snapshot revision (not the live revision) so a non-focused
    // pane's frozen snapshot doesn't re-sort on every background sync tick.
    const std::uint64_t activeTicketsRevision = pane.snapshotRevision;
    if (activeTicketsRevision != pane.cachedSortTicketsRevision) {
        pane.cachedSortValid = false;
    }
    const std::uint64_t catalogRevision = app.GetFieldCatalogRevision();
    if (catalogRevision != pane.cachedSortCatalogRevision) {
        pane.cachedSortValid = false;
    }

    // A pane on another tracker is drawn over the focused view as a stand-in: its own view's switches decide here.
    const GridHierarchyOptions hierarchy = HierarchyOptionsForView(
        PaneOwnsView(pane, activeViewForGrid) ? activeViewForGrid
                                              : ViewState.FindInBucket(pane.backendKey, pane.viewId));
    const std::string fingerprint = BuildGridSortFingerprint(sortSpecs, hierarchy);

    // Compare RAW box text: a change that only flips the classification (plain words gaining an
    // "=") leaves the effective filter empty but must still rebuild the projection.
    bool filterChanged = (std::strcmp(lastFilter, pane.gridSearchBuf) != 0);
    if (filterChanged) {
        // A search clears the row selection and the range, kept ids included (else the identity remap brings the rows
        // back).
        pane.gridState.RectSel.ClearAll();
        pane.gridState.RectSel.KeepIssueIds.clear();
        pane.gridState.RectSel.KeepRows.clear();
    }

    // Treat sort+filter as one cached projection with a dirty flag and refresh it at a bounded interval (500ms)
    // during streaming
    bool needsProjectionRefresh = false;
    if (!pane.cachedSortValid || pane.cachedSortFingerprint != fingerprint ||
        pane.cachedSortedIndices.size() != tickets.size() || activeTicketsRevision != pane.cachedSortTicketsRevision ||
        catalogRevision != pane.cachedSortCatalogRevision || filterChanged) {
        needsProjectionRefresh = true;
    }

    bool okToRefreshProjection = true;
    if (app.IsStreamingSyncActive() && needsProjectionRefresh) {
        // Debounce cheap reshuffles while tickets stream, but never delay a user-driven sort change:
        // header/persist fingerprint differs from last applied projection → apply immediately (fixes header
        // clicks feeling stuck while Sort By still worked due to slower interaction pacing).
        const bool sortKeyChanged = (fingerprint != pane.cachedSortFingerprint);
        auto now = std::chrono::steady_clock::now();
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - pane.lastGridSortAt).count();
        if (!sortKeyChanged && elapsedMs < 500) {
            okToRefreshProjection = false;
        }
    }

    if (needsProjectionRefresh && okToRefreshProjection) {
        RebuildGridSortAndFilterProjection(pane, d.cfg, sortSpecs, tickets, columns, catalogIndex, fingerprint,
                                           activeTicketsRevision, catalogRevision, lastFilter,
                                           sizeof(pane.lastSearchBuf), hierarchy);
    }
}

// The project the catalog this pane's cells read this frame was fetched for ("" = unscoped), always the key read with
// that catalog's snapshot: the pane's cached own-catalog key when resolvePaneCatalog routed it to its own index, else
// `sharedIndexProjectKey`, the key read with the shared frame index's snapshot. Never a live read, which can belong
// to another catalog (focus moved after the shared index was built; a re-created context at the cached revision).
static const std::string& RoutedCatalogProjectKey(const GridPane& pane, const std::string& sharedIndexProjectKey) {
    return pane.cachedPaneCatalogValid ? pane.cachedPaneCatalogProjectKey : sharedIndexProjectKey;
}

// The selection, the cell range and the active cell are drawn by sort-order row index and kept by identity
// (SpreadsheetState: KeepIssueIds / RangeIssueIds / ActiveIssueId). A change of sort order, shown rows or row count
// re-expresses them in the new order (Remap) instead of clearing them: a sync, a re-sort or a landed edit moves the
// rows, and only a row that left the view drops out of the selection. A search changes the shown order without
// changing the sort signature, hence the filtered-rows revision.
static void RemapGridSelectionIdentity(GridPane& pane, const std::vector<CachedTicket>& tickets,
                                       const std::vector<TicketGridColumn>& columns, std::uint64_t gridSortSig,
                                       bool rowsShrunk) {
    GridRectSelection& rectSel = pane.gridState.RectSel;
    SpreadsheetState& gs = pane.gridState;
    const bool shownRowsChanged = gs.ShownRowsRevision != pane.filteredRowsRevision;
    const bool orderChanged = (rectSel.HasAnySelection() || !rectSel.KeepIssueIds.empty()) &&
                              (rectSel.SortSignature != gridSortSig || shownRowsChanged);
    const GridShownRowIds shownIds{pane.filteredIndices, tickets};
    const GridDrawnColumnFieldIds columnIds{columns};
    const int shownRowCount = static_cast<int>(pane.filteredIndices.size());
    const int drawnColumnCount = static_cast<int>(columns.size());
    if (orderChanged || rowsShrunk) {
        rectSel.Remap(shownRowCount, shownIds, drawnColumnCount, columnIds, gridSortSig,
                      pane.cachedSortTicketsRevision == pane.snapshotRevision);
    } else if (rectSel.SortSignature == gridSortSig) {
        rectSel.SyncRows(shownRowCount, shownIds); // a gesture (or a menu) changed Rows: mirror it by identity
    }
    gs.ShownRowsRevision = pane.filteredRowsRevision;
    gs.ResolveActive(shownRowCount, shownIds, drawnColumnCount, columnIds, gridSortSig);
    if (gs.ScrollToRow >= shownRowCount) {
        gs.ScrollToRow = gs.ScrollToCol = -1; // the row left the view: a pending scroll must not land elsewhere later
    }
    // PageUp / PageDown move one body of rows: the room below the header row, in rows. The cursor is below the header
    // here, at the same place however far the rows are scrolled (the row is frozen), and so is the lower edge of the
    // visible part. GetContentRegionAvail() is not used: its end moves with the scroll, and ImGui clamps it.
    const float bodyRowH = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
    const float bodyH = ImGui::GetCurrentWindowRead()->InnerRect.Max.y - ImGui::GetCursorScreenPos().y;
    const int bodyRows = bodyRowH > 0.0f ? static_cast<int>(bodyH / bodyRowH) : 0;
    gs.PageRows = bodyRows > 2 ? bodyRows - 1 : 1;
}

void SmatchetUI::drawActiveProjectGridRows(ActiveProjectDrawCtx& ctx) {
    AppController& app = ctx.app;
    GridPane& pane = ctx.pane;
    const std::vector<CachedTicket>& tickets = ctx.tickets;
    const std::vector<TicketGridColumn>& columns = ctx.columns;
    const bool readOnlyMode = ctx.readOnlyMode;
    std::uint64_t& gridSortSig = ctx.gridSortSig;

    gridSortSig = ComputeGridSortSignature(pane.cachedSortFingerprint, pane.snapshotRevision, tickets.size());
    SMATCHET_UI_PERF_SCOPE("activeProject:grid.rows");
    // The pending-edit cue (offline queue) of this pane's rows: the index is rebuilt only when a queue snapshot changed
    // (no SQLite, no per-row work), and the pane's own cache namespace keys every row lookup below.
    RefreshPendingOverlay(app, ctx.d);
    ctx.cacheBackendKey = app.PaneCacheBackendKey(pane.id);
    ctx.catalogProjectKey = RoutedCatalogProjectKey(pane, gridFrameCtx_.catalogProjectKey);
    ctx.cellMenu = GridKeyCellMenuCtx{&ctx.tickets,      &pane.filteredIndices,   &ctx.columns,
                                      &ctx.catalogIndex, &pane.gridState.RectSel, -1,
                                      nullptr,           &ctx.cacheBackendKey,    &ctx.catalogProjectKey};
    const size_t oldFilteredCount = pane.filteredIndices.size();
    pane.filteredIndices.erase(std::remove_if(pane.filteredIndices.begin(), pane.filteredIndices.end(),
                                              [&](size_t idx) { return idx >= tickets.size(); }),
                               pane.filteredIndices.end());
    const bool rowsShrunk = pane.filteredIndices.size() != oldFilteredCount;
    const std::vector<size_t>& indicesToUse = pane.filteredIndices;
    std::string& boundKey = pane.gridState.BoundBackendKey;
    if (boundKey != ctx.cacheBackendKey &&
        smatchet::cache_keys::IsSameLinearSiteIdentified(ctx.d.cfg, boundKey, ctx.cacheBackendKey)) {
        boundKey = ctx.cacheBackendKey; // the same rows under their final key: an open editor keeps its text
    }
    pane.gridState.BindBackend(ctx.cacheBackendKey);
    RemapGridSelectionIdentity(pane, tickets, columns, gridSortSig, rowsShrunk);

    // Per-frame cache: raw status string → highlight color. Avoids ToLowerAsciiCopy +
    // 4 find() per visible row — each unique status value is lowercased only once.
    std::unordered_map<std::string, ImVec4> statusColorMap;
    auto StatusRowColor = [&](const std::string& raw) -> ImVec4 {
        const auto it = statusColorMap.find(raw);
        if (it != statusColorMap.end())
            return it->second;
        const std::string lower = ToLowerAsciiCopy(raw);
        ImVec4 color(0, 0, 0, 0);
        if (lower.find("done") != std::string::npos || lower.find("resolved") != std::string::npos)
            color = SmatchetTheme::Colors::StatusDone;
        else if (lower.find("progress") != std::string::npos)
            color = SmatchetTheme::Colors::StatusInProgress;
        else if (lower.find("todo") != std::string::npos || lower.find("open") != std::string::npos ||
                 lower.find("backlog") != std::string::npos)
            color = SmatchetTheme::Colors::StatusToDo;
        else if (lower.find("block") != std::string::npos)
            color = SmatchetTheme::Colors::StatusBlocked;
        statusColorMap.emplace(raw, color);
        return color;
    };

    // ticket-change-monitor: one-shot scroll to a focus-requested ticket (a Notification Center row
    // click → FocusTicketInGrid latches d.pendingFocusIssueId). Resolve the target's ordered row
    // index and pixel-scroll to it — clipper-safe, mirroring the scenario SetScrollY path — then
    // clear the latch. Focused pane only, so a background pane showing the same id doesn't grab it.
    if (!ctx.d.pendingFocusIssueId.empty() && pane.focused) {
        const float rowH = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
        for (size_t r = 0; r < indicesToUse.size(); ++r) {
            const size_t ti = indicesToUse[r];
            if (ti < tickets.size() && tickets[ti].id == ctx.d.pendingFocusIssueId) {
                ImGui::SetScrollY(static_cast<float>(r) * rowH);
                ctx.d.pendingFocusIssueId.clear();
                break;
            }
        }
    }

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(indicesToUse.size()));
    // Rows a keyboard move is heading for stay drawn (and so reachable by the scroll) wherever the clipper window
    // sits: without this, a cell the arrows moved far off screen is never submitted and never scrolled to.
    if (pane.gridState.ScrollToRow >= 0 && pane.gridState.ScrollToRow < static_cast<int>(indicesToUse.size())) {
        clipper.IncludeItemByIndex(pane.gridState.ScrollToRow);
    }
    while (clipper.Step()) {
        for (int clippedRow = clipper.DisplayStart; clippedRow < clipper.DisplayEnd; ++clippedRow) {
            const size_t r = static_cast<size_t>(clippedRow);
            const size_t ticketIndex = indicesToUse[r];
            if (ticketIndex >= tickets.size())
                continue;
            const CachedTicket& ticket = tickets[ticketIndex];
            bool isActiveIssue = (pane.gridState.ActiveIssueId == ticket.id);
            const bool idKeySelectableSelected = pane.gridState.RectSel.RowSelected(clippedRow);
            const bool activeIssueWasThisRow = isActiveIssue;
            if (isActiveIssue && !readOnlyMode) {
                app.WarmIssueEditMetaAsync(ticket.id);
            }
            thread_local char rowPerfLabel[288];
            const char* rowPerfScopeName = nullptr;
            if (isActiveIssue) {
                std::snprintf(rowPerfLabel, sizeof(rowPerfLabel), "activeProject:row[%zu] %s", r, ticket.id.c_str());
                rowPerfLabel[sizeof(rowPerfLabel) - 1] = '\0';
                rowPerfScopeName = rowPerfLabel;
            }
            SMATCHET_UI_PERF_SCOPE(rowPerfScopeName);
            // One line of text + table cell Y padding (compact; close to a single-line InputText without
            // TextLineHeightWithSpacing’s extra line gap). Do not use GetContentRegionAvail().y for row height.
            const float kTicketGridRowH = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
            ImGui::TableNextRow(0, kTicketGridRowH);

            // Status-based Row Highlighting — color looked up from a per-frame cache so
            // ToLowerAsciiCopy + 4 string::find are paid once per unique status value,
            // not once per visible row. Cache is a lambda-captured unordered_map.
            const ImVec4 statusColor = StatusRowColor(ticket.GetFieldValue("status"));
            // Parent-hierarchy depth for this row (Id-cell indent); 0 unless StoryGroupSort is on
            // with parents shown (HideParents flattens the indent and drops the tint).
            ctx.currentRowDepth = (ticketIndex < pane.cachedDepths.size()) ? pane.cachedDepths[ticketIndex] : 0;
            // Unconfirmed local edit of this row (offline queue): one hash lookup, none when nothing is queued.
            ctx.currentRowPending =
                smatchet::sync::PendingRowCueFor(ctx.d.pendingOverlay, ctx.cacheBackendKey, ticket.id);
            if (statusColor.w > 0.0f) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0,
                                       ImGui::GetColorU32(ImVec4(statusColor.x, statusColor.y, statusColor.z, 0.12f)));
            } else if (!pane.cachedParentIds.empty() && pane.cachedParentIds.count(ticket.id) != 0) {
                // Parent-row tint (FS parity): status colour wins; a parent that is itself nested
                // gets the half-strength tint so the tree reads top-down.
                const SmatchetThemeSemanticColors& semantic = SmatchetTheme::GetActiveSemanticColors();
                const ImVec4& tint = ctx.currentRowDepth > 0 ? semantic.ParentRowNestedBg : semantic.ParentRowBg;
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(tint));
            }

            if (ctx.d.cfg.HighlightGridRowOnHover) {
                ApplyRowHoverHighlight(kTicketGridRowH);
            }

            for (int colIndex = 0; colIndex < static_cast<int>(columns.size()); ++colIndex) {
                drawActiveProjectGridCell(ctx, ticket, columns[static_cast<size_t>(colIndex)], clippedRow, colIndex,
                                          idKeySelectableSelected, activeIssueWasThisRow, kTicketGridRowH);
            }
        }
    }
}

void SmatchetUI::drawActiveProjectGridPost(ActiveProjectDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    const std::vector<TicketGridColumn>& columns = ctx.columns;
    ViewDefinition* activeViewForGrid = ctx.activeViewForGrid;

    SMATCHET_UI_PERF_SCOPE("activeProject:grid.post");
    // After layout: a fit requested this frame is applied by the next BeginTable (see
    // GridPane::pendingAutoFitColumn); the width capture below then persists the fitted width.
    ctx.pane.pendingAutoFitColumn = smatchet::ui::PendingSingleColumnAutoFit(ImGui::GetCurrentTable());
    RouteVerticalWheelToHorizontalAtTableVerticalEnds(ImGui::GetCurrentTable(), d, ctx.pane);
    smatchet::ui::DriveGridHeaderDragReorder(ImGui::GetCurrentTable());

    // Capture column widths + a header-drag reorder into the active view IN MEMORY so the
    // grid renders the user's drag immediately, and arm the debounced disk save
    // (column-view-save-simplification: layout autosaves — no dirty flag, no strip, no
    // snapshot; the moment a resize/reorder happens it IS the view, same as it already was
    // in memory, just now also persisted without a Save click). Sort is handled entirely by
    // the event-driven SyncHeaderSortClicksToView (drawActiveProjectGridSort) — the
    // every-frame mirror this function used to also do here is deleted: reading
    // ImGui::TableGetSortSpecs() unconditionally on every frame could observe a transient
    // SpecsCount==0 and wipe a view's SortSpecs mid-cycle.
    //
    // Strict view ownership: `columns` was built for the RENDERED view, but every write below
    // lands in ViewState.GetActiveViewMutable() — a different object whenever resolvePaneView
    // hands back something that is not this pane's own view (a cross-backend pane whose
    // self-repair is refused renders the other backend's active view, and a pane holding its
    // OWN stored view is not necessarily the globally-active one). Without the Id equality a
    // width drag or a header reorder in such a pane bakes one view's column keys into another
    // view's Columns. Same class as the HIGH-1 sort-mirror guard in drawActiveProjectGridSort,
    // and the same argument makes Id equality sufficient: resolvePaneView's self-repair
    // already ran this draw, so a pane still mismatching here is exactly a repair-refused one.
    const bool paneOwnsRenderedView = PaneOwnsView(ctx.pane, activeViewForGrid);
    if (paneOwnsRenderedView && ctx.pane.focused) {
        ViewDefinition* mutableActive = ViewState.GetActiveViewMutable();
        if (mutableActive && mutableActive->Id == ctx.pane.viewId) {
            bool widthChanged = false;
            ImGuiTable* table = ImGui::GetCurrentTable();
            if (table) {
                for (int i = 0; i < static_cast<int>(columns.size()); ++i) {
                    const std::string& key = columns[static_cast<size_t>(i)].Key;
                    // Not WidthGiven: that is also smaller while the frozen Key column has too little room (#3535).
                    const float given = smatchet::ui::GridColumnWidthBeforeCap(*table, i);
                    const float requested = (static_cast<size_t>(i) < ctx.requestedColumnWidths.size())
                                                ? ctx.requestedColumnWidths[static_cast<size_t>(i)]
                                                : given;
                    if (ShouldCaptureColumnWidth(requested, given, 0.5f)) {
                        auto it = std::find_if(mutableActive->Columns.begin(), mutableActive->Columns.end(),
                                               [&](const ViewColumn& c) { return c.Key == key; });
                        if (it != mutableActive->Columns.end()) {
                            it->Width = ColumnWidthToStore(given, ctx.columnScale);
                            if (ctx.embedded) {
                                it->Width = PhoneResizedWidth(key, it->Width);
                            }
                            widthChanged = true;
                        }
                    }
                }
            }
            if (widthChanged) {
                ViewState.BumpRevision();
                d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
            }

            // Capture a user-driven column reorder (drag the header); see
            // CaptureHeaderDragColumnOrder — autosaves + bumps revision itself.
            CaptureHeaderDragColumnOrder(d, ViewState, columns, *mutableActive);

            // After the captures, which compare against this frame's layout.
            ApplyGridColumnRequest(d, ViewState, ctx.pane, columns, *mutableActive, ctx.columnScale, ctx.embedded);
        }
    }
}
