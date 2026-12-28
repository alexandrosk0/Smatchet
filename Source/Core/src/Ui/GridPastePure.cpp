#include "Ui/GridPastePure.h"

#include "CompactDateFormat.h" // TryParseJiraDateTime, FormatJiraDateOrDateTimeForApi
#include "StringUtil.h"
#include "Tracker/ProjectResolver.h" // ExtractIssueKeyPrefix
#include "Tracker/TrackerFieldOptionLookup.h"
#include "Tracker/TrackerFieldPayloadPure.h"
#include "Tracker/TrackerFieldValueUtils.h"
#include "Ui/BulkFieldEditPure.h"

#include <algorithm>
#include <utility>

namespace smatchet {
namespace grid {
namespace paste {

namespace {

using TrackerParseExplain::CivilDate;
using TrackerParseExplain::DateOrder;

std::string WithoutCarriageReturns(const std::string& text) {
    std::string out = text;
    out.erase(std::remove(out.begin(), out.end(), '\r'), out.end());
    return out;
}

// A date or date-time in the form trackers store it, naming a day that exists.
bool ReadStoredDate(const std::string& text, const CivilDate& today, ParsedJiraDateTime& out) {
    ParsedJiraDateTime parsed;
    if (!TryParseJiraDateTime(text, parsed)) {
        return false;
    }
    const std::string day = TrimCopy(text).substr(0, 10);
    if (!TrackerParseExplain::ParseDateInput(day, today, DateOrder::MonthFirst).Ok) {
        return false;
    }
    out = parsed;
    return true;
}

bool ReadPastedDate(const std::string& text, const std::string& exact, const CivilDate& today,
                    ParsedJiraDateTime& out) {
    if (ReadStoredDate(exact, today, out) || ReadStoredDate(text, today, out)) {
        return true;
    }
    // A signed offset is how the grid shows an old or far date ("-2w"); it no longer says which day.
    if (text[0] == '+' || text[0] == '-') {
        return false;
    }
    const TrackerParseExplain::DateParse typed =
        TrackerParseExplain::ParseDateInput(text, today, DateOrder::MonthFirst);
    if (!typed.Ok) {
        return false;
    }
    out = ParsedJiraDateTime();
    out.Year = typed.Date.Year;
    out.Month = typed.Date.Month;
    out.Day = typed.Date.Day;
    return true;
}

// A day pasted onto a date-time field keeps the cell's time of day and zone; a cell with none gets noon UTC, which is
// the same calendar day almost everywhere.
void KeepTimeOfDay(const std::string& current, ParsedJiraDateTime& value) {
    if (value.HasWallTime) {
        return;
    }
    ParsedJiraDateTime held;
    if (TryParseJiraDateTime(current, held) && held.HasWallTime) {
        held.Year = value.Year;
        held.Month = value.Month;
        held.Day = value.Day;
        value = held;
        return;
    }
    value.Hour = 12;
    value.HasWallTime = true;
}

bool ResolveDate(bool dateOnly, const PasteValueInput& in, const CivilDate& today, std::vector<std::string>& out) {
    const std::string text = TrimCopy(in.Text);
    if (text.empty()) {
        return true; // no value clears the date, as the picker's Clear does
    }
    ParsedJiraDateTime value;
    if (!ReadPastedDate(text, in.Exact, today, value)) {
        return false;
    }
    if (!dateOnly) {
        KeepTimeOfDay(in.Current, value);
    }
    out.push_back(FormatJiraDateOrDateTimeForApi(dateOnly, value));
    return true;
}

bool ResolveDuration(const std::string& raw, TrackerParseExplain::BareNumberUnit bareUnit,
                     std::vector<std::string>& out) {
    const std::string text = TrimCopy(raw);
    if (text.empty()) {
        out.push_back(std::string());
        return true;
    }
    const TrackerParseExplain::DurationParse parsed = TrackerParseExplain::ParseDurationInput(text, bareUnit);
    if (!parsed.Ok) {
        return false;
    }
    out.push_back(parsed.Canonical);
    return true;
}

// The longest text read as option names. The longest real selections are a few hundred short names.
constexpr std::size_t kMaxChoiceTextBytes = 16u * 1024u;

// The options shown as `name` with an id of their own, counted up to two. The Jira roster lists the second account of a
// shared display name as "<name>_<first characters of its account id>", while the issue's cell still holds the plain
// name, so such an option counts for the plain name too.
int CountOptionsNamed(const std::vector<TrackerFieldOption>& options, const std::string& name, bool userField,
                      const TrackerFieldOption*& first) {
    int count = 0;
    for (const TrackerFieldOption& option : options) {
        const bool suffixed = userField && !option.Id.empty() && option.Value.size() > name.size() + 1 &&
                              option.Value.compare(0, name.size(), name) == 0 && option.Value[name.size()] == '_' &&
                              option.Id.compare(0, option.Value.size() - name.size() - 1, option.Value, name.size() + 1,
                                                std::string::npos) == 0;
        if (option.HasName(name) || suffixed) {
            if (first == nullptr) {
                first = &option;
                count = 1;
            } else if (!first->HasId(option.Id)) {
                return 2;
            }
        }
        count += CountOptionsNamed(option.Children, name, userField, first);
        if (count > 1) {
            return 2;
        }
    }
    return count;
}

// True when `text` names two options or more, so it does not say which one is meant. An option's id always does.
bool NamesSeveralOptions(const TrackerField& field, const std::string& text) {
    if (tracker_field_options::FindById(field.AllowedValueOptions, text) != nullptr) {
        return false;
    }
    const TrackerFieldOption* first = nullptr;
    return CountOptionsNamed(field.AllowedValueOptions, text, field.IsUserType, first) > 1;
}

bool HasAmbiguousEntry(const TrackerField& field, bulk::BulkFieldKind kind, const std::string& text) {
    if (kind != bulk::BulkFieldKind::MultiChoice) {
        return kind == bulk::BulkFieldKind::SingleChoice && NamesSeveralOptions(field, text);
    }
    const std::vector<std::string> parts = SplitAndTrim(text);
    return std::any_of(parts.begin(), parts.end(),
                       [&field](const std::string& part) { return NamesSeveralOptions(field, part); });
}

bool ResolveChoice(const TrackerField& field, bulk::BulkFieldKind kind, const std::string& raw,
                   std::vector<std::string>& out) {
    const std::string text = TrimCopy(raw);
    if (text.empty()) {
        // A ticket always has a status and a type.
        return field.Family != TrackerFieldFamily::Status && field.Family != TrackerFieldFamily::IssueType;
    }
    if (kind != bulk::BulkFieldKind::Labels && text.size() > kMaxChoiceTextBytes) {
        return false; // every entry is looked up in the option list, so an endless one would freeze the window
    }
    if (HasAmbiguousEntry(field, kind, text)) {
        return false; // two people, or two sprints, with one name: writing the first could be the wrong one
    }
    std::vector<std::string> values = bulk::BeforeValuesFor(field, kind, text);
    if (values.empty() || (kind != bulk::BulkFieldKind::Labels && !bulk::AllEntriesResolve(field, values))) {
        return false;
    }
    out = std::move(values);
    return true;
}

// The exponent that starts at `at` ("e-05", "E+16"): a sign is optional, at least one digit is not, and nothing
// follows.
bool ReadsAsExponent(const std::string& text, std::size_t at) {
    ++at; // the 'e'
    if (at < text.size() && (text[at] == '+' || text[at] == '-')) {
        ++at;
    }
    return at < text.size() && text.find_first_not_of("0123456789", at) == std::string::npos;
}

// A decimal number: an optional sign, digits with at most one point (at least one digit), and an optional exponent. A
// tracker's very large or very small number is stored with one ("1e-05"), so a copied cell must read back.
bool ReadsAsNumber(const std::string& text) {
    std::size_t at = (!text.empty() && (text[0] == '+' || text[0] == '-')) ? 1 : 0;
    bool digit = false;
    bool point = false;
    for (; at < text.size(); ++at) {
        const char c = text[at];
        if (c >= '0' && c <= '9') {
            digit = true;
        } else if (c == '.' && !point) {
            point = true;
        } else {
            return digit && (c == 'e' || c == 'E') && ReadsAsExponent(text, at);
        }
    }
    return digit;
}

// A number field: the trimmed number, or an empty text that clears it. Other text is a column header or a note.
bool ResolveNumber(const std::string& raw, std::vector<std::string>& out) {
    const std::string text = TrimCopy(raw);
    if (!text.empty() && !ReadsAsNumber(text)) {
        return false;
    }
    out.push_back(text);
    return true;
}

} // namespace

bool IsOwnCopy(const CopyRecord& copy, const std::string& clipboard) {
    return !copy.Tsv.empty() && WithoutCarriageReturns(copy.Tsv) == WithoutCarriageReturns(clipboard);
}

std::string WithoutFinalBlankLines(const std::string& clipboard) {
    // `kept` is the length up to and including the last line break worth keeping: walk back over the breaks that end
    // the text, and stop at the first one that ends a line with something on it.
    std::size_t kept = clipboard.size();
    while (kept > 0 && clipboard[kept - 1] == '\n') {
        std::size_t lineEnd = kept - 1;
        if (lineEnd > 0 && clipboard[lineEnd - 1] == '\r') {
            --lineEnd;
        }
        if (lineEnd == 0 || clipboard[lineEnd - 1] != '\n') {
            break;
        }
        kept = lineEnd;
    }
    return clipboard.substr(0, kept);
}

std::string ExactAt(const CopyRecord& copy, int row, int col) {
    if (row < 0 || col < 0 || static_cast<std::size_t>(row) >= copy.Exact.size()) {
        return std::string();
    }
    const std::vector<std::string>& cells = copy.Exact[static_cast<std::size_t>(row)];
    return static_cast<std::size_t>(col) < cells.size() ? cells[static_cast<std::size_t>(col)] : std::string();
}

bool IsFreeValueField(const TrackerField& field) {
    if (!field.AllowedValueOptions.empty()) {
        return false;
    }
    return field.Family == TrackerFieldFamily::Text || field.Family == TrackerFieldFamily::Number ||
           TrackerFieldValueUtils::IsTimeDurationField(field.Id);
}

bool IsBulkFreeValueField(const TrackerField& field) {
    if (field.ReadOnly || TrackerFieldPayloadPure::FieldUsesAdfDocument(field) ||
        bulk::ClassifyBulkField(field) != bulk::BulkFieldKind::Unsupported) {
        return false;
    }
    return field.Type == "date" || field.Type == "datetime" || IsFreeValueField(field);
}

bool ResolveCellText(const TrackerField& field, const PasteValueInput& in, const TrackerParseExplain::CivilDate& today,
                     std::vector<std::string>& out) {
    out.clear();
    if (field.ReadOnly || TrackerFieldPayloadPure::FieldUsesAdfDocument(field)) {
        return false;
    }
    if (field.Type == "date" || field.Type == "datetime") {
        return ResolveDate(field.Type == "date", in, today, out);
    }
    if (TrackerFieldValueUtils::IsTimeDurationField(field.Id)) {
        return ResolveDuration(in.Text, in.BareUnit, out);
    }
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    if (kind != bulk::BulkFieldKind::Unsupported) {
        return ResolveChoice(field, kind, in.Text, out);
    }
    if (!IsFreeValueField(field)) {
        return false;
    }
    if (field.Family == TrackerFieldFamily::Number) {
        return ResolveNumber(in.Text, out);
    }
    out.push_back(in.Text);
    return true;
}

const TrackerIssueTypeCreateMeta* IssueTypeMetaOf(const std::vector<TrackerIssueTypeCreateMeta>& meta,
                                                  const CachedTicket& ticket) {
    const std::string issueType = TrimCopy(ticket.GetFieldValue("issuetype"));
    if (meta.empty() || issueType.empty()) {
        return nullptr;
    }
    const std::string projectKey = ExtractIssueKeyPrefix(ticket.id);
    const auto found = std::find_if(meta.begin(), meta.end(), [&](const TrackerIssueTypeCreateMeta& m) {
        return (m.ProjectKey.empty() || EqualsIgnoreCaseAscii(m.ProjectKey, projectKey)) &&
               (m.IssueTypeId == issueType || EqualsIgnoreCaseAscii(m.IssueTypeName, issueType));
    });
    return found != meta.end() ? &*found : nullptr;
}

bool IsRequiredOnType(const TrackerIssueTypeCreateMeta* meta, const std::string& fieldId) {
    return meta != nullptr && meta->RequiredFieldIds.count(fieldId) != 0;
}

ClearVerdict ResolveCellClear(const TrackerField& field, std::vector<std::string>& out, bool requiredOnType) {
    out.clear();
    if (field.ReadOnly || TrackerFieldPayloadPure::FieldUsesAdfDocument(field)) {
        return ClearVerdict::NotClearable;
    }
    if (field.IsRequired || requiredOnType || field.Id == "summary" || field.Id == "project" ||
        field.Family == TrackerFieldFamily::Status || field.Family == TrackerFieldFamily::IssueType) {
        return ClearVerdict::Required;
    }
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    if (bulk::IsMultiValueKind(kind)) {
        return ClearVerdict::Clearable; // no entries
    }
    const bool emptiable = kind == bulk::BulkFieldKind::SingleChoice || IsFreeValueField(field) || field.IsUserType ||
                           field.Family == TrackerFieldFamily::CascadingSelect || field.Type == "date" ||
                           field.Type == "datetime" || TrackerFieldValueUtils::IsTimeDurationField(field.Id);
    if (!emptiable) {
        return ClearVerdict::NotClearable;
    }
    out.push_back(std::string());
    return ClearVerdict::Clearable;
}

bool CanRestore(const TrackerField& field, const std::string& shown) {
    if (field.Type == "date" || field.Type == "datetime") {
        return true;
    }
    const bulk::BulkFieldKind kind = bulk::ClassifyBulkField(field);
    if (kind == bulk::BulkFieldKind::Unsupported) {
        return IsFreeValueField(field);
    }
    if (HasAmbiguousEntry(field, kind, shown)) {
        return false;
    }
    const std::vector<std::string> values = bulk::BeforeValuesFor(field, kind, shown);
    if (kind == bulk::BulkFieldKind::Labels) {
        return !values.empty();
    }
    return !values.empty() && bulk::AllEntriesResolve(field, values);
}

bool IsAmbiguousChoice(const TrackerField& field, const std::string& shown) {
    return HasAmbiguousEntry(field, bulk::ClassifyBulkField(field), shown);
}

} // namespace paste
} // namespace grid
} // namespace smatchet
