// AiAssistantUiDetail — unit gate for the pure (ImGui-free) helpers extracted
// from SmatchetAiAssistantUi.cpp during the function-size decomposition. These
// helpers carry the layout-arithmetic + picker-resolution logic that used to be
// inline in the over-cap draw functions; pinning them here keeps the
// behaviour-preserving guarantee testable without an ImGui context.
//
// See Source/Core/include/Ui/SmatchetAiAssistantUi_detail.h for the helpers.

#include <doctest/doctest.h>

#include "Ui/SmatchetAiAssistantUi_detail.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace smatchet::ai;

TEST_CASE("AiFocusReturnWindowWhileHidden: kept only while a caret request is under way") {
    CHECK(AiFocusReturnWindowWhileHidden(42u, /*caretRequestFresh=*/true) == 42u);
    CHECK(AiFocusReturnWindowWhileHidden(42u, false) == 0u); // hidden and nothing asked for: forgotten
    CHECK(AiFocusReturnWindowWhileHidden(0u, true) == 0u);   // none noted stays none
}

TEST_CASE("AiCaretRequestFresh: acts on a young request, drops none, stale and future ones") {
    CHECK_FALSE(AiCaretRequestFresh(-1, 10, 3)); // no request
    CHECK(AiCaretRequestFresh(10, 10, 3));       // the frame it was made on
    CHECK(AiCaretRequestFresh(10, 13, 3));       // an inactive dock tab needed a frame to come forward
    CHECK_FALSE(AiCaretRequestFresh(10, 14, 3)); // too old: the user would not expect the caret to move
    CHECK_FALSE(AiCaretRequestFresh(10, 9, 3));  // frame counter went back (context rebuilt)
}

TEST_CASE("AiPinStripVisibleRows: clamps to the cap, floors at zero") {
    CHECK(AiPinStripVisibleRows(0, 4) == 0);
    CHECK(AiPinStripVisibleRows(-3, 4) == 0);
    CHECK(AiPinStripVisibleRows(1, 4) == 1);
    CHECK(AiPinStripVisibleRows(4, 4) == 4);
    CHECK(AiPinStripVisibleRows(50, 4) == 4);
    CHECK(AiPinStripVisibleRows(3, 4) == 3);
}

TEST_CASE("AiPinStripReservedHeight: zero when nothing visible, else rows*frame + pad") {
    CHECK(AiPinStripReservedHeight(0, 20.0f, 6.0f) == doctest::Approx(0.0f));
    // 2 rows * 20 + 4 (internal pad) + 6 (item spacing) = 50.
    CHECK(AiPinStripReservedHeight(2, 20.0f, 6.0f) == doctest::Approx(50.0f));
    // 4 rows * 18 + 4 + 8 = 84.
    CHECK(AiPinStripReservedHeight(4, 18.0f, 8.0f) == doctest::Approx(84.0f));
}

TEST_CASE("AiHistoryBodyHeight: subtracts reservations, floors at 80px") {
    // 500 - 30 - 100 - 0 - 0 = 370.
    CHECK(AiHistoryBodyHeight(500.0f, 30.0f, 100.0f, 0.0f, 0.0f) == doctest::Approx(370.0f));
    // Over-subscribed: would be negative, clamps to 80.
    CHECK(AiHistoryBodyHeight(100.0f, 50.0f, 60.0f, 20.0f, 10.0f) == doctest::Approx(80.0f));
    // Exactly at the floor.
    CHECK(AiHistoryBodyHeight(200.0f, 40.0f, 50.0f, 20.0f, 10.0f) == doctest::Approx(80.0f));
}

TEST_CASE("AiResolveProvider: maps cfg int to enum, clamps out-of-range to OpenAi") {
    CHECK(AiResolveProvider(0) == AiProvider::OpenAi);
    CHECK(AiResolveProvider(1) == AiProvider::Anthropic);
    CHECK(AiResolveProvider(2) == AiProvider::OllamaOpenAiCompat);
    CHECK(AiResolveProvider(3) == AiProvider::OllamaNative);
    // DR19: DeepSeek (kind 4) is a real selectable provider — it must not fall
    // through to OpenAi, or the per-turn model picker offers the wrong catalog.
    CHECK(AiResolveProvider(4) == AiProvider::DeepSeek);
    CHECK(AiResolveProvider(99) == AiProvider::OpenAi);
    CHECK(AiResolveProvider(-1) == AiProvider::OpenAi);
}

TEST_CASE("AiProviderFromKind: single source of truth for kind->provider (DR19)") {
    // AiResolveProvider and ai.validate-prefs both delegate here; keep this the
    // one place a new provider must be added so the copies can't drift again.
    CHECK(AiProviderFromKind(0) == AiProvider::OpenAi);
    CHECK(AiProviderFromKind(1) == AiProvider::Anthropic);
    CHECK(AiProviderFromKind(2) == AiProvider::OllamaOpenAiCompat);
    CHECK(AiProviderFromKind(3) == AiProvider::OllamaNative);
    CHECK(AiProviderFromKind(4) == AiProvider::DeepSeek);
    CHECK(AiProviderFromKind(99) == AiProvider::OpenAi);
}

TEST_CASE("AiResolveModelCombo: empty catalog -> free-form input") {
    std::vector<std::string> empty;
    const AiModelComboResolution r = AiResolveModelCombo(empty, "anything");
    CHECK(r.useFreeformInput);
    CHECK(r.comboIndex == 0);
}

TEST_CASE("AiResolveModelCombo: empty override -> default sentinel, combo path") {
    std::vector<std::string> catalog = {"gpt-a", "gpt-b"};
    const AiModelComboResolution r = AiResolveModelCombo(catalog, "");
    CHECK_FALSE(r.useFreeformInput);
    CHECK(r.comboIndex == 0);
}

TEST_CASE("AiResolveModelCombo: matching override -> 1-based catalog index") {
    std::vector<std::string> catalog = {"gpt-a", "gpt-b", "gpt-c"};
    CHECK(AiResolveModelCombo(catalog, "gpt-a").comboIndex == 1);
    CHECK(AiResolveModelCombo(catalog, "gpt-b").comboIndex == 2);
    CHECK(AiResolveModelCombo(catalog, "gpt-c").comboIndex == 3);
    CHECK_FALSE(AiResolveModelCombo(catalog, "gpt-b").useFreeformInput);
}

TEST_CASE("AiResolveModelCombo: stale override not in catalog -> free-form fallback") {
    std::vector<std::string> catalog = {"gpt-a", "gpt-b"};
    const AiModelComboResolution r = AiResolveModelCombo(catalog, "stale-id-from-other-provider");
    CHECK(r.useFreeformInput);
    CHECK(r.comboIndex == 0);
}

TEST_CASE("AiEffortComboIndex: id -> index, unknown/empty -> default 0") {
    CHECK(AiEffortComboIndex("") == 0);
    CHECK(AiEffortComboIndex("low") == 1);
    CHECK(AiEffortComboIndex("medium") == 2);
    CHECK(AiEffortComboIndex("high") == 3);
    CHECK(AiEffortComboIndex("bogus") == 0);
}

TEST_CASE("AiToastAlpha: full before fade window, linear ramp inside, clamped") {
    CHECK(AiToastAlpha(1000, 250) == doctest::Approx(1.0f)); // before fade window
    CHECK(AiToastAlpha(250, 250) == doctest::Approx(1.0f));  // at the boundary
    CHECK(AiToastAlpha(125, 250) == doctest::Approx(0.5f));  // mid-ramp
    CHECK(AiToastAlpha(0, 250) == doctest::Approx(0.0f));    // fully dismissed
    CHECK(AiToastAlpha(-10, 250) == doctest::Approx(0.0f));  // past dismissal clamps
    CHECK(AiToastAlpha(100, 0) == doctest::Approx(1.0f));    // zero fade window -> full
}

TEST_CASE("AiTruncatedPasteDroppedBytes: zero under cap, overflow above, degenerate guards") {
    constexpr int kBufCap = 8 * 1024; // BufSize = capacity+1; usable text = 8191 bytes
    // Comfortably under cap -> nothing dropped.
    CHECK(AiTruncatedPasteDroppedBytes(100, kBufCap) == 0u);
    // Exactly at the usable limit (cap-1) -> nothing dropped.
    CHECK(AiTruncatedPasteDroppedBytes(kBufCap - 1, kBufCap) == 0u);
    // One byte over the usable limit -> exactly 1 dropped.
    CHECK(AiTruncatedPasteDroppedBytes(kBufCap, kBufCap) == 1u);
    // 2 KB over -> that many bytes dropped.
    CHECK(AiTruncatedPasteDroppedBytes(kBufCap - 1 + 2048, kBufCap) == 2048u);
    // Degenerate inputs guard to zero.
    CHECK(AiTruncatedPasteDroppedBytes(0, kBufCap) == 0u);
    CHECK(AiTruncatedPasteDroppedBytes(-5, kBufCap) == 0u);
    CHECK(AiTruncatedPasteDroppedBytes(100, 1) == 0u);
    CHECK(AiTruncatedPasteDroppedBytes(100, 0) == 0u);
}

// --- Assistant dock-side fallback (issue #2048) ------------------------------------
// ApplyAssistantDocking falls back to the OTHER side bar when the requested one is not
// live. kSecondarySideBar is cut by no DockBuilder call and is absent from the embedded
// default ini, so a stored AssistantPanelOnSecondarySide = true falls back on every stock
// layout. Persisting that fallback destroyed the preference outright — and the swap button
// is disabled in exactly that state, so the UI offered no way back. These two helpers keep
// the fallback session-only while the header label still describes where the panel IS.

TEST_CASE("AiAssistantSideFallbackAfterDock: no override when the requested side was reached") {
    CHECK(AiAssistantSideFallbackAfterDock(false, false) == -1);
    CHECK(AiAssistantSideFallbackAfterDock(true, true) == -1);
}

TEST_CASE("AiAssistantSideFallbackAfterDock: records the side actually reached when it differs") {
    // The #2048 case: preference says secondary, no live secondary node, panel lands primary.
    CHECK(AiAssistantSideFallbackAfterDock(true, false) == 0);
    CHECK(AiAssistantSideFallbackAfterDock(false, true) == 1);
}

TEST_CASE("AiAssistantSideFallbackFromLiveDock: the live dock node is the truth, not the write target (#2171)") {
    // The #2048 recovery path: pref=secondary, the panel sits ini-docked on PRIMARY, and the
    // secondary node is now live. The FirstUseEver write targets secondary but does not apply;
    // recording from the target reset the fallback to -1 (label: "on the right") while the panel
    // stayed left. From the live node the fallback stays 0 (primary) and the label is honest.
    CHECK(AiAssistantSideFallbackFromLiveDock(true, /*inPrimary=*/true, /*inSecondary=*/false, -1) == 0);
    CHECK_FALSE(AiAssistantEffectiveOnSecondary(true, 0));
    // Panel really on the requested side: no override.
    CHECK(AiAssistantSideFallbackFromLiveDock(true, false, true, 0) == -1);
    CHECK(AiAssistantSideFallbackFromLiveDock(false, true, false, 1) == -1);
    // Landed on the other side than preferred: override records it.
    CHECK(AiAssistantSideFallbackFromLiveDock(false, false, true, -1) == 1);
}

TEST_CASE("AiAssistantSideFallbackFromLiveDock: floating or docked elsewhere keeps the previous value") {
    // No side to report — the pending re-dock resolves it on a later frame. Whatever the
    // previous frame established must not be wiped to "preference is the truth".
    CHECK(AiAssistantSideFallbackFromLiveDock(true, false, false, 0) == 0);
    CHECK(AiAssistantSideFallbackFromLiveDock(false, false, false, 1) == 1);
    CHECK(AiAssistantSideFallbackFromLiveDock(true, false, false, -1) == -1);
}

TEST_CASE("AiAssistantEffectiveOnSecondary: the stored preference rules while no fallback is set") {
    CHECK_FALSE(AiAssistantEffectiveOnSecondary(false, -1));
    CHECK(AiAssistantEffectiveOnSecondary(true, -1));
}

TEST_CASE("AiAssistantEffectiveOnSecondary: an active fallback wins without disturbing the preference") {
    // The preference stays true — the panel returns to the right the moment a real
    // secondary node exists — while the label reads "on the left" today.
    CHECK_FALSE(AiAssistantEffectiveOnSecondary(true, 0));
    CHECK(AiAssistantEffectiveOnSecondary(false, 1));
}

TEST_CASE("Assistant dock side: a stock-layout fallback round-trips without touching the preference") {
    // The whole #2048 regression at the data level: the user prefers the secondary side,
    // only the primary node is live, and the fallback fires frame after frame. The
    // preference must be untouched throughout, and the label must track the real side.
    const bool preference = true; // AssistantPanelOnSecondarySide as loaded from config
    int sideFallback = -1;
    for (int frame = 0; frame < 3; ++frame) {
        sideFallback = AiAssistantSideFallbackAfterDock(preference, false);
        CHECK(sideFallback == 0);
        CHECK_FALSE(AiAssistantEffectiveOnSecondary(preference, sideFallback));
    }
    // A secondary node appears (layout reset / a newer default ini): the stored preference
    // is honoured again with no user action and without ever having been rewritten.
    sideFallback = AiAssistantSideFallbackAfterDock(preference, true);
    CHECK(sideFallback == -1);
    CHECK(AiAssistantEffectiveOnSecondary(preference, sideFallback));
}

TEST_CASE("AiUtf8KeepBytes: never cuts inside a character") {
    const std::string text = "a\xC3\xA9\xE2\x82\xAC"; // a, e-acute (2 bytes), euro sign (3 bytes)
    CHECK(AiUtf8KeepBytes(text.data(), text.size(), 6) == 6u);
    CHECK(AiUtf8KeepBytes(text.data(), text.size(), 99) == 6u);
    CHECK(AiUtf8KeepBytes(text.data(), text.size(), 5) == 3u);
    CHECK(AiUtf8KeepBytes(text.data(), text.size(), 4) == 3u);
    CHECK(AiUtf8KeepBytes(text.data(), text.size(), 3) == 3u);
    CHECK(AiUtf8KeepBytes(text.data(), text.size(), 2) == 1u);
    CHECK(AiUtf8KeepBytes(text.data(), text.size(), 0) == 0u);
    CHECK(AiUtf8KeepBytes(nullptr, 0, 4) == 0u);
}

TEST_CASE("AiDecideTailFollow: follows growing content, lets go when the user scrolls up (#3188)") {
    // At the end, content grew: scroll on.
    AiTailFollow f = AiDecideTailFollow(true, 700.0f, 760.0f, 700.0f, 20.0f);
    CHECK(f.armed);
    CHECK(f.scrollToEnd);
    // At the end, nothing grew: nothing to do.
    f = AiDecideTailFollow(true, 700.0f, 700.0f, 700.0f, 20.0f);
    CHECK(f.armed);
    CHECK_FALSE(f.scrollToEnd);
    // One wheel notch up, with and without growth in the same frame.
    f = AiDecideTailFollow(true, 635.0f, 700.0f, 700.0f, 20.0f);
    CHECK_FALSE(f.armed);
    CHECK_FALSE(f.scrollToEnd);
    f = AiDecideTailFollow(true, 635.0f, 760.0f, 700.0f, 20.0f);
    CHECK_FALSE(f.armed);
    // Scrolled up and left alone: stays up.
    f = AiDecideTailFollow(false, 635.0f, 800.0f, 635.0f, 20.0f);
    CHECK_FALSE(f.armed);
    CHECK_FALSE(f.scrollToEnd);
    // A send arms it from anywhere.
    f = AiDecideTailFollow(true, 635.0f, 800.0f, 635.0f, 20.0f);
    CHECK(f.armed);
    CHECK(f.scrollToEnd);
    // Content got shorter: ImGui pulls the view to the new end, which is not a scroll up.
    f = AiDecideTailFollow(true, 400.0f, 400.0f, 700.0f, 20.0f);
    CHECK(f.armed);
    // Coming down to just above the end counts as the end; a view left there does not.
    f = AiDecideTailFollow(false, 790.0f, 800.0f, 635.0f, 20.0f);
    CHECK(f.armed);
    CHECK(f.scrollToEnd);
    CHECK_FALSE(AiDecideTailFollow(false, 790.0f, 800.0f, 790.0f, 20.0f).armed);
    // Slow scrolling up from the end, a few pixels a frame, is not pulled back.
    CHECK_FALSE(AiDecideTailFollow(true, 797.0f, 800.0f, 800.0f, 20.0f).armed);
    // Back at the end by hand, or nothing to scroll: armed again.
    CHECK(AiDecideTailFollow(false, 799.5f, 800.0f, 635.0f, 20.0f).armed);
    CHECK(AiDecideTailFollow(false, 0.0f, 0.0f, 0.0f, 20.0f).armed);
}

TEST_CASE("AiUsePaneRows: the AI context names the rows the pane shows, not the ones a search hid (#3175)") {
    auto tickets = std::make_shared<std::vector<CachedTicket>>(4);
    (*tickets)[0].id = "A";
    (*tickets)[1].id = "B";
    (*tickets)[2].id = "C";
    (*tickets)[3].id = "D";
    GridPane pane;
    pane.ticketsSnapshot = tickets;
    pane.cachedSortedIndices = {0, 1, 2, 3};
    pane.filteredIndices = {2, 3}; // the search box left C and D
    pane.gridState.RectSel.Rows = {0};
    pane.gridState.ActiveIssueId = "D";

    AiContextBuilder::Inputs in;
    AiUsePaneRows(in, pane);
    in.EnableAuditTrail = false;
    const std::vector<AiContextBlock> blocks = AiContextBuilder::BuildAll(in);
    REQUIRE(blocks.size() == 5u);
    CHECK(blocks[0].Body == "- C\n");
    CHECK(blocks[1].Body == "- C\n- D\n");
    CHECK(blocks[2].Body == "id: D\n");

    // A pane that has not drawn yet sends no ticket rows.
    const GridPane fresh;
    AiUsePaneRows(in, fresh);
    const std::vector<AiContextBlock> none = AiContextBuilder::BuildAll(in);
    CHECK(none[0].Body.empty());
    CHECK(none[1].Body.empty());
    CHECK(none[2].Body.empty());
}

TEST_CASE("AiPinPreview: one line, whole characters (#3228, #3226)") {
    using smatchet::ai::AiPinPreview;
    CHECK(AiPinPreview("") == "");
    CHECK(AiPinPreview("## Root cause\n\nThe lock") == "## Root cause The lock");
    CHECK(AiPinPreview(std::string(80, 'a')) == std::string(80, 'a'));
    CHECK(AiPinPreview(std::string(81, 'a')) == std::string(80, 'a') + "...");
    // The 80-byte cut falls inside a two-byte character.
    CHECK(AiPinPreview(std::string(79, 'a') + "\xC3\xA9 more") == std::string(79, 'a') + "...");
}

TEST_CASE("AiAppendUnstoredTurns: turns of a session-only start follow the stored conversation (#3227)") {
    const auto msg = [](const char* text) {
        AiMessage m;
        m.Content = text;
        return m;
    };
    std::vector<AiMessage> loaded{msg("old1"), msg("old2")};
    std::vector<std::int64_t> ids{11, 12};
    std::vector<AiMessage> session{msg("q"), msg("a")};
    session[1].Pinned = true;
    CHECK(smatchet::ai::AiAppendUnstoredTurns(loaded, ids, session) == 2u);
    REQUIRE(loaded.size() == 4u);
    CHECK(loaded[2].Content == "q");
    CHECK(loaded[3].Pinned);
    CHECK(ids == std::vector<std::int64_t>{11, 12, -1, -1});
    CHECK(smatchet::ai::AiAppendUnstoredTurns(loaded, ids, std::vector<AiMessage>()) == 4u);
    CHECK(ids.size() == 4u);
}
