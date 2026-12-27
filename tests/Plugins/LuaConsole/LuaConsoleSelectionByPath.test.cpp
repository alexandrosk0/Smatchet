// Bucket-A doctest for DR11: the LuaConsole script selection is tracked by
// path/name identity rather than by list index, so a background RefreshScriptList
// re-sort (every ~0.35s) can never retarget a save at an unrelated file.
//
// Exercises the pure, ImGui-free resolver
// `lua_console_detail::ResolveSelectedScriptIndex` in isolation, mirroring the
// three invariants from the plugin's `SyncSelectionToList`:
//   - selection survives insert/delete/reorder (index re-derived from the name);
//   - a missing tracked name resolves to -1 (caller clears, never clobbers);
//   - an empty selection resolves to -1.
//
// Anchors: Source/Plugins/LuaConsole/LuaConsolePlugin_detail.h,
//          Source/Plugins/LuaConsole/LuaConsolePlugin.cpp (SaveCurrentScript).

#include "LuaConsolePlugin_detail.h"
#include "ShownTextTracker.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace {

using lua_console_detail::ResolveSelectedScriptIndex;

// Mirror of LuaConsolePlugin::SyncSelectionToList so the test asserts the full
// caller policy (default-to-first vs clear) that guards against DR11, not just
// the resolver in isolation.
void SyncSelection(const std::vector<std::string>& list, std::string& name, int& index) {
    const int resolved = ResolveSelectedScriptIndex(list, name);
    if (resolved >= 0) {
        index = resolved;
        return;
    }
    if (name.empty() && !list.empty()) {
        index = 0;
        name = list.front();
        return;
    }
    index = -1;
    name.clear();
}

} // namespace

TEST_CASE("ResolveSelectedScriptIndex finds the tracked name") {
    const std::vector<std::string> list = {"Automation.lua", "RunLua.lua", "SmatchetHooks.lua"};
    CHECK(ResolveSelectedScriptIndex(list, "Automation.lua") == 0);
    CHECK(ResolveSelectedScriptIndex(list, "RunLua.lua") == 1);
    CHECK(ResolveSelectedScriptIndex(list, "SmatchetHooks.lua") == 2);
}

TEST_CASE("ResolveSelectedScriptIndex returns -1 for empty or missing names") {
    const std::vector<std::string> list = {"a.lua", "b.lua"};
    CHECK(ResolveSelectedScriptIndex(list, "") == -1);
    CHECK(ResolveSelectedScriptIndex(list, "gone.lua") == -1);
    CHECK(ResolveSelectedScriptIndex({}, "a.lua") == -1);
}

TEST_CASE("DR11: selection index follows the tracked file across an insert re-sort") {
    // User is editing "m.lua" (index 1). A new file "b.lua" appears and the list
    // re-sorts, shifting "m.lua" to index 2. An index-based selection would now
    // point at "z.lua" and a save would clobber it; name tracking re-resolves.
    std::string name = "m.lua";
    int index = 1;
    std::vector<std::string> list = {"a.lua", "m.lua", "z.lua"};
    SyncSelection(list, name, index);
    REQUIRE(index == 1);

    list = {"a.lua", "b.lua", "m.lua", "z.lua"}; // re-sorted after insert
    SyncSelection(list, name, index);
    CHECK(name == "m.lua"); // identity preserved
    CHECK(index == 2);      // index re-derived, not stale
}

TEST_CASE("DR11: selection index follows the tracked file across a delete re-sort") {
    std::string name = "m.lua";
    int index = 2;
    std::vector<std::string> list = {"a.lua", "b.lua", "m.lua", "z.lua"};
    SyncSelection(list, name, index);
    REQUIRE(index == 2);

    list = {"a.lua", "m.lua", "z.lua"}; // "b.lua" removed, list re-sorted
    SyncSelection(list, name, index);
    CHECK(name == "m.lua");
    CHECK(index == 1);
}

TEST_CASE("DR11: a vanished tracked file clears the selection instead of clobbering") {
    // The edited file disappears from the list. The selection must clear (index
    // -1, empty name) so a subsequent save has no target and cannot overwrite the
    // unrelated file that now sits at the old index.
    std::string name = "m.lua";
    int index = 1;
    std::vector<std::string> list = {"a.lua", "z.lua"}; // "m.lua" gone
    SyncSelection(list, name, index);
    CHECK(index == -1);
    CHECK(name.empty());
}

TEST_CASE("DR11: an unset selection defaults to the first entry, not a clear") {
    std::string name; // never selected
    int index = -1;
    const std::vector<std::string> list = {"a.lua", "b.lua"};
    SyncSelection(list, name, index);
    CHECK(index == 0);
    CHECK(name == "a.lua");
}

// --- #2042: buffer provenance, the hole DR11's identity tracking does NOT cover ----------------
//
// DR11 anchored the SELECTION to a file across a background re-sort. #2042 is the complementary
// gap: the editor BUFFER can stop corresponding to the selection entirely. When an async script
// read is dropped by PollScriptLoad's name-mismatch bail, the editor is left holding the blank
// placeholder with diskSnapshot_ re-baselined onto it, no read in flight and no refusal latched —
// and a later SyncSelectionToList auto-selects an unrelated script, so Save truncates a real file.
//
// These exercise the production predicate LuaConsolePlugin::SaveCurrentScript calls, not a copy of
// it. LuaConsolePlugin.cpp is ImGui-bound and outside the Linux compile lane, which is exactly why
// the decision was extracted into the pure header.

using lua_console_detail::EditorBufferMatchesSelection;

TEST_CASE("#2042: a buffer loaded for the selected script may be saved") {
    CHECK(EditorBufferMatchesSelection("m.lua", "m.lua"));
}

TEST_CASE("#2042: the blank in-flight placeholder is never saveable") {
    // StartLoadSelectedScriptIntoEditor blanks the editor and clears the provenance before kicking
    // the read; until PollScriptLoad lands a body, no write may be issued.
    CHECK_FALSE(EditorBufferMatchesSelection("", "m.lua"));
}

TEST_CASE("#2042: the reported sequence — dropped read then auto-selected script — cannot save") {
    // 1. Select A -> read kicked, editor blanked, provenance cleared.
    std::string editorContentName;
    std::string selected = "A.lua";
    CHECK_FALSE(EditorBufferMatchesSelection(editorContentName, selected));

    // 2/3. A vanishes from disk; SyncSelectionToList clears the selection and the in-flight result
    //      for A is dropped by the name-mismatch bail (provenance stays empty).
    selected.clear();
    CHECK_FALSE(EditorBufferMatchesSelection(editorContentName, selected));

    // 4. A later tick auto-selects the first script, B — an unrelated, intact file.
    selected = "B.lua";
    // 5. Save must refuse: the blank buffer never loaded B. This is the truncation in the issue.
    CHECK_FALSE(EditorBufferMatchesSelection(editorContentName, selected));

    // Reselecting B kicks a read that actually lands, which arms the buffer for B and only B.
    editorContentName = "B.lua";
    CHECK(EditorBufferMatchesSelection(editorContentName, selected));
}

TEST_CASE("#2042: a stale buffer is never written to a different selection") {
    // The editor still holds A's text while the selection has moved to B (a retarget that raced the
    // editor). Writing here would overwrite B with A's contents — the DR11 failure mode arriving
    // through the buffer rather than through the index.
    CHECK_FALSE(EditorBufferMatchesSelection("A.lua", "B.lua"));
}

TEST_CASE("#2042: an empty selection is never a save target, whatever the buffer holds") {
    CHECK_FALSE(EditorBufferMatchesSelection("A.lua", ""));
    CHECK_FALSE(EditorBufferMatchesSelection("", ""));
}

using lua_console_detail::ApproveClick;
using lua_console_detail::ApproveEditorState;
using lua_console_detail::DecideApproveClick;
using lua_console_detail::EditorTextForScript;
using smatchet::lua_consent::EditorScriptVersion;
using smatchet::lua_consent::VersionToApprove;

TEST_CASE("Approve and run approves only the text the editor shows (#2901)") {
    ApproveEditorState editor;
    editor.selectedName = "m.lua";
    editor.contentName = "m.lua";
    editor.loadedSha = "sha-of-raw-file";
    editor.shownAtPress = true;
    EditorScriptVersion v;

    SUBCASE("loaded: the fingerprint of the raw file") {
        CHECK(DecideApproveClick("m.lua", editor, "editor text", v) == ApproveClick::Send);
        CHECK(VersionToApprove(v, "held-back") == "sha-of-raw-file");
        CHECK(v.SavedBytes.empty());
    }
    SUBCASE("saved since: the bytes Save wrote replace the loaded fingerprint") {
        editor.savedSinceLoad = true;
        CHECK(DecideApproveClick("m.lua", editor, "saved text", v) == ApproveClick::Send);
        CHECK(VersionToApprove(v, "held-back") == smatchet::lua_consent::FingerprintLuaScript("saved text"));
    }
    SUBCASE("no file was read: an empty fingerprint, not the held-back version") {
        editor.loadedSha.clear();
        CHECK(DecideApproveClick("m.lua", editor, "-- New file", v) == ApproveClick::Send);
        CHECK(VersionToApprove(v, "held-back").empty());
    }
    SUBCASE("unsaved edits are refused, also when the selection moved off the text on screen") {
        editor.unsavedEdits = true;
        CHECK(DecideApproveClick("m.lua", editor, "", v) == ApproveClick::UnsavedEdits);
        editor.selectedName.clear();
        CHECK(DecideApproveClick("m.lua", editor, "", v) == ApproveClick::UnsavedEdits);
    }
    SUBCASE("picked but blank: refused, never the held-back version") {
        editor.contentName.clear();
        editor.loadedSha.clear();
        editor.loadInFlight = true;
        CHECK(DecideApproveClick("m.lua", editor, "", v) == ApproveClick::StillLoading);
        editor.loadInFlight = false; // the read failed
        CHECK(DecideApproveClick("m.lua", editor, "", v) == ApproveClick::NotReadable);
    }
    SUBCASE("the text was not on screen yet when the button went down: refused") {
        editor.shownAtPress = false;
        CHECK(DecideApproveClick("m.lua", editor, "", v) == ApproveClick::NotShown);
        CHECK(v.Source == EditorScriptVersion::Kind::NotOpen);
        CHECK(DecideApproveClick("other.lua", editor, "", v) == ApproveClick::Send); // not about that script's text
    }
    SUBCASE("another script open: the held-back version decides, whatever that script's state") {
        editor.unsavedEdits = true;
        editor.loadInFlight = true;
        CHECK(DecideApproveClick("other.lua", editor, "text", v) == ApproveClick::Send);
        CHECK(v.Source == EditorScriptVersion::Kind::NotOpen);
        CHECK(VersionToApprove(v, "held-back") == "held-back");
    }
    SUBCASE("a name in another case: the worker learns which file the editor shows") {
        editor.selectedName = "M.LUA";
        editor.contentName = "M.LUA";
        CHECK(DecideApproveClick("m.lua", editor, "", v) == ApproveClick::Send);
        CHECK(v.ScriptName == "M.LUA");
        CHECK(VersionToApprove(v, "held-back") == "sha-of-raw-file");
    }
}

TEST_CASE("Saving a script reports a write that failed") {
    std::string err;
    CHECK_FALSE(lua_console_detail::WriteFileAll("no_such_directory/a.lua", "x", err));
    CHECK(err.find("Could not write") != std::string::npos);
#if defined(__linux__)
    // Every write to /dev/full fails as on a full disk. A short text fails only when close() flushes it.
    CHECK_FALSE(lua_console_detail::WriteFileAll("/dev/full", "print('x')", err));
    CHECK(err.find("Write failed") != std::string::npos);
#endif
}

namespace {
std::string Shown(const std::string& raw) {
    bool hasEscapes = false;
    return EditorTextForScript(raw, hasEscapes);
}
bool ShownWithEscapes(const std::string& raw) {
    bool hasEscapes = false;
    (void)EditorTextForScript(raw, hasEscapes);
    return hasEscapes;
}
} // namespace

TEST_CASE("The file list shows the whole script name") {
    using lua_console_detail::ScriptPickerLabel;
    CHECK(ScriptPickerLabel("a.lua") == "a.lua");
    CHECK(ScriptPickerLabel("c#.lua") == "c#.lua");
    CHECK(ScriptPickerLabel("a b.lua") == "a b.lua");
    CHECK(ScriptPickerLabel("a.lua##b.lua") == "a.lua#\\x23b.lua");
    CHECK(ScriptPickerLabel("###a.lua") == "#\\x23\\x23a.lua");
    CHECK(ScriptPickerLabel("a.lua   b.lua") == "a.lua \\x20\\x20b.lua");
    CHECK(ScriptPickerLabel("a\r.lua") == "a\\x0D.lua");
    CHECK(ScriptPickerLabel("#\\x23.lua") == "#\\x5Cx23.lua"); // not the label of "##.lua"
    CHECK(ScriptPickerLabel("").empty());
}

TEST_CASE("The editor shows a line break wherever Lua ends a line") {
    CHECK(Shown("-- note\rrun()") == "-- note\nrun()");
    CHECK(Shown("a\r\nb\n") == "a\nb\n");
    CHECK(Shown("a\n\rb\n\r\nc") == "a\nb\n\nc"); // "\n\r" is one line end too
    CHECK(Shown("a\r\rb\r") == "a\n\nb\n");
    CHECK(Shown("a\n\r\rb") == "a\n\nb");
    CHECK(Shown("a\r\n\rb") == "a\n\nb");
    CHECK(Shown("").empty());
    CHECK_FALSE(ShownWithEscapes("a\r\nb\rc\td"));
}

TEST_CASE("The first line the loader skips ends in the editor where the loader ends it") {
    using smatchet::lua_consent::LuaChunkTextForLoad;
    for (const std::string bom : {"", "\xEF\xBB\xBF"}) {
        const std::string raw = bom + "#one\rtwo\r\nthree\rfour";
        CHECK(Shown(raw) == bom + "#one\\x0Dtwo\nthree\nfour");
        CHECK(ShownWithEscapes(raw));
        CHECK(LuaChunkTextForLoad(raw) == "\nthree\rfour"); // the text Lua gets starts at the same line end
        CHECK_FALSE(ShownWithEscapes(bom + "#one\r\ntwo\rthree"));
        CHECK(Shown(bom + "#one\r") == bom + "#one\\x0D"); // no '\n' at all: the loader skips everything
        CHECK(LuaChunkTextForLoad(bom + "#one\r").empty());
    }
    CHECK(Shown("-- #one\rtwo") == "-- #one\ntwo"); // not a skipped line
}

TEST_CASE("Valid UTF-8 reaches the editor unchanged") {
    const char* const valid[] = {
        "\xC3\xA9 \xCE\xB1",                      // two bytes: e acute, alpha
        "\xE2\x82\xAC \xE0\xA0\x80 \xED\x9F\xBF", // three bytes: euro sign, U+0800, U+D7FF
        "\xF0\x9F\x98\x80 \xF0\x90\x80\x80",      // four bytes: an emoji, U+10000
        "\xF4\x8F\xBF\xBF \xC2\x80",              // U+10FFFF, U+0080
        "\xEF\xBB\xBF-- BOM",
    };
    for (const char* text : valid) {
        CAPTURE(text);
        CHECK(Shown(text) == text);
        CHECK_FALSE(ShownWithEscapes(text));
    }
}

TEST_CASE("Bytes the editor cannot draw are shown as escapes, and nothing after them is lost") {
    struct Case {
        std::string raw;
        const char* shown;
    };
    const Case cases[] = {
        {std::string("a\0b", 3), "a\\x00b"},
        {"a\x01\x08\tb", "a\\x01\\x08\tb"}, // control characters, but not the tab
        {"\x0B\x0C\x1B[0m\x1F\x7F", "\\x0B\\x0C\\x1B[0m\\x1F\\x7F"},
        {"\xF0xyz", "\\xF0xyz"},                        // lead byte with no continuation
        {"\xE2\x82x", "\\xE2\\x82x"},                   // cut short in the line
        {"ab\xE0", "ab\\xE0"},                          // cut short at the end of the file
        {"\xF0\x9F\nx", "\\xF0\\x9F\nx"},               // cut short at the end of a line
        {"\x80 \xBF", "\\x80 \\xBF"},                   // stray continuation
        {"\xC0\xAF \xC1\xBF", "\\xC0\\xAF \\xC1\\xBF"}, // overlong, two bytes
        {"\xE0\x80\xAF", "\\xE0\\x80\\xAF"},            // overlong, three bytes
        {"\xF0\x8F\xBF\xBF", "\\xF0\\x8F\\xBF\\xBF"},   // overlong, four bytes
        {"\xED\xA0\x80", "\\xED\\xA0\\x80"},            // surrogate
        {"\xF4\x90\x80\x80", "\\xF4\\x90\\x80\\x80"},   // past U+10FFFF
        {"\xF8\xFF", "\\xF8\\xFF"},                     // never valid
        {"caf\xE9 \xC3\xA9", "caf\\xE9 \xC3\xA9"},      // Latin-1 next to valid UTF-8
    };
    for (const Case& c : cases) {
        CAPTURE(c.shown);
        CHECK(Shown(c.raw) == c.shown);
        CHECK(ShownWithEscapes(c.raw));
    }
}

TEST_CASE("Only text drawn before the button went down counts as shown at the press") {
    lua_console_detail::ShownTextTracker shown;
    CHECK_FALSE(shown.ShownAtPress());
    shown.OnTextReplaced(); // the load blanked the editor
    shown.OnTextDrawn(true);
    shown.OnPress();
    shown.OnTextReplaced(); // the text landed while the button was held
    shown.OnTextDrawn(true);
    CHECK_FALSE(shown.ShownAtPress());

    shown.OnPress(); // a new press, with the text on screen
    CHECK(shown.ShownAtPress());

    shown.OnTextReplaced(); // landed in the frame of the press, before the editor was drawn
    shown.OnPress();
    shown.OnTextDrawn(true);
    CHECK_FALSE(shown.ShownAtPress());

    shown.OnTextReplaced();
    CHECK_FALSE(shown.OnTextDrawn(false)); // the pane clipped the editor away
    shown.OnPress();
    CHECK_FALSE(shown.ShownAtPress());
    CHECK(shown.OnTextDrawn(true)); // the first time this text is visible
    CHECK_FALSE(shown.OnTextDrawn(true));
    shown.OnTextDrawn(false); // scrolled away after it was seen
    shown.OnPress();
    CHECK(shown.ShownAtPress());
}
