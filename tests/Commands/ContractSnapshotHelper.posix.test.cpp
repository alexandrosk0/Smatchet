// The contract-snapshot helper's own behaviour (tests/support/ContractSnapshot.h): what counts as a difference,
// which differences break callers, that an empty surface or an empty file can never pass, and that the file is
// rewritten only on request and never on CI. Linked into SmatchetCommandsTests.

#include <doctest/doctest.h>

#include "../support/ContractSnapshot.h"
#include "../support/TestEnvGuard.h"

#include <fstream>
#include <string>

using smatchet_tests::contract::CheckSnapshotIn;
using smatchet_tests::contract::Compare;
using smatchet_tests::contract::Comparison;
using smatchet_tests::contract::DescribeDifferences;
using smatchet_tests::contract::Entries;
using smatchet_tests::contract::Outcome;
using smatchet_tests::contract::Parse;
using smatchet_tests::contract::ReadFileBounded;
using smatchet_tests::contract::Serialize;
using smatchet_tests::contract::Surface;
using smatchet_tests::contract::UpdatePolicy;

namespace {

Surface TestSurface() {
    Surface surface;
    surface.Name = "helper";
    surface.FileName = "helper.snap";
    surface.Profile = "helper self-test";
    surface.MinEntries = 2;
    return surface;
}

Entries TwoEntries() {
    Entries entries;
    entries["command a"] = "flags=[]";
    entries["command b"] = "flags=[destructive]";
    return entries;
}

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void WriteFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

UpdatePolicy ReadOnly() { return UpdatePolicy(); }

UpdatePolicy UpdateLocally() {
    UpdatePolicy policy;
    policy.UpdateRequested = true;
    return policy;
}

} // namespace

TEST_CASE("contract snapshot: the file format round-trips and rejects what it cannot hold") {
    const Surface surface = TestSurface();
    std::string text;
    std::string error;
    REQUIRE(Serialize(surface, TwoEntries(), text, error));
    CHECK(Contains(text, "# Smatchet contract snapshot: helper\n"));
    CHECK(Contains(text, "command a => flags=[]\ncommand b => flags=[destructive]\n"));

    Entries parsed;
    REQUIRE(Parse(text, parsed, error));
    CHECK(parsed == TwoEntries());

    SUBCASE("a checkout with CRLF line ends parses to the same entries") {
        std::string crlf;
        for (const char c : text) {
            if (c == '\n') {
                crlf.push_back('\r');
            }
            crlf.push_back(c);
        }
        REQUIRE(Parse(crlf, parsed, error));
        CHECK(parsed == TwoEntries());
    }
    SUBCASE("a line break inside a value is refused, not written as two entries") {
        Entries bad = TwoEntries();
        bad["command c"] = "first\nsecond";
        CHECK_FALSE(Serialize(surface, bad, text, error));
        CHECK(Contains(error, "line break"));
    }
    SUBCASE("an id that holds the separator is refused") {
        Entries bad = TwoEntries();
        bad["command => c"] = "x";
        CHECK_FALSE(Serialize(surface, bad, text, error));
        CHECK(Contains(error, "separator"));
    }
    SUBCASE("an id that ends where the separator starts is refused") {
        Entries bad = TwoEntries();
        bad["command =>"] = "x";
        CHECK_FALSE(Serialize(surface, bad, text, error));
        CHECK(Contains(error, "separator"));
    }
    SUBCASE("a line without the separator and a repeated id are parse errors") {
        CHECK_FALSE(Parse("command a\n", parsed, error));
        CHECK(Contains(error, "line 1"));
        CHECK_FALSE(Parse("command a => 1\ncommand a => 2\n", parsed, error));
        CHECK(Contains(error, "repeats"));
    }
}

TEST_CASE("contract snapshot: removed and changed entries break callers, added ones do not") {
    const Entries snapshot = TwoEntries();

    SUBCASE("identical maps are the same") {
        const Comparison same = Compare(snapshot, TwoEntries(), nullptr);
        CHECK(same.Same());
        CHECK_FALSE(same.Breaking());
    }
    SUBCASE("a removed entry is breaking") {
        Entries actual = TwoEntries();
        actual.erase("command b");
        const Comparison comparison = Compare(snapshot, actual, nullptr);
        CHECK(comparison.Removed == 1);
        CHECK(comparison.Breaking());
        const std::string report = DescribeDifferences(TestSurface(), comparison);
        CHECK(Contains(report, "BREAKING"));
        CHECK(Contains(report, "- removed   command b => flags=[destructive]"));
    }
    SUBCASE("a changed value is breaking and shows both values") {
        Entries actual = TwoEntries();
        actual["command b"] = "flags=[]";
        const Comparison comparison = Compare(snapshot, actual, nullptr);
        CHECK(comparison.Changed == 1);
        CHECK(comparison.Breaking());
        const std::string report = DescribeDifferences(TestSurface(), comparison);
        CHECK(Contains(report, "~ changed   command b"));
        CHECK(Contains(report, "was: flags=[destructive]"));
        CHECK(Contains(report, "now: flags=[]"));
    }
    SUBCASE("an added entry is additive") {
        Entries actual = TwoEntries();
        actual["command c"] = "flags=[]";
        const Comparison comparison = Compare(snapshot, actual, nullptr);
        CHECK(comparison.Added == 1);
        CHECK_FALSE(comparison.Same());
        CHECK_FALSE(comparison.Breaking());
        const std::string report = DescribeDifferences(TestSurface(), comparison);
        CHECK(Contains(report, "ADDITIVE"));
        CHECK(Contains(report, "+ added     command c => flags=[]"));
    }
    SUBCASE("an added entry the surface marks as breaking is breaking") {
        Entries actual = TwoEntries();
        actual["argument a key"] = "required=yes";
        actual["argument a note"] = "required=no";
        const Comparison comparison =
            Compare(snapshot, actual, [](const std::string&, const std::string& value, const Entries&) {
                return value == "required=yes";
            });
        CHECK(comparison.Added == 1);
        CHECK(comparison.AddedBreaking == 1);
        CHECK(comparison.Breaking());
        CHECK(Contains(DescribeDifferences(TestSurface(), comparison), "+ added (breaks callers)  argument a key"));
    }
}

TEST_CASE("contract snapshot: an empty surface, an empty file and a missing file all fail") {
    smatchet_tests::TestEnvGuard env;
    const Surface surface = TestSurface();
    const std::string path = env.Dir() + "/" + surface.FileName;

    SUBCASE("a generator that returns nothing fails even when the file is empty too") {
        WriteFile(path, "# only a header\n");
        const Outcome outcome = CheckSnapshotIn(env.Dir(), surface, Entries(), ReadOnly());
        CHECK_FALSE(outcome.Ok);
        CHECK(Contains(outcome.Message, "the generator produced 0 entries"));
    }
    SUBCASE("a generator under the floor fails") {
        Entries one;
        one["command a"] = "flags=[]";
        CHECK_FALSE(CheckSnapshotIn(env.Dir(), surface, one, ReadOnly()).Ok);
    }
    SUBCASE("a missing file fails and names the regeneration command") {
        const Outcome outcome = CheckSnapshotIn(env.Dir(), surface, TwoEntries(), ReadOnly());
        CHECK_FALSE(outcome.Ok);
        CHECK(Contains(outcome.Message, "cannot read"));
        CHECK(Contains(outcome.Message, "update-contract-snapshots.sh"));
    }
    SUBCASE("a file emptied below the floor fails") {
        WriteFile(path, "# header\ncommand a => flags=[]\n");
        const Outcome outcome = CheckSnapshotIn(env.Dir(), surface, TwoEntries(), ReadOnly());
        CHECK_FALSE(outcome.Ok);
        CHECK(Contains(outcome.Message, "holds 1 entries"));
    }
    SUBCASE("a surface declared with a floor of zero is itself an error") {
        Surface noFloor = surface;
        noFloor.MinEntries = 0;
        CHECK_FALSE(CheckSnapshotIn(env.Dir(), noFloor, TwoEntries(), ReadOnly()).Ok);
    }
}

TEST_CASE("contract snapshot: a normal run never writes, and CI refuses the update switch") {
    smatchet_tests::TestEnvGuard env;
    const Surface surface = TestSurface();
    const std::string path = env.Dir() + "/" + surface.FileName;
    std::string onDisk;

    SUBCASE("a mismatch in a normal run leaves the file as it was") {
        const std::string stale = "# header\ncommand a => flags=[]\ncommand old => flags=[]\n";
        WriteFile(path, stale);
        const Outcome outcome = CheckSnapshotIn(env.Dir(), surface, TwoEntries(), ReadOnly());
        CHECK_FALSE(outcome.Ok);
        CHECK_FALSE(outcome.Updated);
        REQUIRE(ReadFileBounded(path, 4096, onDisk));
        CHECK(onDisk == stale);
    }
    SUBCASE("the update switch writes the file, and the next normal run passes") {
        const Outcome written = CheckSnapshotIn(env.Dir(), surface, TwoEntries(), UpdateLocally());
        CHECK(written.Ok);
        CHECK(written.Updated);
        const Outcome checked = CheckSnapshotIn(env.Dir(), surface, TwoEntries(), ReadOnly());
        CHECK(checked.Ok);
        CHECK_FALSE(checked.Updated);
    }
    SUBCASE("the update switch on CI fails and writes nothing") {
        UpdatePolicy onCi = UpdateLocally();
        onCi.RunningOnCi = true;
        const Outcome outcome = CheckSnapshotIn(env.Dir(), surface, TwoEntries(), onCi);
        CHECK_FALSE(outcome.Ok);
        CHECK(Contains(outcome.Message, "never rewritten on CI"));
        CHECK_FALSE(ReadFileBounded(path, 4096, onDisk));
    }
    SUBCASE("the update switch does not write an empty surface") {
        CHECK_FALSE(CheckSnapshotIn(env.Dir(), surface, Entries(), UpdateLocally()).Ok);
        CHECK_FALSE(ReadFileBounded(path, 4096, onDisk));
    }
}

TEST_CASE("contract snapshot helper: only \"1\" asks for a write, and any non-empty CI refuses it") {
    using smatchet_tests::contract::PolicyFromValues;
    CHECK(PolicyFromValues("1", nullptr).UpdateRequested);
    CHECK_FALSE(PolicyFromValues("false", nullptr).UpdateRequested);
    CHECK_FALSE(PolicyFromValues("0", nullptr).UpdateRequested);
    CHECK_FALSE(PolicyFromValues("true", nullptr).UpdateRequested);
    CHECK_FALSE(PolicyFromValues("", nullptr).UpdateRequested);
    CHECK_FALSE(PolicyFromValues(nullptr, nullptr).UpdateRequested);
    CHECK(PolicyFromValues("1", "true").RunningOnCi);
    CHECK(PolicyFromValues("1", "0").RunningOnCi);
    CHECK(PolicyFromValues("1", "false").RunningOnCi);
    CHECK_FALSE(PolicyFromValues("1", "").RunningOnCi);
    CHECK_FALSE(PolicyFromValues("1", nullptr).RunningOnCi);
}

TEST_CASE("contract snapshot helper: the difference of two profiles holds added, changed and lost entries only") {
    Entries base;
    base["same"] = "function";
    base["changed"] = "function";
    base["lost"] = "function";
    Entries profile;
    profile["same"] = "function";
    profile["changed"] = "table";
    profile["added"] = "function";

    Entries expected;
    expected["changed"] = "table";
    expected["lost"] = smatchet_tests::contract::kMissingInProfile;
    expected["added"] = "function";
    CHECK(smatchet_tests::contract::DifferenceFrom(base, profile) == expected);
    CHECK(smatchet_tests::contract::DifferenceFrom(base, base).empty());
}
