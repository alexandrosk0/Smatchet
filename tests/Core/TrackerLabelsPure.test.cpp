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

// #2889: the open labels combo asks for its suggestions on every frame.
TEST_CASE("SnapshotLabelPool: walks the tickets once per snapshot") {
    const auto ticketWith = [](const std::string& labels) {
        CachedTicket t;
        t.fieldValues["labels"] = labels;
        return t;
    };
    TrackerLabelsPure::SnapshotLabelPool pool;
    auto tickets = std::make_shared<const std::vector<CachedTicket>>(
        std::vector<CachedTicket>{ticketWith("beta, alpha"), ticketWith("Beta"), ticketWith(""), CachedTicket{}});

    CHECK(pool.SuggestionsFor(tickets, "alpha") == std::vector<std::string>{"alpha", "Beta"});
    CHECK(pool.SuggestionsFor(tickets, "gamma, aaa") == std::vector<std::string>{"aaa", "alpha", "Beta", "gamma"});
    CHECK(pool.SuggestionsFor(tickets, "") == std::vector<std::string>{"alpha", "Beta"}); // nothing leaked in
    CHECK(pool.RebuildCount() == 1);

    tickets = std::make_shared<const std::vector<CachedTicket>>(std::vector<CachedTicket>{ticketWith("delta")});
    CHECK(pool.SuggestionsFor(tickets, "") == std::vector<std::string>{"delta"});
    CHECK(pool.RebuildCount() == 2);
    CHECK(pool.SuggestionsFor(nullptr, "x, x") == std::vector<std::string>{"x"});
}

// #2951: labels are edited as comma-joined text, so "bug, urgent" comes back as two labels.
TEST_CASE("RejoinCurrentLabels: a comma label the issue holds survives an edit of another label") {
    using TrackerLabelsPure::RejoinCurrentLabels;
    typedef std::vector<std::string> Labels;
    std::string unclear;

    SUBCASE("untouched parts become the label again") {
        Labels intended{"bug", "new", "urgent"};
        CHECK(RejoinCurrentLabels({"bug, urgent"}, intended, unclear));
        CHECK(intended == Labels{"new", "bug, urgent"});
    }
    SUBCASE("a part that is also a label of its own stays") {
        Labels intended{"bug", "urgent"};
        CHECK(RejoinCurrentLabels({"bug, urgent", "bug"}, intended, unclear));
        CHECK(intended == Labels{"bug", "bug, urgent"});
    }
    SUBCASE("two comma labels can share a part") {
        Labels intended{"a", "b", "c"};
        CHECK(RejoinCurrentLabels({"a, b", "b, c"}, intended, unclear));
        CHECK(intended == Labels{"a, b", "b, c"});
    }
    SUBCASE("no part left: the label was removed") {
        Labels intended{"new"};
        CHECK(RejoinCurrentLabels({"bug, urgent"}, intended, unclear));
        CHECK(intended == Labels{"new"});
    }
    SUBCASE("only some parts left is refused") {
        Labels intended{"bug"};
        CHECK_FALSE(RejoinCurrentLabels({"bug, urgent"}, intended, unclear));
        CHECK(unclear == "bug, urgent");
    }
    SUBCASE("a part that is gone and was a label of its own makes the edit unclear") {
        Labels intended{"bug"};
        CHECK_FALSE(RejoinCurrentLabels({"bug, urgent", "bug", "urgent"}, intended, unclear));
        CHECK(unclear == "bug, urgent");
    }
    SUBCASE("exactly the parts that are labels of their own are left: the comma label was removed") {
        Labels intended{"bug"};
        CHECK(RejoinCurrentLabels({"bug, urgent", "bug"}, intended, unclear));
        CHECK(intended == Labels{"bug"});
    }
    SUBCASE("a kept part gets the issue's own spelling back") {
        Labels intended{"Bug", "new", "urgent"}; // the editor folds "bug" and "Bug"
        CHECK(RejoinCurrentLabels({"bug", "Bug, urgent"}, intended, unclear));
        CHECK(intended == Labels{"bug", "new", "Bug, urgent"});
    }
    SUBCASE("a set that already names the label whole is left alone") {
        Labels intended{"bug, urgent", "bug"};
        CHECK(RejoinCurrentLabels({"bug, urgent"}, intended, unclear));
        CHECK(intended == Labels{"bug, urgent", "bug"});
    }
    SUBCASE("labels without a comma are untouched") {
        Labels intended{"bug", "urgent"};
        CHECK(RejoinCurrentLabels({"bug"}, intended, unclear));
        CHECK(intended == Labels{"bug", "urgent"});
    }
}

TEST_CASE("RejoinKnownLabels: the catalog decides when the issue's own labels are not read") {
    using TrackerLabelsPure::RejoinKnownLabels;
    typedef std::vector<std::string> Labels;
    std::string unclear;

    Labels intended{"bug", "new", "urgent"};
    CHECK(RejoinKnownLabels({"bug, urgent", "new"}, intended, unclear));
    CHECK(intended == Labels{"new", "bug, urgent"});

    Labels onePart{"bug", "urgent"}; // "bug" is a label too: it may be meant as well, or not
    CHECK_FALSE(RejoinKnownLabels({"bug", "bug, urgent"}, onePart, unclear));
    CHECK(unclear == "bug, urgent");

    Labels both{"bug", "urgent"};
    CHECK_FALSE(RejoinKnownLabels({"bug", "urgent", "bug, urgent"}, both, unclear));
    CHECK(unclear == "bug, urgent");

    Labels plain{"bug"};
    CHECK(RejoinKnownLabels({"bug", "bug, urgent"}, plain, unclear));
    CHECK(plain == Labels{"bug"});
}

TEST_CASE("EditCutsKnownLabel: an edit that keeps only some parts of a comma label the issue held") {
    using TrackerLabelsPure::EditCutsKnownLabel;
    std::string unclear;
    CHECK(EditCutsKnownLabel({"bug, urgent", "urgent"}, {"bug", "urgent"}, {"urgent"}, unclear));
    CHECK(unclear == "bug, urgent");
    CHECK_FALSE(EditCutsKnownLabel({"bug, urgent"}, {"bug", "urgent"}, {"bug", "new", "urgent"}, unclear));
    CHECK_FALSE(EditCutsKnownLabel({"bug, urgent"}, {"bug", "urgent"}, {"new"}, unclear));
    CHECK_FALSE(EditCutsKnownLabel({"bug, urgent", "urgent"}, {"urgent"}, {"urgent", "new"}, unclear));
}
