#include <doctest/doctest.h>

#include "TrackerOptionDropdown.h"

#include "SmatchetLocalization.h"
#include "TrackerLabelsPure.h"

#include <string>
#include <vector>

using smatchet::dropdown::Item;
using smatchet::dropdown::ItemForOption;
using smatchet::dropdown::ItemsForLabels;
using smatchet::dropdown::ItemsForOptions;
using smatchet::dropdown::LabelsDropdownOptions;
using smatchet::dropdown::OptionPickId;

TEST_CASE("OptionPickId: the Id, else the Value, never empty for a named option") {
    TrackerFieldOption withId;
    withId.Id = "10001";
    withId.Value = "High";
    CHECK(std::string(OptionPickId(withId)) == "10001");

    // An option the tracker returned without an id is picked by its name. Picking it as "" would be
    // read as a field clear.
    TrackerFieldOption nameOnly;
    nameOnly.Value = "Backlog";
    CHECK(std::string(OptionPickId(nameOnly)) == "Backlog");
}

TEST_CASE("ItemForOption: id, label and secondary text come from the option") {
    TrackerFieldOption option;
    option.Id = "acc-1";
    option.Value = "Alice Smith";
    option.SecondaryValue = "alice@example.com";
    const Item item = ItemForOption(option);
    CHECK(std::string(item.Id) == "acc-1");
    CHECK(std::string(item.Label) == "Alice Smith");
    REQUIRE(item.Secondary != nullptr);
    CHECK(std::string(item.Secondary) == "alice@example.com");
    CHECK(item.Tooltip == nullptr);
    CHECK_FALSE(item.Checked);
    CHECK_FALSE(item.Disabled);

    TrackerFieldOption plain;
    plain.Value = "Bug";
    const Item plainItem = ItemForOption(plain);
    CHECK(std::string(plainItem.Id) == "Bug");
    CHECK(plainItem.Secondary == nullptr); // no empty dimmed text beside the label
}

TEST_CASE("ItemForOption: an option the tracker marks disabled is a disabled row") {
    TrackerFieldOption retired;
    retired.Id = "10";
    retired.Value = "Retired";
    retired.Disabled = true;
    CHECK(ItemForOption(retired).Disabled); // every picker built on it skips the row when picking
}

TEST_CASE("ItemsForLabels: id and label are the label, Checked comes from the predicate") {
    const std::vector<std::string> labels = {"bug", "ui"};
    const auto items = ItemsForLabels(labels, [](const char* id) { return std::string(id) == "ui"; });
    REQUIRE(items.size() == 2);
    CHECK(std::string(items[0].Id) == "bug");
    CHECK(std::string(items[0].Label) == "bug");
    CHECK(items[0].Id == labels[0].c_str()); // points into the caller's list, not a copy
    CHECK_FALSE(items[0].Checked);
    CHECK(items[1].Checked);
    CHECK(items[1].Tooltip == nullptr);
}

TEST_CASE("ItemsForOptions: wraps ItemForOption, tooltip optional, Checked from predicate") {
    std::vector<TrackerFieldOption> options(2);
    options[0].Id = "c1";
    options[0].Value = "Core";
    options[0].SecondaryValue = "engine";
    options[1].Value = "UI";
    options[1].Disabled = true;
    const auto checkedC1 = [](const char* id) { return std::string(id) == "c1"; };

    const auto plain = ItemsForOptions(options, false, checkedC1);
    REQUIRE(plain.size() == 2);
    CHECK(std::string(plain[0].Id) == "c1");
    CHECK(plain[0].Checked);
    CHECK(plain[0].Tooltip == nullptr);
    CHECK_FALSE(plain[1].Checked);
    CHECK(plain[1].Disabled);

    const auto tipped = ItemsForOptions(options, true, checkedC1);
    REQUIRE(tipped[0].Tooltip != nullptr);
    CHECK(std::string(tipped[0].Tooltip) == "engine");
    CHECK(tipped[1].Tooltip == nullptr); // no secondary text, no tooltip
}

TEST_CASE("ItemsForLabels: a case-differing selection ticks the row (grid labels rule)") {
    const std::vector<std::string> labels = {"Bug", "ui"};
    const std::vector<std::string> selected = {"bug"};
    const auto items = ItemsForLabels(
        labels, [&selected](const char* id) { return TrackerLabelsPure::ContainsLabelCaseInsensitive(selected, id); });
    CHECK(items[0].Checked);
    CHECK_FALSE(items[1].Checked);
}

TEST_CASE("LabelsDropdownOptions: tick boxes + create + no-labels empty text") {
    const std::string scope = "jira:abc::labels";
    const auto options = LabelsDropdownOptions(scope);
    CHECK(options.MultiSelect);
    CHECK(options.KeepCheckedVisible);
    CHECK(options.AllowCreate);
    CHECK(options.RecentsScope == scope.c_str());
    REQUIRE(options.ClearLabel != nullptr);
    CHECK(std::string(options.ClearLabel) == SmatchetLocalization::T("field.clear_all", "<clear all>"));
    REQUIRE(options.EmptyText != nullptr);
    CHECK(std::string(options.EmptyText) == SmatchetLocalization::T("field.no_labels", "(no labels discovered yet)"));
}

TEST_CASE("SingleSelect / TickBoxes presets") {
    const std::string scope = "s";
    const auto single = smatchet::dropdown::SingleSelect(scope);
    CHECK_FALSE(single.MultiSelect);
    CHECK_FALSE(single.AllowCreate);
    CHECK(single.ClearLabel == nullptr);
    CHECK(single.RecentsScope == scope.c_str());
    const auto ticks = smatchet::dropdown::TickBoxes(scope, "<all>");
    CHECK(ticks.MultiSelect);
    CHECK(ticks.KeepCheckedVisible);
    CHECK_FALSE(ticks.AllowCreate);
    CHECK(std::string(ticks.ClearLabel) == "<all>");
}
