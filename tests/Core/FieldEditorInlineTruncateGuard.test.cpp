#include <doctest/doctest.h>

#include "SpreadsheetState.h"
#include "TicketFieldEditorCommitPolicyPure.h"

#include <cstddef>
#include <cstring>
#include <string>

// DR23 — a duration cell's editor seeds the stored value into a fixed char[512] buffer. When the
// stored value needs the whole buffer its tail is dropped on seed; committing that truncated copy
// would silently overwrite the tracker field. InlineEditLoadedTruncated is ANDed into the commit
// gate to refuse such a commit (the value is preserved) and surface a warning. A text cell edits its
// value whole, at any length, in SpreadsheetState::EditText (last case below).

using TicketFieldEditorCommitPolicyPure::InlineEditLoadedTruncated;
using TicketFieldEditorCommitPolicyPure::SeedRejectedValueIfFits;

namespace {
constexpr std::size_t kInlineBufferCapacity = 512; // == sizeof(SpreadsheetState::EditBuffer)
}

TEST_CASE("InlineEditLoadedTruncated: a value that fits is not truncated -> commits normally") {
    CHECK_FALSE(InlineEditLoadedTruncated(/*originalValueSize=*/0, kInlineBufferCapacity));
    CHECK_FALSE(InlineEditLoadedTruncated(/*originalValueSize=*/10, kInlineBufferCapacity));
    // 511 bytes + the NUL terminator exactly fills the buffer with no loss.
    CHECK_FALSE(InlineEditLoadedTruncated(/*originalValueSize=*/511, kInlineBufferCapacity));
}

TEST_CASE("InlineEditLoadedTruncated: a value at/over capacity dropped its tail -> commit is refused") {
    // 512 bytes cannot coexist with the NUL in a 512-byte buffer: the last byte was dropped.
    CHECK(InlineEditLoadedTruncated(/*originalValueSize=*/512, kInlineBufferCapacity));
    CHECK(InlineEditLoadedTruncated(/*originalValueSize=*/4096, kInlineBufferCapacity));
}

TEST_CASE("InlineEditLoadedTruncated: a zero-capacity buffer never reports truncation (guard)") {
    CHECK_FALSE(InlineEditLoadedTruncated(/*originalValueSize=*/0, /*bufferCapacity=*/0));
    CHECK_FALSE(InlineEditLoadedTruncated(/*originalValueSize=*/100, /*bufferCapacity=*/0));
}

// #2600 — a rejected value is reseeded into the inline editor only when it fits whole. A 600-byte rejected
// value (e.g. a long single-cell paste the tracker refused) used to be snprintf'd in cut short; the truncated
// seed read as a change, so Enter / click-away committed it and dropped the end of the text.
TEST_CASE("SeedRejectedValueIfFits: a 600-byte rejected value is never seeded truncated; the live value stays") {
    char buffer[kInlineBufferCapacity];
    const std::string live = "live value";
    std::memcpy(buffer, live.c_str(), live.size() + 1);
    const std::string rejected(600, 'x');

    CHECK_FALSE(SeedRejectedValueIfFits(rejected.data(), rejected.size(), buffer, sizeof(buffer)));
    CHECK(std::string(buffer) == live);

    // 512 bytes cannot coexist with the NUL either: not seeded.
    const std::string atCapacity(kInlineBufferCapacity, 'y');
    CHECK_FALSE(SeedRejectedValueIfFits(atCapacity.data(), atCapacity.size(), buffer, sizeof(buffer)));
    CHECK(std::string(buffer) == live);
}

TEST_CASE("SeedRejectedValueIfFits: a rejected value that fits is seeded whole") {
    char buffer[kInlineBufferCapacity];
    std::memcpy(buffer, "live", 5);

    const std::string shortValue = "too long for the tracker? no, just invalid";
    CHECK(SeedRejectedValueIfFits(shortValue.data(), shortValue.size(), buffer, sizeof(buffer)));
    CHECK(std::string(buffer) == shortValue);

    const std::string fills(kInlineBufferCapacity - 1, 'z'); // 511 bytes + NUL fills the buffer exactly
    CHECK(SeedRejectedValueIfFits(fills.data(), fills.size(), buffer, sizeof(buffer)));
    CHECK(std::string(buffer) == fills);

    CHECK(SeedRejectedValueIfFits("", 0, buffer, sizeof(buffer)));
    CHECK(std::string(buffer).empty());
}

TEST_CASE("SpreadsheetState: a text cell's edit starts from the whole value, however long") {
    const std::string value(5000, 'v');
    SpreadsheetState state;
    state.StartEditingField("SMAT-1", "summary", value);
    CHECK(state.EditText == value);
    CHECK(state.EditInitialValue == value);
    CHECK(std::strlen(state.EditBuffer) == sizeof(state.EditBuffer) - 1);

    state.StartEditingFieldWithText("SMAT-1", "summary", value, "a");
    CHECK(state.EditText == "a");
    CHECK(state.EditInitialValue == value); // typing the old value back is no change
    state.ClearEditing();
    CHECK(state.EditText.empty());
}
