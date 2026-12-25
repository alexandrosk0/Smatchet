#ifndef SMATCHET_TRACKER_LABELS_PURE_H
#define SMATCHET_TRACKER_LABELS_PURE_H

#include "FilterDropdown.h"
#include "TrackerFieldSchema.h"

#include <string>
#include <vector>

/**
 * Pure-logic helpers lifted from TrackerLabelsEditor.cpp's anonymous namespace so they can
 * be unit-tested without ImGui / AppController / CachedTicket. Implementations are
 * byte-identical to the originals (control flow + comparator preserved); the only change
 * is namespace + linkage.
 *
 * No ImGui, no cpr, no SQLite, no AppController. Stdlib + StringUtil only.
 *
 * Owner: TrackerLabelsEditor (UI) — pure helpers live here.
 * Test surface: tests/Core/TrackerLabelsPure.test.cpp.
 */
namespace TrackerLabelsPure {

/**
 * Split a comma-separated string into trimmed, non-empty parts. Whitespace around each
 * part is stripped via TrimCopy (ASCII space / tab / CR / LF). Empty parts (between
 * adjacent commas, trailing comma, leading comma) are dropped. Whitespace-only parts
 * are dropped.
 *
 * Empty / pure-whitespace input -> empty vector. No UB on any string.
 */
std::vector<std::string> ParseCsv(const std::string& csv);

/**
 * Case-insensitive label equality (ASCII fold). Used by the dup-detect path. Folds both
 * sides via ToLowerAsciiCopy then compares. Non-ASCII bytes pass through unchanged.
 */
bool LabelsEqualCaseInsensitive(const std::string& a, const std::string& b);

/**
 * Returns true if `needle` matches any element of `values` under case-insensitive ASCII
 * equality. Empty `values` -> false. Empty `needle` matches any empty element.
 */
bool ContainsLabelCaseInsensitive(const std::vector<std::string>& values, const std::string& needle);

/**
 * Normalise a label list: trim each entry, drop empties, sort case-insensitively (with
 * raw lexicographic tiebreak on case-collision so the kept duplicate is deterministic),
 * and dedupe under case-insensitive equality.
 *
 * Empty input -> empty output. Whitespace-only entries are stripped. Stable contract:
 * dedupe keeps the first equivalent entry after sort; later equivalents drop.
 */
std::vector<std::string> SortAndUniqueLabels(std::vector<std::string> values);

/**
 * Append the trimmed, non-empty parts of `csv` to `out` (ParseCsv, appended). No sort, no dedupe: the
 * caller feeds many tickets' label strings in, then runs SortAndUniqueLabels once over the pool.
 */
void AppendCsvLabels(std::vector<std::string>& out, const std::string& csv);

/// The labels a label list offers: the field's own choices, used by a loaded row or not, and the labels in `used`.
std::vector<std::string> SuggestedLabels(const TrackerField& field, std::vector<std::string> used);

/// What ApplyLabelEvent did to the set.
enum class LabelEventOutcome { Unchanged, Added, Removed };

/**
 * The tick-box toggle rule shared by the grid labels editor and the bulk-edit picker. `create` is false for
 * a Picked row and true for a Created ('Add "<text>"') row. An unset label is appended (order kept); a set
 * label is removed on a pick; a create of an already-set label is a no-op. Match is case-insensitive.
 * Callers keep their own commit timing and ordering (the grid sorts, the bulk picker keeps tick order).
 */
LabelEventOutcome ApplyLabelEvent(std::vector<std::string>& labels, const std::string& id, bool create);

/**
 * What a tick-box event does to the grid labels cell. Cleared on a non-empty set -> `out` = {} (true);
 * Picked / Created -> ApplyLabelEvent on a copy, `out` = the sorted, de-duplicated result (true) unless
 * nothing changed. Everything else (None, Done, Cleared on an empty set) -> false, `out` untouched.
 */
bool LabelsAfterComboEvent(const std::vector<std::string>& selected, const smatchet::dropdown::Event& ev,
                           std::vector<std::string>& out);

} // namespace TrackerLabelsPure

#endif
