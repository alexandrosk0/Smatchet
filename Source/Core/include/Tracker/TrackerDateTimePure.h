#ifndef SMATCHET_TRACKER_DATETIME_PURE_H
#define SMATCHET_TRACKER_DATETIME_PURE_H

#include "CompactDateFormat.h"

#include <ctime>
#include <string>
#include <vector>

/**
 * Pure-logic date helpers lifted from TrackerDateTimeFieldEditor.cpp's anonymous namespace so
 * they can be unit-tested without dragging in ImGui (the production TU also hosts the calendar
 * widget which pulls `<imgui.h>`). No GUI, no I/O, no SQLite, no cpr. Implementations are
 * byte-identical to the originals (arithmetic + control flow preserved); the only change is
 * namespace + linkage.
 *
 * Owner: `tracker-backend` / `grid-engine` subsystem split. Test surface:
 * tests/Core/TrackerDateTimePure.test.cpp.
 */
namespace TrackerDateTimePure {

/** Cross-platform `timegm` wrapper. Uses `_mkgmtime` on Windows, `timegm` on POSIX. */
std::time_t TimeGmPortable(std::tm* tmUtc);

/** Proleptic Gregorian leap-year predicate. */
bool IsLeapYear(int y);

/**
 * Days in `month` of `year`. `month` is 1-12; out-of-range months return 31 (legacy widget
 * fallback — kept byte-identical so the calendar grid never under-allocates rows).
 */
int DaysInMonth(int year, int month);

/** Decrement `month` (1-12); rolls back to December of `year - 1` when month drops below 1. */
void DecMonth(int& year, int& month);

/** Increment `month` (1-12); rolls forward to January of `year + 1` when month rises above 12. */
void IncMonth(int& year, int& month);

/**
 * Weekday-of-1st-of-month in UTC, 0 = Sunday .. 6 = Saturday. Returns 0 (Sunday fallback) on
 * `mktime`/`gmtime` failure — same legacy fallback the calendar widget relies on.
 */
int FirstOfMonthWeekday0Sun(int year, int month);

/**
 * Current UTC wall-time wrapped in a ParsedJiraDateTime. `includeTime = false` zeros the
 * H/M/S fields and clears `HasWallTime`. `HasTimeZoneSuffix` is always false (caller decides
 * how to format).
 */
ParsedJiraDateTime TodayUtcParsed(bool includeTime);

/**
 * What an empty picker opens on. A date-only field gets today on the user's own calendar: near midnight, far from UTC,
 * the UTC day is the user's yesterday or tomorrow. A date-time field is edited as UTC, so it gets the UTC time now.
 */
ParsedJiraDateTime EmptyPickerSeed(bool isDateOnly);

/** Days since 1970-01-01 of a proleptic Gregorian date (H. Hinnant's days_from_civil); any year, no platform time
 * functions. */
long long DaysFromCivil(int y, int m, int d);

/** The inverse of DaysFromCivil: the calendar date `z` days after 1970-01-01. */
void CivilFromDays(long long z, int& year, int& month, int& day);

/**
 * Rewrites a date-time that carries a non-zero zone offset (`10:20:30+0200`) as the same instant in UTC
 * (`08:20:30Z`), the zone the date picker labels its time in. A value with no time of day, no zone suffix
 * or a zero offset is left alone. Plain calendar arithmetic, so any year converts (dates before 1970 too).
 * Returns false (value untouched) for a month or day that does not exist.
 */
bool ConvertToUtcWall(ParsedJiraDateTime& p);

/**
 * Today's date on the user's own calendar (local time, not UTC), for "today" / "tomorrow" / "fri" typed
 * into a date field: late in the evening west of Greenwich the UTC date is already tomorrow. Returns
 * false (outputs untouched) when the clock cannot be converted.
 */
bool TodayLocalYmd(int& outYear, int& outMonth, int& outDay);

/**
 * Clamp `w.Day` to `[1, DaysInMonth(year, month)]` in-place. Used by the calendar widget when
 * the user navigates months and the current day would fall off the new month's last row.
 */
void ClampDayToMonth(ParsedJiraDateTime& w, int year, int month);

/**
 * Move the calendar date `y`-`m`-`d` by `deltaDays` (negative goes back), rolling across month and year
 * ends. An out-of-range input day is clamped into its month first, and the delta to +/-36600 days (a
 * century). Used by the calendar's quick picks.
 */
void AddDaysToDate(int& y, int& m, int& d, int deltaDays);

/**
 * Move `y`-`m` by `deltaMonths` and clamp `d` to the new month's length (Jan 31 + 1 month = Feb 28/29).
 * Used by the calendar's PageUp / PageDown (one month) and Shift+PageUp / PageDown (twelve).
 */
void AddMonthsClampDay(int& y, int& m, int& d, int deltaMonths);

/**
 * Today's date on the local clock, which is the day the user means by "Today" (the empty-field seed stays
 * UTC, see TodayUtcParsed). Returns false, leaving the outputs untouched, when the clock cannot be read.
 */
bool TodayLocalDate(int& y, int& m, int& d);

/** Format `M/D/YYYY` (no zero-padding on month / day). Used by the friendly-input row. */
std::string FormatFriendlyDate(const ParsedJiraDateTime& p);

/**
 * Parse `M/D/YYYY`. Accepts 1-12 / 1-31 / 1900-3000; rejects anything else. Returns false
 * without touching outputs on parse miss. Year overflow / negative inputs are rejected
 * because `sscanf` accepts them but the explicit range gate rejects them.
 */
bool ParseFriendlyDate(const std::string& s, int& outY, int& outM, int& outD);

/**
 * Format `HH:MM AM/PM` from a ParsedJiraDateTime (hours / minutes only — seconds dropped).
 * Hour 0 -> 12 AM; hour 12 -> 12 PM; 13-23 -> 1-11 PM.
 */
std::string FormatFriendlyTime(const ParsedJiraDateTime& p);

/**
 * Parse `HH:MM AM/PM` or `HH:MM` (24-hour). AM/PM token case-insensitive. Rejects
 * out-of-range hour / minute. Returns false without touching outputs on parse miss.
 */
bool ParseFriendlyTime(const std::string& s, int& outH, int& outM);

/**
 * Seed the date-picker working state when an edit session starts (lifted byte-identical from
 * TrackerDateTimeFieldEditor.cpp's InitDatePickerWorking — gap map Tier 1 #4). Three modes:
 * parseable `currentValue` → working = parsed (day clamped to the view month); empty →
 * working = today (the user's local day when `isDateOnly`, else UTC with the wall time);
 * non-empty unparseable → only `forceTextMode` flips true (working / view outputs untouched,
 * matching the widget's raw-ISO fallback branch).
 */
void InitDatePickerWorking(const std::string& currentValue, bool isDateOnly, ParsedJiraDateTime& working, int& viewYear,
                           int& viewMonth, bool& forceTextMode);

/**
 * Seeds the full date-time picker, whose time is labelled UTC: InitDatePickerWorking, then a zoned seed is
 * rewritten as the same instant in UTC (ConvertToUtcWall). A date-time seed that parses but names a date that
 * does not exist (`2026-13-01T10:20:30+0200`) cannot be converted, and keeping it would write its retained
 * zone offset to every row, so it is dropped and the picker starts on today (UTC) like an empty seed. (A day
 * that does not exist in a real month, `2026-02-30`, is clamped by InitDatePickerWorking first and converts.)
 * `isDateOnly` seeds and the raw-ISO fallback (`forceTextMode`) are left as InitDatePickerWorking made them.
 */
void InitFullPickerWorking(const std::string& currentValue, bool isDateOnly, ParsedJiraDateTime& working, int& viewYear,
                           int& viewMonth, bool& forceTextMode);

/** Decision output of PlanDateTimeCommit: whether to queue, and the values to queue. */
struct DateTimeCommitPlan {
    bool Queue = false;
    std::vector<std::string> Values; // empty vector = clear the field
};

/**
 * The Apply/Clear commit gate of the date-picker popup (lifted byte-identical from
 * TrackerDateTimeFieldEditor.cpp — gap map Tier 1 #4). Gates the PUT on a REAL change so a
 * re-Apply of an unchanged value or a Clear of an already-empty cell never fires a stray
 * no-op PUT: Apply clamps `working`'s day (in-place, matching the widget), formats it via
 * FormatJiraDateOrDateTimeForApi, and compares against the CANONICAL form of `currentValue`
 * (both sides through the same formatter, so ms/seconds/zone-spelling differences in the wire
 * value never read as a change; unparseable `currentValue` conservatively compares raw).
 * Clear queues an empty value-list iff the current value is not already blank.
 */
DateTimeCommitPlan PlanDateTimeCommit(bool applyPressed, bool clearPressed, bool isDateOnly,
                                      ParsedJiraDateTime& working, const std::string& currentValue);

/**
 * Compact date dropdown's Apply (lifted byte-identical from DrawGenericCalendarDropdown): clamp the picked
 * day into its month, keep the time-of-day of `existing` (the field's current value, not the picker's
 * working copy), and format for the API. Always yields a value, even when the day is unchanged.
 */
std::string ApplyCompactDatePick(ParsedJiraDateTime picked, const ParsedJiraDateTime& existing, bool isDateOnly);

/**
 * `parsed` with its time set to `hour`:`minute`:00 and `HasWallTime` true — what the compact picker's time
 * field, "reset" button and 30-minute slots all do before formatting.
 */
ParsedJiraDateTime WithWallTime(ParsedJiraDateTime parsed, int hour, int minute);

/** 30-minute dropdown slot label "H:MM AM/PM" (hour not zero-padded; 0 -> 12 AM, 12 -> 12 PM). */
std::string TimeSlotLabel(int hour, int minute);

/**
 * The full picker's footer time rule: date-only fields zero the time and drop `HasWallTime`; date-time
 * fields take `hour`/`minute`/`second` clamped to 0-23 / 0-59 / 0-59 and set `HasWallTime`.
 */
void NormalizeFooterTime(ParsedJiraDateTime& working, bool isDateOnly, int hour, int minute, int second);

/** True when typed date text is non-empty and does not read — the full picker's Apply stays off then. */
inline bool TypedDateBlocksApply(bool parsedOk, bool parsedEmpty) { return !parsedOk && !parsedEmpty; }

} // namespace TrackerDateTimePure

#endif
