#include "TrackerFieldPayloadPure.h"

#include "CompactDateFormat.h"
#include "Json/BoundedJsonParse.h"
#include "MarkdownConvert.h"
#include "StringUtil.h"
#include "Tracker/JqlUserDisplayPure.h"
#include "Tracker/ParentHierarchyPure.h"
#include "Tracker/TrackerFieldOptionLookup.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Tracker/TrackerLabelsPure.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace TrackerFieldPayloadPure {

void DecodeCascadingSelection(const std::string& encoded, std::string& outParentId, std::string& outChildId) {
    const size_t sep = encoded.find('\x1f');
    if (sep == std::string::npos) {
        outParentId = encoded;
        outChildId.clear();
        return;
    }
    outParentId = encoded.substr(0, sep);
    outChildId = encoded.substr(sep + 1);
}

const TrackerFieldOption* FindOptionById(const std::vector<TrackerFieldOption>& options, const std::string& id) {
    return tracker_field_options::FindById(options, id);
}

// Id-preferred resolution: scan for option.Id == value first; only fall back to
// option.Value == value when no id matches. Avoids the id/name collision where a
// component literally named "10033" shadows the option whose Id is 10033.
std::string ResolveOptionLabelByIdRecursive(const std::vector<TrackerFieldOption>& options, const std::string& value) {
    for (const auto& option : options) {
        if (option.HasId(value)) {
            return option.Value;
        }
        if (!option.Children.empty()) {
            const std::string nested = ResolveOptionLabelByIdRecursive(option.Children, value);
            if (!nested.empty()) {
                return nested;
            }
        }
    }
    return {};
}

std::string ResolveOptionLabelByValueRecursive(const std::vector<TrackerFieldOption>& options,
                                               const std::string& value) {
    for (const auto& option : options) {
        if (option.HasName(value)) {
            return option.Value;
        }
        if (!option.Children.empty()) {
            const std::string nested = ResolveOptionLabelByValueRecursive(option.Children, value);
            if (!nested.empty()) {
                return nested;
            }
        }
    }
    return {};
}

std::string ResolveOptionLabel(const std::vector<TrackerFieldOption>& options, const std::string& value) {
    const std::string byId = ResolveOptionLabelByIdRecursive(options, value);
    if (!byId.empty()) {
        return byId;
    }
    return ResolveOptionLabelByValueRecursive(options, value);
}

// Mirrors ResolveOptionLabel's two-pass ordering so the payload path serializes the same option the
// display path resolves.
const TrackerFieldOption* FindOptionByIdOrValue(const std::vector<TrackerFieldOption>& options,
                                                const std::string& idOrValue) {
    return tracker_field_options::FindByIdOrName(options, idOrValue);
}

nlohmann::json MinimalPayloadForStructuredOption(const nlohmann::json& raw) {
    if (!raw.is_object()) {
        return raw;
    }
    nlohmann::json out = nlohmann::json::object();
    if (raw.contains("id") && (raw["id"].is_string() || raw["id"].is_number())) {
        out["id"] = raw["id"];
        return out;
    }
    if (raw.contains("accountId") && raw["accountId"].is_string()) {
        out["accountId"] = raw["accountId"];
        return out;
    }
    if (raw.contains("groupId") && raw["groupId"].is_string()) {
        out["groupId"] = raw["groupId"];
        if (raw.contains("name") && raw["name"].is_string()) {
            out["name"] = raw["name"];
        }
        return out;
    }
    if (raw.contains("key") && raw["key"].is_string()) {
        out["key"] = raw["key"];
        return out;
    }
    if (raw.contains("value") && raw["value"].is_string()) {
        out["value"] = raw["value"];
        return out;
    }
    if (raw.contains("name") && raw["name"].is_string()) {
        out["name"] = raw["name"];
        return out;
    }
    return raw;
}

Optional<nlohmann::json> BuildStructuredOptionPayload(const TrackerFieldOption& option,
                                                      const std::string& nestedChildId) {
    if (option.PayloadJson.empty()) {
        return Optional<nlohmann::json>();
    }
    // PayloadJson round-trips through the on-disk field-catalog cache, so a tampered
    // cache can plant a depth bomb inside this string leaf — bound the re-parse
    // (same class as the DetectFieldFamily fix; graceful not-structured on failure).
    const nlohmann::json raw = smatchet::json_safe::ParseBoundedOrDiscarded(option.PayloadJson);
    if (raw.is_discarded()) {
        return Optional<nlohmann::json>();
    }
    nlohmann::json outPayload = MinimalPayloadForStructuredOption(raw);
    if (!nestedChildId.empty()) {
        const TrackerFieldOption* child = FindOptionByIdOrValue(option.Children, nestedChildId);
        if (child == nullptr) {
            return Optional<nlohmann::json>();
        }
        Optional<nlohmann::json> childPayload = BuildStructuredOptionPayload(*child, std::string());
        nlohmann::json childJson = childPayload.has_value() ? std::move(childPayload.value())
                                                            : nlohmann::json::object({{"id", nestedChildId}});
        if (!outPayload.is_object()) {
            outPayload = nlohmann::json::object();
        }
        outPayload["child"] = std::move(childJson);
    }
    return Optional<nlohmann::json>(std::move(outPayload));
}

// A status target is matched against the issue's own /transitions, and the catalog row's id can belong
// to another workflow's status of the same name. Sends the id that was picked when it is one of the
// row's merged ids, plus the name, so the move still resolves on an issue whose workflow uses another id.
Optional<nlohmann::json> BuildStatusOptionPayload(const TrackerFieldOption& option, const std::string& selectedValue) {
    Optional<nlohmann::json> payload = BuildStructuredOptionPayload(option, std::string());
    if (!payload.has_value() || !payload.value().is_object()) {
        return payload;
    }
    if (selectedValue != option.Id && option.HasId(selectedValue)) {
        payload.value()["id"] = selectedValue;
    }
    if (!option.Value.empty()) {
        payload.value()["name"] = option.Value;
    }
    return payload;
}

Optional<nlohmann::json> BuildFieldOptionPayload(const TrackerField& field, const std::string& selectedValue) {
    if (field.Family == TrackerFieldFamily::CascadingSelect) {
        std::string parentId;
        std::string childId;
        DecodeCascadingSelection(selectedValue, parentId, childId);
        const TrackerFieldOption* option = FindOptionByIdOrValue(field.AllowedValueOptions, parentId);
        if (option == nullptr) {
            return Optional<nlohmann::json>();
        }
        return BuildStructuredOptionPayload(*option, childId);
    }
    const TrackerFieldOption* option = FindOptionByIdOrValue(field.AllowedValueOptions, selectedValue);
    if (option == nullptr) {
        return Optional<nlohmann::json>();
    }
    if (field.Family == TrackerFieldFamily::Status) {
        return BuildStatusOptionPayload(*option, selectedValue);
    }
    return BuildStructuredOptionPayload(*option, std::string());
}

bool IsDigitsOnly(const std::string& value) {
    return !value.empty() &&
           std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

nlohmann::json FallbackPayloadForSelectableField(const TrackerField& field, const std::string& scalarValue) {
    if (field.IsUserType) {
        return nlohmann::json{{"accountId", scalarValue}};
    }
    if (field.Family == TrackerFieldFamily::Status) {
        // A picked target is an id, and the catalog can lack it (a failed /status fetch, an older
        // snapshot). Sent as a name alone it would match no transition; a status named with digits still
        // matches through the name.
        if (IsDigitsOnly(scalarValue)) {
            return nlohmann::json{{"id", scalarValue}, {"name", scalarValue}};
        }
        return nlohmann::json{{"name", scalarValue}};
    }
    if (field.Family == TrackerFieldFamily::IssueType) {
        return nlohmann::json{{"id", scalarValue}};
    }
    if (field.Type == "component" || field.ItemsType == "component") {
        const std::string trimmed = TrimCopy(scalarValue);
        if (const TrackerFieldOption* opt = FindOptionByIdOrValue(field.AllowedValueOptions, trimmed)) {
            if (!opt->Id.empty()) {
                return nlohmann::json{{"id", opt->Id}};
            }
        }
        return nlohmann::json{{"name", trimmed}};
    }
    if (field.Type == "option" || !field.AllowedValueOptions.empty()) {
        return nlohmann::json{{"id", scalarValue}};
    }
    return scalarValue;
}

void BuildUserFieldPayload(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue) {
    const std::string trimmed = TrimCopy(scalarValue);
    if (trimmed.empty()) {
        outValue = nullptr;
        return;
    }
    if (trimmed.front() == '{') {
        // The scalar can arrive from grid edits, Lua automation, or a tracker-sourced
        // round-trip — bound the parse so a deep string can't crash DOM teardown.
        const nlohmann::json j = smatchet::json_safe::ParseBoundedOrDiscarded(trimmed);
        if (!j.is_discarded() && j.is_object()) {
            if (j.contains("accountId") && j["accountId"].is_string()) {
                outValue = MinimalPayloadForStructuredOption(j);
                return;
            }
            if (j.contains("displayName") && j["displayName"].is_string()) {
                const std::string dn = j["displayName"].get<std::string>();
                if (const TrackerFieldOption* opt = FindOptionByIdOrValue(field.AllowedValueOptions, dn)) {
                    if (!opt->Id.empty()) {
                        outValue = nlohmann::json{{"accountId", opt->Id}};
                        return;
                    }
                }
            }
        }
    }
    if (const TrackerFieldOption* opt = FindOptionByIdOrValue(field.AllowedValueOptions, trimmed)) {
        if (!opt->Id.empty()) {
            outValue = nlohmann::json{{"accountId", opt->Id}};
            return;
        }
    }
    // Already an account id, or catalog could not resolve (Jira validates).
    outValue = nlohmann::json{{"accountId", trimmed}};
}

Optional<nlohmann::json> ParseNumberValue(const std::string& rawValue) {
    const std::string trimmed = TrimCopy(rawValue);
    if (trimmed.empty()) {
        return Optional<nlohmann::json>(nlohmann::json(nullptr));
    }
    // stod also reads "nan", "inf" and hex. JSON has no such numbers: they are written as null, which clears the field.
    if (trimmed.find_first_not_of("0123456789+-.eE") != std::string::npos) {
        return Optional<nlohmann::json>();
    }
    size_t parsedChars = 0;
    try {
        const double parsed = std::stod(trimmed, &parsedChars);
        if (parsedChars != trimmed.size() || !std::isfinite(parsed)) {
            return Optional<nlohmann::json>();
        }
        return Optional<nlohmann::json>(nlohmann::json(parsed));
    } catch (...) {
        return Optional<nlohmann::json>();
    }
}

bool LooksLikeIssueKey(const std::string& value) {
    const size_t dash = value.find('-');
    if (dash == std::string::npos || dash == 0 || dash + 1 >= value.size()) {
        return false;
    }
    for (size_t i = 0; i < dash; ++i) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (!(std::isupper(c) != 0 || std::isdigit(c) != 0 || c == '_')) {
            return false;
        }
    }
    if (!std::all_of(value.begin() + static_cast<ptrdiff_t>(dash) + 1, value.end(),
                     [](unsigned char c) { return std::isdigit(c) != 0; })) {
        return false;
    }
    return true;
}

std::vector<std::string> SplitCommaSeparatedTrimmed(const std::string& input) {
    return TrackerLabelsPure::ParseCsv(input);
}

std::string SanitizeJiraLabelToken(std::string s) {
    s = TrimCopy(s);
    std::replace_if(s.begin(), s.end(), [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }, '-');
    return s;
}

bool FieldUsesAdfDocument(const TrackerField& field) {
    const std::string idLower = ToLowerAsciiCopy(field.Id);
    if (idLower == "description" || idLower == "environment") {
        return true;
    }
    const std::string typeLower = ToLowerAsciiCopy(field.Type);
    if (typeLower == "doc") {
        return true;
    }
    const std::string customLower = ToLowerAsciiCopy(field.SchemaCustom);
    if (customLower.empty()) {
        return false;
    }
    if (customLower.find("adf") != std::string::npos || customLower.find("atlassian-document") != std::string::npos) {
        return true;
    }
    // Multiline / wiki-style custom fields on Jira Cloud typically reject plain strings on v3 create/edit.
    if (customLower.find("textarea") != std::string::npos) {
        return true;
    }
    if (customLower.find("wiki-renderer") != std::string::npos ||
        customLower.find("jira-wiki-renderer") != std::string::npos) {
        return true;
    }
    if (!field.RawFieldDefinitionJson.empty()) {
        const std::string r = ToLowerAsciiCopy(field.RawFieldDefinitionJson);
        if (r.find("atlassian-document-format") != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string ExtractIssueKey(const std::string& value) {
    const std::string trimmed = TrimCopy(value);
    if (LooksLikeIssueKey(trimmed)) {
        return trimmed;
    }
    // A pasted link to the issue ("https://acme.atlassian.net/browse/PROJ-12") names its key.
    if (TrackerParseExplain::LooksLikeUrl(trimmed)) {
        const TrackerParseExplain::IssueReferenceParse ref = TrackerParseExplain::ParseIssueReference(trimmed);
        return ref.Ok && LooksLikeIssueKey(ref.Key) ? ref.Key : std::string();
    }
    const std::string key = ParentHierarchyPure::ParentKeyFromFieldValue(trimmed);
    if (key == trimmed) {
        return std::string(); // no "KEY - Summary" separator present
    }
    return LooksLikeIssueKey(key) ? key : std::string();
}

bool IsArrayLike(const TrackerField& field) { return field.IsArray; }

bool IsSprintField(const TrackerField& field) {
    return field.Family == TrackerFieldFamily::Sprint || field.SchemaCustom.find("gh-sprint") != std::string::npos;
}

std::vector<std::string> SplitCommaSeparatedValues(const std::string& input) {
    return TrackerLabelsPure::ParseCsv(input);
}

std::string ResolveSprintIdForAgile(const TrackerField& field, const std::string& rawValue) {
    const std::string trimmed = TrimCopy(rawValue);
    if (trimmed.empty()) {
        return {};
    }
    if (const TrackerFieldOption* opt = FindOptionByIdOrValue(field.AllowedValueOptions, trimmed)) {
        if (!opt->Id.empty()) {
            return opt->Id;
        }
    }
    const bool allDigit = !trimmed.empty() && std::all_of(trimmed.begin(), trimmed.end(),
                                                          [](unsigned char c) { return std::isdigit(c) != 0; });
    return allDigit ? trimmed : std::string{};
}

std::string ResolveDisplayValueForSubmittedSelection(const TrackerField& field, const std::string& value) {
    if (field.Family == TrackerFieldFamily::CascadingSelect) {
        std::string parentId;
        std::string childId;
        DecodeCascadingSelection(value, parentId, childId);
        const TrackerFieldOption* parent = FindOptionById(field.AllowedValueOptions, parentId);
        if (parent == nullptr) {
            return value;
        }
        if (childId.empty()) {
            return parent->Value;
        }
        const TrackerFieldOption* child = FindOptionById(parent->Children, childId);
        if (child == nullptr) {
            return parent->Value;
        }
        return parent->Value + " > " + child->Value;
    }
    if (field.IsArray) {
        // Multi-valued fields (SelectMulti / StructuredMulti / components) arrive comma-joined
        // (", " separator, matching NormalizeTrackerFieldValue's JoinStrings). Resolve each element
        // individually, then re-join — otherwise the whole "10033, 10034" string never matches a
        // single option and falls through to the raw numeric id.
        const std::vector<std::string> parts = SplitAndTrim(value);
        if (parts.empty()) {
            return value;
        }
        std::vector<std::string> resolvedParts;
        resolvedParts.reserve(parts.size());
        for (const auto& part : parts) {
            const std::string resolvedPart = ResolveOptionLabel(field.AllowedValueOptions, part);
            resolvedParts.push_back(resolvedPart.empty() ? part : resolvedPart);
        }
        return JoinStrings(resolvedParts, ", ");
    }
    const std::string resolved = ResolveOptionLabel(field.AllowedValueOptions, value);
    return resolved.empty() ? value : resolved;
}

// Per-shape builders for BuildValue's array path. Each appends to an array.
namespace {

bool ArrayItemUsesStructuredFamily(const TrackerField& field) {
    return field.Family == TrackerFieldFamily::StructuredMulti || field.Family == TrackerFieldFamily::IssueType ||
           field.Family == TrackerFieldFamily::Status || field.Family == TrackerFieldFamily::CascadingSelect;
}

bool ArrayItemIsSelectable(const TrackerField& field) {
    return field.ItemsType == "option" || field.ItemsType == "component" || !field.AllowedValueOptions.empty();
}

void AppendArrayItem(const TrackerField& field, const std::string& value, nlohmann::json& outArray) {
    if (field.IsUserType) {
        nlohmann::json one;
        BuildUserFieldPayload(field, value, one);
        if (!one.is_null()) {
            outArray.push_back(std::move(one));
        }
        return;
    }
    if (ArrayItemUsesStructuredFamily(field)) {
        Optional<nlohmann::json> optionPayload = BuildFieldOptionPayload(field, value);
        if (optionPayload.has_value()) {
            outArray.push_back(std::move(optionPayload.value()));
        } else if (ArrayItemIsSelectable(field)) {
            outArray.push_back(FallbackPayloadForSelectableField(field, value));
        } else {
            outArray.push_back(value);
        }
        return;
    }
    if (ArrayItemIsSelectable(field)) {
        Optional<nlohmann::json> optionPayload = BuildFieldOptionPayload(field, value);
        if (optionPayload.has_value()) {
            outArray.push_back(std::move(optionPayload.value()));
        } else {
            outArray.push_back(FallbackPayloadForSelectableField(field, value));
        }
        return;
    }
    outArray.push_back(value);
}

void BuildLabelsValue(const std::vector<std::string>& values, nlohmann::json& outValue) {
    // Grid stores labels as comma-separated text; Jira expects an array of separate label strings.
    outValue = nlohmann::json::array();
    for (const auto& value : values) {
        for (const std::string& seg : SplitCommaSeparatedTrimmed(value)) {
            const std::string fixed = SanitizeJiraLabelToken(seg);
            if (!fixed.empty()) {
                outValue.push_back(fixed);
            }
        }
    }
    if (outValue.empty()) {
        outValue = nullptr;
    }
}

void BuildArrayValue(const TrackerField& field, const std::vector<std::string>& values, nlohmann::json& outValue) {
    outValue = nlohmann::json::array();
    for (const auto& value : values) {
        // The new-issue form and ticket.set_field pass several items as one comma-joined text. An option whose own
        // name has a comma wins over the split, and a structured item (JSON) holds commas of its own.
        const bool joined = value.find(',') != std::string::npos && TrimCopy(value).front() != '{' &&
                            FindOptionByIdOrValue(field.AllowedValueOptions, TrimCopy(value)) == nullptr;
        if (!joined) {
            AppendArrayItem(field, value, outValue);
            continue;
        }
        for (const std::string& item : SplitCommaSeparatedTrimmed(value)) {
            AppendArrayItem(field, item, outValue);
        }
    }
}

// Scalar dispatch table: each per-type builder produces byte-identical output
// to the original inline branch. A builder returns true when it claims the
// field (writing outValue / outError); false to fall through to the next.
using ScalarBuilderFn = bool (*)(const TrackerField&, const std::string&, nlohmann::json&, std::string&);

bool BuildParentScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                       std::string& /*outError*/) {
    if (field.Id != "parent") {
        return false;
    }
    const std::string parentKey = ExtractIssueKey(scalarValue);
    outValue = parentKey.empty() ? nlohmann::json(scalarValue) : nlohmann::json{{"key", parentKey}};
    return true;
}

bool BuildProjectScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                        std::string& /*outError*/) {
    if (field.Id != "project") {
        return false;
    }
    // Create payload: project identified by key (Jira also accepts id).
    outValue = nlohmann::json{{"key", scalarValue}};
    return true;
}

bool BuildUserScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                     std::string& /*outError*/) {
    if (!field.IsUserType) {
        return false;
    }
    BuildUserFieldPayload(field, scalarValue, outValue);
    return true;
}

bool BuildStructuredSelectScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                                 std::string& /*outError*/) {
    if (!(field.Family == TrackerFieldFamily::StructuredSingle || field.Family == TrackerFieldFamily::IssueType ||
          field.Family == TrackerFieldFamily::Status || field.Family == TrackerFieldFamily::CascadingSelect ||
          field.Family == TrackerFieldFamily::SelectSingle)) {
        return false;
    }
    Optional<nlohmann::json> payload = BuildFieldOptionPayload(field, scalarValue);
    outValue = payload.has_value() ? std::move(payload.value()) : FallbackPayloadForSelectableField(field, scalarValue);
    return true;
}

bool BuildOptionComponentScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                                std::string& /*outError*/) {
    if (!(field.Type == "option" || field.Type == "component" || !field.AllowedValueOptions.empty())) {
        return false;
    }
    outValue = nlohmann::json{{"id", scalarValue}};
    return true;
}

// REST v3 expects structured objects for priority/securitylevel; id when digits-only else name.
bool BuildPriorityLikeScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                             std::string& /*outError*/) {
    const std::string typeLower = ToLowerAsciiCopy(field.Type);
    if (!(typeLower == "priority" || field.Id == "priority" || typeLower == "securitylevel")) {
        return false;
    }
    Optional<nlohmann::json> optPayload = BuildFieldOptionPayload(field, scalarValue);
    if (optPayload.has_value()) {
        outValue = std::move(optPayload.value());
        return true;
    }
    const std::string t = TrimCopy(scalarValue);
    outValue = IsDigitsOnly(t) ? nlohmann::json{{"id", t}} : nlohmann::json{{"name", t}};
    return true;
}

// version / resolution: structured option if catalogued, else {name: trimmed}.
bool BuildNamedOptionScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                            std::string& /*outError*/) {
    const std::string typeLower = ToLowerAsciiCopy(field.Type);
    if (!(typeLower == "version" || typeLower == "resolution")) {
        return false;
    }
    Optional<nlohmann::json> optPayload = BuildFieldOptionPayload(field, scalarValue);
    if (optPayload.has_value()) {
        outValue = std::move(optPayload.value());
        return true;
    }
    outValue = nlohmann::json{{"name", TrimCopy(scalarValue)}};
    return true;
}

bool BuildGroupScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                      std::string& /*outError*/) {
    if (ToLowerAsciiCopy(field.Type) != "group") {
        return false;
    }
    outValue = nlohmann::json{{"name", TrimCopy(scalarValue)}};
    return true;
}

bool BuildAdfScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                    std::string& /*outError*/) {
    if (!FieldUsesAdfDocument(field)) {
        return false;
    }
    // The long-text modal editor produces Markdown for ADF fields (description, environment,
    // textarea / wiki-renderer customfields). MarkdownToAdf preserves headings, lists, code
    // blocks, links, and inline emphasis. Plain-text input still works (no Markdown features =
    // a single paragraph). See docs/plans/rich-text-editing-v2-remaining.md.
    outValue = MarkdownConvert::MarkdownToAdf(scalarValue);
    return true;
}

bool BuildDateScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                     std::string& outError) {
    if (!(field.Type == "date" || field.Type == "datetime")) {
        return false;
    }
    ParsedJiraDateTime parsed;
    if (!TryParseJiraDateTime(scalarValue, parsed)) {
        outError = "Invalid date/datetime value: " + scalarValue;
        return true;
    }
    outValue = FormatJiraDateOrDateTimeForApi(field.Type == "date", parsed);
    return true;
}

bool BuildNumberScalar(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                       std::string& outError) {
    if (field.Type != "number") {
        return false;
    }
    Optional<nlohmann::json> parsed = ParseNumberValue(scalarValue);
    if (parsed.has_value()) {
        outValue = std::move(parsed.value());
    } else {
        outError = "Invalid numeric value: " + scalarValue;
    }
    return true;
}

// Ordered scalar dispatch table — first builder to claim the field wins, exactly
// mirroring the original top-to-bottom if/else tower's precedence.
const ScalarBuilderFn kScalarBuilders[] = {
    &BuildParentScalar,
    &BuildProjectScalar,
    &BuildUserScalar,
    &BuildStructuredSelectScalar,
    &BuildOptionComponentScalar,
    &BuildPriorityLikeScalar,
    &BuildNamedOptionScalar,
    &BuildGroupScalar,
    &BuildAdfScalar,
    &BuildDateScalar,
    &BuildNumberScalar,
};

bool BuildScalarValue(const TrackerField& field, const std::string& scalarValue, nlohmann::json& outValue,
                      std::string& outError) {
    for (ScalarBuilderFn builder : kScalarBuilders) {
        if (builder(field, scalarValue, outValue, outError)) {
            return outError.empty();
        }
    }
    outValue = scalarValue;
    return true;
}

} // namespace

std::vector<std::string> NonEmptyValues(const std::vector<std::string>& rawValues) {
    std::vector<std::string> values;
    values.reserve(rawValues.size());
    std::copy_if(rawValues.begin(), rawValues.end(), std::back_inserter(values),
                 [](const std::string& value) { return !value.empty(); });
    return values;
}

Result<nlohmann::json> BuildValue(const TrackerField& field, const std::vector<std::string>& rawValues) {
    const std::vector<std::string> values = NonEmptyValues(rawValues);

    nlohmann::json outValue;

    if (field.Id == "labels" || field.Family == TrackerFieldFamily::Labels) {
        BuildLabelsValue(values, outValue);
        return Result<nlohmann::json>::Ok(std::move(outValue));
    }
    if (field.IsArray) {
        BuildArrayValue(field, values, outValue);
        return Result<nlohmann::json>::Ok(std::move(outValue));
    }

    const std::string scalarValue = values.empty() ? std::string() : values.front();
    if (scalarValue.empty()) {
        return Result<nlohmann::json>::Ok(nlohmann::json(nullptr));
    }
    std::string outError;
    if (!BuildScalarValue(field, scalarValue, outValue, outError)) {
        return Result<nlohmann::json>::Err(std::move(outError));
    }
    return Result<nlohmann::json>::Ok(std::move(outValue));
}

nlohmann::json AdfCommentBodyFromMarkdown(const std::string& markdown) {
    // Same Markdown→ADF conversion as the grid long-text editor (BuildAdfScalar) so a Jira comment
    // keeps headings, lists, code, links, and inline emphasis instead of a flat plain paragraph.
    nlohmann::json doc = MarkdownConvert::MarkdownToAdf(markdown);
    const bool hasContent =
        doc.is_object() && doc.contains("content") && doc["content"].is_array() && !doc["content"].empty();
    if (hasContent) {
        return doc;
    }
    // Empty / whitespace-only input converts to an empty document; Jira rejects an ADF `doc` with
    // empty content, so emit a single empty paragraph — the minimal valid, non-empty body.
    return nlohmann::json{
        {"type", "doc"}, {"version", 1}, {"content", nlohmann::json::array({nlohmann::json{{"type", "paragraph"}}})}};
}

nlohmann::json MakeSprintAddPayload(const std::string& sprintId) {
    nlohmann::json payload = nlohmann::json::object();
    payload[kSprintAddPayloadKey] = sprintId;
    return payload;
}

bool TryParseSprintAddPayload(const nlohmann::json& payload, std::string& outSprintId) {
    if (!payload.is_object() || payload.size() != 1) {
        return false;
    }
    const auto it = payload.find(kSprintAddPayloadKey);
    if (it == payload.end() || !it->is_string()) {
        return false;
    }
    std::string sprintId = it->get<std::string>();
    if (sprintId.empty()) {
        return false;
    }
    outSprintId = std::move(sprintId);
    return true;
}

const char* TimetrackingKeyForEstimateField(const std::string& fieldId) {
    if (fieldId == "timeoriginalestimate") {
        return "originalEstimate";
    }
    if (fieldId == "timeestimate") {
        return "remainingEstimate";
    }
    return nullptr;
}

Result<TimetrackingEstimateEdit> BuildTimetrackingEstimateEdit(const std::string& fieldId,
                                                               const std::string& editedValue,
                                                               const std::string& originalEstimate,
                                                               const std::string& remainingEstimate) {
    const char* const editedKey = TimetrackingKeyForEstimateField(fieldId);
    if (editedKey == nullptr) {
        return Result<TimetrackingEstimateEdit>::Err("Not an editable time-tracking estimate: " + fieldId);
    }
    if (editedValue.empty()) {
        return Result<TimetrackingEstimateEdit>::Err(
            "Clearing Jira timetracking estimates is not supported by this editor.");
    }
    TimetrackingEstimateEdit edit;
    edit.OriginalEstimate = originalEstimate;
    edit.RemainingEstimate = remainingEstimate;
    if (fieldId == "timeoriginalestimate") {
        edit.OriginalEstimate = editedValue;
    } else {
        edit.RemainingEstimate = editedValue;
    }
    nlohmann::json timetracking = nlohmann::json::object();
    if (!edit.OriginalEstimate.empty()) {
        timetracking["originalEstimate"] = edit.OriginalEstimate;
    }
    if (!edit.RemainingEstimate.empty()) {
        timetracking["remainingEstimate"] = edit.RemainingEstimate;
    }
    edit.FieldsPayload = nlohmann::json::object();
    edit.FieldsPayload["timetracking"] = std::move(timetracking);
    return Result<TimetrackingEstimateEdit>::Ok(std::move(edit));
}

namespace {

// The `timetracking` object of a payload that holds nothing else, or nullptr.
const nlohmann::json* SoleTimetrackingObject(const nlohmann::json& payload) {
    if (!payload.is_object() || payload.size() != 1) {
        return nullptr;
    }
    const auto it = payload.find("timetracking");
    return (it != payload.end() && it->is_object()) ? &(*it) : nullptr;
}

} // namespace

bool TryDescribeQueuedFieldValue(const std::string& fieldId, const nlohmann::json& payload, bool stringifyStructured,
                                 std::string& out) {
    std::string sprintId;
    if (TryParseSprintAddPayload(payload, sprintId)) {
        out = std::move(sprintId);
        return true;
    }
    if (const nlohmann::json* timetracking = SoleTimetrackingObject(payload)) {
        const char* const key = TimetrackingKeyForEstimateField(fieldId);
        const auto it = key != nullptr ? timetracking->find(key) : timetracking->end();
        if (it == timetracking->end() || !it->is_string()) {
            return false;
        }
        out = it->get<std::string>();
        return true;
    }
    if (!payload.is_object()) {
        return false;
    }
    auto it = payload.find(fieldId);
    if (it == payload.end()) {
        it = payload.find(fieldId + "_html");
    }
    if (it == payload.end()) {
        return false;
    }
    if (it->is_string()) {
        out = it->get<std::string>();
        return true;
    }
    if (!stringifyStructured) {
        return false;
    }
    out = it->dump();
    return true;
}

namespace {

// The names a field's value is queued under when that is not the catalog id (BuildFieldPayload of each client).
struct QueuedFieldAlias {
    const char* FieldId;
    const char* PlaneKey;
    const char* LinearKey;
};
const QueuedFieldAlias kQueuedFieldAliases[] = {
    {"summary", "name", "title"},        {"status", "state", "stateId"},  {"sprint", "cycle", nullptr},
    {"assignee", nullptr, "assigneeId"}, {"labels", nullptr, "labelIds"}, {"project", nullptr, "projectId"},
};

const nlohmann::json* FindQueuedValue(const std::string& fieldId, const nlohmann::json& payload) {
    if (!payload.is_object()) {
        return nullptr;
    }
    const auto own = payload.find(fieldId);
    if (own != payload.end()) {
        return &(*own);
    }
    // A field edit queues one member, so an alias counts only when it is the whole payload.
    if (payload.size() != 1) {
        return nullptr;
    }
    for (const QueuedFieldAlias& alias : kQueuedFieldAliases) {
        if (fieldId != alias.FieldId) {
            continue;
        }
        for (const char* key : {alias.PlaneKey, alias.LinearKey}) {
            if (key != nullptr && payload.begin().key() == key) {
                return &payload.begin().value();
            }
        }
    }
    return nullptr;
}

std::string CatalogLabel(const TrackerField* field, const std::string& idOrName) {
    return field != nullptr ? ResolveOptionLabel(field->AllowedValueOptions, idOrName) : std::string();
}

// A string is shown as its option's label, else as it is, unless it is an account / record id. Free text is
// never taken for an id.
bool DescribeQueuedString(const TrackerField* field, const std::string& text, std::string& out) {
    const bool freeText = field != nullptr && field->Family == TrackerFieldFamily::Text;
    std::string label = freeText ? std::string() : CatalogLabel(field, text);
    if (label.empty() && !freeText && jql_user_display::LooksLikeAccountId(text)) {
        return false;
    }
    out = label.empty() ? text : std::move(label);
    return true;
}

// A number is the value itself only in a number field; elsewhere it is an option's id (a Linear priority).
bool DescribeQueuedNumber(const TrackerField* field, const nlohmann::json& number, std::string& out) {
    std::string text = number.dump();
    if (field != nullptr && field->Family == TrackerFieldFamily::Number) {
        // Number edits are queued as doubles: 5 is stored as 5.0, and the grid shows it as 5.
        if (text.size() > 2 && text.compare(text.size() - 2, 2, ".0") == 0) {
            text.resize(text.size() - 2);
        }
        out = std::move(text);
        return true;
    }
    std::string label = CatalogLabel(field, text);
    if (label.empty()) {
        return false;
    }
    out = std::move(label);
    return true;
}

// One option / user / component object, its `child` aside: the catalog label of its id, else a name it carries.
bool DescribeQueuedOption(const TrackerField* field, const nlohmann::json& option, std::string& out) {
    if (!option.is_object()) {
        return false;
    }
    std::string id;
    for (const char* key : {"id", "accountId", "groupId"}) {
        const auto it = option.find(key);
        if (it == option.end() || !(it->is_string() || it->is_number_integer())) {
            continue;
        }
        id = it->is_string() ? it->get<std::string>() : it->dump();
        std::string label = CatalogLabel(field, id);
        if (!label.empty()) {
            out = std::move(label);
            return true;
        }
    }
    for (const char* key : {"displayName", "value", "name", "key"}) {
        const auto it = option.find(key);
        if (it == option.end() || !it->is_string()) {
            continue;
        }
        std::string name = it->get<std::string>();
        // A status the catalog does not know is queued with its id as its name.
        if (!name.empty() && name != id) {
            out = std::move(name);
            return true;
        }
    }
    return false;
}

bool DescribeQueuedObject(const TrackerField* field, const nlohmann::json& value, std::string& out) {
    std::string parent;
    if (!DescribeQueuedOption(field, value, parent)) {
        return false;
    }
    const auto child = value.find("child");
    if (child != value.end()) {
        std::string childLabel;
        if (!DescribeQueuedOption(field, *child, childLabel)) {
            return false;
        }
        parent += " > " + childLabel;
    }
    out = std::move(parent);
    return true;
}

// A GitHub Projects v2 edit: `{fieldId, value}`, where `value` is null (cleared) or holds one typed member.
bool IsProjectV2Edit(const nlohmann::json& value) {
    return value.is_object() && value.size() == 2 && value.contains("fieldId") && value.contains("value") &&
           (value["value"].is_null() || value["value"].is_object());
}

bool DescribeProjectV2Edit(const TrackerField* field, const nlohmann::json& edit, std::string& out) {
    const nlohmann::json& typed = edit["value"];
    if (typed.is_null()) {
        out.clear();
        return true;
    }
    if (typed.size() != 1) {
        return false;
    }
    const std::string kind = typed.begin().key();
    const nlohmann::json& content = typed.begin().value();
    if (kind == "number" && content.is_number()) {
        return DescribeQueuedNumber(field, content, out);
    }
    if (!content.is_string()) {
        return false;
    }
    std::string text = content.get<std::string>();
    if (kind != "text" && kind != "date") {
        text = CatalogLabel(field, text); // an option or iteration id
        if (text.empty()) {
            return false;
        }
    }
    out = std::move(text);
    return true;
}

// Every value but an array.
bool DescribeQueuedItem(const TrackerField* field, const nlohmann::json& value, std::string& out) {
    if (value.is_null()) {
        out.clear();
        return true;
    }
    if (value.is_string()) {
        return DescribeQueuedString(field, value.get<std::string>(), out);
    }
    if (value.is_boolean()) {
        out = value.get<bool>() ? "true" : "false";
        return true;
    }
    if (value.is_number()) {
        return DescribeQueuedNumber(field, value, out);
    }
    if (IsProjectV2Edit(value)) {
        return DescribeProjectV2Edit(field, value, out);
    }
    return value.is_object() && DescribeQueuedObject(field, value, out);
}

// Every item, joined. False when one has no readable form: a partial list would misstate the edit.
bool DescribeQueuedItems(const TrackerField* field, const nlohmann::json& items, std::string& out) {
    std::vector<std::string> labels;
    labels.reserve(items.size());
    for (const nlohmann::json& item : items) {
        std::string label;
        if (!DescribeQueuedItem(field, item, label)) {
            return false;
        }
        labels.push_back(std::move(label));
    }
    out = JoinStrings(labels, ", ");
    return true;
}

// A field whose shown text is its value. The family alone does not say so: a field of an unknown kind, or a choice
// without its options, is a Text one too, and so are GitHub's people and milestone, which no type tells apart.
bool TextIsTheValue(const TrackerField& field) {
    if (field.IsArray || field.IsUserType || !field.AllowedValueOptions.empty()) {
        return false;
    }
    switch (field.Family) {
    case TrackerFieldFamily::Number:
    case TrackerFieldFamily::Date:
    case TrackerFieldFamily::DateTime:
        return true;
    case TrackerFieldFamily::Text:
        return field.Type == "string" && field.Id != "description" && field.Id != "assignee" && field.Id != "milestone";
    default:
        return false;
    }
}

} // namespace

bool TryDescribeQueuedFieldValueReadable(const std::string& fieldId, const TrackerField* field,
                                         const nlohmann::json& payload, std::string& out) {
    std::string sprintId;
    if (TryParseSprintAddPayload(payload, sprintId)) {
        std::string label = CatalogLabel(field, sprintId);
        out = label.empty() ? std::move(sprintId) : std::move(label);
        return true;
    }
    if (IsTimetrackingPayload(payload)) {
        return TryDescribeQueuedFieldValue(fieldId, payload, false, out);
    }
    const nlohmann::json* const value = FindQueuedValue(fieldId, payload);
    if (value == nullptr) {
        // `<fieldId>_html`: text, shown as it is stored.
        return TryDescribeQueuedFieldValue(fieldId, payload, false, out);
    }
    if (value->is_array()) {
        return DescribeQueuedItems(field, *value, out);
    }
    if (fieldId == "assignee" && value->is_string()) {
        // Plane and GitHub queue several people as one text of ids or logins, which never hold a comma.
        return DescribeQueuedItems(field, SplitCommaSeparatedTrimmed(value->get_ref<const std::string&>()), out);
    }
    return DescribeQueuedItem(field, *value, out);
}

bool TryReadQueuedPlainValue(const std::string& fieldId, const TrackerField* field, const nlohmann::json& payload,
                             std::string& out) {
    if (field == nullptr || !TextIsTheValue(*field)) {
        return false;
    }
    const nlohmann::json* const value = FindQueuedValue(fieldId, payload);
    if (value == nullptr || value->is_array()) {
        return false; // no value under the field's name (an estimate), or several
    }
    // A GitHub project edit writes to the field with its `fieldId`. Another field may have that one's name by now.
    if (value->is_object() && (!IsProjectV2Edit(*value) || (*value)["fieldId"] != field->SchemaCustom)) {
        return false;
    }
    return DescribeQueuedItem(field, *value, out);
}

const char* OtherEstimateFieldId(const std::string& fieldId) {
    if (fieldId == "timeoriginalestimate") {
        return "timeestimate";
    }
    if (fieldId == "timeestimate") {
        return "timeoriginalestimate";
    }
    return nullptr;
}

bool RefreshUntouchedEstimate(const std::string& editedFieldId, const std::string& currentOtherEstimate,
                              nlohmann::json& payload) {
    const char* const otherField = OtherEstimateFieldId(editedFieldId);
    if (otherField == nullptr || SoleTimetrackingObject(payload) == nullptr) {
        return false;
    }
    const char* const otherKey = TimetrackingKeyForEstimateField(otherField);
    nlohmann::json& timetracking = payload["timetracking"];
    const std::string value = TrimCopy(currentOtherEstimate);
    if (value.empty()) {
        timetracking.erase(otherKey);
    } else {
        timetracking[otherKey] = value;
    }
    return true;
}

bool EstimateEditCanBeSentAlone(const std::string& fieldId) { return fieldId == "timeoriginalestimate"; }

bool IsTimetrackingPayload(const nlohmann::json& payload) { return SoleTimetrackingObject(payload) != nullptr; }

bool CarriesUntouchedEstimate(const std::string& editedFieldId, const nlohmann::json& payload) {
    const char* const otherField = OtherEstimateFieldId(editedFieldId);
    const nlohmann::json* timetracking = SoleTimetrackingObject(payload);
    return otherField != nullptr && timetracking != nullptr &&
           timetracking->contains(TimetrackingKeyForEstimateField(otherField));
}

bool DropUntouchedEstimate(const std::string& editedFieldId, nlohmann::json& payload) {
    const char* const editedKey = TimetrackingKeyForEstimateField(editedFieldId);
    const nlohmann::json* timetracking = SoleTimetrackingObject(payload);
    if (editedKey == nullptr || timetracking == nullptr) {
        return false;
    }
    const auto edited = timetracking->find(editedKey);
    if (edited == timetracking->end() || !edited->is_string() || TrimCopy(edited->get<std::string>()).empty()) {
        return false;
    }
    payload["timetracking"].erase(TimetrackingKeyForEstimateField(OtherEstimateFieldId(editedFieldId)));
    return true;
}

SpecialPayloadRebuild RebuildSpecialQueuedPayload(const std::string& fieldId, const nlohmann::json& queued,
                                                  const TrackerField* field, const std::string& resolvedValue,
                                                  nlohmann::json& out) {
    std::string queuedSprintId;
    if (TryParseSprintAddPayload(queued, queuedSprintId)) {
        if (field != nullptr &&
            tracker_field_options::IsAmbiguousName(field->AllowedValueOptions, TrimCopy(resolvedValue))) {
            return SpecialPayloadRebuild::Unresolvable;
        }
        const std::string sprintId = ResolveSprintIdForAgile(field != nullptr ? *field : TrackerField(), resolvedValue);
        if (sprintId.empty()) {
            return SpecialPayloadRebuild::Unresolvable;
        }
        out = MakeSprintAddPayload(sprintId);
        return SpecialPayloadRebuild::Rebuilt;
    }
    const nlohmann::json* timetracking = SoleTimetrackingObject(queued);
    if (timetracking == nullptr) {
        return SpecialPayloadRebuild::NotSpecial;
    }
    const char* const key = TimetrackingKeyForEstimateField(fieldId);
    const std::string value = TrimCopy(resolvedValue);
    if (key == nullptr || value.empty()) {
        return SpecialPayloadRebuild::Unresolvable;
    }
    nlohmann::json rebuilt = *timetracking;
    rebuilt[key] = value;
    out = nlohmann::json::object();
    out["timetracking"] = std::move(rebuilt);
    return SpecialPayloadRebuild::Rebuilt;
}

} // namespace TrackerFieldPayloadPure
