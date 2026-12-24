// The new-issue row's draft as it is sent (Ui/NewIssueDraftPure.h): kept texts no column shows (#3180), and the parent
// across a second Create (#3254).
#include <doctest/doctest.h>

#include "Ui/NewIssueDraftPure.h"

#include <string>
#include <unordered_map>
#include <vector>

using smatchet::newissue::ApplyUndrawnKeptTexts;
using smatchet::newissue::MapParentCell;

namespace {

std::vector<char> Buffer(const std::string& text) {
    std::vector<char> buf(text.begin(), text.end());
    buf.push_back('\0');
    return buf;
}

} // namespace

TEST_CASE("NewIssueDraftPure: a kept text without a column replaces the inherited value (#3180)") {
    IssueDraft draft;
    draft.FieldValues["description"] = "another ticket's description";
    draft.FieldValues["summary"] = "typed in the box";
    const std::unordered_map<std::string, std::string> kept = {
        {"description", "what the user typed"}, {"environment", "Linux"}, {"summary", "older kept summary"}};
    const std::unordered_map<std::string, std::vector<char>> drawn = {{"summary", Buffer("typed in the box")}};

    ApplyUndrawnKeptTexts(draft, kept, drawn);

    CHECK(draft.FieldValues["description"] == "what the user typed");
    CHECK(draft.FieldValues["environment"] == "Linux");
    CHECK(draft.FieldValues["summary"] == "typed in the box"); // the drawn box wins
    CHECK(kept.size() == 3u);                                  // a failed create still has it
}

TEST_CASE("NewIssueDraftPure: an allocated but empty buffer does not hide a kept text") {
    IssueDraft draft;
    const std::unordered_map<std::string, std::string> kept = {{"environment", "Linux"}};
    const std::unordered_map<std::string, std::vector<char>> drawn = {{"environment", std::vector<char>()}};
    ApplyUndrawnKeptTexts(draft, kept, drawn);
    CHECK(draft.FieldValues["environment"] == "Linux");
}

TEST_CASE("NewIssueDraftPure: the parent cell becomes the parent key") {
    IssueDraft draft;
    draft.ParentKey = "OLD-1";
    draft.FieldValues["parent"] = "PROJ-7 - Some epic";
    MapParentCell(draft);
    CHECK(draft.ParentKey == "PROJ-7");
    CHECK(draft.FieldValues.count("parent") == 0);
}

TEST_CASE("NewIssueDraftPure: an emptied parent cell clears the parent") {
    IssueDraft draft;
    draft.ParentKey = "PROJ-7";
    draft.FieldValues["parent"] = "";
    MapParentCell(draft);
    CHECK(draft.ParentKey.empty());
    CHECK(draft.FieldValues.count("parent") == 0);
}

TEST_CASE("NewIssueDraftPure: every Create of one row sends the same parent (#3254)") {
    IssueDraft row; // "Open as draft" of a failed sub-task, in a view without a Parent column
    row.ParentKey = "PROJ-7";
    row.FieldValues["parent"] = "PROJ-7";
    for (int create = 0; create < 2; ++create) {
        IssueDraft sent = row;
        MapParentCell(sent);
        CHECK(sent.ParentKey == "PROJ-7");
        CHECK(sent.FieldValues.count("parent") == 0);
    }
    MapParentCell(row); // the mapping run twice on one draft keeps it too
    MapParentCell(row);
    CHECK(row.ParentKey == "PROJ-7");
}
