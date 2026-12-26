#include <doctest/doctest.h>

#include "SmatchetLocalization.h"
#include "Ui/BulkPickDropdownPure.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace smatchet::grid::bulk;
using smatchet::dropdown::Event;
using smatchet::dropdown::EventKind;

namespace {

Event Ev(EventKind kind, const std::string& id = std::string()) {
    Event ev;
    ev.Kind = kind;
    ev.Id = id;
    return ev;
}

TrackerFieldOption Opt(const char* id, const char* value, const char* secondary = "", bool disabled = false) {
    TrackerFieldOption option;
    option.Id = id;
    option.Value = value;
    option.SecondaryValue = secondary;
    option.Disabled = disabled;
    return option;
}

// The popup's original ApplyMultiEvent, kept verbatim as the oracle (exact matching for every kind).
void LegacyApply(const Event& ev, std::vector<std::string>& picked, std::vector<std::string>& suggestions,
                 bool& clear) {
    if (ev.Kind == EventKind::Cleared) {
        picked.clear();
        clear = true;
        return;
    }
    if (ev.Kind != EventKind::Picked && ev.Kind != EventKind::Created) {
        return;
    }
    const auto it = std::find(picked.begin(), picked.end(), ev.Id);
    if (it != picked.end()) {
        if (ev.Kind == EventKind::Picked) {
            picked.erase(it);
        }
    } else {
        picked.push_back(ev.Id);
        if (ev.Kind == EventKind::Created &&
            std::find(suggestions.begin(), suggestions.end(), ev.Id) == suggestions.end()) {
            suggestions.push_back(ev.Id);
            suggestions = TrackerLabelsPure::SortAndUniqueLabels(std::move(suggestions));
        }
    }
    clear = false;
}

} // namespace

TEST_CASE("BuildBulkPickItems: labels") {
    const std::vector<std::string> suggestions = {"bug", "ui"};
    const std::vector<std::string> picked = {"ui"};
    const auto items = BuildBulkPickItems(BulkFieldKind::Labels, suggestions, picked, {}, "ignored");
    REQUIRE(items.size() == 2);
    CHECK(std::string(items[0].Id) == "bug");
    CHECK_FALSE(items[0].Checked);
    CHECK(items[1].Checked);
    CHECK(items[1].Tooltip == nullptr);
    // A tracker list that arrives later may spell a ticked label its own way; the row stays ticked.
    const std::vector<std::string> trackersSpelling = {"UI"};
    CHECK(BuildBulkPickItems(BulkFieldKind::Labels, trackersSpelling, picked, {}, "ignored")[0].Checked);
}

TEST_CASE("BuildBulkPickItems: multi-choice has tooltip + exact picked ticks + disabled") {
    const std::vector<TrackerFieldOption> opts = {Opt("1", "Core", "engine"), Opt("2", "core"),
                                                  Opt("3", "Old", "", true)};
    const auto items = BuildBulkPickItems(BulkFieldKind::MultiChoice, {}, {"1"}, opts, "ignored");
    REQUIRE(items.size() == 3);
    CHECK(items[0].Checked);
    CHECK_FALSE(items[1].Checked);
    REQUIRE(items[0].Tooltip != nullptr);
    CHECK(std::string(items[0].Tooltip) == "engine");
    CHECK(items[1].Tooltip == nullptr);
    CHECK(items[2].Disabled);
}

TEST_CASE("BuildBulkPickItems: single choice ticks the common before-value, no tooltip") {
    const std::vector<TrackerFieldOption> opts = {Opt("1", "High", "desc"), Opt("2", "Low", "", true)};
    const auto items = BuildBulkPickItems(BulkFieldKind::SingleChoice, {}, {"1"}, opts, "2");
    REQUIRE(items.size() == 2);
    CHECK_FALSE(items[0].Checked); // picked is ignored for a single choice
    CHECK(items[1].Checked);
    CHECK(items[0].Tooltip == nullptr);
    CHECK(items[1].Disabled);

    const auto none = BuildBulkPickItems(BulkFieldKind::SingleChoice, {}, {}, opts, "");
    CHECK_FALSE(none[0].Checked);
    CHECK_FALSE(none[1].Checked);

    // An option with neither id nor value is never ticked by an empty common value.
    const std::vector<TrackerFieldOption> blank = {Opt("", "")};
    CHECK_FALSE(BuildBulkPickItems(BulkFieldKind::SingleChoice, {}, {}, blank, "")[0].Checked);
}

TEST_CASE("ApplyBulkPickEvent: matches the popup's original handling for every event") {
    const BulkFieldKind kinds[] = {BulkFieldKind::Labels, BulkFieldKind::MultiChoice};
    const EventKind eventKinds[] = {EventKind::None, EventKind::Picked, EventKind::Cleared, EventKind::Created,
                                    EventKind::Done};
    const std::vector<std::vector<std::string>> starts = {{}, {"b"}, {"z", "a"}};
    for (const BulkFieldKind kind : kinds) {
        for (const EventKind eventKind : eventKinds) {
            // A multi-choice picker never offers an 'Add' row (AllowCreate is off), so Created is not reachable there.
            if (kind == BulkFieldKind::MultiChoice && eventKind == EventKind::Created) {
                continue;
            }
            for (const char* id : {"a", "b", "new"}) {
                for (const auto& start : starts) {
                    for (const bool startClear : {false, true}) {
                        std::vector<std::string> expPicked = start, actPicked = start;
                        std::vector<std::string> expSug = {"a", "b", "z"}, actSug = {"a", "b", "z"};
                        bool expClear = startClear, actClear = startClear;
                        const Event ev = Ev(eventKind, id);
                        LegacyApply(ev, expPicked, expSug, expClear);
                        ApplyBulkPickEvent(kind, ev, actPicked, actSug, actClear);
                        CHECK(actPicked == expPicked);
                        CHECK(actSug == expSug);
                        CHECK(actClear == expClear);
                    }
                }
            }
        }
    }
}

TEST_CASE("ApplyBulkPickEvent: named cases") {
    std::vector<std::string> picked, sug = {"bug"};
    bool clear = false;
    ApplyBulkPickEvent(BulkFieldKind::Labels, Ev(EventKind::Cleared), picked, sug, clear);
    CHECK(clear); // set even when nothing was picked
    ApplyBulkPickEvent(BulkFieldKind::Labels, Ev(EventKind::Created, "Zeta"), picked, sug, clear);
    CHECK_FALSE(clear);
    CHECK(picked == std::vector<std::string>{"Zeta"});
    CHECK(sug == std::vector<std::string>{"bug", "Zeta"}); // typed label becomes a row
    ApplyBulkPickEvent(BulkFieldKind::Labels, Ev(EventKind::Created, "Zeta"), picked, sug, clear);
    CHECK(picked.size() == 1); // create of a ticked label is a no-op
    ApplyBulkPickEvent(BulkFieldKind::Labels, Ev(EventKind::Done), picked, sug, clear);
    CHECK(picked.size() == 1);

    // Tick order is kept (not sorted).
    std::vector<std::string> order;
    std::vector<std::string> sug2;
    ApplyBulkPickEvent(BulkFieldKind::Labels, Ev(EventKind::Picked, "z"), order, sug2, clear);
    ApplyBulkPickEvent(BulkFieldKind::Labels, Ev(EventKind::Picked, "a"), order, sug2, clear);
    CHECK(order == std::vector<std::string>{"z", "a"});
}

TEST_CASE("ApplyBulkPickEvent: option ids are exact, labels match case-insensitively") {
    // Two components that differ only by case stay distinct.
    std::vector<std::string> picked, sug;
    bool clear = false;
    ApplyBulkPickEvent(BulkFieldKind::MultiChoice, Ev(EventKind::Picked, "Core"), picked, sug, clear);
    ApplyBulkPickEvent(BulkFieldKind::MultiChoice, Ev(EventKind::Picked, "core"), picked, sug, clear);
    CHECK(picked == std::vector<std::string>{"Core", "core"});

    // The one deliberate difference from the old exact matching, unreachable from the UI (suggestions are unique
    // ignoring case): a case variant of a ticked label toggles it off.
    std::vector<std::string> labels = {"foo"};
    ApplyBulkPickEvent(BulkFieldKind::Labels, Ev(EventKind::Picked, "Foo"), labels, sug, clear);
    CHECK(labels.empty());
}

TEST_CASE("BulkPickOptions: the options matrix") {
    const std::string scope = "jira::f";
    const std::string clearAll = SmatchetLocalization::T("field.clear_all", "<clear all>");
    const std::string clearOne = SmatchetLocalization::T("field.clear", "<clear>");
    const std::string noCommon =
        SmatchetLocalization::T("grid.bulk.no_common_status", "(no status that every selected row can move to)");

    const auto labels = BulkPickOptions(BulkFieldKind::Labels, true, false, false, scope);
    CHECK(labels.MultiSelect);
    CHECK(labels.AllowCreate);
    CHECK(std::string(labels.ClearLabel) == clearAll);
    CHECK(std::string(labels.EmptyText) == SmatchetLocalization::T("field.no_labels", "(no labels discovered yet)"));

    const auto multi = BulkPickOptions(BulkFieldKind::MultiChoice, true, false, false, scope);
    CHECK(multi.MultiSelect);
    CHECK_FALSE(multi.AllowCreate);
    CHECK(std::string(multi.ClearLabel) == clearAll);
    CHECK(multi.EmptyText == nullptr);

    const auto single = BulkPickOptions(BulkFieldKind::SingleChoice, false, false, false, scope);
    CHECK_FALSE(single.MultiSelect);
    CHECK_FALSE(single.AllowCreate);
    CHECK(std::string(single.ClearLabel) == clearOne);
    CHECK(single.RecentsScope == scope.c_str());

    const auto status = BulkPickOptions(BulkFieldKind::SingleChoice, false, true, true, scope);
    CHECK(status.ClearLabel == nullptr); // a status cannot be emptied
    CHECK(std::string(status.EmptyText) == noCommon);

    const auto transitionOnly = BulkPickOptions(BulkFieldKind::SingleChoice, false, false, true, scope);
    CHECK(std::string(transitionOnly.EmptyText) == noCommon);
}
