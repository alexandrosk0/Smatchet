#include "Tracker/TrackerFieldDisplayTextPure.h"

#include "StringUtil.h"
#include "Tracker/JqlUserDisplayPure.h"
#include "Tracker/TrackerFieldOptionLookup.h"
#include "Tracker/TrackerFieldPayloadPure.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace tracker_field_text {

namespace {

// "2026-12-20", alone or before a time. A tracker takes a date field in this shape only.
bool StartsWithIsoDate(const std::string& text) {
    const std::string shape = "dddd-dd-dd";
    return text.size() >= shape.size() && std::equal(shape.begin(), shape.end(), text.begin(), [](char want, char c) {
               return want == 'd' ? (c >= '0' && c <= '9') : c == want;
           });
}

const char kCascadingSeparator = '\x1f'; // "parentId\x1fchildId", see TrackerFieldPayloadPure::DecodeCascadingSelection

using ValuesResult = Result<std::vector<std::string>>;

bool IsLabelsField(const TrackerField& field) {
    return field.Id == "labels" || field.Family == TrackerFieldFamily::Labels;
}

bool IsComponentField(const TrackerField& field) { return field.Type == "component" || field.ItemsType == "component"; }

bool IsMultiValue(const TrackerField& field) {
    return field.IsArray || IsLabelsField(field) || field.Family == TrackerFieldFamily::SelectMulti ||
           field.Family == TrackerFieldFamily::StructuredMulti || field.Family == TrackerFieldFamily::UserMulti;
}

// The fields an id-only tracker stores as a record id. The rest (title, priority word, date) are plain text.
bool TakesRecord(const TrackerField& field) {
    switch (field.Family) {
    case TrackerFieldFamily::Status:
    case TrackerFieldFamily::IssueType:
    case TrackerFieldFamily::Sprint:
    case TrackerFieldFamily::SelectSingle:
    case TrackerFieldFamily::StructuredSingle:
        return true;
    default:
        return field.IsUserType || IsMultiValue(field);
    }
}

std::string OptionKey(const TrackerFieldOption& option) { return option.Id.empty() ? option.Value : option.Id; }

// The id `text` stands for; none when it is a name that options with different ids share: picking one could be wrong.
// An id is kept as given: a status merged from several workflows answers to more than one.
bool FindOptionValue(const TrackerField& field, const std::string& text, std::string& out) {
    const TrackerFieldOption* const option = tracker_field_options::FindByIdOrName(field.AllowedValueOptions, text);
    if (option == nullptr) {
        return false;
    }
    if (option->HasId(text)) {
        out = text;
        return true;
    }
    if (tracker_field_options::IsNameShared(field.AllowedValueOptions, text, *option)) {
        return false;
    }
    out = OptionKey(*option);
    return true;
}

// Whether `text`, which names no loaded option, can still be sent as it is. Each case follows the shape
// TrackerFieldPayloadPure::BuildValue gives such a value.
bool CanSendUnmapped(const TrackerField& field, const std::string& text, ChoiceRef ref) {
    if (field.IsUserType || (ref == ChoiceRef::IdOnly && TakesRecord(field))) {
        return jql_user_display::LooksLikeAccountId(text);
    }
    if (IsComponentField(field)) {
        return true; // sent by name; the loaded list may belong to another project
    }
    if (field.Family == TrackerFieldFamily::Status) {
        return true; // sent by name and matched against the issue's own transitions, which the list may lack
    }
    if (!field.AllowedValueOptions.empty()) {
        return IsLabelsField(field) && ref == ChoiceRef::NameAllowed; // a label may be new
    }
    if (IsMultiValue(field)) {
        return IsLabelsField(field) || field.ItemsType.empty() || field.ItemsType == "string";
    }
    if (field.Family == TrackerFieldFamily::IssueType || field.Type == "option") {
        return TrackerFieldPayloadPure::IsDigitsOnly(text); // sent as {"id": text}
    }
    return true;
}

// The comma-separated pieces of a text, and how many ways they group into values.
class ValueSplitter {
  public:
    ValueSplitter(const TrackerField& field, const std::string& text, ChoiceRef ref)
        : field_(field), text_(text), ref_(ref) {
        starts_.push_back(0);
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == ',') {
                starts_.push_back(i + 1);
            }
        }
        for (const TrackerFieldOption& option : field.AllowedValueOptions) {
            const auto commas = std::count(option.Value.begin(), option.Value.end(), ',');
            longestRun_ = (std::max)(longestRun_, static_cast<std::size_t>(commas) + 1);
        }
    }

    ValuesResult Split() {
        // Options alone first: "Smith, John" is one user, not two unknown names.
        std::size_t ways = CountWays(false);
        if (ways == 0) {
            ways = CountWays(true);
        }
        if (ways == 0) {
            return ValuesResult::Err("a value is not one of the options of '" + field_.Id + "'");
        }
        if (ways > 1) {
            return ValuesResult::Err("the commas in the text can be read in more than one way for '" + field_.Id + "'");
        }
        std::vector<std::string> values;
        for (std::size_t at = 0; at < starts_.size(); at += runs_[at].Pieces) {
            const std::string& value = runs_[at].Value;
            if (!value.empty() && std::find(values.begin(), values.end(), value) == values.end()) {
                values.push_back(value);
            }
        }
        return ValuesResult::Ok(std::move(values));
    }

  private:
    struct Run {
        std::size_t Pieces = 1;
        std::string Value; // empty for a blank piece
    };

    std::string PieceText(std::size_t first, std::size_t pieces) const {
        const std::size_t next = first + pieces;
        const std::size_t end = next < starts_.size() ? starts_[next] - 1 : text_.size();
        return TrimCopy(text_.substr(starts_[first], end - starts_[first]));
    }

    bool ReadRun(std::size_t first, std::size_t pieces, bool allowUnmapped, std::string& out) const {
        const std::string piece = PieceText(first, pieces);
        if (piece.empty()) {
            out.clear();
            return pieces == 1;
        }
        if (FindOptionValue(field_, piece, out)) {
            return true;
        }
        if (!allowUnmapped || pieces != 1 || !CanSendUnmapped(field_, piece, ref_)) {
            return false;
        }
        if (IsComponentField(field_) && starts_.size() > 1) {
            return false; // a component name may hold a comma, so this piece may be part of one
        }
        out = piece;
        return true;
    }

    // Fills `runs_` with one grouping and returns how many there are, counted up to 2.
    std::size_t CountWays(bool allowUnmapped) {
        const std::size_t count = starts_.size();
        std::vector<std::size_t> ways(count + 1, 0);
        ways[count] = 1;
        runs_.assign(count, Run());
        for (std::size_t first = count; first-- > 0;) {
            const std::size_t longest = (std::min)(longestRun_, count - first);
            for (std::size_t pieces = 1; pieces <= longest; ++pieces) {
                std::string value;
                if (ways[first + pieces] == 0 || !ReadRun(first, pieces, allowUnmapped, value)) {
                    continue;
                }
                ways[first] = (std::min)(ways[first] + ways[first + pieces], static_cast<std::size_t>(2));
                runs_[first].Pieces = pieces;
                runs_[first].Value = std::move(value);
            }
        }
        return ways[0];
    }

    const TrackerField& field_;
    const std::string& text_;
    ChoiceRef ref_;
    std::vector<std::size_t> starts_; // where each piece begins
    std::vector<Run> runs_;           // per piece: the value that begins there
    std::size_t longestRun_ = 1;      // most pieces one option name spans
};

const TrackerFieldOption* FindTopLevel(const std::vector<TrackerFieldOption>& options, const std::string& idOrName) {
    auto it = std::find_if(options.begin(), options.end(), [&](const auto& option) { return option.HasId(idOrName); });
    if (it == options.end()) {
        it = std::find_if(options.begin(), options.end(), [&](const auto& option) { return option.HasName(idOrName); });
    }
    return it == options.end() ? nullptr : &*it;
}

ValuesResult CascadingValue(const TrackerField& field, const std::string& text) {
    std::vector<std::string> readings;
    if (const TrackerFieldOption* const parent = FindTopLevel(field.AllowedValueOptions, text)) {
        readings.push_back(OptionKey(*parent));
        if (parent->HasId(text)) {
            return ValuesResult::Ok(std::move(readings));
        }
    }
    // A name can hold the separator itself, so every place it occurs is tried.
    const std::string separator = " > ";
    for (std::size_t at = text.find(separator); at != std::string::npos; at = text.find(separator, at + 1)) {
        const TrackerFieldOption* const parent = FindTopLevel(field.AllowedValueOptions, TrimCopy(text.substr(0, at)));
        if (parent == nullptr) {
            continue;
        }
        if (const TrackerFieldOption* const child =
                FindTopLevel(parent->Children, TrimCopy(text.substr(at + separator.size())))) {
            readings.push_back(OptionKey(*parent) + kCascadingSeparator + OptionKey(*child));
        }
    }
    if (readings.size() > 1) {
        return ValuesResult::Err("the text names more than one option of '" + field.Id + "'");
    }
    return readings.empty() ? ValuesResult::Err("the value is not one of the options of '" + field.Id + "'")
                            : ValuesResult::Ok(std::move(readings));
}

} // namespace

ValuesResult ValuesFromText(const TrackerField& field, const std::string& text, ChoiceRef ref) {
    const std::string trimmed = TrimCopy(text);
    if (IsMultiValue(field)) {
        return ValueSplitter(field, trimmed, ref).Split();
    }
    if (trimmed.empty()) {
        if (field.Family == TrackerFieldFamily::Status || field.Family == TrackerFieldFamily::IssueType) {
            return ValuesResult::Err("'" + field.Id + "' cannot be empty");
        }
        // No value clears a record. An empty string would be sent as an id (a Plane assignee or cycle).
        return ValuesResult::Ok(TakesRecord(field) ? std::vector<std::string>() : std::vector<std::string>{text});
    }
    if (field.Family == TrackerFieldFamily::CascadingSelect) {
        return CascadingValue(field, trimmed);
    }
    std::string value;
    if (FindOptionValue(field, trimmed, value)) {
        return ValuesResult::Ok(std::vector<std::string>{std::move(value)});
    }
    if (!CanSendUnmapped(field, trimmed, ref)) {
        return ValuesResult::Err("the value is not one of the options of '" + field.Id + "'");
    }
    const bool freeText = !TakesRecord(field) && field.Type != "option";
    return ValuesResult::Ok(std::vector<std::string>{freeText ? text : trimmed});
}

bool IsPlainTextValue(const nlohmann::json& queued) {
    if (!queued.is_string()) {
        return false;
    }
    const std::string& text = queued.get_ref<const std::string&>();
    return !jql_user_display::LooksLikeAccountId(text) && !StartsWithIsoDate(text);
}

} // namespace tracker_field_text
