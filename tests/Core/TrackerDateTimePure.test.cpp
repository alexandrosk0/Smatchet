#include <doctest/doctest.h>

#include "TrackerDateTimePure.h"

#include <cstdlib>
#include <ctime>
#include <string>

using TrackerDateTimePure::ClampDayToMonth;
using TrackerDateTimePure::DaysInMonth;
using TrackerDateTimePure::DecMonth;
using TrackerDateTimePure::FirstOfMonthWeekday0Sun;
using TrackerDateTimePure::FormatFriendlyDate;
using TrackerDateTimePure::FormatFriendlyTime;
using TrackerDateTimePure::IncMonth;
using TrackerDateTimePure::IsLeapYear;
using TrackerDateTimePure::ParseFriendlyDate;
using TrackerDateTimePure::ParseFriendlyTime;
using TrackerDateTimePure::TodayUtcParsed;

TEST_CASE("IsLeapYear + DaysInMonth — Gregorian rules + out-of-range fallback") {
    SUBCASE("leap-year predicate") {
        CHECK(IsLeapYear(2000));       // /400
        CHECK(IsLeapYear(2024));       // /4 and not /100
        CHECK_FALSE(IsLeapYear(1900)); // /100 but not /400
        CHECK_FALSE(IsLeapYear(2023));
        CHECK_FALSE(IsLeapYear(2100));
    }
    SUBCASE("DaysInMonth — February honours leap year") {
        CHECK(DaysInMonth(2024, 2) == 29);
        CHECK(DaysInMonth(2023, 2) == 28);
        CHECK(DaysInMonth(2000, 2) == 29);
        CHECK(DaysInMonth(1900, 2) == 28);
    }
    SUBCASE("DaysInMonth — 30/31 day months") {
        CHECK(DaysInMonth(2024, 1) == 31);
        CHECK(DaysInMonth(2024, 4) == 30);
        CHECK(DaysInMonth(2024, 12) == 31);
    }
    SUBCASE("DaysInMonth — out-of-range month returns 31 (legacy widget fallback)") {
        CHECK(DaysInMonth(2024, 0) == 31);
        CHECK(DaysInMonth(2024, 13) == 31);
        CHECK(DaysInMonth(2024, -1) == 31);
    }
}

TEST_CASE("DecMonth + IncMonth — wrap across year boundary") {
    int y = 2026;
    int m = 5;
    SUBCASE("DecMonth within year") {
        DecMonth(y, m);
        CHECK(y == 2026);
        CHECK(m == 4);
    }
    SUBCASE("DecMonth wraps January -> December of prior year") {
        m = 1;
        DecMonth(y, m);
        CHECK(y == 2025);
        CHECK(m == 12);
    }
    SUBCASE("IncMonth within year") {
        IncMonth(y, m);
        CHECK(y == 2026);
        CHECK(m == 6);
    }
    SUBCASE("IncMonth wraps December -> January of next year") {
        m = 12;
        IncMonth(y, m);
        CHECK(y == 2027);
        CHECK(m == 1);
    }
}

TEST_CASE("FirstOfMonthWeekday0Sun — known anchors + crash-safety on bad inputs") {
    // 2024-01-01 was a Monday (UTC). Verified against `cal` / std::mktime.
    CHECK(FirstOfMonthWeekday0Sun(2024, 1) == 1);
    // 2026-05-01 was a Friday (UTC).
    CHECK(FirstOfMonthWeekday0Sun(2026, 5) == 5);
    // 2000-01-01 was a Saturday (UTC).
    CHECK(FirstOfMonthWeekday0Sun(2000, 1) == 6);
    // Pillar 3: malformed inputs must not crash; widget treats sentinel 0 as Sunday fallback.
    const int badYear = FirstOfMonthWeekday0Sun(-9999, 1);
    CHECK(badYear >= 0);
    CHECK(badYear <= 6);
    const int badMonth = FirstOfMonthWeekday0Sun(2024, 13);
    CHECK(badMonth >= 0);
    CHECK(badMonth <= 6);
}

TEST_CASE("TodayUtcParsed — shape contract (no wall-clock pinning)") {
    SUBCASE("date-only request") {
        const ParsedJiraDateTime p = TodayUtcParsed(false);
        CHECK(p.Year >= 1970);
        CHECK(p.Month >= 1);
        CHECK(p.Month <= 12);
        CHECK(p.Day >= 1);
        CHECK(p.Day <= 31);
        CHECK_FALSE(p.HasWallTime);
        CHECK(p.Hour == 0);
        CHECK(p.Minute == 0);
        CHECK(p.Second == 0);
        CHECK_FALSE(p.HasTimeZoneSuffix);
        CHECK(p.OffsetSec == 0);
    }
    SUBCASE("datetime request — wall time populated") {
        const ParsedJiraDateTime p = TodayUtcParsed(true);
        CHECK(p.HasWallTime);
        CHECK(p.Hour >= 0);
        CHECK(p.Hour <= 23);
        CHECK(p.Minute >= 0);
        CHECK(p.Minute <= 59);
        CHECK(p.Second >= 0);
        CHECK(p.Second <= 60); // tolerate leap-second tick
    }
}

TEST_CASE("ClampDayToMonth — boundary clamp + Feb leap-year") {
    ParsedJiraDateTime p{};
    SUBCASE("Day past end of month clamps to last day") {
        p.Day = 31;
        ClampDayToMonth(p, 2024, 4); // April: 30 days
        CHECK(p.Day == 30);
    }
    SUBCASE("Day below 1 clamps to 1") {
        p.Day = 0;
        ClampDayToMonth(p, 2024, 1);
        CHECK(p.Day == 1);
        p.Day = -5;
        ClampDayToMonth(p, 2024, 1);
        CHECK(p.Day == 1);
    }
    SUBCASE("Feb 29 valid in leap year, clamped to 28 otherwise") {
        p.Day = 29;
        ClampDayToMonth(p, 2024, 2); // leap
        CHECK(p.Day == 29);
        p.Day = 29;
        ClampDayToMonth(p, 2023, 2); // non-leap
        CHECK(p.Day == 28);
    }
    SUBCASE("In-range day untouched") {
        p.Day = 15;
        ClampDayToMonth(p, 2024, 6);
        CHECK(p.Day == 15);
    }
}

TEST_CASE("FormatFriendlyDate / ParseFriendlyDate — round-trip + range gates") {
    SUBCASE("Format M/D/YYYY") {
        ParsedJiraDateTime p{};
        p.Year = 2026;
        p.Month = 5;
        p.Day = 16;
        CHECK(FormatFriendlyDate(p) == "5/16/2026");
    }
    SUBCASE("Format pads year to 4 digits but not M/D") {
        ParsedJiraDateTime p{};
        p.Year = 99;
        p.Month = 1;
        p.Day = 2;
        CHECK(FormatFriendlyDate(p) == "1/2/0099");
    }
    SUBCASE("Parse accepts valid M/D/YYYY") {
        int y = 0, m = 0, d = 0;
        CHECK(ParseFriendlyDate("12/31/2030", y, m, d));
        CHECK(y == 2030);
        CHECK(m == 12);
        CHECK(d == 31);
    }
    SUBCASE("Parse rejects month > 12") {
        int y = 9999, m = 9999, d = 9999;
        CHECK_FALSE(ParseFriendlyDate("13/1/2026", y, m, d));
        // Pillar 3: rejection must leave outputs untouched (no garbage on failure).
        CHECK(y == 9999);
        CHECK(m == 9999);
        CHECK(d == 9999);
    }
    SUBCASE("Parse rejects day > 31") {
        int y = 0, m = 0, d = 0;
        CHECK_FALSE(ParseFriendlyDate("5/32/2026", y, m, d));
    }
    SUBCASE("DR32: Parse rejects days beyond the month's real length") {
        int y = 9999, m = 9999, d = 9999;
        CHECK_FALSE(ParseFriendlyDate("2/31/2026", y, m, d)); // Feb never has 31
        CHECK_FALSE(ParseFriendlyDate("2/29/2026", y, m, d)); // 2026 is not a leap year
        CHECK_FALSE(ParseFriendlyDate("4/31/2026", y, m, d)); // Apr has 30
        CHECK_FALSE(ParseFriendlyDate("6/31/2026", y, m, d)); // Jun has 30
        // rejection leaves outputs untouched
        CHECK(y == 9999);
        CHECK(m == 9999);
        CHECK(d == 9999);
    }
    SUBCASE("DR32: Parse accepts the real last day, incl. leap-year Feb 29") {
        int y = 0, m = 0, d = 0;
        CHECK(ParseFriendlyDate("2/28/2026", y, m, d));
        CHECK(ParseFriendlyDate("2/29/2024", y, m, d)); // 2024 is a leap year
        CHECK(ParseFriendlyDate("4/30/2026", y, m, d));
        CHECK(ParseFriendlyDate("12/31/2026", y, m, d));
    }
    SUBCASE("Parse rejects year < 1900 and > 3000") {
        int y = 0, m = 0, d = 0;
        CHECK_FALSE(ParseFriendlyDate("5/16/1899", y, m, d));
        CHECK_FALSE(ParseFriendlyDate("5/16/3001", y, m, d));
    }
    SUBCASE("Parse rejects malformed / empty") {
        int y = 0, m = 0, d = 0;
        CHECK_FALSE(ParseFriendlyDate("", y, m, d));
        CHECK_FALSE(ParseFriendlyDate("not a date", y, m, d));
        CHECK_FALSE(ParseFriendlyDate("5/16", y, m, d));
    }
    SUBCASE("Round-trip preserves Y/M/D for valid input") {
        ParsedJiraDateTime p{};
        p.Year = 2026;
        p.Month = 7;
        p.Day = 4;
        const std::string s = FormatFriendlyDate(p);
        int y = 0, m = 0, d = 0;
        REQUIRE(ParseFriendlyDate(s, y, m, d));
        CHECK(y == p.Year);
        CHECK(m == p.Month);
        CHECK(d == p.Day);
    }
}

TEST_CASE("FormatFriendlyTime / ParseFriendlyTime — 12-hour wrap + AM/PM + malformed") {
    SUBCASE("Format midnight as 12:MM AM") {
        ParsedJiraDateTime p{};
        p.Hour = 0;
        p.Minute = 5;
        CHECK(FormatFriendlyTime(p) == "12:05 AM");
    }
    SUBCASE("Format noon as 12:MM PM") {
        ParsedJiraDateTime p{};
        p.Hour = 12;
        p.Minute = 0;
        CHECK(FormatFriendlyTime(p) == "12:00 PM");
    }
    SUBCASE("Format PM hour subtracts 12") {
        ParsedJiraDateTime p{};
        p.Hour = 15;
        p.Minute = 30;
        CHECK(FormatFriendlyTime(p) == "03:30 PM");
    }
    SUBCASE("Parse 12-hour with AM/PM token") {
        int h = 0, m = 0;
        REQUIRE(ParseFriendlyTime("3:45 PM", h, m));
        CHECK(h == 15);
        CHECK(m == 45);
        REQUIRE(ParseFriendlyTime("12:00 AM", h, m));
        CHECK(h == 0);
        CHECK(m == 0);
        REQUIRE(ParseFriendlyTime("12:00 PM", h, m));
        CHECK(h == 12);
        CHECK(m == 0);
    }
    SUBCASE("Parse 24-hour fallback (no AM/PM)") {
        int h = 0, m = 0;
        REQUIRE(ParseFriendlyTime("23:59", h, m));
        CHECK(h == 23);
        CHECK(m == 59);
    }
    SUBCASE("Parse AM/PM token is case-insensitive") {
        int h = 0, m = 0;
        REQUIRE(ParseFriendlyTime("3:00 pm", h, m));
        CHECK(h == 15);
        REQUIRE(ParseFriendlyTime("3:00 Am", h, m));
        CHECK(h == 3);
    }
    SUBCASE("Parse rejects out-of-range") {
        int h = 0, m = 0;
        CHECK_FALSE(ParseFriendlyTime("24:00", h, m));
        CHECK_FALSE(ParseFriendlyTime("12:60 PM", h, m));
    }
    SUBCASE("Parse rejects malformed / empty — outputs untouched") {
        int h = 9999, m = 9999;
        CHECK_FALSE(ParseFriendlyTime("", h, m));
        CHECK_FALSE(ParseFriendlyTime("not a time", h, m));
        CHECK_FALSE(ParseFriendlyTime("12", h, m));
        CHECK(h == 9999);
        CHECK(m == 9999);
    }
}

// --- Gap map Tier 1 #4 — picker seed + Apply/Clear commit gate lifted from
// TrackerDateTimeFieldEditor.cpp (the untested editor TU). These pin the no-op-PUT rule:
// a re-Apply of an unchanged value (even when the wire form differs only in ms/seconds/zone
// spelling) and a Clear of an already-blank cell must never queue an edit.

TEST_CASE("InitDatePickerWorking — parseable / empty / unparseable seed modes") {
    using TrackerDateTimePure::InitDatePickerWorking;

    SUBCASE("parseable current value seeds working + view from the parse") {
        ParsedJiraDateTime working{};
        int viewYear = 0, viewMonth = 0;
        bool forceTextMode = true;
        InitDatePickerWorking("2026-03-05T10:20:30.000Z", /*isDateOnly=*/false, working, viewYear, viewMonth,
                              forceTextMode);
        CHECK_FALSE(forceTextMode);
        CHECK(working.Year == 2026);
        CHECK(working.Month == 3);
        CHECK(working.Day == 5);
        CHECK(viewYear == 2026);
        CHECK(viewMonth == 3);
    }
    SUBCASE("empty current value seeds today (local day for a date-only field); wall time iff not date-only") {
        ParsedJiraDateTime working{};
        int viewYear = 0, viewMonth = 0;
        bool forceTextMode = true;
        InitDatePickerWorking("", /*isDateOnly=*/true, working, viewYear, viewMonth, forceTextMode);
        CHECK_FALSE(forceTextMode);
        CHECK(working.Year >= 2026); // "today" — sanity floor, not an exact clock assertion
        CHECK_FALSE(working.HasWallTime);
        CHECK(viewYear == working.Year);
        CHECK(viewMonth == working.Month);

        ParsedJiraDateTime workingDt{};
        bool forceTextModeDt = true;
        InitDatePickerWorking("", /*isDateOnly=*/false, workingDt, viewYear, viewMonth, forceTextModeDt);
        CHECK(workingDt.HasWallTime);
    }
    SUBCASE("non-empty unparseable value flips text mode and touches nothing else") {
        ParsedJiraDateTime working{};
        working.Year = 1234; // sentinels prove the outputs stay untouched
        int viewYear = -7, viewMonth = -8;
        bool forceTextMode = false;
        InitDatePickerWorking("not a date", /*isDateOnly=*/false, working, viewYear, viewMonth, forceTextMode);
        CHECK(forceTextMode);
        CHECK(working.Year == 1234);
        CHECK(viewYear == -7);
        CHECK(viewMonth == -8);
    }
}

TEST_CASE("PlanDateTimeCommit — Apply/Clear gate PUTs on real change only") {
    using TrackerDateTimePure::DateTimeCommitPlan;
    using TrackerDateTimePure::PlanDateTimeCommit;

    SUBCASE("neither pressed never queues") {
        ParsedJiraDateTime working{};
        const DateTimeCommitPlan plan = PlanDateTimeCommit(false, false, true, working, "2026-01-01");
        CHECK_FALSE(plan.Queue);
    }
    SUBCASE("Apply with a real change queues the canonical value") {
        ParsedJiraDateTime working{};
        REQUIRE(TryParseJiraDateTime("2026-03-05", working));
        const DateTimeCommitPlan plan = PlanDateTimeCommit(true, false, /*isDateOnly=*/true, working, "2026-03-04");
        REQUIRE(plan.Queue);
        REQUIRE(plan.Values.size() == 1);
        CHECK(plan.Values[0] == "2026-03-05");
    }
    SUBCASE("re-Apply of an unchanged value is a no-op even when the wire form differs") {
        // The stored wire value carries non-zero milliseconds + the +0000 offset spelling; the
        // picker's working copy is the parse of that same instant. Raw-string comparison would
        // read "changed" (".123" vs ".000"); the canonical-form comparison must not.
        const std::string wire = "2026-03-05T10:00:00.123+0000";
        ParsedJiraDateTime working{};
        REQUIRE(TryParseJiraDateTime(wire, working));
        const DateTimeCommitPlan plan = PlanDateTimeCommit(true, false, /*isDateOnly=*/false, working, wire);
        CHECK_FALSE(plan.Queue);
    }
    SUBCASE("Apply clamps an out-of-range day before formatting (in-place, like the widget)") {
        ParsedJiraDateTime working{};
        REQUIRE(TryParseJiraDateTime("2026-02-10", working));
        working.Day = 31; // month navigation can leave a day past the target month's end
        const DateTimeCommitPlan plan = PlanDateTimeCommit(true, false, /*isDateOnly=*/true, working, "");
        REQUIRE(plan.Queue);
        CHECK(plan.Values[0] == "2026-02-28"); // 2026 is not a leap year
        CHECK(working.Day == 28);              // clamp mutates the working copy, byte-identical to the original
    }
    SUBCASE("Clear on an already-blank cell never queues; Clear on a populated cell queues empty") {
        ParsedJiraDateTime working{};
        const DateTimeCommitPlan blankPlan = PlanDateTimeCommit(false, true, true, working, "   ");
        CHECK_FALSE(blankPlan.Queue);
        const DateTimeCommitPlan popPlan = PlanDateTimeCommit(false, true, true, working, "2026-03-04");
        REQUIRE(popPlan.Queue);
        CHECK(popPlan.Values.empty());
    }
    SUBCASE("unparseable current value is conservatively treated as changed") {
        ParsedJiraDateTime working{};
        REQUIRE(TryParseJiraDateTime("2026-03-05", working));
        const DateTimeCommitPlan plan =
            PlanDateTimeCommit(true, false, /*isDateOnly=*/true, working, "not a date at all");
        CHECK(plan.Queue);
    }
}

// --- Calendar keyboard steps (docs/plans/input-ux-w2-gesture-keys.md) -------------------------------------

TEST_CASE("AddDaysToDate — rolls across month ends, year ends and leap days") {
    int y = 2026, m = 1, d = 31;
    TrackerDateTimePure::AddDaysToDate(y, m, d, 1);
    CHECK(((y == 2026) && (m == 2) && (d == 1)));

    y = 2026;
    m = 12;
    d = 31;
    TrackerDateTimePure::AddDaysToDate(y, m, d, 1);
    CHECK(((y == 2027) && (m == 1) && (d == 1)));

    y = 2024;
    m = 2;
    d = 28; // leap year
    TrackerDateTimePure::AddDaysToDate(y, m, d, 1);
    CHECK(((y == 2024) && (m == 2) && (d == 29)));
    TrackerDateTimePure::AddDaysToDate(y, m, d, 1);
    CHECK(((y == 2024) && (m == 3) && (d == 1)));

    y = 2026;
    m = 3;
    d = 1;
    TrackerDateTimePure::AddDaysToDate(y, m, d, -1);
    CHECK(((y == 2026) && (m == 2) && (d == 28)));

    y = 2026;
    m = 1;
    d = 1;
    TrackerDateTimePure::AddDaysToDate(y, m, d, -1);
    CHECK(((y == 2025) && (m == 12) && (d == 31)));

    y = 2026;
    m = 11;
    d = 16; // In a week
    TrackerDateTimePure::AddDaysToDate(y, m, d, 7);
    CHECK(((y == 2026) && (m == 11) && (d == 23)));
    y = 2026;
    m = 11;
    d = 28;
    TrackerDateTimePure::AddDaysToDate(y, m, d, 7);
    CHECK(((y == 2026) && (m == 12) && (d == 5)));

    y = 2026;
    m = 5;
    d = 9;
    TrackerDateTimePure::AddDaysToDate(y, m, d, 0);
    CHECK(((y == 2026) && (m == 5) && (d == 9)));
}

TEST_CASE("AddDaysToDate — bad input is clamped, a huge delta is bounded") {
    int y = 2026, m = 2, d = 40; // day past the month end
    TrackerDateTimePure::AddDaysToDate(y, m, d, 0);
    CHECK(((y == 2026) && (m == 2) && (d == 28)));

    y = 2026;
    m = 13;
    d = 0; // month out of range
    TrackerDateTimePure::AddDaysToDate(y, m, d, 0);
    CHECK(((m >= 1) && (m <= 12) && (d >= 1)));

    y = 2026;
    m = 1;
    d = 1;
    TrackerDateTimePure::AddDaysToDate(y, m, d, 2000000000); // bounded to a century, not a 2-billion-step loop
    CHECK(y <= 2126);
    CHECK(((m >= 1) && (m <= 12) && (d >= 1) && (d <= DaysInMonth(y, m))));
}

TEST_CASE("AddMonthsClampDay — month steps clamp the day, year steps keep it") {
    int y = 2026, m = 1, d = 31;
    TrackerDateTimePure::AddMonthsClampDay(y, m, d, 1);
    CHECK(((y == 2026) && (m == 2) && (d == 28)));

    y = 2024;
    m = 1;
    d = 31;
    TrackerDateTimePure::AddMonthsClampDay(y, m, d, 1);
    CHECK(((y == 2024) && (m == 2) && (d == 29)));

    y = 2026;
    m = 12;
    d = 15;
    TrackerDateTimePure::AddMonthsClampDay(y, m, d, 1);
    CHECK(((y == 2027) && (m == 1) && (d == 15)));

    y = 2026;
    m = 1;
    d = 15;
    TrackerDateTimePure::AddMonthsClampDay(y, m, d, -1);
    CHECK(((y == 2025) && (m == 12) && (d == 15)));

    y = 2026;
    m = 3;
    d = 31;
    TrackerDateTimePure::AddMonthsClampDay(y, m, d, -12);
    CHECK(((y == 2025) && (m == 3) && (d == 31)));

    y = 2024;
    m = 2;
    d = 29; // a leap day one year on
    TrackerDateTimePure::AddMonthsClampDay(y, m, d, 12);
    CHECK(((y == 2025) && (m == 2) && (d == 28)));

    y = 2026;
    m = 6;
    d = 10;
    TrackerDateTimePure::AddMonthsClampDay(y, m, d, -30); // more than two years back
    CHECK(((y == 2023) && (m == 12) && (d == 10)));
}

TEST_CASE("TodayLocalDate — a plausible calendar date") {
    int y = 0, m = 0, d = 0;
    REQUIRE(TrackerDateTimePure::TodayLocalDate(y, m, d));
    CHECK(y >= 2024);
    CHECK(((m >= 1) && (m <= 12)));
    CHECK(((d >= 1) && (d <= DaysInMonth(y, m))));
}

namespace {
ParsedJiraDateTime MakeDt(int y, int mo, int d, int h = 0, int mi = 0, int s = 0, bool wall = false) {
    ParsedJiraDateTime p;
    p.Year = y;
    p.Month = mo;
    p.Day = d;
    p.Hour = h;
    p.Minute = mi;
    p.Second = s;
    p.HasWallTime = wall;
    return p;
}
} // namespace

TEST_CASE("ApplyCompactDatePick — clamps the day, keeps the existing time, always formats") {
    SUBCASE("day 31 picked in a 30-day month clamps to 30") {
        const ParsedJiraDateTime picked = MakeDt(2026, 4, 31);
        const ParsedJiraDateTime existing = MakeDt(2026, 3, 5, 10, 30, 0, true);
        CHECK(TrackerDateTimePure::ApplyCompactDatePick(picked, existing, true) == "2026-04-30");
    }
    SUBCASE("date-time keeps the time of the existing value, not the picker's working copy") {
        const ParsedJiraDateTime picked = MakeDt(2026, 5, 7, 1, 2, 3, true);
        const ParsedJiraDateTime existing = MakeDt(2026, 5, 1, 10, 30, 0, true);
        const std::string out = TrackerDateTimePure::ApplyCompactDatePick(picked, existing, false);
        CHECK(out.rfind("2026-05-07T10:30:00", 0) == 0);
    }
    SUBCASE("picking the day that is already set still yields a value (annotate re-scan relies on it)") {
        const ParsedJiraDateTime same = MakeDt(2026, 5, 1, 10, 30, 0, true);
        CHECK_FALSE(TrackerDateTimePure::ApplyCompactDatePick(same, same, false).empty());
    }
    SUBCASE("date-only output carries no time") {
        const std::string out =
            TrackerDateTimePure::ApplyCompactDatePick(MakeDt(2026, 1, 9), MakeDt(2026, 1, 1, 8, 0, 0, true), true);
        CHECK(out == "2026-01-09");
    }
    SUBCASE("leap day clamps in a non-leap year") {
        CHECK(TrackerDateTimePure::ApplyCompactDatePick(MakeDt(2026, 2, 31), MakeDt(2026, 2, 1), true) == "2026-02-28");
    }
}

TEST_CASE("WithWallTime — seconds zeroed, HasWallTime set, date untouched") {
    const ParsedJiraDateTime out = TrackerDateTimePure::WithWallTime(MakeDt(2026, 5, 7, 9, 9, 9, false), 15, 45);
    CHECK(out.Hour == 15);
    CHECK(out.Minute == 45);
    CHECK(out.Second == 0);
    CHECK(out.HasWallTime);
    CHECK(((out.Year == 2026) && (out.Month == 5) && (out.Day == 7)));
    const ParsedJiraDateTime reset = TrackerDateTimePure::WithWallTime(MakeDt(2026, 5, 7, 9, 9, 9, true), 0, 0);
    CHECK(((reset.Hour == 0) && (reset.Minute == 0) && (reset.Second == 0) && reset.HasWallTime));
}

TEST_CASE("TimeSlotLabel — 12-hour label, hour not padded, minutes padded") {
    CHECK(TrackerDateTimePure::TimeSlotLabel(0, 0) == "12:00 AM");
    CHECK(TrackerDateTimePure::TimeSlotLabel(0, 30) == "12:30 AM");
    CHECK(TrackerDateTimePure::TimeSlotLabel(1, 0) == "1:00 AM");
    CHECK(TrackerDateTimePure::TimeSlotLabel(11, 30) == "11:30 AM");
    CHECK(TrackerDateTimePure::TimeSlotLabel(12, 0) == "12:00 PM");
    CHECK(TrackerDateTimePure::TimeSlotLabel(12, 30) == "12:30 PM");
    CHECK(TrackerDateTimePure::TimeSlotLabel(13, 0) == "1:00 PM");
    CHECK(TrackerDateTimePure::TimeSlotLabel(23, 30) == "11:30 PM");
}

TEST_CASE("TimeSlotLabel — every slot round-trips through ParseFriendlyTime") {
    for (int h = 0; h < 24; ++h) {
        for (int m : {0, 30}) {
            int ph = -1, pm = -1;
            REQUIRE(ParseFriendlyTime(TrackerDateTimePure::TimeSlotLabel(h, m), ph, pm));
            CHECK(ph == h);
            CHECK(pm == m);
        }
    }
}

TEST_CASE("NormalizeFooterTime — date-only zeroes; date-time clamps") {
    SUBCASE("date-only zeroes the time and drops HasWallTime") {
        ParsedJiraDateTime w = MakeDt(2026, 5, 7, 10, 20, 30, true);
        TrackerDateTimePure::NormalizeFooterTime(w, true, 10, 20, 30);
        CHECK(((w.Hour == 0) && (w.Minute == 0) && (w.Second == 0)));
        CHECK_FALSE(w.HasWallTime);
    }
    SUBCASE("date-time takes the values and sets HasWallTime") {
        ParsedJiraDateTime w = MakeDt(2026, 5, 7);
        TrackerDateTimePure::NormalizeFooterTime(w, false, 9, 8, 7);
        CHECK(((w.Hour == 9) && (w.Minute == 8) && (w.Second == 7)));
        CHECK(w.HasWallTime);
    }
    SUBCASE("out-of-range values clamp to 23:59:59 and 0:0:0") {
        ParsedJiraDateTime w = MakeDt(2026, 5, 7);
        TrackerDateTimePure::NormalizeFooterTime(w, false, 99, 99, 99);
        CHECK(((w.Hour == 23) && (w.Minute == 59) && (w.Second == 59)));
        TrackerDateTimePure::NormalizeFooterTime(w, false, -5, -1, -9);
        CHECK(((w.Hour == 0) && (w.Minute == 0) && (w.Second == 0)));
    }
    SUBCASE("date untouched") {
        ParsedJiraDateTime w = MakeDt(2026, 5, 7);
        TrackerDateTimePure::NormalizeFooterTime(w, false, 1, 2, 3);
        CHECK(((w.Year == 2026) && (w.Month == 5) && (w.Day == 7)));
    }
}

TEST_CASE("TypedDateBlocksApply — only text that is non-empty and does not read blocks Apply") {
    CHECK_FALSE(TrackerDateTimePure::TypedDateBlocksApply(true, false)); // reads
    CHECK_FALSE(TrackerDateTimePure::TypedDateBlocksApply(false, true)); // empty
    CHECK(TrackerDateTimePure::TypedDateBlocksApply(false, false));      // unreadable
}

TEST_CASE("ConvertToUtcWall — a zoned date-time becomes the same instant in UTC") {
    ParsedJiraDateTime p;
    REQUIRE(TryParseJiraDateTime("2026-12-01T10:20:30.000+0200", p));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(p));
    CHECK(((p.Year == 2026) && (p.Month == 12) && (p.Day == 1)));
    CHECK(((p.Hour == 8) && (p.Minute == 20) && (p.Second == 30)));
    CHECK(p.OffsetSec == 0);
    CHECK(FormatJiraDateOrDateTimeForApi(false, p) == "2026-12-01T08:20:30.000Z");

    // The date moves with the time: 00:30 at +0100 is the previous evening in UTC.
    ParsedJiraDateTime q;
    REQUIRE(TryParseJiraDateTime("2027-01-01T00:30:00.000+0100", q));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(q));
    CHECK(((q.Year == 2026) && (q.Month == 12) && (q.Day == 31) && (q.Hour == 23) && (q.Minute == 30)));

    // West of Greenwich the date can move forward.
    ParsedJiraDateTime w;
    REQUIRE(TryParseJiraDateTime("2026-12-31T22:00:00.000-0500", w));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(w));
    CHECK(((w.Year == 2027) && (w.Month == 1) && (w.Day == 1) && (w.Hour == 3)));
}

TEST_CASE("ConvertToUtcWall — a UTC value, a date and an unzoned value stay as they are") {
    ParsedJiraDateTime utc;
    REQUIRE(TryParseJiraDateTime("2026-12-01T10:20:30.000Z", utc));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(utc));
    CHECK(((utc.Hour == 10) && (utc.Minute == 20)));

    ParsedJiraDateTime date;
    REQUIRE(TryParseJiraDateTime("2026-12-01", date));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(date));
    CHECK(((date.Year == 2026) && (date.Month == 12) && (date.Day == 1) && !date.HasWallTime));
}

TEST_CASE("ConvertToUtcWall — dates before 1970, leap days and half-hour offsets convert too") {
    // The wall time of 1969-12-31T23:59:59+0200 is before the epoch: no platform timegm is involved.
    ParsedJiraDateTime pre;
    REQUIRE(TryParseJiraDateTime("1969-12-31T23:59:59.000+0200", pre));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(pre));
    CHECK(FormatJiraDateOrDateTimeForApi(false, pre) == "1969-12-31T21:59:59.000Z");

    ParsedJiraDateTime old;
    REQUIRE(TryParseJiraDateTime("1900-03-01T00:30:00.000+0100", old));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(old));
    CHECK(FormatJiraDateOrDateTimeForApi(false, old) == "1900-02-28T23:30:00.000Z"); // 1900 is not a leap year

    ParsedJiraDateTime leapBack;
    REQUIRE(TryParseJiraDateTime("2028-03-01T00:30:00.000+0100", leapBack));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(leapBack));
    CHECK(FormatJiraDateOrDateTimeForApi(false, leapBack) == "2028-02-29T23:30:00.000Z");

    ParsedJiraDateTime leapForward;
    REQUIRE(TryParseJiraDateTime("2028-02-28T23:00:00.000-0200", leapForward));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(leapForward));
    CHECK(FormatJiraDateOrDateTimeForApi(false, leapForward) == "2028-02-29T01:00:00.000Z");

    ParsedJiraDateTime half;
    REQUIRE(TryParseJiraDateTime("2026-12-01T05:15:00.000+0530", half));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(half));
    CHECK(FormatJiraDateOrDateTimeForApi(false, half) == "2026-11-30T23:45:00.000Z");

    // The epoch itself, and the second before it.
    ParsedJiraDateTime epoch;
    REQUIRE(TryParseJiraDateTime("1970-01-01T01:00:00.000+0100", epoch));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(epoch));
    CHECK(FormatJiraDateOrDateTimeForApi(false, epoch) == "1970-01-01T00:00:00.000Z");
    ParsedJiraDateTime beforeEpoch;
    REQUIRE(TryParseJiraDateTime("1970-01-01T00:59:59.000+0100", beforeEpoch));
    REQUIRE(TrackerDateTimePure::ConvertToUtcWall(beforeEpoch));
    CHECK(FormatJiraDateOrDateTimeForApi(false, beforeEpoch) == "1969-12-31T23:59:59.000Z");
}

TEST_CASE("ConvertToUtcWall — an impossible month or day is refused and left untouched") {
    ParsedJiraDateTime bad;
    bad.Year = 2026;
    bad.Month = 13;
    bad.Day = 5;
    bad.Hour = 10;
    bad.HasWallTime = true;
    bad.HasTimeZoneSuffix = true;
    bad.OffsetSec = 7200;
    CHECK_FALSE(TrackerDateTimePure::ConvertToUtcWall(bad));
    CHECK(((bad.Month == 13) && (bad.Hour == 10) && (bad.OffsetSec == 7200)));

    ParsedJiraDateTime noSuchDay = bad;
    noSuchDay.Month = 2;
    noSuchDay.Day = 30; // February has no 30th
    CHECK_FALSE(TrackerDateTimePure::ConvertToUtcWall(noSuchDay));
    CHECK(((noSuchDay.Day == 30) && (noSuchDay.Hour == 10) && (noSuchDay.OffsetSec == 7200)));

    ParsedJiraDateTime leapDay = bad;
    leapDay.Year = 2028;
    leapDay.Month = 2;
    leapDay.Day = 29; // a real leap day converts
    CHECK(TrackerDateTimePure::ConvertToUtcWall(leapDay));
    CHECK(((leapDay.Day == 29) && (leapDay.Hour == 8) && (leapDay.OffsetSec == 0)));
}

TEST_CASE("InitFullPickerWorking — a zoned seed starts in UTC, a seed that cannot convert starts on today") {
    ParsedJiraDateTime w;
    int vy = 0;
    int vm = 0;
    bool text = true;
    TrackerDateTimePure::InitFullPickerWorking("2026-03-01T01:30:00.000+0200", false, w, vy, vm, text);
    CHECK_FALSE(text);
    CHECK(((w.Year == 2026) && (w.Month == 2) && (w.Day == 28) && (w.Hour == 23) && (w.Minute == 30)));
    CHECK(w.OffsetSec == 0);
    CHECK(((vy == 2026) && (vm == 2))); // the view follows the converted date

    // A month that does not exist cannot be converted; its +0200 must not survive into the written value.
    TrackerDateTimePure::InitFullPickerWorking("2026-13-01T10:20:30+0200", false, w, vy, vm, text);
    CHECK_FALSE(text);
    CHECK(w.OffsetSec == 0);
    CHECK_FALSE(w.HasTimeZoneSuffix);
    CHECK(((w.Month >= 1) && (w.Month <= 12)));
    CHECK(vm == w.Month);
    CHECK(vy == w.Year);
    ParsedJiraDateTime noSuchDay;
    TrackerDateTimePure::InitFullPickerWorking("2026-02-30T10:20:30+0200", false, noSuchDay, vy, vm, text);
    CHECK(noSuchDay.OffsetSec == 0);
    CHECK(((noSuchDay.Day >= 1) && (noSuchDay.Day <= 31)));

    // Date-only seeds and unparseable text are left to InitDatePickerWorking.
    TrackerDateTimePure::InitFullPickerWorking("not a date", false, w, vy, vm, text);
    CHECK(text);
}

#if !defined(_WIN32)
TEST_CASE("EmptyPickerSeed — a date-only field opens on the user's own day, not the UTC one") {
    using TrackerDateTimePure::EmptyPickerSeed;
    struct ZoneScope {
        std::string Old;
        bool Had = false;
        ZoneScope() {
            if (const char* tz = std::getenv("TZ")) {
                Old = tz;
                Had = true;
            }
        }
        static void Set(const char* tz) {
            ::setenv("TZ", tz, 1);
            ::tzset();
        }
        ~ZoneScope() {
            if (Had) {
                ::setenv("TZ", Old.c_str(), 1);
            } else {
                ::unsetenv("TZ");
            }
            ::tzset();
        }
    } zone;
    // UTC+14 and UTC-11: whatever the time is, at least one of them is not on the UTC date.
    int differs = 0;
    for (const char* tz : {"EAST-14", "WEST11"}) {
        ZoneScope::Set(tz);
        int y = 0, m = 0, d = 0;
        REQUIRE(TrackerDateTimePure::TodayLocalDate(y, m, d));
        const ParsedJiraDateTime seed = EmptyPickerSeed(true);
        CHECK(seed.Year == y);
        CHECK(seed.Month == m);
        CHECK(seed.Day == d);
        CHECK_FALSE(seed.HasWallTime);
        differs += seed.Day != TodayUtcParsed(false).Day ? 1 : 0;
        CHECK(EmptyPickerSeed(false).Day == TodayUtcParsed(true).Day); // edited as UTC, so it stays UTC
    }
    CHECK(differs >= 1);
}
#endif
