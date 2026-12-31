// The p4 output parsers checked against the std::regex patterns that define their formats.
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
