#include <doctest/doctest.h>

#include "Ui/TextCapPure.h"

#include <string>

// The growing text fields (grid cell editor, worklog description) take any length up to one cap, and an edit that would
// pass it is cut back. These pin which characters go.

using smatchet::textinput::CountCodePoints;
using smatchet::textinput::OverflowCut;
using smatchet::textinput::TextCut;

namespace {
// The text left after the cut for an edit that ended with the caret at `cursor`.
std::string AfterCut(std::string text, std::size_t cursor, std::size_t charsBefore, std::size_t cap) {
    const TextCut cut = OverflowCut(text.data(), text.size(), cursor, charsBefore, cap);
    text.erase(cut.Pos, cut.Count);
    return text;
}
} // namespace

TEST_CASE("OverflowCut: text within the cap stays whole") {
    CHECK(AfterCut("", 0, 0, 5) == "");
    CHECK(AfterCut("abcde", 5, 4, 5) == "abcde");
}

TEST_CASE("OverflowCut: the characters just typed or pasted go, not the end of the text") {
    CHECK(AfterCut("abXYZcd", 5, 4, 5) == "abXcd"); // "XYZ" pasted into "ab|cd"
    CHECK(AfterCut("abcdeX", 6, 5, 5) == "abcde");
}

TEST_CASE("OverflowCut: a caret with too little before it takes the end of the text instead") {
    CHECK(AfterCut("abcdefgh", 1, 5, 5) == "abcde");
}

TEST_CASE("OverflowCut: a value that was already longer keeps its length and cannot grow") {
    CHECK(AfterCut("abcdefgh", 8, 8, 5) == "abcdefgh");
    CHECK(AfterCut("abcdefg", 7, 8, 5) == "abcdefg"); // shortened, still past the cap
    CHECK(AfterCut("abcdefghX", 9, 8, 5) == "abcdefgh");
}

TEST_CASE("OverflowCut: the cap counts characters and never splits one") {
    const std::string accents = u8"éééé";
    CHECK(CountCodePoints(accents.data(), accents.size()) == 4);
    CHECK(AfterCut(accents, accents.size(), 3, 3) == u8"ééé");
    CHECK(AfterCut(accents, accents.size(), 3, 4) == accents); // 8 bytes, 4 characters
}
