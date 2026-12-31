// The p4 output scans checked against the std::regex patterns they replaced, plus the very long
// lines those patterns could not take.
//
// The oracles below are the patterns verbatim. The generated samples are short, so the oracle's
// matcher stays well inside its depth. Each generator starts from a line p4 would print and then
// damages it, so both the matching and the refusing paths are compared.

#include "P4AnnotateParse.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <random>
#include <regex>
#include <string>
#include <vector>

namespace {

namespace oracle {

struct AnnotateLine {
    bool Matched = false;
    std::string Cl;
    std::string User;
    std::string Date;
    std::string Code;
};

AnnotateLine ParseAnnotateTextLine(const std::string& line) {
    AnnotateLine r;
    r.Code = line;
    static const std::regex reUserColonCode(R"(^\s*(\d+)\s+(\S+)\s*:\s?(.*)$)");
    static const std::regex reRevUserDateCode(R"(^\s*(\d+)\s*:\s*(\S+)\s+(\S+)(?:\s(.*))?$)");
    static const std::regex reRevUserDateCodeNoColon(R"(^\s*(\d+)\s+(\S+)\s+(\S+)(?:\s(.*))?$)");
    static const std::regex revOnlyColonCode(R"(^\s*(\d+)\s*:\s?(.*)$)");
    std::smatch m;
    if (std::regex_match(line, m, reUserColonCode)) {
        r.Matched = true;
        r.Cl = m[1].str();
        r.User = m[2].str();
        r.Code = m[3].str();
        P4AnnotateParse::StripP4UserDomain(r.User);
        return r;
    }
    if (std::regex_match(line, m, reRevUserDateCode) || std::regex_match(line, m, reRevUserDateCodeNoColon)) {
        r.Matched = true;
        r.Cl = m[1].str();
        r.User = m[2].str();
        r.Date = m[3].str();
        r.Code = m[4].str();
        P4AnnotateParse::StripP4UserDomain(r.User);
        return r;
    }
    if (std::regex_match(line, m, revOnlyColonCode)) {
        r.Matched = true;
        r.Cl = m[1].str();
        r.Code = m[2].str();
        return r;
    }
    return r;
}

struct LatestChange {
    bool Matched = false;
    std::string Cl;
    std::string User;
};

LatestChange ParseLatestChange(const std::string& text) {
    LatestChange r;
    static const std::regex re(R"(Change\s+(\d+)\s+on\s+[^\s]+\s+by\s+(\S+))");
    std::smatch m;
    if (std::regex_search(text, m, re)) {
        r.Matched = true;
        r.Cl = m[1].str();
        r.User = m[2].str();
        P4AnnotateParse::StripP4UserDomain(r.User);
    }
    return r;
}

std::vector<P4ChangeSummary> ParseChangesForUser(const std::string& text) {
    std::vector<P4ChangeSummary> changes;
    static const std::regex re(R"(^Change\s+(\d+)\s+on\s+(\S+)\s+by\s+(\S+)\s+'(.*?)'?\s*$)");
    const std::vector<std::string> lines = P4AnnotateParse::SplitLines(text);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        std::smatch m;
        if (!std::regex_match(lines[i], m, re)) {
            continue;
        }
        P4ChangeSummary c;
        c.Changelist = m[1].str();
        c.Date = m[2].str();
        c.User = m[3].str();
        P4AnnotateParse::StripP4UserDomain(c.User);
        c.Description = m[4].str();
        changes.push_back(std::move(c));
    }
    return changes;
}

struct DescribeHeader {
    bool Matched = false;
    std::string Author;
    std::string Date;
};

DescribeHeader ParseDescribeHeader(const std::string& out) {
    DescribeHeader r;
    std::smatch m;
    static const std::regex headByOn(R"(Change\s+\d+\s+by\s+(\S+)\s+on\s+([^\r\n]+))");
    static const std::regex headOnBy(R"(Change\s+\d+\s+on\s+(\S+)\s+by\s+(\S+))");
    if (std::regex_search(out, m, headByOn)) {
        r.Matched = true;
        r.Author = m[1].str();
        P4AnnotateParse::StripP4UserDomain(r.Author);
        r.Date = m[2].str();
        while (!r.Date.empty() && (r.Date.back() == ' ' || r.Date.back() == '\t')) {
            r.Date.pop_back();
        }
        while (!r.Date.empty() && (r.Date.front() == ' ' || r.Date.front() == '\t')) {
            r.Date.erase(0, 1);
        }
    } else if (std::regex_search(out, m, headOnBy)) {
        r.Matched = true;
        r.Date = m[1].str();
        r.Author = m[2].str();
        P4AnnotateParse::StripP4UserDomain(r.Author);
    }
    return r;
}

} // namespace oracle

const std::string& Pick(std::mt19937& rng, const std::vector<std::string>& pieces) {
    return pieces[static_cast<std::size_t>(rng() % pieces.size())];
}

// Inserts up to three pieces at random places, or removes a byte: most samples stay close to a real line.
std::string Damage(std::mt19937& rng, std::string text, const std::vector<std::string>& pieces) {
    const unsigned edits = static_cast<unsigned>(rng() % 4);
    for (unsigned i = 0; i < edits; ++i) {
        const std::size_t at = static_cast<std::size_t>(rng() % (text.size() + 1));
        if (rng() % 3 == 0 && at < text.size()) {
            text.erase(at, 1);
        } else {
            text.insert(at, Pick(rng, pieces));
        }
    }
    return text;
}

const std::vector<std::string>& Gaps() {
    static const std::vector<std::string> kGaps = {" ", " ", " ", "  ", "\t", "", " \t "};
    return kGaps;
}

const std::vector<std::string>& Noise() {
    static const std::vector<std::string> kNoise = {" ",    "\t",     ":",   "::",      "'",  "\r", "\n",   "\v",
                                                    "7",    "x",      "a:b", "@",       "on", "by", "On",   "bye",
                                                    "only", "Change", "12a", "Change ", " 3", "''", "' ' ", "\f"};
    return kNoise;
}

std::string AnnotateSample(std::mt19937& rng) {
    static const std::vector<std::string> kRevs = {"1", "42", "123456", "007", ""};
    static const std::vector<std::string> kUsers = {"alice", "bob@corp.io", "a:b", "u:", "@", "x"};
    static const std::vector<std::string> kDates = {"2026/01/02", "2026/12/31", "today"};
    static const std::vector<std::string> kCode = {
        "", "int a = 1;", "    indented();", "\tTabbed", "a: b", "x  y 2026/01/01 z", ":", " "};
    std::string line = Pick(rng, Gaps()) + Pick(rng, kRevs);
    switch (rng() % 4) {
    case 0:
        line += Pick(rng, Gaps()) + Pick(rng, kUsers) + Pick(rng, Gaps()) + ":" + Pick(rng, Gaps()) + Pick(rng, kCode);
        break;
    case 1:
        line += Pick(rng, Gaps()) + ":" + Pick(rng, Gaps()) + Pick(rng, kUsers) + Pick(rng, Gaps()) +
                Pick(rng, kDates) + Pick(rng, Gaps()) + Pick(rng, kCode);
        break;
    case 2:
        line += Pick(rng, Gaps()) + Pick(rng, kUsers) + Pick(rng, Gaps()) + Pick(rng, kDates) + Pick(rng, Gaps()) +
                Pick(rng, kCode);
        break;
    default:
        line += Pick(rng, Gaps()) + ":" + Pick(rng, Gaps()) + Pick(rng, kCode);
        break;
    }
    return Damage(rng, std::move(line), Noise());
}

std::string ChangesLine(std::mt19937& rng) {
    static const std::vector<std::string> kNumbers = {"1", "987654", "0", ""};
    static const std::vector<std::string> kDates = {"2026/03/14", "2026/03/14 10:11:12", "x"};
    static const std::vector<std::string> kUsers = {"alice@ws", "bob", "c@d@e", "'q'"};
    static const std::vector<std::string> kDescriptions = {
        "'fix the build'", "'it's a fix'", "'cut off mid wor", "''", "'", "' padded '  ", "", "'a' 'b'", "'tab\there'"};
    const std::string line = "Change" + Pick(rng, Gaps()) + Pick(rng, kNumbers) + Pick(rng, Gaps()) + "on" +
                             Pick(rng, Gaps()) + Pick(rng, kDates) + Pick(rng, Gaps()) + "by" + Pick(rng, Gaps()) +
                             Pick(rng, kUsers) + Pick(rng, Gaps()) + Pick(rng, kDescriptions);
    return Damage(rng, line, Noise());
}

std::string ChangesSample(std::mt19937& rng) {
    static const std::vector<std::string> kEndings = {"\n", "\n", "\r\n", "", "\n\n"};
    std::string text;
    const unsigned lines = 1 + static_cast<unsigned>(rng() % 3);
    for (unsigned i = 0; i < lines; ++i) {
        text += (rng() % 5 == 0 ? std::string("info: no such thing") : ChangesLine(rng)) + Pick(rng, kEndings);
    }
    return text;
}

std::string DescribeSample(std::mt19937& rng) {
    static const std::vector<std::string> kNumbers = {"1", "987654", ""};
    static const std::vector<std::string> kUsers = {"alice@ws", "bob", "c@d@e"};
    static const std::vector<std::string> kDates = {"2026/03/14", "2026/03/14 10:11:12", "2026/03/14 *pending*", ""};
    static const std::vector<std::string> kTails = {"\n\n\tFix it\n", "\r\n\tFix it\r\n", "", " ", "\n", " \t",
                                                    " \r\n"};
    std::string text = rng() % 4 == 0 ? std::string("info line\n") : std::string();
    text += "Change" + Pick(rng, Gaps()) + Pick(rng, kNumbers) + Pick(rng, Gaps());
    if (rng() % 2 == 0) {
        text += "by" + Pick(rng, Gaps()) + Pick(rng, kUsers) + Pick(rng, Gaps()) + "on" + Pick(rng, Gaps()) +
                Pick(rng, kDates);
    } else {
        text += "on" + Pick(rng, Gaps()) + Pick(rng, kDates) + Pick(rng, Gaps()) + "by" + Pick(rng, Gaps()) +
                Pick(rng, kUsers);
    }
    text += Pick(rng, kTails);
    if (rng() % 4 == 0) {
        text += "Change 5 by zed@ws on 2020/01/01\n";
    }
    return Damage(rng, std::move(text), Noise());
}

bool SameChanges(const std::vector<P4ChangeSummary>& a, const std::vector<P4ChangeSummary>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].Changelist != b[i].Changelist || a[i].Date != b[i].Date || a[i].User != b[i].User ||
            a[i].Description != b[i].Description) {
            return false;
        }
    }
    return true;
}

const int kSamples = 20000;

} // namespace

TEST_CASE("ParseAnnotateTextLine: generated lines parse as the four line formats say") {
    std::mt19937 rng(0x5A4D0001u);
    int matched = 0;
    int mismatches = 0;
    for (int i = 0; i < kSamples; ++i) {
        const std::string line = AnnotateSample(rng);
        const oracle::AnnotateLine want = oracle::ParseAnnotateTextLine(line);
        std::string cl = "stale";
        std::string user = "stale";
        std::string date = "stale";
        std::string code = "stale";
        const bool got = P4AnnotateParse::ParseAnnotateTextLine(line, cl, user, date, code);
        matched += want.Matched ? 1 : 0;
        if (got != want.Matched || cl != want.Cl || user != want.User || date != want.Date || code != want.Code) {
            ++mismatches;
            CAPTURE(line);
            CHECK(got == want.Matched);
            CHECK(cl == want.Cl);
            CHECK(user == want.User);
            CHECK(date == want.Date);
            CHECK(code == want.Code);
        }
    }
    CHECK(mismatches == 0);
    // Both outcomes must be well represented, or the comparison proves little.
    CHECK(matched > kSamples / 4);
    CHECK(matched < kSamples - kSamples / 20);
}

TEST_CASE("ParseLatestChangeFromChangesOutput: generated output parses as the header format says") {
    std::mt19937 rng(0x5A4D0002u);
    int matched = 0;
    int mismatches = 0;
    for (int i = 0; i < kSamples; ++i) {
        const std::string text = ChangesSample(rng);
        const oracle::LatestChange want = oracle::ParseLatestChange(text);
        const P4LineAnnotate got = P4AnnotateParse::ParseLatestChangeFromChangesOutput(text, "stderr text");
        matched += want.Matched ? 1 : 0;
        const std::string wantError = want.Matched ? std::string() : std::string("stderr text");
        if (got.Changelist != want.Cl || got.User != want.User || got.Error != wantError || !got.Approximate) {
            ++mismatches;
            CAPTURE(text);
            CHECK(got.Changelist == want.Cl);
            CHECK(got.User == want.User);
            CHECK(got.Error == wantError);
            CHECK(got.Approximate);
        }
    }
    CHECK(mismatches == 0);
    CHECK(matched > kSamples / 10);
    CHECK(matched < kSamples - kSamples / 20);
}

TEST_CASE("ParseChangesForUserOutput: generated output parses as the summary line format says") {
    std::mt19937 rng(0x5A4D0003u);
    int withChanges = 0;
    int mismatches = 0;
    for (int i = 0; i < kSamples; ++i) {
        const std::string text = ChangesSample(rng);
        const std::vector<P4ChangeSummary> want = oracle::ParseChangesForUser(text);
        const std::vector<P4ChangeSummary> got = P4AnnotateParse::ParseChangesForUserOutput(text);
        withChanges += want.empty() ? 0 : 1;
        if (!SameChanges(got, want)) {
            ++mismatches;
            CAPTURE(text);
            CHECK(got.size() == want.size());
        }
    }
    CHECK(mismatches == 0);
    CHECK(withChanges > kSamples / 10);
    CHECK(withChanges < kSamples - kSamples / 20);
}

TEST_CASE("ParseChangesForUserOutput: where the description starts and ends") {
    using P4AnnotateParse::ParseChangesForUserOutput;
    const auto description = [](const std::string& line) {
        const std::vector<P4ChangeSummary> changes = ParseChangesForUserOutput(line);
        return changes.size() == 1 ? changes[0].Description : std::string("<no match>");
    };
    CHECK(description("Change 12 on 2026/03/14 by alice@ws 'fix the build'") == "fix the build");
    // A quote inside the text belongs to it; only the last one closes.
    CHECK(description("Change 12 on 2026/03/14 by alice@ws 'it's a fix'") == "it's a fix");
    // p4 cuts a long description off, closing quote included.
    CHECK(description("Change 12 on 2026/03/14 by alice@ws 'cut off mid wor") == "cut off mid wor");
    CHECK(description("Change 12 on 2026/03/14 by alice@ws ''") == "");
    CHECK(description("Change 12 on 2026/03/14 by alice@ws '") == "");
    CHECK(description("Change 12 on 2026/03/14 by alice@ws ' padded '") == " padded ");
    // No description at all is not a summary line.
    CHECK(description("Change 12 on 2026/03/14 by alice@ws") == "<no match>");
    CHECK(description("Change 12 on 2026/03/14 by alice@ws fix") == "<no match>");
    CHECK(description(" Change 12 on 2026/03/14 by alice@ws 'indented line is trimmed first'") ==
          "indented line is trimmed first");
    CHECK(description("change 12 on 2026/03/14 by alice@ws 'lower case'") == "<no match>");
}

TEST_CASE("ParseDescribeHeader: generated output parses as the two header formats say") {
    std::mt19937 rng(0x5A4D0004u);
    int matched = 0;
    int mismatches = 0;
    for (int i = 0; i < kSamples; ++i) {
        const std::string text = DescribeSample(rng);
        const oracle::DescribeHeader want = oracle::ParseDescribeHeader(text);
        std::string author = "kept";
        std::string date = "kept";
        const bool got = P4AnnotateParse::ParseDescribeHeader(text, author, date);
        matched += want.Matched ? 1 : 0;
        const std::string wantAuthor = want.Matched ? want.Author : std::string("kept");
        const std::string wantDate = want.Matched ? want.Date : std::string("kept");
        if (got != want.Matched || author != wantAuthor || date != wantDate) {
            ++mismatches;
            CAPTURE(text);
            CHECK(got == want.Matched);
            CHECK(author == wantAuthor);
            CHECK(date == wantDate);
        }
    }
    CHECK(mismatches == 0);
    CHECK(matched > kSamples / 10);
    CHECK(matched < kSamples - kSamples / 20);
}

TEST_CASE("p4 output scans: a line of any length parses, in time linear in its length") {
    const std::size_t kLong = 4u * 1024u * 1024u;
    const std::string filler(kLong, 'x');

    SUBCASE("changes: a long description") {
        const std::vector<P4ChangeSummary> changes = P4AnnotateParse::ParseChangesForUserOutput(
            "Change 12 on 2026/03/14 by alice@ws '" + filler + "'\nChange 11 on 2026/03/13 by bob@ws 'short'\n");
        REQUIRE(changes.size() == 2);
        CHECK(changes[0].Changelist == "12");
        CHECK(changes[0].Description == std::string(2000, 'x') + "...");
        CHECK(changes[1].Description == "short");
    }
    SUBCASE("changes: long fields and long runs of blanks") {
        const std::string blanks(kLong, ' ');
        const std::vector<P4ChangeSummary> changes = P4AnnotateParse::ParseChangesForUserOutput(
            "Change" + blanks + "12 on " + filler + " by " + filler + "@ws" + blanks + "'d'" + blanks + "\v");
        // A date or user that long is not one, so the line is no summary line.
        CHECK(changes.empty());
        const std::vector<P4ChangeSummary> spaced = P4AnnotateParse::ParseChangesForUserOutput(
            "Change" + blanks + "12 on" + blanks + "2026/03/14 by alice@ws" + blanks + "'d'" + blanks + "\v");
        REQUIRE(spaced.size() == 1);
        CHECK(spaced[0].Changelist == "12");
        CHECK(spaced[0].Description == "d");
    }
    SUBCASE("latest change: a header after a long line, and none in a long text") {
        const P4LineAnnotate found = P4AnnotateParse::ParseLatestChangeFromChangesOutput(
            filler + "\nChange 77 on 2026/03/14 by carol@ws '" + filler + "'\n", "");
        CHECK(found.Changelist == "77");
        CHECK(found.User == "carol");
        // Every "Change" is a place a header could start; none of them is one.
        std::string many;
        many.reserve(kLong);
        while (many.size() < kLong) {
            many += "Change 1 on x Change ";
        }
        CHECK(P4AnnotateParse::ParseLatestChangeFromChangesOutput(many, "").Changelist.empty());
    }
    SUBCASE("describe: a long first line and a long description") {
        std::string author;
        std::string date;
        REQUIRE(P4AnnotateParse::ParseDescribeHeader("Change 9 by dave@ws on 2026/01/01 " + filler + "\n\n\t" + filler,
                                                     author, date));
        CHECK(author == "dave");
        CHECK(date == "2026/01/01 " + std::string(245, 'x') + "...");
        REQUIRE(P4AnnotateParse::ParseDescribeHeader(filler + " Change 9 on 2026/01/01 by erin@ws", author, date));
        CHECK(author == "erin");
        CHECK(date == "2026/01/01");
    }
}

TEST_CASE("p4 output scans: a number, user or date has a longest length") {
    const std::string fits(256, 'u');
    const std::string tooLong(257, 'u');
    std::string author;
    std::string date;
    CHECK(P4AnnotateParse::ParseLatestChangeFromChangesOutput("Change 1 on d by " + fits, "").User == fits);
    CHECK(P4AnnotateParse::ParseLatestChangeFromChangesOutput("Change 1 on d by " + tooLong, "").User.empty());
    CHECK(P4AnnotateParse::ParseLatestChangeFromChangesOutput("Change 1 on " + tooLong + " by u", "").User.empty());
    CHECK(P4AnnotateParse::ParseLatestChangeFromChangesOutput("Change " + std::string(257, '7') + " on d by u", "")
              .Changelist.empty());
    CHECK(P4AnnotateParse::ParseDescribeHeader("Change 1 by " + fits + " on d", author, date));
    CHECK(author == fits);
    CHECK_FALSE(P4AnnotateParse::ParseDescribeHeader("Change 1 by " + tooLong + " on d", author, date));
    // A later header in the same text is still found.
    CHECK(P4AnnotateParse::ParseLatestChangeFromChangesOutput("Change 1 on d by " + tooLong + "\nChange 2 on d by bob",
                                                              "")
              .Changelist == "2");
    // Free text is cut on a character boundary.
    REQUIRE(P4AnnotateParse::ParseDescribeHeader("Change 1 by u on " + std::string(255, 'x') + "\xC3\xA9tail", author,
                                                 date));
    CHECK(date == std::string(255, 'x') + "...");
}
