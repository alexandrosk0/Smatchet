#pragma once

// GridPastePure — what one pasted cell writes (docs/plans/shipped/input-ux-w3-grid-spreadsheet.md). PlanPaste
// (Ui/GridCursorPure.h) says which cell each pasted text lands on; ResolveCellText says what that text means for the
// cell's field, or that it means nothing there (the cell is then skipped and counted, never written as raw text).
// No ImGui, cpr or SQLite includes.

#include "CachedTicketTypes.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Tracker/TrackerFieldValueParseExplain.h" // CivilDate, BareNumberUnit

#include <string>
#include <vector>

namespace smatchet {
namespace grid {
namespace paste {

/// One pasted cell for one grid cell.
struct PasteValueInput {
    std::string Text;    ///< the pasted text
    std::string Exact;   ///< the stored date behind Text, when this app copied it (CopyRecord); empty otherwise
    std::string Current; ///< the cell's stored value: a date-only paste keeps a date-time's time of day
    /// What a duration with no unit means: the user's setting (BareUnitFromSetting).
    TrackerParseExplain::BareNumberUnit BareUnit;

    /// The unit has no default: a caller that forgot the setting would write 2 minutes for 2 hours.
    explicit PasteValueInput(TrackerParseExplain::BareNumberUnit bareUnit) : BareUnit(bareUnit) {}
};

/// The last grid copy. A date column is copied in its display form ("-2w", "Jan 5 '26"), which does not say the stored
/// date, so a paste of this very text reads the dates from here instead.
struct CopyRecord {
    std::string Tsv;                             ///< the text put on the clipboard
    std::vector<std::vector<std::string>> Exact; ///< per copied row and cell: the stored date; empty for other columns
};

/// True when `clipboard` is still the text of `copy` (carriage returns ignored).
bool IsOwnCopy(const CopyRecord& copy, const std::string& clipboard);

/// `clipboard` without the blank lines at its end; one line break stays, and a text of blank lines keeps the first.
/// Text from another app often ends in a blank line, which would read as a row that empties the cells it lands on. Not
/// for this app's own copy (IsOwnCopy), whose last row can be an empty cell.
std::string WithoutFinalBlankLines(const std::string& clipboard);

/// The stored date of the copied cell at (row, col), counted from the copy's first cell; empty when there is none.
std::string ExactAt(const CopyRecord& copy, int row, int col);

/// A free value: text, number or duration with no option list, so the displayed text is what its editor writes.
bool IsFreeValueField(const TrackerField& field);

/// A field the cell menu's bulk edit sets from typed text: a date, date-time, text, number or duration field that is
/// writable, has no option list (a choice field takes the picker) and is not a rich-text document. The same set
/// ResolveCellText reads, so a bulk value parses exactly as a paste does.
bool IsBulkFreeValueField(const TrackerField& field);

/// Reads `in.Text` for `field` into the values its editor would queue. False (and `out` empty) when the field takes no
/// paste (read-only, rich text, a lazily filled or cascading option list) or the text does not read as its kind: an
/// option that is not in the list, a date, duration or number that does not parse, an empty status. An empty text
/// clears.
bool ResolveCellText(const TrackerField& field, const PasteValueInput& in, const TrackerParseExplain::CivilDate& today,
                     std::vector<std::string>& out);

/// Whether Delete / Ctrl+X may empty a cell of a field.
enum class ClearVerdict {
    Clearable,
    Required,     ///< a ticket always has a value here (summary, status, type, project, or a required field)
    NotClearable, ///< read-only, rich text, or a kind no grid editor empties
};

/// The verdict for `field`, and when Clearable the values its editor queues for "no value". `requiredOnType`: the
/// issue's own type requires the field (IsRequiredOnType).
ClearVerdict ResolveCellClear(const TrackerField& field, std::vector<std::string>& out, bool requiredOnType = false);

/// The create-meta entry of `ticket`'s project and issue type (a cell holds the type's name or its id); null when the
/// tracker sent none.
const TrackerIssueTypeCreateMeta* IssueTypeMetaOf(const std::vector<TrackerIssueTypeCreateMeta>& meta,
                                                  const CachedTicket& ticket);

/// Jira says per project and issue type which fields must hold a value, not on the field itself. Null `meta`: false.
bool IsRequiredOnType(const TrackerIssueTypeCreateMeta* meta, const std::string& fieldId);

/// True when an undo can write `shown`, the cell's value now, back after a clear: a date (stored form), a free value,
/// labels, or a choice whose entries are all in the option list. False for a lazily filled list (users) and a
/// cascading select, whose displayed text is not what the tracker takes.
bool CanRestore(const TrackerField& field, const std::string& shown);

/// True when `shown`, the text a cell of a choice field displays, names two options or more (two people with one
/// display name): it then does not say which one the cell holds, so no write and no comparison may resolve it to an id.
bool IsAmbiguousChoice(const TrackerField& field, const std::string& shown);

} // namespace paste
} // namespace grid
} // namespace smatchet
