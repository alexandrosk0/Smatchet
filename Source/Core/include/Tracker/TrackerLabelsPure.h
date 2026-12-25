#ifndef SMATCHET_TRACKER_LABELS_PURE_H
#define SMATCHET_TRACKER_LABELS_PURE_H

#include "CachedTicketTypes.h"
#include "FilterDropdown.h"

#include <memory>
#include <string>
#include <vector>

/**
 * Pure-logic helpers lifted from TrackerLabelsEditor.cpp's anonymous namespace so they can
 * be unit-tested without ImGui / AppController. Implementations are
 * byte-identical to the originals (control flow + comparator preserved); the only change
 * is namespace + linkage.
 *
 * No ImGui, no cpr, no SQLite, no AppController. Stdlib + StringUtil + the CachedTicket POD only.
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

/**
 * The labels in use across a tickets snapshot, sorted and de-duplicated: the suggestions of an open labels
 * combo. Reading them walks every cached ticket, so the result is kept until the snapshot changes. It holds
 * the snapshot weakly, so a closed pane's tickets are not kept alive. Not thread-safe (UI thread only).
 */
class SnapshotLabelPool {
  public:
    using Snapshot = std::shared_ptr<const std::vector<CachedTicket>>;

    /// The pooled labels plus those of `currentValue` (a label just added may not be in the snapshot yet).
    std::vector<std::string> SuggestionsFor(const Snapshot& tickets, const std::string& currentValue);

    /// How many times the snapshot was walked (tests).
    int RebuildCount() const { return rebuildCount_; }

  private:
    std::weak_ptr<const std::vector<CachedTicket>> source_;
    std::vector<std::string> pooled_;
    int rebuildCount_ = 0;
};

/**
 * Labels are cached and edited as comma-joined text, so a label with a comma in its own name comes back from
 * an edit as its parts. This puts such labels back together before the set is written.
 *
 * `current` is the issue's label set on the tracker. When every part of a comma label it holds is in
 * `intended`, the parts become the label again (a part that is also a label of its own on the issue stays).
 * When only some parts are left, the label was removed if exactly the parts that are labels of their own stay.
 * Otherwise what the user meant cannot be told: returns false, `outUnclear` names the label and the edit must be
 * refused. No part left means the label was removed. Names are compared without case, as the editor does.
 */
bool RejoinCurrentLabels(const std::vector<std::string>& current, std::vector<std::string>& intended,
                         std::string& outUnclear);

/**
 * The same for a tracker whose current set is not read before the write: `known` is every label name of the
 * catalog. Parts that are all in `intended` become the label again, unless a part is a known label too:
 * then both readings are possible and it returns false with the label in `outUnclear`. It cannot see a label
 * that lost only some of its parts: EditCutsKnownLabel does, with the text the edit started from.
 */
bool RejoinKnownLabels(const std::vector<std::string>& known, std::vector<std::string>& intended,
                       std::string& outUnclear);

/// True when `original` (the cached labels the edit started from) holds every part of a comma label of `known` and
/// `intended` only some of them: sent as it is, the edit would swap that label for other ones. `outUnclear` names it.
bool EditCutsKnownLabel(const std::vector<std::string>& known, const std::vector<std::string>& original,
                        const std::vector<std::string>& intended, std::string& outUnclear);

/// The reason shown when an edit is refused for `label`.
std::string UnclearLabelError(const std::string& label);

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
