#include "TrackerDateTimePure.h"

#include "TicketFieldEditorCommitPolicyPure.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

namespace TrackerDateTimePure {

#if defined(_WIN32)
std::time_t TimeGmPortable(std::tm* tmUtc) { return _mkgmtime(tmUtc); }
#else
std::time_t TimeGmPortable(std::tm* tmUtc) { return timegm(tmUtc); }
#endif

bool IsLeapYear(int y) { return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0); }

int DaysInMonth(int year, int month) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) {
        return 31;
    }
    int d = kDays[month - 1];
    if (month == 2 && IsLeapYear(year)) {
        d = 29;
    }
    return d;
}

void DecMonth(int& year, int& month) {
    if (--month < 1) {
        month = 12;
        --year;
    }
}

void IncMonth(int& year, int& month) {
    if (++month > 12) {
        month = 1;
        ++year;
    }
}

int FirstOfMonthWeekday0Sun(int year, int month) {
    std::tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = 1;
    t.tm_hour = 0;
    t.tm_min = 0;
    t.tm_sec = 0;
    t.tm_isdst = 0;
    const std::time_t tt = TimeGmPortable(&t);
    if (tt == static_cast<std::time_t>(-1)) {
        return 0;
    }
    std::tm r{};
#if defined(_WIN32)
    if (gmtime_s(&r, &tt) != 0) {
        return 0;
    }
#else
    if (gmtime_r(&tt, &r) == nullptr) {
        return 0;
    }
#endif
    return r.tm_wday;
}

void AddDaysToDate(int& y, int& m, int& d, int deltaDays) {
    if (m < 1 || m > 12) {
        m = 1;
    }
    d = (std::max)(1, (std::min)(d, DaysInMonth(y, m)));
    // Step a month at a time: a calendar jump is days to weeks, so the loop stays short. The clamp to a
    // century bounds the loop for any caller.
    const int kMaxDeltaDays = 36600;
    long long left = (std::max)(-kMaxDeltaDays, (std::min)(deltaDays, kMaxDeltaDays));
    while (left > 0) {
        const int room = DaysInMonth(y, m) - d;
        if (left <= room) {
            d += static_cast<int>(left);
            return;
        }
        left -= room + 1;
        IncMonth(y, m);
        d = 1;
    }
    while (left < 0) {
        if (-left < d) {
            d += static_cast<int>(left);
            return;
        }
        left += d;
        DecMonth(y, m);
        d = DaysInMonth(y, m);
    }
}

void AddMonthsClampDay(int& y, int& m, int& d, int deltaMonths) {
    if (m < 1 || m > 12) {
        m = 1;
    }
    // Months since year 0, so the division floors the same way for negative deltas.
    const long long total = static_cast<long long>(y) * 12 + (m - 1) + deltaMonths;
    long long newY = total / 12;
    long long newM0 = total % 12;
    if (newM0 < 0) {
        newM0 += 12;
        newY -= 1;
    }
    y = static_cast<int>(newY);
    m = static_cast<int>(newM0) + 1;
    d = (std::max)(1, (std::min)(d, DaysInMonth(y, m)));
}

bool TodayLocalDate(int& y, int& m, int& d) {
    // SMATCHET_DEVIATION(rule=duplication; reason=the platform-split broken-down-time call is a fixed idiom repeated across the date helpers (CompactDateFormat, AiChatTimestamp, P4Annotate); a shared wrapper would couple these independent units; owner=ui; revisit=2027-03-31)
    const std::time_t now = std::time(nullptr);
    std::tm r{};
#if defined(_WIN32)
    if (localtime_s(&r, &now) != 0) {
        return false;
    }
#else
    if (localtime_r(&now, &r) == nullptr) {
        return false;
    }
#endif
    y = r.tm_year + 1900;
    m = r.tm_mon + 1;
    d = r.tm_mday;
    return true;
}

long long DaysFromCivil(int y, int m, int d) {
    y -= m <= 2 ? 1 : 0;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const long long yoe = y - era * 400;
    const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void CivilFromDays(long long z, int& year, int& month, int& day) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const long long doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    year = static_cast<int>(yoe + era * 400 + (month <= 2 ? 1 : 0));
}

bool ConvertToUtcWall(ParsedJiraDateTime& p) {
    if (!p.HasWallTime || !p.HasTimeZoneSuffix || p.OffsetSec == 0) {
        return true;
    }
    if (p.Month < 1 || p.Month > 12 || p.Day < 1 || p.Day > DaysInMonth(p.Year, p.Month)) {
        return false;
    }
    const long long wallSeconds = DaysFromCivil(p.Year, p.Month, p.Day) * 86400LL + p.Hour * 3600LL + p.Minute * 60LL +
                                  p.Second - static_cast<long long>(p.OffsetSec);
    long long days = wallSeconds / 86400LL;
    long long secondOfDay = wallSeconds - days * 86400LL;
    if (secondOfDay < 0) {
        secondOfDay += 86400LL;
        --days;
    }
    CivilFromDays(days, p.Year, p.Month, p.Day);
    p.Hour = static_cast<int>(secondOfDay / 3600);
    p.Minute = static_cast<int>((secondOfDay % 3600) / 60);
    p.Second = static_cast<int>(secondOfDay % 60);
    p.OffsetSec = 0;
    p.TimeZoneWasZ = true;
    return true;
}

ParsedJiraDateTime TodayUtcParsed(bool includeTime) {
    ParsedJiraDateTime p{};
    const std::time_t now = std::time(nullptr);
    std::tm r{};
#if defined(_WIN32)
    if (gmtime_s(&r, &now) != 0) {
        return p;
    }
#else
    if (gmtime_r(&now, &r) == nullptr) {
        return p;
    }
#endif
    p.Year = r.tm_year + 1900;
    p.Month = r.tm_mon + 1;
    p.Day = r.tm_mday;
    p.HasWallTime = includeTime;
    p.Hour = includeTime ? r.tm_hour : 0;
    p.Minute = includeTime ? r.tm_min : 0;
    p.Second = includeTime ? r.tm_sec : 0;
    p.HasTimeZoneSuffix = false;
    p.TimeZoneWasZ = false;
    p.OffsetSec = 0;
    return p;
}

ParsedJiraDateTime EmptyPickerSeed(bool isDateOnly) {
    ParsedJiraDateTime seed = TodayUtcParsed(!isDateOnly);
    if (isDateOnly) {
        TodayLocalDate(seed.Year, seed.Month, seed.Day); // leaves the UTC date when the clock cannot be read
    }
    return seed;
}

bool TodayLocalYmd(int& outYear, int& outMonth, int& outDay) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = localtime_s(&local, &now) == 0;
#else
    const bool converted = localtime_r(&now, &local) != nullptr;
#endif
    if (converted) {
        outYear = local.tm_year + 1900;
        outMonth = local.tm_mon + 1;
        outDay = local.tm_mday;
    }
    return converted;
}

void ClampDayToMonth(ParsedJiraDateTime& w, int year, int month) {
    const int dim = DaysInMonth(year, month);
    if (w.Day > dim) {
        w.Day = dim;
    }
    if (w.Day < 1) {
        w.Day = 1;
    }
}

std::string FormatFriendlyDate(const ParsedJiraDateTime& p) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d/%d/%04d", p.Month, p.Day, p.Year);
    return std::string(buf);
}

bool ParseFriendlyDate(const std::string& s, int& outY, int& outM, int& outD) {
    int m = 0, d = 0, y = 0;
    if (std::sscanf(s.c_str(), "%d/%d/%d", &m, &d, &y) == 3) {
        // Validate the day against the actual length of that month/year (leap years
        // included) rather than a blanket <= 31, so impossible dates like "2/31/2026"
        // are rejected here instead of being formatted and submitted to the tracker.
        if (m >= 1 && m <= 12 && y >= 1900 && y <= 3000 && d >= 1 && d <= DaysInMonth(y, m)) {
            outY = y;
            outM = m;
            outD = d;
            return true;
        }
    }
    return false;
}

std::string FormatFriendlyTime(const ParsedJiraDateTime& p) {
    int h = p.Hour;
    const char* ampm = "AM";
    if (h >= 12) {
        ampm = "PM";
        if (h > 12)
            h -= 12;
    }
    if (h == 0)
        h = 12;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d %s", h, p.Minute, ampm);
    return std::string(buf);
}

void InitDatePickerWorking(const std::string& currentValue, bool isDateOnly, ParsedJiraDateTime& working, int& viewYear,
                           int& viewMonth, bool& forceTextMode) {
    ParsedJiraDateTime parsed;
    if (TryParseJiraDateTime(currentValue, parsed)) {
        working = parsed;
        forceTextMode = false;
        viewYear = parsed.Year;
        viewMonth = parsed.Month;
        ClampDayToMonth(working, viewYear, viewMonth);
    } else if (currentValue.empty()) {
        working = EmptyPickerSeed(isDateOnly);
        forceTextMode = false;
        viewYear = working.Year;
        viewMonth = working.Month;
    } else {
        forceTextMode = true;
    }
}

void InitFullPickerWorking(const std::string& currentValue, bool isDateOnly, ParsedJiraDateTime& working, int& viewYear,
                           int& viewMonth, bool& forceTextMode) {
    InitDatePickerWorking(currentValue, isDateOnly, working, viewYear, viewMonth, forceTextMode);
    if (isDateOnly || forceTextMode) {
        return;
    }
    if (!ConvertToUtcWall(working)) {
        working = TodayUtcParsed(true);
    }
    viewYear = working.Year;
    viewMonth = working.Month;
}

DateTimeCommitPlan PlanDateTimeCommit(bool applyPressed, bool clearPressed, bool isDateOnly,
                                      ParsedJiraDateTime& working, const std::string& currentValue) {
    DateTimeCommitPlan plan;
    if (!applyPressed && !clearPressed) {
        return plan;
    }
    std::string canon;
    if (applyPressed) {
        ClampDayToMonth(working, working.Year, working.Month);
        canon = FormatJiraDateOrDateTimeForApi(isDateOnly, working);
    }
    const bool curBlank =
        std::all_of(currentValue.begin(), currentValue.end(), [](unsigned char ch) { return std::isspace(ch) != 0; });
    // Compare canon against the canonical form of currentValue, not its raw wire string:
    // FormatJiraDateOrDateTimeForApi forces ".000" milliseconds and always emits seconds, so a
    // re-Apply of an unchanged value whose Jira wire form differs only in ms/seconds/zone
    // spelling (e.g. "...T10:00:00.123+0000") would otherwise read as changed and fire a stray
    // no-op PUT. Both sides go through the same formatter, so equality means semantic identity.
    // Unparseable currentValue falls back to the raw string (conservative — treats as changed).
    std::string canonCurrent = currentValue;
    ParsedJiraDateTime curParsed;
    if (TryParseJiraDateTime(currentValue, curParsed)) {
        canonCurrent = FormatJiraDateOrDateTimeForApi(isDateOnly, curParsed);
    }
    const bool valueChanged = clearPressed ? !curBlank : (canon != canonCurrent);
    if (TicketFieldEditorCommitPolicyPure::ShouldCommitTouchPopupEdit(/*savePressed=*/true, valueChanged)) {
        plan.Queue = true;
        if (!clearPressed) {
            plan.Values.push_back(canon);
        }
    }
    return plan;
}

bool ParseFriendlyTime(const std::string& s, int& outH, int& outM) {
    int h = 0, m = 0;
    char ampm[8] = "";
    if (std::sscanf(s.c_str(), "%d:%d %7s", &h, &m, ampm) == 3) {
        std::string ampmStr = ampm;
        std::transform(ampmStr.begin(), ampmStr.end(), ampmStr.begin(),
                       [](unsigned char c) { return std::toupper(c); });
        if (ampmStr == "PM" && h < 12)
            h += 12;
        if (ampmStr == "AM" && h == 12)
            h = 0;
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
            outH = h;
            outM = m;
            return true;
        }
    } else if (std::sscanf(s.c_str(), "%d:%d", &h, &m) == 2) {
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
            outH = h;
            outM = m;
            return true;
        }
    }
    return false;
}

std::string ApplyCompactDatePick(ParsedJiraDateTime picked, const ParsedJiraDateTime& existing, bool isDateOnly) {
    ClampDayToMonth(picked, picked.Year, picked.Month);
    picked.Hour = existing.Hour;
    picked.Minute = existing.Minute;
    picked.Second = existing.Second;
    picked.HasWallTime = existing.HasWallTime;
    return FormatJiraDateOrDateTimeForApi(isDateOnly, picked);
}

ParsedJiraDateTime WithWallTime(ParsedJiraDateTime parsed, int hour, int minute) {
    parsed.Hour = hour;
    parsed.Minute = minute;
    parsed.Second = 0;
    parsed.HasWallTime = true;
    return parsed;
}

std::string TimeSlotLabel(int hour, int minute) {
    int displayH = hour;
    const char* ampm = "AM";
    if (displayH >= 12) {
        ampm = "PM";
        if (displayH > 12) {
            displayH -= 12;
        }
    }
    if (displayH == 0) {
        displayH = 12;
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d:%02d %s", displayH, minute, ampm);
    return buf;
}

void NormalizeFooterTime(ParsedJiraDateTime& working, bool isDateOnly, int hour, int minute, int second) {
    if (isDateOnly) {
        working.HasWallTime = false;
        working.Hour = 0;
        working.Minute = 0;
        working.Second = 0;
        return;
    }
    working.HasWallTime = true;
    working.Hour = (std::max)(0, (std::min)(23, hour));
    working.Minute = (std::max)(0, (std::min)(59, minute));
    working.Second = (std::max)(0, (std::min)(59, second));
}

} // namespace TrackerDateTimePure
