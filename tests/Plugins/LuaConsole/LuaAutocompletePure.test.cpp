// Bucket-A doctest for the pure Lua console autocomplete logic (audit #105): the identifier prefix, the
// fuzzy ranking, when the popup opens by itself, and what Up/Down/Tab/Enter/Esc do.
// Anchors: Source/Plugins/LuaConsole/LuaAutocompletePure.h.

#include "LuaAutocompletePure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace {

using namespace lua_console_ac;

const std::vector<std::string> kNames = {"tostring",
                                         "tonumber",
                                         "table",
                                         "string",
                                         "ipairs",
                                         "pairs",
                                         "pcall",
                                         "xpcall",
                                         "print",
                                         "local",
                                         "register_global_action"};

FrameInput Typed(const std::string& prefix, double now) {
    FrameInput in;
    in.prefix = prefix;
    in.textChanged = true;
    in.editorFocused = true;
    in.now = now;
    return in;
}

FrameInput Idle(const std::string& prefix, double now) {
    FrameInput in = Typed(prefix, now);
    in.textChanged = false;
    return in;
}

} // namespace

TEST_CASE("IdentifierPrefixBeforeCaret takes the trailing name only") {
    CHECK(IdentifierPrefixBeforeCaret("local x = tos") == "tos");
    CHECK(IdentifierPrefixBeforeCaret("smatchet.ti") == "ti");
    CHECK(IdentifierPrefixBeforeCaret("foo(").empty());
    CHECK(IdentifierPrefixBeforeCaret("").empty());
    CHECK(IdentifierPrefixBeforeCaret("x = 12") == "12"); // a number is returned whole, for IsNamePrefix to reject
    CHECK(IdentifierPrefixBeforeCaret("x = 12ab") == "12ab");
    CHECK(IdentifierPrefixBeforeCaret("x = 0xpc") == "0xpc");
    CHECK(IdentifierPrefixBeforeCaret("_priv_1") == "_priv_1");
    CHECK(IdentifierPrefixBeforeCaret("caf\xC3\xA9").empty()); // non-ASCII ends a name: never split a sequence
}

TEST_CASE("IsNamePrefix rejects a word that starts with a digit") {
    CHECK(IsNamePrefix(""));
    CHECK(IsNamePrefix("to"));
    CHECK(IsNamePrefix("_1"));
    CHECK_FALSE(IsNamePrefix("9"));
    CHECK_FALSE(IsNamePrefix("0xpc"));
}

TEST_CASE("RankCandidates: prefix first, then letters in order, never an unrelated name") {
    const auto r = RankCandidates("to", kNames);
    REQUIRE(r.size() >= 2);
    CHECK(r[0] == "tonumber"); // equal scores sort by name
    CHECK(r[1] == "tostring");
    for (const auto& n : r) {
        CHECK(n.find("to") != std::string::npos); // an exact row exists, so no letters-in-order rows
    }
}

TEST_CASE("RankCandidates: fuzzy letters in order when nothing holds the text as written") {
    const auto r = RankCandidates("tstr", kNames);
    REQUIRE(r.size() == 1);
    CHECK(r[0] == "tostring");
    CHECK(RankCandidates("zzz", kNames).empty());
}

TEST_CASE("RankCandidates is case-insensitive, de-duplicates and skips the exact word") {
    const auto r = RankCandidates("PCA", std::vector<std::string>{"pcall", "pcall", "xpcall"});
    REQUIRE(r.size() == 2);
    CHECK(r[0] == "pcall"); // starts with the text: above the one that merely contains it
    CHECK(r[1] == "xpcall");
    CHECK(RankCandidates("pcall", std::vector<std::string>{"pcall"}).empty());
}

TEST_CASE("RankCandidates: empty prefix lists everything by name; empty names are dropped") {
    const auto r = RankCandidates("", std::vector<std::string>{"b", "", "a", "b"});
    REQUIRE(r.size() == 2);
    CHECK(r[0] == "a");
    CHECK(r[1] == "b");
}

TEST_CASE("RankCandidates is capped") {
    std::vector<std::string> many;
    for (int i = 0; i < 1000; ++i) {
        many.push_back("name" + std::to_string(i));
    }
    CHECK(RankCandidates("name", many).size() == kMaxListedRows);
    CHECK(RankCandidates("", many).size() == kMaxListedRows);
}

TEST_CASE("Advance opens only after two typed characters and the debounce") {
    PopupState s;
    Advance(s, Typed("t", 1.0));
    CHECK_FALSE(s.open);
    Advance(s, Typed("to", 1.1));
    CHECK_FALSE(s.open); // typed, but not settled
    Advance(s, Idle("to", 1.1 + kAutoOpenDebounceSeconds * 0.5));
    CHECK_FALSE(s.open);
    Advance(s, Idle("to", 1.1 + kAutoOpenDebounceSeconds + 0.01));
    CHECK(s.open);
    CHECK_FALSE(s.manual);
}

TEST_CASE("Advance: another keystroke restarts the debounce") {
    PopupState s;
    Advance(s, Typed("to", 1.0));
    Advance(s, Typed("tos", 1.1));
    Advance(s, Idle("tos", 1.0 + kAutoOpenDebounceSeconds + 0.01));
    CHECK_FALSE(s.open); // 0.16 s after the first key, but only 0.06 s after the last
    Advance(s, Idle("tos", 1.1 + kAutoOpenDebounceSeconds + 0.01));
    CHECK(s.open);
}

TEST_CASE("Advance never opens without typing, in an unfocused editor or on a number") {
    PopupState s;
    Advance(s, Idle("to", 5.0)); // e.g. a script load or a click into a word
    Advance(s, Idle("to", 6.0));
    CHECK_FALSE(s.open);
    FrameInput unfocused = Typed("to", 7.0);
    unfocused.editorFocused = false;
    Advance(s, unfocused);
    Advance(s, Idle("to", 8.0));
    CHECK_FALSE(s.open);
    // Through the real prefix scan: inside a hex literal the trailing letters must not open the list.
    const std::string hex = IdentifierPrefixBeforeCaret("x = 0xpc");
    Advance(s, Typed(hex, 9.0));
    Advance(s, Idle(hex, 10.0));
    CHECK_FALSE(s.open);
}

TEST_CASE("Advance closes when the word ends, the caret moves, or focus leaves") {
    PopupState s;
    Advance(s, Typed("to", 1.0));
    Advance(s, Idle("to", 2.0));
    REQUIRE(s.open);
    Advance(s, Typed("t", 2.1)); // backspaced below two characters
    CHECK_FALSE(s.open);

    Advance(s, Typed("to", 3.0));
    Advance(s, Idle("to", 4.0));
    REQUIRE(s.open);
    FrameInput moved = Idle("to", 4.1);
    moved.caretMovedOnly = true;
    Advance(s, moved);
    CHECK_FALSE(s.open);

    Advance(s, Typed("to", 5.0));
    Advance(s, Idle("to", 6.0));
    REQUIRE(s.open);
    FrameInput blurred = Idle("to", 6.1);
    blurred.editorFocused = false;
    Advance(s, blurred);
    CHECK_FALSE(s.open);
}

TEST_CASE("Advance: a dismissed popup stays shut for the rest of the word, then re-arms") {
    PopupState s;
    Advance(s, Typed("to", 1.0));
    Advance(s, Idle("to", 2.0));
    REQUIRE(s.open);
    Dismiss(s);
    CHECK_FALSE(s.open);
    Advance(s, Typed("tos", 3.0));
    Advance(s, Idle("tos", 4.0));
    CHECK_FALSE(s.open);
    Advance(s, Typed("", 5.0)); // the word ended
    Advance(s, Typed("pa", 6.0));
    Advance(s, Idle("pa", 7.0));
    CHECK(s.open);
}

TEST_CASE("Advance: Ctrl+Space opens at once, even for an empty prefix, and stays open") {
    PopupState s;
    FrameInput m = Idle("", 1.0);
    m.manualRequest = true;
    Advance(s, m);
    CHECK(s.open);
    CHECK(s.manual);
    Advance(s, Typed("t", 1.1));
    CHECK(s.open); // one character is enough once asked for
    Advance(s, Typed("", 1.2));
    CHECK(s.open); // an empty prefix is still a name position
    Advance(s, Typed(IdentifierPrefixBeforeCaret("x = 9"), 1.3));
    CHECK_FALSE(s.open); // a number is not a name
}

TEST_CASE("Advance: after Esc, moving the caret re-arms auto-open for the next word") {
    PopupState s;
    Advance(s, Typed("to", 1.0));
    Advance(s, Idle("to", 2.0));
    REQUIRE(s.open);
    Dismiss(s);
    FrameInput moved = Idle("pairs_lo", 3.0); // clicked into another word
    moved.caretMovedOnly = true;
    Advance(s, moved);
    CHECK_FALSE(s.dismissed);
    Advance(s, Typed("pairs_loc", 4.0));
    Advance(s, Idle("pairs_loc", 5.0));
    CHECK(s.open);
}

TEST_CASE("Advance resets the highlight when the prefix changes") {
    PopupState s;
    FrameInput m = Idle("to", 1.0);
    m.manualRequest = true;
    Advance(s, m);
    s.selected = 3;
    s.navigated = true;
    Advance(s, Idle("to", 1.1));
    CHECK(s.selected == 3);
    Advance(s, Typed("tos", 1.2));
    CHECK(s.selected == 0);
    CHECK_FALSE(s.navigated);
}

TEST_CASE("ResolveKeys: Down and Up wrap and mark the list as navigated") {
    KeyInput k;
    k.down = true;
    KeyOutcome o = ResolveKeys(3, 2, false, k);
    CHECK(o.action == KeyAction::Move);
    CHECK(o.selected == 0);
    CHECK(o.navigated);
    CHECK(o.consumeKeys);
    k = KeyInput();
    k.up = true;
    o = ResolveKeys(3, 0, false, k);
    CHECK(o.selected == 2);
    k.down = true; // both at once cancel out and do nothing
    o = ResolveKeys(3, 1, false, k);
    CHECK(o.action == KeyAction::None);
    CHECK_FALSE(o.consumeKeys);
}

TEST_CASE("ResolveKeys: Tab always accepts, Enter only after navigating") {
    KeyInput tab;
    tab.tab = true;
    KeyOutcome o = ResolveKeys(4, 1, false, tab);
    CHECK(o.action == KeyAction::Accept);
    CHECK(o.selected == 1);
    CHECK(o.consumeKeys);

    KeyInput enter;
    enter.enter = true;
    o = ResolveKeys(4, 0, false, enter);
    CHECK(o.action == KeyAction::None); // a plain Enter is a new line
    CHECK_FALSE(o.consumeKeys);
    o = ResolveKeys(4, 2, true, enter);
    CHECK(o.action == KeyAction::Accept);
    CHECK(o.selected == 2);
}

TEST_CASE("ResolveKeys: Esc dismisses, with or without rows; other keys need rows") {
    KeyInput esc;
    esc.esc = true;
    CHECK(ResolveKeys(3, 0, false, esc).action == KeyAction::Dismiss);
    CHECK(ResolveKeys(0, 0, false, esc).action == KeyAction::Dismiss);
    KeyInput tab;
    tab.tab = true;
    const KeyOutcome none = ResolveKeys(0, 0, false, tab);
    CHECK(none.action == KeyAction::None);
    CHECK_FALSE(none.consumeKeys);
}

TEST_CASE("ResolveKeys clamps a stale highlight") {
    KeyInput tab;
    tab.tab = true;
    CHECK(ResolveKeys(2, 9, false, tab).selected == 1);
    CHECK(ResolveKeys(2, -4, false, tab).selected == 0);
}
