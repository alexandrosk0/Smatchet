#include <doctest/doctest.h>

#include "TrackerLabelsPure.h"

#include <algorithm>
#include <string>
#include <vector>

using TrackerLabelsPure::AppendCsvLabels;
using TrackerLabelsPure::ApplyLabelEvent;
using TrackerLabelsPure::ContainsLabelCaseInsensitive;
using TrackerLabelsPure::LabelEventOutcome;
using TrackerLabelsPure::LabelsAfterComboEvent;
using TrackerLabelsPure::LabelsEqualCaseInsensitive;
using TrackerLabelsPure::ParseCsv;
using TrackerLabelsPure::SortAndUniqueLabels;

TEST_CASE("ParseCsv: split + trim + drop-empty") {
    SUBCASE("simple three-element csv") {
        const auto out = ParseCsv("alpha,beta,gamma");
        REQUIRE(out.size() == 3);
        CHECK(out[0] == "alpha");
        CHECK(out[1] == "beta");
        CHECK(out[2] == "gamma");
    }

    SUBCASE("trims whitespace around each entry") {
        const auto out = ParseCsv("  alpha , \tbeta\r ,\n gamma  ");
        REQUIRE(out.size() == 3);
        CHECK(out[0] == "alpha");
        CHECK(out[1] == "beta");
        CHECK(out[2] == "gamma");
    }

    SUBCASE("drops empty / whitespace-only parts (leading, trailing, double-comma)") {
        const auto out = ParseCsv(",alpha,,  ,beta,");
        REQUIRE(out.size() == 2);
        CHECK(out[0] == "alpha");
        CHECK(out[1] == "beta");
    }

    SUBCASE("empty input yields empty vector") {
        const auto out = ParseCsv("");
        CHECK(out.empty());
    }

    SUBCASE("whitespace-only input yields empty vector") {
        const auto out = ParseCsv("   \t\r\n  ");
        CHECK(out.empty());
    }

    SUBCASE("single label without comma") {
        const auto out = ParseCsv("solo");
        REQUIRE(out.size() == 1);
        CHECK(out[0] == "solo");
    }

    SUBCASE("preserves embedded spaces inside a label") {
        const auto out = ParseCsv("hello world,foo bar");
        REQUIRE(out.size() == 2);
        CHECK(out[0] == "hello world");
        CHECK(out[1] == "foo bar");
    }
}

TEST_CASE("LabelsEqualCaseInsensitive: ASCII fold equality") {
    CHECK(LabelsEqualCaseInsensitive("Alpha", "alpha"));
    CHECK(LabelsEqualCaseInsensitive("BUG", "bug"));
    CHECK(LabelsEqualCaseInsensitive("MixedCase", "mIXEDcASE"));
    CHECK_FALSE(LabelsEqualCaseInsensitive("alpha", "beta"));
    CHECK_FALSE(LabelsEqualCaseInsensitive("alpha", "alpha "));
    CHECK(LabelsEqualCaseInsensitive("", ""));
    CHECK_FALSE(LabelsEqualCaseInsensitive("a", ""));
}

TEST_CASE("ContainsLabelCaseInsensitive: any-of under case-insensitive equality") {
    const std::vector<std::string> values = {"Alpha", "Beta", "GAMMA"};

    SUBCASE("matches under fold") {
        CHECK(ContainsLabelCaseInsensitive(values, "alpha"));
        CHECK(ContainsLabelCaseInsensitive(values, "BETA"));
        CHECK(ContainsLabelCaseInsensitive(values, "gamma"));
        CHECK(ContainsLabelCaseInsensitive(values, "GAMMA"));
    }

    SUBCASE("no match returns false") {
        CHECK_FALSE(ContainsLabelCaseInsensitive(values, "delta"));
        CHECK_FALSE(ContainsLabelCaseInsensitive(values, ""));
    }

    SUBCASE("empty input vector never matches") {
        CHECK_FALSE(ContainsLabelCaseInsensitive({}, "alpha"));
        CHECK_FALSE(ContainsLabelCaseInsensitive({}, ""));
    }

    SUBCASE("empty needle matches empty entry") {
        const std::vector<std::string> withEmpty = {"foo", ""};
        CHECK(ContainsLabelCaseInsensitive(withEmpty, ""));
    }
}

TEST_CASE("SortAndUniqueLabels: trim + sort + dedupe (case-insensitive)") {
    SUBCASE("dedupe collapses case-equivalent entries") {
        const auto out = SortAndUniqueLabels({"Bug", "bug", "BUG", "feature"});
        REQUIRE(out.size() == 2);
        CHECK(out[0] == "BUG");
        CHECK(out[1] == "feature");
    }

    SUBCASE("sorts case-insensitively") {
        const auto out = SortAndUniqueLabels({"zebra", "Alpha", "mango"});
        REQUIRE(out.size() == 3);
        CHECK(out[0] == "Alpha");
        CHECK(out[1] == "mango");
        CHECK(out[2] == "zebra");
    }

    SUBCASE("strips whitespace + drops empty/whitespace-only entries") {
        const auto out = SortAndUniqueLabels({"  alpha  ", "\t", "", "beta\n", "  "});
        REQUIRE(out.size() == 2);
        CHECK(out[0] == "alpha");
        CHECK(out[1] == "beta");
    }

    SUBCASE("empty input yields empty output") {
        const auto out = SortAndUniqueLabels({});
        CHECK(out.empty());
    }

    SUBCASE("single-element input passes through") {
        const auto out = SortAndUniqueLabels({"solo"});
        REQUIRE(out.size() == 1);
        CHECK(out[0] == "solo");
    }

    SUBCASE("idempotent on already-normalised input") {
        const std::vector<std::string> normalised = {"alpha", "beta", "gamma"};
        const auto out = SortAndUniqueLabels(normalised);
        REQUIRE(out.size() == 3);
        CHECK(out[0] == "alpha");
        CHECK(out[1] == "beta");
        CHECK(out[2] == "gamma");
    }
}

TEST_CASE("ParseCsv + SortAndUniqueLabels round-trip") {
    SUBCASE("dup-detect across csv splits") {
        const auto out = SortAndUniqueLabels(ParseCsv("Bug, feature , BUG , bug"));
        REQUIRE(out.size() == 2);
        CHECK(out[0] == "BUG");
        CHECK(out[1] == "feature");
    }

    SUBCASE("trailing-comma + whitespace-only chunks round-trip cleanly") {
        const auto out = SortAndUniqueLabels(ParseCsv(" alpha,  ,beta,, "));
        REQUIRE(out.size() == 2);
        CHECK(out[0] == "alpha");
        CHECK(out[1] == "beta");
    }
}

TEST_CASE("AppendCsvLabels: parse + trim + append, no sort or dedupe") {
    std::vector<std::string> out = {"keep"};
    AppendCsvLabels(out, " b , a,, B ");
    REQUIRE(out.size() == 4);
    CHECK(out[0] == "keep");
    CHECK(out[1] == "b");
    CHECK(out[2] == "a");
    CHECK(out[3] == "B");

    AppendCsvLabels(out, "");
    CHECK(out.size() == 4);
}

TEST_CASE("AppendCsvLabels + SortAndUniqueLabels: suggestion pool over several tickets") {
    std::vector<std::string> pool;
    AppendCsvLabels(pool, "beta,Alpha");
    AppendCsvLabels(pool, "alpha, gamma");
    AppendCsvLabels(pool, "");
    const auto out = SortAndUniqueLabels(std::move(pool));
    REQUIRE(out.size() == 3);
    CHECK(out[0] == "Alpha");
    CHECK(out[1] == "beta");
    CHECK(out[2] == "gamma");
}

TEST_CASE("ApplyLabelEvent: Picked toggles, Created only adds") {
    SUBCASE("Picked of an unset label adds it, order kept") {
        std::vector<std::string> labels = {"zeta"};
        CHECK(ApplyLabelEvent(labels, "alpha", false) == LabelEventOutcome::Added);
        REQUIRE(labels.size() == 2);
        CHECK(labels[0] == "zeta");
        CHECK(labels[1] == "alpha");
    }
    SUBCASE("Picked of a set label removes it, case-insensitively") {
        std::vector<std::string> labels = {"Bug", "ui"};
        CHECK(ApplyLabelEvent(labels, "bug", false) == LabelEventOutcome::Removed);
        REQUIRE(labels.size() == 1);
        CHECK(labels[0] == "ui");
    }
    SUBCASE("Created of an unset label adds it") {
        std::vector<std::string> labels;
        CHECK(ApplyLabelEvent(labels, "new", true) == LabelEventOutcome::Added);
        REQUIRE(labels.size() == 1);
        CHECK(labels[0] == "new");
    }
    SUBCASE("Created of an already-set label is a no-op") {
        std::vector<std::string> labels = {"Bug"};
        CHECK(ApplyLabelEvent(labels, "bug", true) == LabelEventOutcome::Unchanged);
        REQUIRE(labels.size() == 1);
        CHECK(labels[0] == "Bug");
    }
}

namespace {

smatchet::dropdown::Event MakeEvent(smatchet::dropdown::EventKind kind, const std::string& id = std::string()) {
    smatchet::dropdown::Event ev;
    ev.Kind = kind;
    ev.Id = id;
    return ev;
}

// The grid labels editor's original body for a tick-box event, kept verbatim as the oracle the shared helper must
// match (null result = nothing queued).
bool LegacyGridEvent(const std::vector<std::string>& selectedLabels, const smatchet::dropdown::Event& ev,
                     std::vector<std::string>& queued) {
    using smatchet::dropdown::EventKind;
    if (ev.Kind == EventKind::Cleared) {
        if (!selectedLabels.empty()) {
            queued.clear();
            return true;
        }
        return false;
    }
    if (ev.Kind != EventKind::Picked && ev.Kind != EventKind::Created) {
        return false;
    }
    std::vector<std::string> updated = selectedLabels;
    if (!ContainsLabelCaseInsensitive(updated, ev.Id)) {
        updated.push_back(ev.Id);
    } else if (ev.Kind == EventKind::Picked) {
        updated.erase(
            std::remove_if(updated.begin(), updated.end(),
                           [&](const std::string& label) { return LabelsEqualCaseInsensitive(label, ev.Id); }),
            updated.end());
    } else {
        return false;
    }
    queued = SortAndUniqueLabels(std::move(updated));
    return true;
}

} // namespace

TEST_CASE("LabelsAfterComboEvent: matches the grid editor's original event handling") {
    using smatchet::dropdown::EventKind;
    const std::vector<std::vector<std::string>> sets = {{}, {"Bug"}, {"alpha", "Bug", "ui"}};
    const EventKind kinds[] = {EventKind::None, EventKind::Picked, EventKind::Cleared, EventKind::Created,
                               EventKind::Done};
    const char* ids[] = {"bug", "Bug", "new", "UI"};
    for (const auto& selected : sets) {
        for (const EventKind kind : kinds) {
            for (const char* id : ids) {
                const smatchet::dropdown::Event ev = MakeEvent(kind, id);
                std::vector<std::string> expected = {"sentinel"};
                std::vector<std::string> actual = {"sentinel"};
                const bool expectedQueued = LegacyGridEvent(selected, ev, expected);
                const bool actualQueued = LabelsAfterComboEvent(selected, ev, actual);
                CHECK(actualQueued == expectedQueued);
                CHECK(actual == expected);
            }
        }
    }
}

TEST_CASE("LabelsAfterComboEvent: named cases") {
    using smatchet::dropdown::EventKind;
    std::vector<std::string> out;
    CHECK_FALSE(LabelsAfterComboEvent({}, MakeEvent(EventKind::Cleared), out)); // nothing to clear
    CHECK(LabelsAfterComboEvent({"a"}, MakeEvent(EventKind::Cleared), out));
    CHECK(out.empty());
    CHECK(LabelsAfterComboEvent({"b"}, MakeEvent(EventKind::Picked, "A"), out));
    REQUIRE(out.size() == 2);
    CHECK(out[0] == "A"); // sorted
    CHECK(out[1] == "b");
    CHECK_FALSE(LabelsAfterComboEvent({"b"}, MakeEvent(EventKind::Created, "B"), out)); // already set
    CHECK_FALSE(LabelsAfterComboEvent({"b"}, MakeEvent(EventKind::Done), out));
}

TEST_CASE("Suggestion pool already holds every selected label (the old merge pass added nothing)") {
    const std::string current = " Bug ,ui,, Zed";
    const std::vector<std::string> selected = SortAndUniqueLabels(ParseCsv(current));
    std::vector<std::string> pool;
    AppendCsvLabels(pool, current);
    AppendCsvLabels(pool, "bug, other");
    const auto suggestions = SortAndUniqueLabels(std::move(pool));
    for (const auto& label : selected) {
        CHECK(ContainsLabelCaseInsensitive(suggestions, label));
    }
}

TEST_CASE("SuggestedLabels offers the field's own labels and those in use, once each") {
    TrackerField field;
    for (const char* name : {"unused", "bug"}) {
        TrackerFieldOption option;
        option.Id = std::string("id-") + name;
        option.Value = name;
        field.AllowedValueOptions.push_back(option);
    }
    CHECK(TrackerLabelsPure::SuggestedLabels(field, {"zed", "Bug"}) ==
          std::vector<std::string>{"Bug", "unused", "zed"});
    CHECK(TrackerLabelsPure::SuggestedLabels(TrackerField(), {"b", "a"}) == std::vector<std::string>{"a", "b"});
}
