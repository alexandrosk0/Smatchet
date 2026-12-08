// Companion TU of TrackerFieldValueParser.cpp (god-file-splits convention): same public header, no API change.
// Work-duration parse / format and Jira timetracking display.
#include "TrackerFieldValueParser.h"
#include "TrackerFieldValueParser_detail.h"

#include "Logger.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <exception>
#include <string>
#include <vector>

long long ParseWorkDurationToSeconds(const std::string& input) {
    std::string s = TrimCopy(input);
    if (s.empty()) {
        return 0;
    }

    // Support a plain number (seconds).
    const bool allDigits = std::all_of(s.begin(), s.end(), [](unsigned char ch) { return std::isdigit(ch); });
    if (allDigits) {
        try {
            return std::stoll(s);
        } catch (const std::exception& ex) {
            LOG_DEBUG("JiraClient: ParseWorkDurationToSeconds overflow/invalid value=%s err=%s", s.c_str(), ex.what());
        } catch (...) {
            LOG_DEBUG("JiraClient: ParseWorkDurationToSeconds unknown parse failure value=%s", s.c_str());
        }
    }

    size_t pos = 0;
    long long total = 0;
    while (pos < s.size()) {
        while (pos < s.size() && s[pos] == ' ')
            pos++;
        if (pos >= s.size())
            break;

        long long number = 0;
        if (std::isdigit(static_cast<unsigned char>(s[pos]))) {
            size_t start = pos;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos])))
                pos++;
            try {
                number = std::stoll(s.substr(start, pos - start));
            } catch (const std::exception& ex) {
                LOG_DEBUG("JiraClient: ParseWorkDurationToSeconds token parse failure value=%s err=%s", s.c_str(),
                          ex.what());
                break;
            } catch (...) {
                LOG_DEBUG("JiraClient: ParseWorkDurationToSeconds token parse unknown failure value=%s", s.c_str());
                break;
            }
        } else {
            break;
        }

        // Clamp to a sane upper bound: a tracker-supplied worklog string with a huge
        // magnitude would otherwise make `number * <unit multiplier>` and the running
        // `total` signed-overflow (UB). 1e9 units is far beyond any real duration and
        // keeps every product (max multiplier 144000) well inside long long.
        constexpr long long kMaxDurationUnits = 1000000000LL;
        if (number > kMaxDurationUnits)
            number = kMaxDurationUnits;

        if (pos >= s.size())
            break;
        char u = s[pos++];
        long long addend = 0;
        if (u == 'w' || u == 'W') {
            addend = number * 5 * 8 * 60 * 60;
        } else if (u == 'd' || u == 'D') {
            addend = number * 8 * 60 * 60;
        } else if (u == 'h' || u == 'H') {
            addend = number * 60 * 60;
        } else if (u == 'm' || u == 'M') {
            addend = number * 60;
        } else {
            break;
        }
        // Saturating add: clamping each `number` bounds a single addend, but a worklog
        // string with thousands of tokens could still overflow the running `total`. Cap it
        // at a ceiling far beyond any real duration so the accumulation can never wrap (UB).
        constexpr long long kMaxTotalSeconds = 1000000000000000LL; // ~31.7 million years
        if (total > kMaxTotalSeconds - addend)
            total = kMaxTotalSeconds;
        else
            total += addend;
    }
    return total;
}

bool JsonLooksLikeJiraTimetracking(const nlohmann::json& o) {
    if (!o.is_object()) {
        return false;
    }
    static const char* keys[] = {"originalEstimate",  "originalEstimateSeconds",
                                 "remainingEstimate", "remainingEstimateSeconds",
                                 "timeSpent",         "timeSpentSeconds"};
    for (const char* k : keys) {
        if (o.contains(k)) {
            return true;
        }
    }
    return false;
}

// Jira returns timetracking as an object with human strings and parallel *Seconds fields.
std::string FormatTrackerTimetrackingDisplay(const nlohmann::json& o) {
    if (!o.is_object()) {
        return o.dump();
    }

    auto scalar = [&](const char* strKey, const char* secKey) -> std::string {
        if (o.contains(strKey) && o[strKey].is_string()) {
            std::string s = TrimCopy(o[strKey].get<std::string>());
            if (!s.empty()) {
                return s;
            }
        }
        if (!o.contains(secKey) || o[secKey].is_null()) {
            return {};
        }
        long long sec = 0;
        if (o[secKey].is_number_integer()) {
            sec = o[secKey].get<long long>();
        } else if (o[secKey].is_number_unsigned()) {
            sec = static_cast<long long>(o[secKey].get<unsigned long long>());
        } else {
            return {};
        }
        return FormatWorkDurationFromSeconds(sec);
    };

    std::vector<std::string> bits;
    const std::string orig = scalar("originalEstimate", "originalEstimateSeconds");
    if (!orig.empty()) {
        bits.push_back("Original estimate " + orig);
    }
    const std::string spent = scalar("timeSpent", "timeSpentSeconds");
    if (!spent.empty()) {
        bits.push_back("Spent " + spent);
    }
    const std::string rem = scalar("remainingEstimate", "remainingEstimateSeconds");
    if (!rem.empty()) {
        bits.push_back("Remaining " + rem);
    }
    if (!bits.empty()) {
        return JoinStrings(bits, " | ");
    }
    // Empty {} or object with no usable estimates/spent (show blank cell, not "{}" or raw JSON).
    return {};
}

std::string FormatWorkDurationFromSeconds(long long seconds) {
    if (seconds <= 0) {
        return std::string();
    }

    const long long minutesTotal = seconds / 60;
    const long long minutes = minutesTotal % 60;
    const long long hoursTotal = minutesTotal / 60;
    const long long hours = hoursTotal % 8;
    const long long daysTotal = hoursTotal / 8;
    const long long days = daysTotal % 5;
    const long long weeks = daysTotal / 5;

    std::string out;
    if (weeks > 0) {
        out += std::to_string(weeks) + "w ";
    }
    if (days > 0) {
        out += std::to_string(days) + "d ";
    }
    if (hours > 0 || out.empty()) {
        out += std::to_string(hours) + "h ";
    }
    if (minutes > 0) {
        out += std::to_string(minutes) + "m";
    }
    return TrimCopyAsciiWhitespace(out);
}
