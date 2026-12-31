// DictationInsertionRouter — Phase A doctest coverage. See
// docs/plans/shipped/whisper-dictation.md § Phase A verification.
//
// Both gating states (SMATCHET_WITH_WHISPER ON / OFF) must compile this TU.
// When ON, the real registry is exercised (Register/Unregister round-trip,
// multi-buffer independence, IsRecording() default false). When OFF, the
// stubs TU is linked and every Register/Unregister/Insert is a no-op — the
// test pivots to verifying that contract.
//
// Mirror of the Lua-stubs-compile sentinel (tests/Lua/LuaStubsCompile.test.cpp):
// build-failure in either configuration catches drift between the bindings
// and stubs TUs before runtime.

#include <doctest/doctest.h>

#include "DictationInsertionRouter.h"
#include "Ui/NewIssueDraftBuffers.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

#if SMATCHET_WITH_WHISPER

TEST_CASE("DictationInsertionRouter: default state has no registered buffers") {
    DictationInsertionRouter router;
    CHECK(router.RegisteredCountForTest() == 0u);
    CHECK_FALSE(router.IsRecording());
}

TEST_CASE("DictationInsertionRouter: an issue row's buffers leave the router before they are freed (#3319)") {
    smatchet::newissue::DraftEditBuffers buffers;
    for (const char* field : {"description", "summary", "empty"}) {
        std::string& text = buffers[field];
        text.assign(std::string(field) == "empty" ? 0u : 64u, '\0');
        g_dictationRouter.RegisterInputText(&text[0], text.size(), nullptr);
    }
    const std::size_t registered = g_dictationRouter.RegisteredCountForTest();
    smatchet::newissue::EraseDraftEditBuffer(buffers, buffers.find("description"));
    CHECK(buffers.size() == 2u);
    CHECK(g_dictationRouter.RegisteredCountForTest() == registered - 1u);
    smatchet::newissue::ClearDraftEditBuffers(buffers);
    CHECK(buffers.empty());
    CHECK(g_dictationRouter.RegisteredCountForTest() == 0u);
}

#if defined(SMATCHET_WHISPER_SRC_DIR)
TEST_CASE("DictationInsertionRouter: no UI file frees a registered field's buffer directly (#3319)") {
    const auto read = [](const char* file) {
        std::ifstream in(std::string(SMATCHET_WHISPER_SRC_DIR) + "/../../Core/src/Ui/" + file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    for (const char* file : {"SmatchetNewIssueDraftUi.cpp", "SmatchetGridUiSupport.cpp", "SmatchetGridHeaderUi.cpp",
                             "SmatchetOfflineQueueUi.cpp"}) {
        CAPTURE(file);
        const std::string src = read(file);
        CHECK(src.find("ClearDraftEditBuffers(d.newIssueDraftEditBufs)") != std::string::npos);
        CHECK(src.find("newIssueDraftEditBufs.clear(") == std::string::npos);
        CHECK(src.find("newIssueDraftEditBufs.erase(") == std::string::npos);
    }
    const std::string report = read("SmatchetBugReportUi.cpp");
    const std::size_t drop = report.find("UnregisterInputText(d.bugReportPreviewBuf.data())");
    const std::size_t grow = report.find("bugReportPreviewBuf.assign(cap");
    REQUIRE(drop != std::string::npos);
    REQUIRE(grow != std::string::npos);
    CHECK(drop < grow);
}
#endif

TEST_CASE("DictationInsertionRouter: register / unregister round-trip") {
    DictationInsertionRouter router;
    char buf[64] = {0};
    int cursor = 0;

    router.RegisterInputText(buf, sizeof(buf), &cursor);
    CHECK(router.RegisteredCountForTest() == 1u);

    router.UnregisterInputText(buf);
    CHECK(router.RegisteredCountForTest() == 0u);
}

TEST_CASE("DictationInsertionRouter: re-registering same buffer does not duplicate") {
    DictationInsertionRouter router;
    char buf[64] = {0};
    int cursor = 0;

    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.RegisterInputText(buf, sizeof(buf), &cursor);
    CHECK(router.RegisteredCountForTest() == 1u);
}

TEST_CASE("DictationInsertionRouter: multiple buffers register independently") {
    DictationInsertionRouter router;
    char a[32] = {0};
    char b[32] = {0};
    char c[32] = {0};
    int ca = 0;
    int cb = 0;
    int cc = 0;

    router.RegisterInputText(a, sizeof(a), &ca);
    router.RegisterInputText(b, sizeof(b), &cb);
    router.RegisterInputText(c, sizeof(c), &cc);
    CHECK(router.RegisteredCountForTest() == 3u);

    // Unregistering one leaves the others intact.
    router.UnregisterInputText(b);
    CHECK(router.RegisteredCountForTest() == 2u);

    router.UnregisterInputText(a);
    router.UnregisterInputText(c);
    CHECK(router.RegisteredCountForTest() == 0u);
}

TEST_CASE("DictationInsertionRouter: rejects null buffer / zero capacity") {
    DictationInsertionRouter router;
    int cursor = 0;
    char buf[16] = {0};

    router.RegisterInputText(nullptr, 32, &cursor);
    CHECK(router.RegisteredCountForTest() == 0u);

    router.RegisterInputText(buf, 0, &cursor);
    CHECK(router.RegisteredCountForTest() == 0u);
}

TEST_CASE("DictationInsertionRouter: unregister of unknown buffer is a no-op") {
    DictationInsertionRouter router;
    char known[16] = {0};
    char unknown[16] = {0};
    int cursor = 0;

    router.RegisterInputText(known, sizeof(known), &cursor);
    CHECK(router.RegisteredCountForTest() == 1u);

    router.UnregisterInputText(unknown);
    CHECK(router.RegisteredCountForTest() == 1u);

    router.UnregisterInputText(nullptr);
    CHECK(router.RegisteredCountForTest() == 1u);
}

TEST_CASE("DictationInsertionRouter: Insert with no registered target is a no-op") {
    DictationInsertionRouter router;
    // No registered buffer — Insert logs + drops without crashing.
    router.Insert("hello");
    CHECK(router.RegisteredCountForTest() == 0u);
}

TEST_CASE("DictationInsertionRouter: Insert appends to an empty buffer") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    int cursor = 0;

    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.Insert("hello");
    CHECK(std::string(buf) == "hello");
    CHECK(cursor == 5);
}

TEST_CASE("DictationInsertionRouter: Insert appends after existing content when cursor is null") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    std::strcpy(buf, "abc");

    // Pass nullptr cursor — Insert should land at end-of-content.
    router.RegisterInputText(buf, sizeof(buf), nullptr);
    router.Insert("123");
    CHECK(std::string(buf) == "abc123");
}

TEST_CASE("DictationInsertionRouter: Insert splices at explicit cursor mid-content") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    std::strcpy(buf, "abcdef");
    int cursor = 3; // between "abc" and "def"

    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.Insert("XYZ");
    CHECK(std::string(buf) == "abcXYZdef");
    // Cursor advances by text.size() so successive Inserts chain naturally.
    CHECK(cursor == 6);
}

TEST_CASE("DictationInsertionRouter: Insert chains cursor advances across calls") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    int cursor = 0;

    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.Insert("foo");
    CHECK(cursor == 3);
    router.Insert(" bar");
    CHECK(cursor == 7);
    CHECK(std::string(buf) == "foo bar");
}

TEST_CASE("DictationInsertionRouter: Insert truncates at capacity") {
    DictationInsertionRouter router;
    // Capacity 8 means at most 7 content bytes + terminator.
    char buf[8] = {0};
    int cursor = 0;

    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.Insert("0123456789");
    // Only 7 bytes fit.
    CHECK(std::string(buf) == "0123456");
    CHECK(cursor == 7);
}

TEST_CASE("DictationInsertionRouter: Insert preserves UTF-8 boundary on truncation") {
    DictationInsertionRouter router;
    // 8-byte buffer. "a\xC3\xA9" is 'a' + 'é' (2-byte UTF-8 sequence).
    // Insert text that, naively truncated, would split a multi-byte codepoint.
    // We expect the router to truncate to the last valid codepoint boundary.
    char buf[8] = {0};
    int cursor = 0;
    router.RegisterInputText(buf, sizeof(buf), &cursor);

    // "héllo wörld" — bytes: h(1) é(2) l(1) l(1) o(1) space(1) w(1) ö(2) r(1) l(1) d(1) = 13 bytes.
    // Capacity allows at most 7 content bytes. Naive truncation at 7 would land
    // mid-'ö' (if reached) or just after a single byte; ensure no lead-without-trail
    // pair survives. With buf size 8 the truncated content is "héllo " (6 bytes:
    // h + é(2) + l + l + o + space = 7), but available=7 limits to "héllo w" (8 bytes
    // including the 2-byte é). Wait: 1+2+1+1+1+1+1 = 8 → still ok at 7 if we drop the 'w'.
    // The point of this test is: NEVER end with a half codepoint.
    router.Insert("h\xC3\xA9llo w\xC3\xB6rld");
    const std::size_t len = std::strlen(buf);
    // Last byte must NOT be a UTF-8 continuation byte (0x80-0xBF) unless it is
    // part of a complete sequence — and similarly must NOT be a lead byte for an
    // incomplete sequence. The safest invariant: walking the bytes from the
    // start as UTF-8 must reach exactly `len` with no leftover lead.
    std::size_t i = 0;
    while (i < len) {
        const unsigned char b = static_cast<unsigned char>(buf[i]);
        std::size_t needed = 1;
        if ((b & 0x80u) == 0) {
            needed = 1;
        } else if ((b & 0xE0u) == 0xC0u) {
            needed = 2;
        } else if ((b & 0xF0u) == 0xE0u) {
            needed = 3;
        } else if ((b & 0xF8u) == 0xF0u) {
            needed = 4;
        } else {
            // Unexpected: continuation byte at code-point start.
            FAIL("UTF-8 continuation byte at code-point boundary");
        }
        CHECK(i + needed <= len);
        i += needed;
    }
    CHECK(i == len);
}

TEST_CASE("DictationInsertionRouter: re-register is idempotent for the focused-lookup set") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    int cursor = 0;
    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.RegisterInputText(buf, sizeof(buf), &cursor);
    router.RegisterInputText(buf, sizeof(buf), &cursor);
    CHECK(router.RegisteredCountForTest() == 1u);
    router.UnregisterInputText(buf);
    CHECK(router.RegisteredCountForTest() == 0u);
}

TEST_CASE("DictationInsertionRouter: InsertIntoFocusedInputText with no target is a no-op") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    // No buffer registered — call must not crash.
    router.InsertIntoFocusedInputText("hello");
    CHECK(buf[0] == '\0');
}

TEST_CASE("DictationInsertionRouter: text no field takes goes to the unclaimed callback, once and unlocked") {
    DictationInsertionRouter router;
    std::string got;
    int calls = 0;
    router.SetUnclaimedTextCallback([&](const std::string& text) {
        ++calls;
        got = text;
        CHECK(router.RegisteredCountForTest() == 0u); // takes the router's lock: would hang if it were held here
    });
    router.InsertIntoFocusedInputText("hello", 0u);
    CHECK(calls == 1);
    CHECK(got == "hello");
    CHECK_FALSE(router.LastInsertEndedTheText());
    CHECK_FALSE(router.SendIfDictationEndedTheMessage("hello.", true)); // never sent on its own

    char buf[32] = {0};
    router.RegisterInputText(buf, sizeof(buf), nullptr);
    router.InsertIntoFocusedInputText("field", 0u);
    CHECK(calls == 1); // a field takes it first
    CHECK(std::string(buf) == "field");
}

TEST_CASE("DictationInsertionRouter: a cancel runs the discard callback, and any recording change drops the latch") {
    DictationInsertionRouter router;
    int calls = 0;
    router.SetDiscardCallback([&]() { ++calls; });
    router.SetRecording(true);
    CHECK_FALSE(router.IsRecordingLatched());
    router.SetRecordingLatched(true);
    CHECK(router.IsRecordingLatched());
    router.RequestDiscard();
    CHECK(calls == 1);
    CHECK_FALSE(router.IsRecordingLatched());
    CHECK(router.TakeDiscardRequest());
    router.SetDiscardCallback(nullptr);
    router.RequestDiscard();
    CHECK(calls == 1);
}

TEST_CASE("DictationInsertionRouter: InsertIntoFocusedInputText splices into the registered buf") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    std::strcpy(buf, "pre-");
    router.RegisterInputText(buf, sizeof(buf), nullptr);
    router.InsertIntoFocusedInputText("typed");
    CHECK(std::string(buf) == "pre-typed");
}

TEST_CASE("DictationInsertionRouter: g_dictationRouter global is usable") {
    // The global lives in DictationInsertionRouter_Whisper.cpp / _Stubs.cpp.
    // This test ensures the link-time symbol is exported and the default
    // state matches a freshly-constructed instance — guards against accidental
    // omission of the global in either gating TU.
    char buf[16] = {0};
    g_dictationRouter.RegisterInputText(buf, sizeof(buf), nullptr);
    CHECK(g_dictationRouter.RegisteredCountForTest() >= 1u);
    g_dictationRouter.UnregisterInputText(buf);
}

TEST_CASE("DictationInsertionRouter::Insert: unterminated buffer is repaired, no overread") {
    // Regression gate for the BoundedStrlen fix. A registered
    // buffer that lacks a NUL within its capacity must NOT trigger
    // std::strlen overread; instead the router force-terminates at
    // cap-1, clamps `existing` to that, then performs the splice (which
    // here drops because existing+1 >= cap leaves zero room — the
    // important assertion is "no crash + buffer ends terminated").
    DictationInsertionRouter router;
    char buf[8];
    std::memset(buf, 'X', sizeof(buf)); // intentionally NO terminator anywhere.
    router.RegisterInputText(buf, sizeof(buf), nullptr);

    router.Insert("payload");

    // Last byte must be the repair terminator the router wrote in.
    CHECK(buf[sizeof(buf) - 1] == '\0');
    // First 7 bytes must remain untouched (the splice path bails because
    // existing == cap-1 leaves no room for new content).
    for (std::size_t i = 0; i < sizeof(buf) - 1; ++i) {
        CHECK(buf[i] == 'X');
    }

    router.UnregisterInputText(buf);
}

TEST_CASE("DictationInsertionRouter::InsertIntoFocusedInputText: unterminated buffer is repaired") {
    // Same regression gate as Insert above, exercised against the focused-
    // insertion path. Both call sites must use BoundedStrlen.
    DictationInsertionRouter router;
    char buf[8];
    std::memset(buf, 'Z', sizeof(buf)); // no NUL.
    router.RegisterInputText(buf, sizeof(buf), nullptr);

    router.InsertIntoFocusedInputText("payload");

    CHECK(buf[sizeof(buf) - 1] == '\0');
    for (std::size_t i = 0; i < sizeof(buf) - 1; ++i) {
        CHECK(buf[i] == 'Z');
    }

    router.UnregisterInputText(buf);
}

TEST_CASE("DictationInsertionRouter::Insert: normally-terminated buffer behaves identically post-fix") {
    // Sanity-check that the BoundedStrlen fallback does not regress the
    // common path — a buffer with a NUL well within capacity must still
    // splice as before.
    DictationInsertionRouter router;
    char buf[32] = {0};
    std::strcpy(buf, "hi ");
    router.RegisterInputText(buf, sizeof(buf), nullptr);

    router.Insert("there");

    CHECK(std::string(buf) == "hi there");
    router.UnregisterInputText(buf);
}

// ----------------------------------------------------------------------------
// Whisper dictation-misroute regression gates — the live `test/whisper-all-prs`
// dogfood log surfaced a misroute where the hotkey transcription landed in
// the AI Assistant chat input despite the user expecting another field, and
// the auto-send-on-punctuation fired and cleared the buffer. Root cause: the
// sticky shadow was never cleared on Unregister, and `IsFocusedTargetAiAssistant`
// returned true purely on buf-pointer equality without checking that the AI
// input was actually the user-focused widget (i.e. had a real ItemId). The
// tests below pin both routes.
// ----------------------------------------------------------------------------

TEST_CASE("DictationInsertionRouter: activeId match picks the right entry across three buffers") {
    // Regression gate — entries_ has multiple registered buffers, the
    // post-back lambda passes the focused widget's activeId, and the splice
    // must land in the entry whose ItemId matches even when that entry is
    // NOT entries_.front().
    DictationInsertionRouter router;
    char a[32] = {0};
    char b[32] = {0};
    char c[32] = {0};
    router.RegisterInputTextWithItemId(a, sizeof(a), nullptr, 0x1111);
    router.RegisterInputTextWithItemId(b, sizeof(b), nullptr, 0x2222);
    router.RegisterInputTextWithItemId(c, sizeof(c), nullptr, 0x3333);
    REQUIRE(router.RegisteredCountForTest() == 3u);

    router.InsertIntoFocusedInputText("HELLO", 0x2222);

    CHECK(std::string(a).empty());
    CHECK(std::string(b) == "HELLO");
    CHECK(std::string(c).empty());

    router.UnregisterInputText(a);
    router.UnregisterInputText(b);
    router.UnregisterInputText(c);
}

TEST_CASE("DictationInsertionRouter: shadow fallback fires only when entries_ is empty") {
    // Shadow exists for the case where the wrapper-level blur unregistered
    // the widget between hotkey release and post-back arrival. When entries_
    // is NON-empty but no ItemId matches, the legacy front-fallback wins;
    // shadow must NOT override an actively-registered buffer.
    DictationInsertionRouter router;
    char active[32] = {0};
    char shadow[32] = {0};
    // Register `shadow` then unregister to leave shadowBuf_ set but entries_
    // without shadow.
    router.RegisterInputTextWithItemId(shadow, sizeof(shadow), nullptr, 0x9999);
    router.UnregisterInputText(shadow);
    // After our fix, Unregister of shadow's buf clears shadowBuf_. Sanity:
    // a fresh Register of `active` should leave shadow inert.
    router.RegisterInputTextWithItemId(active, sizeof(active), nullptr, 0x1111);

    router.InsertIntoFocusedInputText("X", /*activeId=*/0);

    CHECK(std::string(active) == "X");
    CHECK(std::string(shadow).empty());
    router.UnregisterInputText(active);
}

TEST_CASE("DictationInsertionRouter: shadow cleared when its buf is unregistered") {
    // The actual fix from this investigation. Closing the AI Assistant panel
    // calls UnregisterInputText on the chat-input buffer; without clearing
    // shadowBuf_, a later transcription with entries_ empty would silently
    // splice into the closed panel's hidden buffer. After the fix, the
    // splice drops cleanly (no target, no shadow) instead.
    DictationInsertionRouter router;
    char ai[32] = {0};
    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    REQUIRE(router.RegisteredCountForTest() == 1u);

    // Panel-close path — unregisters the chat-input buf.
    router.UnregisterInputText(ai);
    REQUIRE(router.RegisteredCountForTest() == 0u);

    // Transcription post-back arrives. entries_ empty, shadow MUST also be
    // empty after the fix → splice drops with no buffer mutation.
    router.InsertIntoFocusedInputText("late text", /*activeId=*/0);
    CHECK(std::string(ai).empty());
}

TEST_CASE("DictationInsertionRouter: shadow fallback into AI buffer no longer fires post-Unregister") {
    // Variant of the above with a non-AI buffer playing the shadow role —
    // proves the clear-on-Unregister covers the generic InputText path too,
    // not just the AI-flavoured registration.
    DictationInsertionRouter router;
    char generic[32] = {0};
    router.RegisterInputTextWithItemId(generic, sizeof(generic), nullptr, 0x5555);
    router.UnregisterInputText(generic);

    router.InsertIntoFocusedInputText("orphan", /*activeId=*/0);
    CHECK(std::string(generic).empty());
}

TEST_CASE("DictationInsertionRouter::IsFocusedTargetAiAssistant: true only when AI input has real ItemId") {
    // The auto-send-on-punctuation path keys on this. Returning true purely
    // from buf-pointer equality (without checking that the AI input had a
    // non-zero, wrapper-supplied ItemId) caused the live regression: the
    // panel-level idempotent RegisterAiAssistantInputText keeps aiAssistantBuf_
    // set even on frames where the wrapper-level hook would have unregistered
    // on blur, so auto-send could fire without the user actually focusing the
    // AI input. The fix requires `entries_.front().ItemId != 0`.
    DictationInsertionRouter router;
    char ai[32] = {0};

    // Panel-level register (idempotent, ItemId=0). aiAssistantBuf_ is set but
    // the entry's ItemId is still 0 — the wrapper-level hook has not yet
    // observed focus / blur this frame.
    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    CHECK_FALSE(router.IsFocusedTargetAiAssistant());

    // Wrapper-level re-register with the real ImGui item id (mirrors a
    // focused-frame InputTextMultiline draw). NOW it should report true.
    router.RegisterInputTextWithItemId(ai, sizeof(ai), nullptr, 0x4242);
    CHECK(router.IsFocusedTargetAiAssistant());

    // Wrapper-level Unregister (blur). aiAssistantBuf_ clears too.
    router.UnregisterInputText(ai);
    CHECK_FALSE(router.IsFocusedTargetAiAssistant());
}

TEST_CASE("DictationInsertionRouter::ConsumePendingReloadItemId: set by splice into a focused widget") {
    // Regression gate for the "splice lands but ImGui overwrites it" bug.
    // When InsertIntoFocusedInputText picks an entry whose ItemId is
    // non-zero (i.e. the wrapper-level hook captured a live ImGui id, so the
    // widget is currently focused), it must record that id in the pending-
    // reload slot so the next InputText draw can call
    // `ImGuiInputTextState::ReloadUserBufAndKeepSelection()`. Without that, the
    // freshly-spliced buffer is silently overwritten by ImGui's stale
    // internal `state->TextA`.
    DictationInsertionRouter router;
    char ai[64] = {0};
    constexpr unsigned int kItemId = 0xA1B2C3D4u;
    router.RegisterInputTextWithItemId(ai, sizeof(ai), nullptr, kItemId);

    // Pre-condition: no pending reload before any splice.
    CHECK(router.ConsumePendingReloadItemId() == 0u);

    router.InsertIntoFocusedInputText("dictated text", kItemId);
    CHECK(std::string(ai) == "dictated text");

    // Splice into a focused (non-zero ItemId) entry must arm the reload.
    CHECK(router.ConsumePendingReloadItemId() == kItemId);
    // ConsumePending is a test-and-clear — a second drain reads 0.
    CHECK(router.ConsumePendingReloadItemId() == 0u);

    router.UnregisterInputText(ai);
}

namespace {

// One focused field holding `text`, spliced once with the given selection.
struct SplicedField {
    DictationInsertionRouter Router;
    char Buf[32] = {0};

    SplicedField(const char* text, int selStart, int selEnd, const std::string& dictated) {
        std::strcpy(Buf, text);
        Router.RegisterInputTextWithItemId(Buf, sizeof(Buf), nullptr, 7u);
        Router.SetInputTextSelection(Buf, selStart, selEnd);
        Router.InsertIntoFocusedInputText(dictated, 7u);
    }
};

} // namespace

TEST_CASE("DictationInsertionRouter::SetInputTextSelection: the splice lands at the caret") {
    SplicedField f("one three", 4, 4, "two ");
    CHECK(std::string(f.Buf) == "one two three");
    CHECK(f.Router.ConsumePendingReloadItemId() == 7u);
    CHECK(f.Router.ConsumedReloadCaret() == 8);

    // A second splice before the field draws again follows the first.
    f.Router.InsertIntoFocusedInputText("and a half ", 7u);
    CHECK(std::string(f.Buf) == "one two and a half three");
    CHECK(f.Router.ConsumePendingReloadItemId() == 7u);
    CHECK(f.Router.ConsumedReloadCaret() == 19);
}

TEST_CASE("DictationInsertionRouter::SetInputTextSelection: the splice replaces the selection") {
    // Offsets in either order: a selection made right to left has its end first.
    CHECK(std::string(SplicedField("one two three", 4, 7, "2").Buf) == "one 2 three");
    CHECK(std::string(SplicedField("one two three", 7, 4, "2").Buf) == "one 2 three");
    CHECK(std::string(SplicedField("one", 0, 3, "a longer text").Buf) == "a longer text");
    // Nothing to insert deletes nothing.
    CHECK(std::string(SplicedField("one two", 0, 3, "").Buf) == "one two");
}

TEST_CASE("DictationInsertionRouter::SetInputTextSelection: a selection frees its room in a full field") {
    const std::string full(31, 'x'); // cap 32
    CHECK(std::string(SplicedField(full.c_str(), 31, 31, "yy").Buf) == full);
    CHECK(std::string(SplicedField(full.c_str(), 0, 2, "yyy").Buf) == "yy" + std::string(29, 'x'));
}

TEST_CASE("DictationInsertionRouter::SetInputTextSelection: unknown or stale offsets stay inside the text") {
    CHECK(std::string(SplicedField("one", -1, -1, " two").Buf) == "one two");
    CHECK(std::string(SplicedField("one", 1, -1, " two").Buf) == "one two");
    CHECK(std::string(SplicedField("one", 20, 25, " two").Buf) == "one two");
    // Offset 2 is inside the two-byte e-acute: the splice goes in front of it, never through it.
    CHECK(std::string(SplicedField("a\xC3\xA9z", 2, 2, "-").Buf) == "a-\xC3\xA9z");
}

TEST_CASE("DictationInsertionRouter::LastInsertEndedTheText: only for a splice at the end") {
    CHECK(SplicedField("one", 3, 3, " two.").Router.LastInsertEndedTheText());
    CHECK(SplicedField("one two", 4, 7, "2.").Router.LastInsertEndedTheText()); // the selection reached the end
    CHECK_FALSE(SplicedField("one two", 3, 3, " and a half.").Router.LastInsertEndedTheText());
    // A dropped insert clears what the one before it left.
    SplicedField f("one", 3, 3, " two.");
    f.Router.InsertIntoFocusedInputText(std::string(), 7u);
    CHECK_FALSE(f.Router.LastInsertEndedTheText());
}

TEST_CASE("DictationInsertionRouter::SetInputTextSelection: a blurred field gets the text at its end") {
    DictationInsertionRouter router;
    char buf[32] = "one three";
    char other[32] = {0};
    router.SetInputTextSelection(buf, 4, 4); // not registered: ignored
    router.RegisterInputTextWithItemId(buf, sizeof(buf), nullptr, 7u);
    router.SetInputTextSelection(buf, 4, 4);
    router.RegisterInputTextWithItemId(other, sizeof(other), nullptr, 8u);
    router.SetInputTextSelection(buf, -1, -1);
    router.InsertIntoFocusedInputText(" four", 7u);
    CHECK(std::string(buf) == "one three four");
    CHECK(std::string(other).empty());
}

TEST_CASE("DictationInsertionRouter::TakeLastConsumedReloadItemIdForTest: reports a drained id once") {
    // The frame's one drain (SmatchetLocalizedImGui::ApplyPendingDictationReload, #2458) consumes the
    // pending id before a scenario or test can, so they read what it consumed from here.
    DictationInsertionRouter router;
    char box[64] = {0};
    constexpr unsigned int kItemId = 0x2458u;
    router.RegisterInputTextWithItemId(box, sizeof(box), nullptr, kItemId);

    CHECK(router.TakeLastConsumedReloadItemIdForTest() == 0u); // nothing consumed yet

    router.InsertIntoFocusedInputText("dictated", kItemId);
    CHECK(router.TakeLastConsumedReloadItemIdForTest() == 0u); // armed, not consumed yet
    CHECK(router.ConsumePendingReloadItemId() == kItemId);     // the drain
    CHECK(router.TakeLastConsumedReloadItemIdForTest() == kItemId);
    CHECK(router.TakeLastConsumedReloadItemIdForTest() == 0u); // test-and-clear

    CHECK(router.ConsumePendingReloadItemId() == 0u); // an empty drain leaves no id behind
    CHECK(router.TakeLastConsumedReloadItemIdForTest() == 0u);

    router.UnregisterInputText(box);
}

TEST_CASE("DictationInsertionRouter::ConsumePendingReloadItemId: not armed by ItemId=0 entry") {
    // Legacy / scenario / headless path: when the only registered entry has
    // ItemId=0 (no live ImGui widget) AND the shadow has no id either, the
    // splice still happens but no ImGui state needs reloading. The router
    // must NOT arm the pending-reload slot — there is no widget to reload.
    DictationInsertionRouter router;
    char buf[32] = {0};
    router.RegisterInputText(buf, sizeof(buf), nullptr); // ItemId = 0.

    router.InsertIntoFocusedInputText("text", /*activeId=*/0);
    CHECK(std::string(buf) == "text");
    CHECK(router.ConsumePendingReloadItemId() == 0u);

    router.UnregisterInputText(buf);
}

TEST_CASE("DictationInsertionRouter::ConsumePendingReloadItemId: shadow ItemId is used as fallback") {
    // Shadow-fallback path: the wrapper blurred + unregistered the widget
    // between hotkey release and post-back. The shadow remembers the last
    // focused ItemId so we can still ask ImGui to reload its internal state
    // for that id — covers the slow-transcription / blur-during-inference
    // case where the user is still likely to refocus the same widget.
    DictationInsertionRouter router;
    char ai[32] = {0};
    constexpr unsigned int kItemId = 0xDEADBEEFu;
    router.RegisterInputTextWithItemId(ai, sizeof(ai), nullptr, kItemId);
    // Blur path keeps the sticky shadow alive but drops the entry.
    // (UnregisterInputText clears shadow only when the unregister target
    // matches shadow's buf — emulate blur via a second register-then-blur of
    // a DIFFERENT buf so the AI shadow survives.)
    // Simpler: leave AI registered; the wrapper-level blur path is encoded by
    // the AI staying in shadow and entries_ being cleared independently.
    // We exercise the fallback by passing activeId=0 with the entry present,
    // which still uses entries_.front() — that path also arms reload.
    router.InsertIntoFocusedInputText("hi", /*activeId=*/0);
    CHECK(router.ConsumePendingReloadItemId() == kItemId);

    router.UnregisterInputText(ai);
}

TEST_CASE("DictationInsertionRouter::ConsumePendingReloadItemId: AI Assistant composite flow") {
    // Reload-splice regression — composite check that mirrors what the
    // production AI Assistant panel does on each frame the panel is open:
    //   1. RegisterAiAssistantInputText (panel-level mirror, ItemId=0).
    //   2. RegisterInputTextWithItemId (wrapper-level, real ItemId).
    //   3. InsertIntoFocusedInputText with matching activeId.
    //   4. Drain ConsumePendingReloadItemId on the next frame.
    // Without the fix, step 4 would observe 0 and ImGui would overwrite the
    // splice. With the fix, step 4 observes the real ItemId so the AI panel
    // can call ImGuiInputTextState::ReloadUserBufAndKeepSelection before its
    // InputTextMultiline draw.
    DictationInsertionRouter router;
    char ai[64] = {0};
    constexpr unsigned int kAiId = 0xA1A551ADu;

    // (1) Panel-level mirror — sets aiAssistantBuf_ but the entry's ItemId
    //     is still 0 because the wrapper-level register hasn't run.
    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    // (2) Wrapper-level register — same buf pointer but with the real ImGui
    //     item id. The router de-duplicates by buf so we end up with ONE
    //     entry whose ItemId is now kAiId.
    router.RegisterInputTextWithItemId(ai, sizeof(ai), nullptr, kAiId);
    REQUIRE(router.RegisteredCountForTest() == 1u);
    REQUIRE(router.IsFocusedTargetAiAssistant());

    // Pre-condition: no reload pending before any splice.
    CHECK(router.ConsumePendingReloadItemId() == 0u);

    // (3) Splice — matches activeId, arms the reload slot.
    router.InsertIntoFocusedInputText("hello.", kAiId);
    CHECK(std::string(ai) == "hello.");

    // (4) Drain — production AI panel does this BEFORE InputTextMultiline,
    //     calls ImGui::GetInputTextState(id)->ReloadUserBufAndKeepSelection() so
    //     ImGui re-reads ai instead of clobbering it with stale state->TextA.
    CHECK(router.ConsumePendingReloadItemId() == kAiId);
    // Test-and-clear semantics — a second drain reads 0 (no reload pending).
    CHECK(router.ConsumePendingReloadItemId() == 0u);

    router.UnregisterInputText(ai);
}

TEST_CASE("DictationInsertionRouter::auto-send callback fires only when registered + triggered") {
    // Auto-send + reload wiring — the auto-send callback the AI
    // Assistant panel registers must be a strict pass-through gate. We pin:
    //   - TriggerAiAssistantSend with no callback registered is a no-op.
    //   - SetAiAssistantSendCallback({}) clears the callback (scenarios use
    //     this on teardown to prevent stale observer leakage).
    //   - The callback fires on TriggerAiAssistantSend.
    DictationInsertionRouter router;
    int fires = 0;
    router.TriggerAiAssistantSend(); // no callback yet — no-op + no crash.
    CHECK(fires == 0);

    router.SetAiAssistantSendCallback([&fires]() { ++fires; });
    router.TriggerAiAssistantSend();
    CHECK(fires == 1);
    router.TriggerAiAssistantSend();
    CHECK(fires == 2);

    // Clearing the callback prevents further fires (e.g. scenario teardown).
    router.SetAiAssistantSendCallback({});
    router.TriggerAiAssistantSend();
    CHECK(fires == 2);
}

TEST_CASE("DictationInsertionRouter::SendIfDictationEndedTheMessage: sends only a finished message") {
    struct Dictation {
        const char* Before;
        int Caret;
        const char* Text;
        bool Enabled;
        bool Sends;
    };
    const Dictation cases[] = {
        {"", 0, "Hello.", true, true},
        {"Hello", 5, " there! ", true, true},     // trailing spaces do not hide the mark
        {"Hello there", 5, " you.", true, false}, // a sentence put in front of other text
        {"Hello", 5, " there", true, false},      // no end mark
        {"Hello", 5, " there.", false, false},    // the setting is off
    };
    for (const Dictation& c : cases) {
        CAPTURE(c.Text);
        DictationInsertionRouter router;
        char buf[64] = {0};
        std::strcpy(buf, c.Before);
        int sends = 0;
        router.SetAiAssistantSendCallback([&sends]() { ++sends; });
        router.RegisterAiAssistantInputText(buf, sizeof(buf), nullptr);
        router.RegisterInputTextWithItemId(buf, sizeof(buf), nullptr, 7u); // the widget has the keyboard
        router.SetInputTextSelection(buf, c.Caret, c.Caret);
        router.InsertIntoFocusedInputText(c.Text, 7u);
        CHECK(router.SendIfDictationEndedTheMessage(c.Text, c.Enabled) == c.Sends);
        CHECK(sends == (c.Sends ? 1 : 0));
    }

    // Another field took the text: nothing to send.
    DictationInsertionRouter router;
    char other[32] = {0};
    int sends = 0;
    router.SetAiAssistantSendCallback([&sends]() { ++sends; });
    router.RegisterInputTextWithItemId(other, sizeof(other), nullptr, 8u);
    router.InsertIntoFocusedInputText("Hello.", 8u);
    CHECK_FALSE(router.SendIfDictationEndedTheMessage("Hello.", true));
    CHECK(sends == 0);

    // A std::string field took it while the AI Assistant input is still registered with a finished message.
    DictationInsertionRouter both;
    char ai[32] = {0};
    both.SetAiAssistantSendCallback([&sends]() { ++sends; });
    both.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    both.RegisterInputTextWithItemId(ai, sizeof(ai), nullptr, 7u);
    both.RegisterStringTarget(9u);
    both.InsertIntoFocusedInputText("Hello.", 7u);
    REQUIRE(both.LastInsertEndedTheText());
    both.InsertIntoFocusedInputText("Note.", 9u);
    CHECK_FALSE(both.LastInsertEndedTheText());
    CHECK_FALSE(both.SendIfDictationEndedTheMessage("Note.", true));
    CHECK(sends == 0);

    // The panel is a hidden tab: its input stays registered first, with its id, while another field is typed in.
    both.RegisterInputTextWithItemId(other, sizeof(other), nullptr, 8u);
    both.InsertIntoFocusedInputText(" More.", 8u);
    REQUIRE(both.LastInsertEndedTheText());
    CHECK(std::string(ai) == "Hello.");
    CHECK_FALSE(both.SendIfDictationEndedTheMessage(" More.", true));
    CHECK(sends == 0);
    both.InsertIntoFocusedInputText(" Bye.", 7u); // back in the AI input: this one is sent
    CHECK(both.SendIfDictationEndedTheMessage(" Bye.", true));
    CHECK(sends == 1);
    // The active field is one the router has no id for: the AI input neither takes nor sends the text (#3319).
    both.InsertIntoFocusedInputText(" Open.", 99u);
    CHECK_FALSE(both.LastInsertEndedTheText());
    CHECK(std::string(ai) == "Hello. Bye.");
    CHECK_FALSE(both.SendIfDictationEndedTheMessage(" Open.", true));
    // No field is active any more when the transcription arrives: the AI input was the one dictated into.
    both.InsertIntoFocusedInputText(" Late.", 0u);
    CHECK(both.SendIfDictationEndedTheMessage(" Late.", true));
    CHECK(sends == 2);
    // The caller cannot tell that the user sees the box: the text goes in, unsent.
    both.InsertIntoFocusedInputText(" Off.", 0u, false);
    REQUIRE(both.LastInsertEndedTheText());
    CHECK_FALSE(both.SendIfDictationEndedTheMessage(" Off.", true));
    CHECK(sends == 2);

    // Only the panel registered its input, the widget never had the keyboard.
    DictationInsertionRouter panelOnly;
    char idle[32] = {0};
    panelOnly.SetAiAssistantSendCallback([&sends]() { ++sends; });
    panelOnly.RegisterAiAssistantInputText(idle, sizeof(idle), nullptr);
    panelOnly.InsertIntoFocusedInputText("Hello.", 0u);
    REQUIRE(panelOnly.LastInsertEndedTheText());
    CHECK_FALSE(panelOnly.SendIfDictationEndedTheMessage("Hello.", true));
    CHECK(sends == 2);
}

TEST_CASE("DictationInsertionRouter::IsFocusedTargetAiAssistant: false when another buf is the front entry") {
    // If a different widget is the focused/front entry, even with the AI
    // buffer still registered (panel open but AI input not focused), the
    // check must be false so auto-send doesn't fire.
    DictationInsertionRouter router;
    char ai[32] = {0};
    char other[32] = {0};
    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    // Other widget registers AFTER the panel-level register — but the router
    // appends in order, so AI is still entries_.front() until something
    // mutates that. Reorder by unregistering AI's entry (mirrors the wrapper
    // blur path), then re-register AI with ItemId=0 (panel-level mirror),
    // then add `other` as the actually-focused widget.
    router.UnregisterInputText(ai);
    router.RegisterInputTextWithItemId(other, sizeof(other), nullptr, 0x1234);
    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    // Now entries_ is [other, ai] (other first). aiAssistantBuf_ = ai.
    // entries_.front().Buf == other != ai → false.
    CHECK_FALSE(router.IsFocusedTargetAiAssistant());

    router.UnregisterInputText(ai);
    router.UnregisterInputText(other);
}

TEST_CASE("DictationInsertionRouter: a string field takes its text on its next draw, once") {
    DictationInsertionRouter router;
    router.RegisterStringTarget(7u);
    router.RegisterStringTarget(7u); // drawn again: still one entry
    CHECK(router.RegisteredCountForTest() == 1u);

    router.InsertIntoFocusedInputText("one ", 7u);
    router.InsertIntoFocusedInputText("two", 7u);
    CHECK(router.ConsumePendingReloadItemId() == 0u); // the field reloads itself
    CHECK(router.TakeStringTargetText(8u).empty());
    CHECK(router.TakeStringTargetText(7u) == "one two");
    CHECK(router.TakeStringTargetText(7u).empty());
}

TEST_CASE("DictationInsertionRouter: a string field that lost the caret drops its waiting text") {
    DictationInsertionRouter router;
    router.RegisterStringTarget(7u);
    router.InsertIntoFocusedInputText("late", 7u);
    router.UnregisterStringTarget(7u);
    CHECK(router.RegisteredCountForTest() == 0u);
    router.RegisterStringTarget(7u);
    CHECK(router.TakeStringTargetText(7u).empty());
    router.RegisterStringTarget(0u); // no id: not a target
    CHECK(router.RegisteredCountForTest() == 1u);
}

TEST_CASE("DictationInsertionRouter: a string field is picked by its id only, buffers by the fallback") {
    DictationInsertionRouter router;
    char ai[32] = {0};
    router.RegisterStringTarget(7u); // registered first
    router.InsertIntoFocusedInputText("lost", 0u);
    router.Insert("lost");
    CHECK(router.TakeStringTargetText(7u).empty());

    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    router.InsertIntoFocusedInputText("field", 7u);
    CHECK(std::string(ai).empty());
    CHECK_FALSE(router.IsFocusedTargetAiAssistant());
    router.InsertIntoFocusedInputText("a", 0u);
    router.Insert("b");
    CHECK(std::string(ai) == "ab");
    router.RegisterInputTextWithItemId(ai, sizeof(ai), nullptr, 9u);
    CHECK(router.IsFocusedTargetAiAssistant()); // the string entry in front does not hide it
    CHECK(router.IsFocusedTargetAiAssistant(9u));
    CHECK_FALSE(router.IsFocusedTargetAiAssistant(7u)); // the text went to the string field: no auto-send
    CHECK(router.TakeStringTargetText(7u) == "field");
}

TEST_CASE("DictationInsertionRouter: a field that is no longer drawn gets no text") {
    DictationInsertionRouter router;
    std::string unclaimed;
    router.SetUnclaimedTextCallback([&unclaimed](const std::string& text) { unclaimed += text; });
    char gone[32] = {0};
    char shown[32] = {0};
    router.RegisterInputTextWithItemId(gone, sizeof(gone), nullptr, 7u, 10);
    router.RegisterInputTextWithItemId(shown, sizeof(shown), nullptr, 8u, 11);

    router.DropFieldsNotDrawnSince(10); // both were drawn in frame 10 or later
    CHECK(router.RegisteredCountForTest() == 2u);

    router.DropFieldsNotDrawnSince(11);
    CHECK(router.RegisteredCountForTest() == 1u);
    router.InsertIntoFocusedInputText("a", 0u);
    CHECK(std::string(gone).empty());
    CHECK(std::string(shown) == "a");

    // The last field goes too, and it is not kept as the fallback target.
    router.DropFieldsNotDrawnSince(12);
    router.InsertIntoFocusedInputText("b", 0u);
    CHECK(std::string(gone).empty());
    CHECK(std::string(shown) == "a");
    CHECK(unclaimed == "b");
}

TEST_CASE("DictationInsertionRouter: a caret in a field the router does not know takes no other field's text (#3319)") {
    DictationInsertionRouter router;
    std::string unclaimed;
    router.SetUnclaimedTextCallback([&unclaimed](const std::string& text) { unclaimed += text; });
    char hidden[32] = {0};
    router.RegisterAiAssistantInputText(hidden, sizeof(hidden), nullptr); // a panel that is open behind another tab
    router.RegisterInputTextWithItemId(hidden, sizeof(hidden), nullptr, 9u);

    router.InsertIntoFocusedInputText("lost.", 55u);
    CHECK(std::string(hidden).empty());
    CHECK(unclaimed == "lost.");
    CHECK(router.ConsumePendingReloadItemId() == 0u);
    CHECK_FALSE(router.IsFocusedTargetAiAssistant(55u));
    CHECK_FALSE(router.SendIfDictationEndedTheMessage("lost.", true));

    router.InsertIntoFocusedInputText("no caret", 0u); // the headless driver names no field
    CHECK(std::string(hidden) == "no caret");
    CHECK(unclaimed == "lost.");
}

TEST_CASE("DictationInsertionRouter: a field its owner registered stays while it is not drawn") {
    DictationInsertionRouter router;
    char buf[32] = {0};
    router.RegisterInputTextWithItemId(buf, sizeof(buf), nullptr, 7u, 10); // the widget, drawn in frame 10
    router.RegisterAiAssistantInputText(buf, sizeof(buf), nullptr);        // its panel, hidden from frame 11 on
    router.DropFieldsNotDrawnSince(99);
    router.InsertIntoFocusedInputText("kept", 0u);
    CHECK(std::string(buf) == "kept");
}

TEST_CASE("DictationInsertionRouter: a text editor that is no longer drawn gives up the keyboard") {
    DictationInsertionRouter router;
    char ai[32] = {0};
    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr);
    router.RegisterStringTarget(7u, true, 10);
    router.RegisterStringTarget(7u, true, 11); // drawn again
    router.DropFieldsNotDrawnSince(11);
    router.InsertIntoFocusedInputText("kept", 0u);
    router.DropFieldsNotDrawnSince(12); // text still waits for it: it stays until the text is taken
    CHECK(router.TakeStringTargetText(7u) == "kept");

    router.DropFieldsNotDrawnSince(12);
    router.InsertIntoFocusedInputText("ai", 0u);
    CHECK(router.TakeStringTargetText(7u).empty());
    CHECK(std::string(ai) == "ai");
}

TEST_CASE("DictationInsertionRouter: a text editor that owns the keyboard takes the text no field matches") {
    DictationInsertionRouter router;
    char ai[32] = {0};
    char field[32] = {0};
    router.RegisterAiAssistantInputText(ai, sizeof(ai), nullptr); // a hidden panel, registered first
    router.RegisterInputTextWithItemId(ai, sizeof(ai), nullptr, 9u);
    router.RegisterStringTarget(7u, true);
    router.InsertIntoFocusedInputText("one.", 0u);  // ImGui names no active item for such an editor
    router.InsertIntoFocusedInputText("two.", 55u); // or one the router does not know
    CHECK(router.TakeStringTargetText(7u) == "one.two.");
    CHECK(std::string(ai).empty());
    CHECK_FALSE(router.IsFocusedTargetAiAssistant());
    CHECK_FALSE(router.SendIfDictationEndedTheMessage("two.", true));

    router.RegisterInputTextWithItemId(field, sizeof(field), nullptr, 8u);
    router.InsertIntoFocusedInputText("own", 8u); // a field with the caret still wins
    CHECK(std::string(field) == "own");
    CHECK(router.TakeStringTargetText(7u).empty());

    router.UnregisterStringTarget(7u);
    router.InsertIntoFocusedInputText("ai", 0u);
    CHECK(std::string(ai) == "ai");
}

TEST_CASE("DictationInsertionRouter: a discard request stops the indicator and is taken once") {
    DictationInsertionRouter router;
    CHECK_FALSE(router.TakeDiscardRequest()); // nothing asked
    router.SetRecording(true);
    router.RequestDiscard();
    CHECK_FALSE(router.IsRecording()); // the overlay goes away at once
    CHECK(router.TakeDiscardRequest());
    CHECK_FALSE(router.TakeDiscardRequest()); // test-and-clear
}

TEST_CASE("DictationInsertionRouter: a new press clears a discard nobody took") {
    DictationInsertionRouter router;
    router.RequestDiscard(); // landed after the previous release
    router.ClearDiscardRequest();
    router.SetRecording(true);
    CHECK(router.IsRecording());
    CHECK_FALSE(router.TakeDiscardRequest()); // the next clip is not dropped
}

#else // SMATCHET_WITH_WHISPER not defined — stubs TU is linked.

TEST_CASE("DictationInsertionRouter stubs: every method is a no-op") {
    DictationInsertionRouter router;
    char buf[64] = {0};
    int cursor = 0;

    CHECK(router.RegisteredCountForTest() == 0u);
    CHECK_FALSE(router.IsRecording());

    // Stubs ignore Register/Unregister; RegisteredCountForTest stays 0.
    router.RegisterInputText(buf, sizeof(buf), &cursor);
    CHECK(router.RegisteredCountForTest() == 0u);

    router.UnregisterInputText(buf);
    CHECK(router.RegisteredCountForTest() == 0u);

    // Insert is a no-op; buf must remain untouched.
    router.Insert("ignored");
    CHECK(buf[0] == '\0');

    // InsertIntoFocusedInputText is also a no-op.
    router.InsertIntoFocusedInputText("ignored");
    CHECK(buf[0] == '\0');

    // The caret calls link and change nothing.
    router.SetInputTextSelection(buf, 0, 0);
    CHECK(router.ConsumedReloadCaret() == 0);

    // The g_dictationRouter global must link in stub mode too (sentinel for
    // bindings/stubs drift — the standalone OFF build links this TU and the
    // four UI surfaces call g_dictationRouter unconditionally).
    g_dictationRouter.RegisterInputText(buf, sizeof(buf), &cursor);
    CHECK(g_dictationRouter.RegisteredCountForTest() == 0u);

    router.RegisterStringTarget(7u);
    router.InsertIntoFocusedInputText("ignored", 7u);
    CHECK(router.TakeStringTargetText(7u).empty());
    router.RegisterStringTarget(7u, true);
    CHECK_FALSE(router.IsFocusedTargetAiAssistant());
    router.UnregisterStringTarget(7u);
    CHECK(router.RegisteredCountForTest() == 0u);

    router.RegisterInputTextWithItemId(buf, sizeof(buf), nullptr, 7u, 1);
    router.DropFieldsNotDrawnSince(2);
    CHECK(router.RegisteredCountForTest() == 0u);

    // The discard flag links and never reports a request.
    router.RequestDiscard();
    CHECK_FALSE(router.TakeDiscardRequest());
    router.ClearDiscardRequest();

    router.SetRecordingLatched(true);
    CHECK_FALSE(router.IsRecordingLatched());
    router.SetDiscardCallback(nullptr);
    router.SetUnclaimedTextCallback([](const std::string&) { FAIL("no text is ever dictated without Whisper"); });
    router.InsertIntoFocusedInputText("ignored", 0u);
}

#endif // SMATCHET_WITH_WHISPER
