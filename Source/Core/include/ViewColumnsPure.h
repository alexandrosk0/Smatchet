#pragma once

// Pure (ImGui-free) helpers around ViewDefinition::Columns — the single ordered source of
// truth for which grid columns exist and where. Replaces the former ColumnOrder + ColumnWidths
// + Fields triple: Fields is now DERIVED from Columns (FieldIdsFromColumns), never assigned
// directly, so the "Fields re-sorted alphabetically on save reshuffles the column tail" and
// "column reorder drops to the end because ColumnOrder went stale" failure classes become
// structurally unrepresentable rather than merely discouraged. See docs/plans/active/
// column-view-save-simplification.md for the full root-cause writeup this header fixes.
//
// Bucket-A testable (tests/Core/ViewColumnsPure.test.cpp) — no ImGui, no session state.

#include "Config/ConfigManager.h"
#include "StringUtil.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ViewColumn itself is declared in Config/ConfigManager.h, so ViewDefinition can hold a
// column vector without every TU that touches ViewDefinition pulling in this header. A zero
// Width there means unset, falling back to DefaultColumnWidthPx below. NormalizeViewDefinition
// always fills it, so a normalized view never carries a zero width.

/// The one width every column falls back to when it has no explicit stored value: 90px for
/// the synthetic "id" column, 180px for everything else. Single definition shared by the grid
/// setup (what width to request), the writeback (what "default" means for the compare), and
/// NormalizeViewDefinition (what to fill a zero width with) — previously three separate
/// 90.0f/180.0f literals that could (and did) drift.
inline float DefaultColumnWidthPx(const std::string& key) { return key == "id" ? 90.0f : 180.0f; }

/// Widest stored column width honoured. Anything wider, non-finite or non-positive is "unset" (the
/// kind default): a non-finite float serializes to JSON null, which would make the views file fail to
/// load.
constexpr float kMaxViewColumnWidthPx = 10000.0f;

/// `width` if it is a usable stored width (finite, > 0, <= kMaxViewColumnWidthPx), else 0 (unset).
inline float SanitizeViewColumnWidth(double width) {
    return (std::isfinite(width) && width > 0.0 && width <= kMaxViewColumnWidthPx) ? static_cast<float>(width) : 0.0f;
}

/// True for a canonical column key the grid can render: the synthetic "id" column or "field:<id>".
inline bool IsRenderableGridColumnKey(const std::string& canonicalKey) {
    return canonicalKey == "id" || (canonicalKey.compare(0, 6, "field:") == 0 && canonicalKey.size() > 6);
}

/// The width a column would render at: its stored value if present and positive, else the
/// kind default. Missing-key and explicit-default-value compare equal — this is what makes a
/// fresh view (only "id" has a stored width) read as NOT dirty on first render.
inline float EffectiveColumnWidth(const ViewDefinition& view, const std::string& key) {
    for (const auto& col : view.Columns) {
        if (col.Key == key) {
            return col.Width > 0.0f ? col.Width : DefaultColumnWidthPx(key);
        }
    }
    return DefaultColumnWidthPx(key);
}

/// Stored widths are desktop pixels at 16 pt. `scale` turns them into screen pixels where the text is larger (the
/// phone); it is exactly 1 on the desktop, so a width there is what the view stores.
inline float ColumnWidthOnScreen(float stored, float scale) { return stored * scale; }
inline float ColumnWidthToStore(float onScreen, float scale) { return scale > 0.0f ? onScreen / scale : onScreen; }

/// The width a phone gives a column the user never resized (its stored width is still the default): the summary
/// takes what the key column leaves of `availLogical` (the list's width in stored units), so key and title show
/// together without a scroll; the rest are narrower than on a desktop. A resized column keeps the user's width.
inline float PhoneColumnWidth(const std::string& key, float stored, float availLogical) {
    constexpr float kKeyWidth = 80.0f;
    if (std::fabs(stored - DefaultColumnWidthPx(key)) > 0.5f) {
        return stored;
    }
    if (key == "id") {
        return kKeyWidth;
    }
    return key == "field:summary" ? std::max(120.0f, availLogical - kKeyWidth) : 120.0f;
}

/// The width to store for a column resized on a phone. One that lands on the desktop default is moved just past it:
/// PhoneColumnWidth reads the default as "never resized" and would put the phone's own width back.
inline float PhoneResizedWidth(const std::string& key, float stored) {
    const float untouched = DefaultColumnWidthPx(key);
    return std::fabs(stored - untouched) > 0.5f ? stored : untouched + 1.0f;
}

/// True when a captured width differs from what we asked ImGui to render meaningfully enough
/// to persist. `requested` is the width the grid setup pushed via TableSetupColumn this frame;
/// `given` is the column's own width read back after layout, before ImGui caps it to the visible room. On an untouched
/// column these are equal (or within layout-clamp noise), so this returns false on every frame with no user interaction
/// — the direct fix for the phantom "unsaved changes" strip on launch.
inline bool ShouldCaptureColumnWidth(float requested, float given, float tolPx) {
    return std::fabs(requested - given) > tolPx;
}

/// Column ids (the "field:<id>" part, in order, "id" excluded) derived from an ordered column
/// list — this is how ViewDefinition::Fields is produced now. Anything not "field:"-prefixed
/// (only "id" should ever reach here from a normalized Columns list) is skipped defensively.
inline std::vector<std::string> FieldIdsFromColumns(const std::vector<ViewColumn>& columns) {
    std::vector<std::string> ids;
    ids.reserve(columns.size());
    for (const auto& col : columns) {
        if (col.Key.compare(0, 6, "field:") == 0) {
            ids.push_back(col.Key.substr(6));
        }
    }
    return ids;
}

/// Rebuild an ordered column list from the pre-Columns on-disk shape (legacy `fields` +
/// `column_order` + `column_widths`), reproducing TicketGridColumnsBuilder::Build's ordering
/// EXACTLY: `columnOrder` keys first (canonicalized, deduped, dropping anything that doesn't
/// name a real field), then every remaining `fields`-derived key appended in `fields` order.
/// This is what makes the v2->v3 migration a no-op for every existing view on disk — nothing
/// moves on upgrade unless it was already reshuffled by the alphabetical-Fields save bug, in
/// which case this restores it to columnOrder's order (the last-known-good visual layout).
inline std::vector<ViewColumn> MigrateLegacyColumns(const std::vector<std::string>& fields,
                                                    const std::vector<std::string>& columnOrder,
                                                    const std::unordered_map<std::string, float>& widths) {
    std::vector<std::string> allKeys;
    allKeys.push_back("id");
    std::unordered_set<std::string> seenFieldIds;
    for (const auto& raw : fields) {
        const std::string id = CanonicalizeGridFieldId(TrimCopyAsciiWhitespace(raw));
        if (id.empty() || !seenFieldIds.insert(id).second) {
            continue;
        }
        allKeys.push_back("field:" + id);
    }
    const std::unordered_set<std::string> validKeys(allKeys.begin(), allKeys.end());

    std::vector<std::string> ordered;
    std::unordered_set<std::string> used;
    for (const auto& raw : columnOrder) {
        const std::string key = CanonicalGridColumnKey(raw);
        if (validKeys.find(key) == validKeys.end() || !used.insert(key).second) {
            continue;
        }
        ordered.push_back(key);
    }
    for (const auto& key : allKeys) {
        if (used.insert(key).second) {
            ordered.push_back(key);
        }
    }

    std::vector<ViewColumn> result;
    result.reserve(ordered.size());
    for (const auto& key : ordered) {
        const auto it = widths.find(key);
        result.push_back({key, it != widths.end() ? it->second : 0.0f});
    }
    return result;
}

/// Canonicalize + dedupe `view.Columns` (keeping first occurrence), drop keys the grid cannot render
/// (not "id" or "field:<id>"), guarantee `"id"` is present (prepended if absent), fill every unset or
/// unusable width (SanitizeViewColumnWidth) from DefaultColumnWidthPx,
/// regenerate `view.Fields` from the result, and prune `view.SortSpecs` entries whose key is
/// no longer a column. Idempotent: calling it twice in a row is a no-op the second time. This
/// is both the load-time migration step and the general "make a ViewDefinition internally
/// consistent" call — run it after any edit that touches Columns/Fields/SortSpecs.
inline void NormalizeViewDefinition(ViewDefinition& view) {
    std::vector<ViewColumn> normalized;
    std::unordered_set<std::string> seen;
    normalized.reserve(view.Columns.size() + 1);
    for (const auto& col : view.Columns) {
        const std::string key = CanonicalGridColumnKey(col.Key);
        // A key the grid never renders would make the rendered order differ from Columns forever, so
        // the header-drag writeback would rewrite the view every frame.
        if (!IsRenderableGridColumnKey(key) || !seen.insert(key).second) {
            continue;
        }
        const float stored = SanitizeViewColumnWidth(col.Width);
        normalized.push_back({key, stored > 0.0f ? stored : DefaultColumnWidthPx(key)});
    }
    const bool hasId =
        std::any_of(normalized.begin(), normalized.end(), [](const ViewColumn& c) { return c.Key == "id"; });
    if (!hasId) {
        normalized.insert(normalized.begin(), ViewColumn{"id", DefaultColumnWidthPx("id")});
    }
    view.Columns = std::move(normalized);
    view.Fields = FieldIdsFromColumns(view.Columns);

    std::unordered_set<std::string> keySet;
    keySet.reserve(view.Columns.size());
    for (const auto& col : view.Columns) {
        keySet.insert(col.Key);
    }
    view.SortSpecs.erase(
        std::remove_if(view.SortSpecs.begin(), view.SortSpecs.end(),
                       [&](const ViewSortSpec& s) { return keySet.find(s.ColumnKey) == keySet.end(); }),
        view.SortSpecs.end());
}

/// Reorder `view.Columns` to `order` (a list of keys, canonicalized on the way in), preserving
/// each column's width. A key in `order` that does not name an existing column is dropped and
/// returned in the result so a caller (the `view.set_column_order` command) can report it as
/// ignored rather than silently swallowing a typo. A column NOT named in `order` keeps its
/// relative position and is appended after the ordered ones — reordering must never silently
/// remove a column, matching TicketGridColumnsBuilder's own tail-append semantics. Ends by
/// running NormalizeViewDefinition, so Fields/SortSpecs stay in lock-step. Used by both the
/// header-drag writeback (where `order` is already a complete permutation, so nothing is
/// ignored or tail-appended) and the column-order command (where it may be partial).
inline std::vector<std::string> ReorderViewColumns(const std::vector<std::string>& order, ViewDefinition& view) {
    std::unordered_map<std::string, ViewColumn> byKey;
    byKey.reserve(view.Columns.size());
    for (const auto& col : view.Columns) {
        byKey[col.Key] = col;
    }

    std::vector<ViewColumn> reordered;
    std::vector<std::string> ignored;
    std::unordered_set<std::string> used;
    reordered.reserve(view.Columns.size());
    for (const auto& raw : order) {
        const std::string key = CanonicalGridColumnKey(raw);
        const auto it = byKey.find(key);
        if (it == byKey.end()) {
            ignored.push_back(raw);
            continue;
        }
        if (!used.insert(key).second) {
            continue;
        }
        reordered.push_back(it->second);
    }
    for (const auto& col : view.Columns) {
        if (used.insert(col.Key).second) {
            reordered.push_back(col);
        }
    }

    view.Columns = std::move(reordered);
    NormalizeViewDefinition(view);
    return ignored;
}

/// Moves `key` one place (`direction` < 0 left, > 0 right) in `drawnKeys`, the grid's columns in drawn order.
/// The first drawn column is frozen while the grid scrolls, so it never moves and nothing moves before it.
/// False, leaving the order as it was, when `key` is not drawn or cannot move that way.
inline bool MoveDrawnColumn(std::vector<std::string>& drawnKeys, const std::string& key, int direction) {
    const auto it = std::find(drawnKeys.begin(), drawnKeys.end(), key);
    if (it == drawnKeys.end() || it == drawnKeys.begin() || direction == 0) {
        return false;
    }
    const std::size_t from = static_cast<std::size_t>(it - drawnKeys.begin());
    if (direction < 0 ? from == 1 : from + 1 == drawnKeys.size()) {
        return false;
    }
    std::swap(drawnKeys[from], drawnKeys[direction < 0 ? from - 1 : from + 1]);
    return true;
}

/// The width one keyboard step gives a column of width `current`: `step` wider (`direction` > 0) or narrower,
/// held between `minPx` and kMaxViewColumnWidthPx.
inline float StepColumnWidth(float current, int direction, float step, float minPx) {
    const float next = current + (direction < 0 ? -step : step);
    return std::min(kMaxViewColumnWidthPx, std::max(minPx, next));
}

/// Moves sort rule `index` one place up (`direction` < 0) or down. Returns the index the rule ends at (`index`
/// itself at an end of the list), -1 when `index` is no rule.
inline int MoveSortRule(std::vector<ViewSortSpec>& specs, int index, int direction) {
    const int count = static_cast<int>(specs.size());
    if (index < 0 || index >= count) {
        return -1;
    }
    const int target = index + (direction < 0 ? -1 : 1);
    if (target < 0 || target >= count) {
        return index;
    }
    std::swap(specs[static_cast<std::size_t>(index)], specs[static_cast<std::size_t>(target)]);
    return target;
}

/// True when `key` names a column of `view` the user may take off it: any "field:<id>" column,
/// wherever it sits. As in the Views editor's Fields tab, the synthetic "id" column is the one
/// locked row (NormalizeViewDefinition would put it straight back), no field is mandatory, and
/// position is not a factor: the frozen strip is simply whichever column comes first. Wider than
/// that tab in one way: a column whose field is not in the catalog has no row to untick there, yet
/// the grid still draws it, and this is what lets the user clear it.
inline bool CanRemoveViewColumn(const ViewDefinition& view, const std::string& key) {
    const std::string canonical = CanonicalGridColumnKey(key);
    if (canonical == "id" || !IsRenderableGridColumnKey(canonical)) {
        return false;
    }
    return std::any_of(view.Columns.begin(), view.Columns.end(),
                       [&](const ViewColumn& col) { return col.Key == canonical; });
}

/// Take `key`'s column off `view`, the outcome of unticking that field in the Fields tab: every
/// other column keeps its position and width, and NormalizeViewDefinition regenerates Fields and
/// prunes a sort rule on the removed column. Returns false, leaving `view` untouched, when
/// CanRemoveViewColumn refuses.
inline bool RemoveViewColumn(const std::string& key, ViewDefinition& view) {
    if (!CanRemoveViewColumn(view, key)) {
        return false;
    }
    const std::string canonical = CanonicalGridColumnKey(key);
    view.Columns.erase(std::remove_if(view.Columns.begin(), view.Columns.end(),
                                      [&](const ViewColumn& col) { return col.Key == canonical; }),
                       view.Columns.end());
    NormalizeViewDefinition(view);
    return true;
}

/// True when both lists name the same columns in the same order (widths ignored).
inline bool ViewColumnKeysEqual(const std::vector<ViewColumn>& a, const std::vector<ViewColumn>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].Key != b[i].Key) {
            return false;
        }
    }
    return true;
}

/// `keys`' column sequence, each carrying the width `widthSource` renders it at (a key new to
/// `widthSource` gets the kind default).
inline std::vector<ViewColumn> ColumnKeysWithWidthsFrom(const std::vector<ViewColumn>& keys,
                                                        const ViewDefinition& widthSource) {
    std::vector<ViewColumn> out;
    out.reserve(keys.size());
    for (const auto& col : keys) {
        out.push_back({col.Key, EffectiveColumnWidth(widthSource, col.Key)});
    }
    return out;
}

/// True when the Views editor's draft carries an edit the user has not applied yet. Only the
/// three things the editor edits through its draft count: the name, the query, and the column
/// key sequence (Fields tab membership + Columns tab order). Widths, sort, hide-parents and
/// story-group are layout: the grid and the editor's Sort tab write those straight into the
/// saved view and autosave them, so they can never be "unsaved" — counting them is what made
/// every view switch after a grid resize/drag/sort raise a confirm the user had no edit behind.
inline bool ViewDraftHasUnsavedEdits(const ViewDefinition& draft, const ViewDefinition& saved) {
    return draft.Name != saved.Name || draft.Jql != saved.Jql || !ViewColumnKeysEqual(draft.Columns, saved.Columns);
}

/// What Apply/Save commits: the live saved view with the draft's name, query and column key
/// sequence laid over it. Everything else (widths, sort, hierarchy flags) comes from `saved`,
/// so applying the editor never reverts a layout change the grid autosaved meanwhile.
inline ViewDefinition MergeDraftEditsOntoSaved(const ViewDefinition& draft, const ViewDefinition& saved) {
    ViewDefinition merged = saved;
    merged.Name = draft.Name;
    merged.Jql = draft.Jql;
    merged.Columns = ColumnKeysWithWidthsFrom(draft.Columns, saved);
    NormalizeViewDefinition(merged);
    return merged;
}

struct ViewDraftRebaseResult {
    bool NameAdopted = false; ///< draft.Name was replaced by the saved name (refresh its text buffer)
    bool JqlAdopted = false;  ///< draft.Jql was replaced by the saved query (refresh its text buffer)
};

/// Three-way rebase of the editor draft onto a saved view that changed underneath it. `base` is
/// the saved view the draft was last synced with. For each editor-owned part (name, query,
/// column key sequence) the draft keeps its own value only if the user edited it (draft differs
/// from base); otherwise it follows `saved`. Everything else always follows `saved`. `base`
/// becomes `saved`. No-op when `saved` still equals `base`.
///
/// Without this the draft is a snapshot taken at view-load time: a grid column drag, resize or
/// sort autosaves into the saved view, the stale draft then reads as "unsaved", the view switch
/// prompts, and "Save & switch" writes the stale column order back over the user's drag.
inline ViewDraftRebaseResult RebaseViewDraft(ViewDefinition& draft, ViewDefinition& base, const ViewDefinition& saved) {
    ViewDraftRebaseResult result;
    if (saved == base) {
        return result;
    }
    const bool nameEdited = draft.Name != base.Name;
    const bool jqlEdited = draft.Jql != base.Jql;
    const bool columnsEdited = !ViewColumnKeysEqual(draft.Columns, base.Columns);
    ViewDefinition rebased = saved;
    if (nameEdited) {
        rebased.Name = draft.Name;
    } else {
        result.NameAdopted = draft.Name != saved.Name;
    }
    if (jqlEdited) {
        rebased.Jql = draft.Jql;
    } else {
        result.JqlAdopted = draft.Jql != saved.Jql;
    }
    if (columnsEdited) {
        rebased.Columns = ColumnKeysWithWidthsFrom(draft.Columns, saved);
        NormalizeViewDefinition(rebased);
    }
    draft = std::move(rebased);
    base = saved;
    return result;
}

/// True when switching the active view away from `saved` would throw away an edit the user made in
/// the Views editor. The same answer the sidebar gets (the dashboard rebases its draft before it
/// asks), for a caller outside the dashboard that cannot rebase the live draft: it rebases COPIES
/// of `draft` and `base` onto `saved`, so a layout change the grid autosaved since the draft was
/// last synced is not read as an edit. A rename still being typed in the title box (`titleEditing`)
/// has not reached the draft yet, because the box commits on Enter or when it is left, so
/// `titleBuffer` counts as the draft's name while it is open.
inline bool ViewDraftWouldLoseEditsOnSwitch(ViewDefinition draft, ViewDefinition base, const ViewDefinition& saved,
                                            bool titleEditing, const std::string& titleBuffer) {
    RebaseViewDraft(draft, base, saved);
    if (titleEditing) {
        draft.Name = titleBuffer;
    }
    return ViewDraftHasUnsavedEdits(draft, saved);
}
