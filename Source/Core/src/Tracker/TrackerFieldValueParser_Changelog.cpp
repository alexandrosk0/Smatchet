// Companion TU of TrackerFieldValueParser.cpp (god-file-splits convention): same public header, no API change.
// Jira changelog history formatting.
#include "TrackerFieldValueParser.h"
#include "TrackerFieldValueParser_detail.h"
#include "TrackerFieldValueUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>

std::string MaybeFormatDateString(const std::string& value) {
    // Keep display compact for ISO datetime values.
    if (value.size() >= 10 && value[4] == '-' && value[7] == '-') {
        return value.substr(0, 10);
    }
    return value;
}

static std::string FormatChangelogTimeValue(const std::string& value) {
    if (value.empty()) {
        return value;
    }
    const bool allDigits = std::all_of(value.begin(), value.end(), [](unsigned char ch) { return std::isdigit(ch); });
    if (allDigits) {
        try {
            long long seconds = std::stoll(value);
            if (seconds == 0) {
                return "0m";
            }
            std::string formatted = FormatWorkDurationFromSeconds(seconds);
            if (!formatted.empty()) {
                return formatted;
            }
        } catch (...) {
            // Keep original string if there's a parsing/overflow error
        }
    }
    return value;
}

namespace {

// Convert one changelog scalar (the value behind a fromString/toString/from/to
// key) to its string form. Returns empty for unhandled JSON types.
std::string ChangelogScalarToString(const nlohmann::json& value) {
    if (value.is_string())
        return value.get<std::string>();
    if (value.is_number_integer())
        return std::to_string(value.get<long long>());
    if (value.is_number_unsigned())
        return std::to_string(value.get<unsigned long long>());
    if (value.is_number_float()) {
        std::ostringstream oss;
        oss << std::setprecision(std::numeric_limits<double>::digits10 + 1) << value.get<double>();
        return TrimTrailingZeros(oss.str());
    }
    if (value.is_boolean())
        return value.get<bool>() ? "true" : "false";
    if (value.is_object() || value.is_array())
        return SafeJsonDump(value);
    return std::string();
}

// Prefer the human-readable string key, then the raw identifier key. The
// identifier path intentionally skips dumping nested objects and arrays —
// preserved verbatim from the original two-block lambda.
std::string ChangelogResolveValue(const nlohmann::json& changeItem, const char* stringKey, const char* idKey) {
    if (changeItem.contains(stringKey) && !changeItem[stringKey].is_null()) {
        const std::string s = ChangelogScalarToString(changeItem[stringKey]);
        if (!s.empty() || changeItem[stringKey].is_string()) {
            return s;
        }
    }
    if (changeItem.contains(idKey) && !changeItem[idKey].is_null()) {
        const auto& value = changeItem[idKey];
        if (value.is_string())
            return value.get<std::string>();
        if (value.is_number_integer())
            return std::to_string(value.get<long long>());
        if (value.is_number_unsigned())
            return std::to_string(value.get<unsigned long long>());
        if (value.is_number_float()) {
            std::ostringstream oss;
            oss << std::setprecision(std::numeric_limits<double>::digits10 + 1) << value.get<double>();
            return TrimTrailingZeros(oss.str());
        }
    }
    return std::string();
}

// Process every change item in one history entry, appending formatted lines.
// Returns once entryCount reaches the cap so the caller can stop iterating.
void ParseChangelogHistory(const nlohmann::json& history, size_t maxEntries, size_t maxValueLength,
                           std::ostringstream& formatted, size_t& entryCount) {
    if (!history.is_object()) {
        return;
    }

    const std::string author = ParseCommentAuthor(history);

    std::string created;
    if (history.contains("created") && history["created"].is_string()) {
        created = MaybeFormatDateString(history["created"].get<std::string>());
    }

    if (!history.contains("items") || !history["items"].is_array()) {
        return;
    }

    for (const auto& changeItem : history["items"]) {
        if (!changeItem.is_object()) {
            continue;
        }
        std::string fieldName;
        if (changeItem.contains("field") && !changeItem["field"].is_null()) {
            const auto& f = changeItem["field"];
            fieldName = f.is_string() ? f.get<std::string>() : f.dump();
        }

        std::string fromValue = ChangelogResolveValue(changeItem, "fromString", "from");
        std::string toValue = ChangelogResolveValue(changeItem, "toString", "to");

        if (TrackerFieldValueUtils::IsTimeDurationField(fieldName)) {
            fromValue = FormatChangelogTimeValue(fromValue);
            toValue = FormatChangelogTimeValue(toValue);
        }

        if (fromValue.size() > maxValueLength) {
            fromValue.resize(maxValueLength);
            fromValue += "...";
        }
        if (toValue.size() > maxValueLength) {
            toValue.resize(maxValueLength);
            toValue += "...";
        }

        if (entryCount > 0) {
            formatted << "\n";
        }
        formatted << "[" << author << "] " << created << "\n"
                  << fieldName << ": " << fromValue << " -> " << toValue << "\n";
        entryCount++;

        if (entryCount >= maxEntries) {
            return;
        }
    }
}

} // namespace

std::string ParseChangelog(const nlohmann::json& histories) {
    const size_t kMaxChangelogEntries = 60;
    const size_t kMaxValueLength = 200;
    const size_t kMaxRawChangelogChars = 16000;

    if (!histories.is_array() || histories.empty()) {
        return std::string();
    }

    std::ostringstream formatted;
    size_t entryCount = 0;

    for (auto it = histories.begin(); it != histories.end() && entryCount < kMaxChangelogEntries; ++it) {
        ParseChangelogHistory(*it, kMaxChangelogEntries, kMaxValueLength, formatted, entryCount);
    }

    if (entryCount >= kMaxChangelogEntries) {
        formatted << "\n[... truncated ...]\n";
    }

    if (!formatted.str().empty()) {
        return formatted.str();
    }

    std::string raw = histories.dump();
    if (raw.size() > kMaxRawChangelogChars) {
        raw.resize(kMaxRawChangelogChars);
        raw += "...";
    }
    return raw;
}
