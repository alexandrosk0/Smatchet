#include <doctest/doctest.h>

#include "TicketFieldEditorLongTextPure.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using TicketFieldEditorLongTextPure::ClassifyRichValue;
using TicketFieldEditorLongTextPure::ComputeLongTextSeed;
using TicketFieldEditorLongTextPure::ComputeRoundTripPreview;
using TicketFieldEditorLongTextPure::FitDraftToEditor;
using TicketFieldEditorLongTextPure::LongTextDraftFit;
using TicketFieldEditorLongTextPure::LongTextRichKind;
using TicketFieldEditorLongTextPure::RoundTripPreview;

TEST_CASE("ClassifyRichValue: empty and whitespace") {
    CHECK(ClassifyRichValue("") == LongTextRichKind::None);
    CHECK(ClassifyRichValue("   ") == LongTextRichKind::None);
    CHECK(ClassifyRichValue("\t\n\r ") == LongTextRichKind::None);
}

TEST_CASE("ClassifyRichValue: ADF detection requires type==doc") {
    SUBCASE("valid ADF doc object") {
        const std::string adf = R"({"type":"doc","version":1,"content":[]})";
        CHECK(ClassifyRichValue(adf) == LongTextRichKind::Adf);
    }
    SUBCASE("leading whitespace before brace is skipped") {
        const std::string adf = "  \n\t{\"type\":\"doc\",\"version\":1,\"content\":[]}";
        CHECK(ClassifyRichValue(adf) == LongTextRichKind::Adf);
    }
    SUBCASE("JSON object without type=doc is not classified as ADF") {
        CHECK(ClassifyRichValue(R"({"foo":"bar"})") == LongTextRichKind::None);
        CHECK(ClassifyRichValue(R"({"type":"paragraph"})") == LongTextRichKind::None);
    }
    SUBCASE("malformed JSON starting with { is not ADF (parse-with-allow-exceptions=false swallows)") {
        CHECK(ClassifyRichValue("{not valid json") == LongTextRichKind::None);
    }
}

TEST_CASE("ClassifyRichValue: HTML detection") {
    CHECK(ClassifyRichValue("<p>hi</p>") == LongTextRichKind::Html);
    CHECK(ClassifyRichValue("  <p>leading ws</p>") == LongTextRichKind::Html);
    CHECK(ClassifyRichValue("<!doctype html>") == LongTextRichKind::Html);
}

TEST_CASE("ClassifyRichValue: plain text falls through to None") {
    CHECK(ClassifyRichValue("just plain text") == LongTextRichKind::None);
    CHECK(ClassifyRichValue("1234567890") == LongTextRichKind::None);
}

TEST_CASE("RichValueToTooltipMarkdown: Plane HTML uses html converter not ADF parse") {
    const std::string html = "<p>Hello <strong>world</strong></p>";
    const std::string md = TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown(html, "fallback");
    CHECK(md.find("Hello") != std::string::npos);
    CHECK(md != "fallback");
}

TEST_CASE("RichValueToTooltipMarkdown: empty rich uses stripped fallback") {
    CHECK(TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown("", "plain body") == "plain body");
}

TEST_CASE("ComputeLongTextSeed: None returns stripped fallback") {
    std::vector<std::string> dropped;
    bool rawMode = true;
    const std::string seed = ComputeLongTextSeed(LongTextRichKind::None, "", "stripped text here", dropped, rawMode);
    CHECK(seed == "stripped text here");
    CHECK(rawMode == false);
    CHECK(dropped.empty());
}

TEST_CASE("ComputeLongTextSeed: Adf with malformed JSON falls back to stripped value") {
    std::vector<std::string> dropped;
    bool rawMode = true;
    const std::string seed =
        ComputeLongTextSeed(LongTextRichKind::Adf, "{ not parseable", "fallback stripped", dropped, rawMode);
    CHECK(seed == "fallback stripped");
    CHECK(rawMode == false);
}

TEST_CASE("ComputeLongTextSeed: Adf with valid minimal ADF returns Markdown") {
    std::vector<std::string> dropped;
    bool rawMode = true;
    const std::string adf =
        R"({"type":"doc","version":1,"content":[{"type":"paragraph","content":[{"type":"text","text":"hello"}]}]})";
    const std::string seed = ComputeLongTextSeed(LongTextRichKind::Adf, adf, "should-not-be-used", dropped, rawMode);
    CHECK(seed.find("hello") != std::string::npos);
    CHECK(rawMode == false);
}

TEST_CASE("ComputeLongTextSeed: Html happy-path returns Markdown") {
    std::vector<std::string> dropped;
    bool rawMode = true;
    const std::string seed =
        ComputeLongTextSeed(LongTextRichKind::Html, "<p>hello world</p>", "fallback", dropped, rawMode);
    CHECK(seed.find("hello world") != std::string::npos);
    CHECK(rawMode == false);
    CHECK(dropped.empty());
}

TEST_CASE("ComputeLongTextSeed: clears outDroppedAdfNodeTypes on entry") {
    std::vector<std::string> dropped;
    dropped.push_back("pre-existing");
    dropped.push_back("more");
    bool rawMode = false;
    (void)ComputeLongTextSeed(LongTextRichKind::None, "", "x", dropped, rawMode);
    CHECK(dropped.empty());
}

TEST_CASE("ComputeLongTextSeed: resets outRawMode to false on entry, except on HTML fallback") {
    std::vector<std::string> dropped;
    bool rawMode = true;
    (void)ComputeLongTextSeed(LongTextRichKind::None, "", "x", dropped, rawMode);
    CHECK(rawMode == false);

    rawMode = true;
    const std::string adf = R"({"type":"doc","version":1,"content":[]})";
    (void)ComputeLongTextSeed(LongTextRichKind::Adf, adf, "x", dropped, rawMode);
    CHECK(rawMode == false);
}

TEST_CASE("ComputeRoundTripPreview: plain markdown survives the ADF round-trip non-lossy") {
    const RoundTripPreview rt = ComputeRoundTripPreview(LongTextRichKind::Adf, "Hello world");
    CHECK(rt.Rendered.find("Hello world") != std::string::npos);
    CHECK(rt.Lossy == false);
}

TEST_CASE("ComputeRoundTripPreview: None kind defaults to the ADF path") {
    const RoundTripPreview rt = ComputeRoundTripPreview(LongTextRichKind::None, "# Heading");
    CHECK(rt.Rendered.find("Heading") != std::string::npos);
    CHECK(rt.Lossy == false);
}

TEST_CASE("ComputeRoundTripPreview: Html kind round-trips through the HTML subset converter") {
    const RoundTripPreview rt = ComputeRoundTripPreview(LongTextRichKind::Html, "Plain paragraph text");
    CHECK(rt.Rendered.find("Plain paragraph text") != std::string::npos);
    // A plain paragraph is fully representable in the HTML subset → not lossy.
    CHECK(rt.Lossy == false);
}

TEST_CASE("ComputeRoundTripPreview: empty markdown yields empty render, not lossy") {
    const RoundTripPreview rt = ComputeRoundTripPreview(LongTextRichKind::Adf, "");
    CHECK(rt.Lossy == false);
}

// --- Seed-copy truncation plan + Save-diff baseline (CPP_CODE_AUDIT.md #1 regression) ---
//
// The long-text modal loads at most kBufferSize - 1 bytes of the seed into its fixed edit
// buffer. The Save diff MUST run against what was actually shown (LongTextSeedPlan::Shown):
// pre-fix it diffed against the untruncated seed, so opening + saving an unmodified >64 KiB
// GitHub/Jira description silently overwrote the tracker field with the truncated text.

TEST_CASE("PlanSeedCopy: seed within capacity is shown verbatim, not truncated") {
    const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy("hello", 64);
    CHECK(plan.Shown == "hello");
    CHECK(plan.Truncated == false);
}

TEST_CASE("PlanSeedCopy: seed exactly at capacity - 1 still fits") {
    const std::string seed(63, 'x');
    const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy(seed, 64);
    CHECK(plan.Shown == seed);
    CHECK(plan.Truncated == false);
}

TEST_CASE("PlanSeedCopy: seed at capacity is cut to capacity - 1 and flagged") {
    const std::string seed(64, 'x');
    const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy(seed, 64);
    CHECK(plan.Shown.size() == 63);
    CHECK(plan.Shown == seed.substr(0, 63));
    CHECK(plan.Truncated == true);
}

TEST_CASE("PlanSeedCopy: the cut never splits a character") {
    // Half a character is invalid UTF-8, which the JSON writer refuses at save time.
    const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy("ab\xC3\xA9z", 4);
    CHECK(plan.Shown == "ab");
    CHECK(plan.Truncated == true);
}

TEST_CASE("PlanSeedCopy: 128 KiB seed against the modal's real 64 KiB buffer") {
    const std::size_t kBufferSize = 64 * 1024; // ActiveLongTextEditorState::kBufferSize
    const std::string seed(128 * 1024, 'y');
    const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy(seed, kBufferSize);
    CHECK(plan.Shown.size() == kBufferSize - 1);
    CHECK(plan.Truncated == true);
}

TEST_CASE("PlanSeedCopy: a cut never splits a UTF-8 character") {
    const std::string euro = "\xE2\x82\xAC"; // three bytes
    const std::string seed = "ab" + euro + "c";
    for (const std::size_t capacity : {std::size_t(4), std::size_t(5)}) {
        const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy(seed, capacity);
        CHECK(plan.Shown == "ab");
        CHECK(plan.Truncated);
    }
    CHECK(TicketFieldEditorLongTextPure::PlanSeedCopy(seed, 6).Shown == "ab" + euro);
    const auto whole = TicketFieldEditorLongTextPure::PlanSeedCopy(seed, seed.size() + 1);
    CHECK(whole.Shown == seed);
    CHECK_FALSE(whole.Truncated);
}

TEST_CASE("NormalizeLineEndings: every line ending becomes a lone newline") {
    using TicketFieldEditorLongTextPure::NormalizeLineEndings;
    CHECK(NormalizeLineEndings("a\r\nb\r\n") == "a\nb\n");
    CHECK(NormalizeLineEndings("a\rb\r") == "a\nb\n");
    CHECK(NormalizeLineEndings("a\r\r\nb") == "a\n\nb");
    CHECK(NormalizeLineEndings("a\nb") == "a\nb");
    CHECK(NormalizeLineEndings("").empty());
}

TEST_CASE("PlanSeedCopy: zero and one-byte capacities degrade to an empty plan") {
    CHECK(TicketFieldEditorLongTextPure::PlanSeedCopy("abc", 0).Shown.empty());
    const auto one = TicketFieldEditorLongTextPure::PlanSeedCopy("abc", 1);
    CHECK(one.Shown.empty());
    CHECK(one.Truncated == true);
}

TEST_CASE("FitInsertion: text is cut to the room left, at a whole character") {
    using TicketFieldEditorLongTextPure::FitInsertion;
    CHECK(FitInsertion("hello", 58, 64) == "hello"); // fills the buffer to its last byte
    CHECK(FitInsertion("hello", 59, 64) == "hell");
    CHECK(FitInsertion("ab\xC3\xA9z", 60, 64) == "ab"); // the cut would fall inside the two-byte character
    CHECK(FitInsertion("ab\xC3\xA9z", 59, 64) == "ab\xC3\xA9");
    CHECK(FitInsertion("\xF0\x9F\x98\x80", 60, 64).empty()); // four bytes, room for three
    CHECK(FitInsertion("x", 63, 64).empty());                // full
    CHECK(FitInsertion("x", 64, 64).empty());                // over the limit: no wrap-around
    CHECK(FitInsertion("x", 1000, 64).empty());
    CHECK(FitInsertion("x", 0, 0).empty());
    CHECK(FitInsertion("", 10, 64).empty());
}

TEST_CASE("ShouldQueueLongTextEdit: unmodified truncated buffer never queues a write-back") {
    const std::size_t kBufferSize = 64 * 1024;
    const std::string fullSeed(100 * 1024, 'z');
    const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy(fullSeed, kBufferSize);
    // The buffer content on an untouched open-then-save is exactly plan.Shown.
    const std::string& untouchedBuffer = plan.Shown;
    // Regression: diffing against the SHOWN seed → no PUT. (Diffing against fullSeed — the
    // pre-fix behaviour — would report a change and queue the truncating write-back.)
    CHECK(TicketFieldEditorLongTextPure::ShouldQueueLongTextEdit(untouchedBuffer, plan.Shown) == false);
    CHECK(untouchedBuffer != fullSeed);
}

TEST_CASE("ShouldQueueLongTextEdit: a real edit still queues") {
    CHECK(TicketFieldEditorLongTextPure::ShouldQueueLongTextEdit("edited", "seed") == true);
    CHECK(TicketFieldEditorLongTextPure::ShouldQueueLongTextEdit("", "seed") == true);
    CHECK(TicketFieldEditorLongTextPure::ShouldQueueLongTextEdit("same", "same") == false);
}

TEST_CASE("ShouldConfirmLongTextDiscard: only typed text that a close would lose asks first") {
    using TicketFieldEditorLongTextPure::ShouldConfirmLongTextDiscard;
    CHECK(ShouldConfirmLongTextDiscard("edited", "seed", /*seedLoading=*/false) == true);
    CHECK(ShouldConfirmLongTextDiscard("", "seed", false) == true); // clearing the field is an edit too
    CHECK(ShouldConfirmLongTextDiscard("same", "same", false) == false);
    CHECK(ShouldConfirmLongTextDiscard("", "", false) == false);
}

TEST_CASE("ShouldConfirmLongTextDiscard: a seed still loading has nothing to lose") {
    using TicketFieldEditorLongTextPure::ShouldConfirmLongTextDiscard;
    // The buffer holds a placeholder the worker's post-back overwrites, typed-over or not.
    CHECK(ShouldConfirmLongTextDiscard("Loading description...", "Loading description...", true) == false);
    CHECK(ShouldConfirmLongTextDiscard("typed over the placeholder", "Loading description...", true) == false);
}

TEST_CASE("ShouldConfirmLongTextDiscard: an untouched truncated document closes without asking") {
    const std::string fullSeed(100 * 1024, 'z');
    const auto plan = TicketFieldEditorLongTextPure::PlanSeedCopy(fullSeed, 64 * 1024);
    CHECK(TicketFieldEditorLongTextPure::ShouldConfirmLongTextDiscard(plan.Shown, plan.Shown, false) == false);
}

TEST_CASE("AssessLongTextSaveFidelity: clean save has no loss and no ack gate") {
    const auto f = TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(
        /*rawMode=*/false, /*droppedAdfNodeTypes=*/{}, /*roundTripLossy=*/false, /*seedTruncated=*/false,
        /*conversionFailed=*/false);
    CHECK(f.LossPossible == false);
    CHECK(f.RequireAck == false);
    CHECK(f.ToastSummary.empty());
}

TEST_CASE("AssessLongTextSaveFidelity: truncation is a definite loss and gates Save") {
    const auto f =
        TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(false, {}, false, /*seedTruncated=*/true, false);
    CHECK(f.LossPossible == true);
    CHECK(f.RequireAck == true);
    CHECK(f.ToastSummary.find("exceeds the editor buffer") != std::string::npos);
}

TEST_CASE("AssessLongTextSaveFidelity: dropped ADF nodes gate Save and list up to five") {
    const auto f = TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(false, {"panel", "mention", "inlineCard"},
                                                                             false, false, false);
    CHECK(f.LossPossible == true);
    CHECK(f.RequireAck == true);
    CHECK(f.ToastSummary.find("panel") != std::string::npos);
    CHECK(f.ToastSummary.find("mention") != std::string::npos);
    CHECK(f.ToastSummary.find("inlineCard") != std::string::npos);
}

TEST_CASE("AssessLongTextSaveFidelity: more than five dropped node types are elided with an ellipsis") {
    const auto f = TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(false, {"a", "b", "c", "d", "e", "f", "g"},
                                                                             false, false, false);
    CHECK(f.RequireAck == true);
    CHECK(f.ToastSummary.find("...") != std::string::npos);
    // The sixth+ node types are not spelled out.
    CHECK(f.ToastSummary.find("f") == std::string::npos);
}

TEST_CASE("AssessLongTextSaveFidelity: a lossy round-trip gates Save") {
    const auto f =
        TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(false, {}, /*roundTripLossy=*/true, false, false);
    CHECK(f.LossPossible == true);
    CHECK(f.RequireAck == true);
    CHECK(f.ToastSummary.find("round-trip") != std::string::npos);
}

TEST_CASE("AssessLongTextSaveFidelity: a converter failure gates Save") {
    const auto f =
        TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(false, {}, false, false, /*conversionFailed=*/true);
    CHECK(f.LossPossible == true);
    CHECK(f.RequireAck == true);
    CHECK(f.ToastSummary.find("could not be converted") != std::string::npos);
}

TEST_CASE("AssessLongTextSaveFidelity: raw HTML warns best-effort but does NOT gate Save") {
    const auto f = TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(/*rawMode=*/true, {}, false, false, false);
    CHECK(f.LossPossible == true);
    CHECK(f.RequireAck == false);
    CHECK(f.ToastSummary.find("verbatim") != std::string::npos);
}

TEST_CASE("AssessLongTextSaveFidelity: multiple signals join in precedence order") {
    const auto f = TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(
        /*rawMode=*/true, {"panel"}, /*roundTripLossy=*/true, /*seedTruncated=*/true, /*conversionFailed=*/true);
    CHECK(f.LossPossible == true);
    CHECK(f.RequireAck == true);
    // Precedence: conversion-failure, truncation, dropped nodes, round-trip, raw — separated by "; ".
    const auto conv = f.ToastSummary.find("could not be converted");
    const auto trunc = f.ToastSummary.find("exceeds the editor buffer");
    const auto dropped = f.ToastSummary.find("panel");
    const auto rt = f.ToastSummary.find("round-trip");
    const auto raw = f.ToastSummary.find("verbatim");
    CHECK(conv != std::string::npos);
    CHECK(conv < trunc);
    CHECK(trunc < dropped);
    CHECK(dropped < rt);
    CHECK(rt < raw);
    CHECK(f.ToastSummary.find("; ") != std::string::npos);
}

TEST_CASE("LongTextDraftScope names the tracker site, the issue and the field (#2504)") {
    using TicketFieldEditorLongTextPure::LegacyLongTextDraftScope;
    using TicketFieldEditorLongTextPure::LongTextDraftScope;
    CHECK(LongTextDraftScope("site-a", "PROJ-12", "description") == "site-a|PROJ-12|description");
    // The same issue key on two sites keeps two drafts.
    CHECK(LongTextDraftScope("site-a", "PROJ-12", "description") !=
          LongTextDraftScope("site-b", "PROJ-12", "description"));
    CHECK(LongTextDraftScope("site-a", "PROJ-12", "description") !=
          LongTextDraftScope("site-a", "PROJ-12", "environment"));
    // No site to name: nothing is kept.
    CHECK(LongTextDraftScope("", "PROJ-12", "description").empty());
    CHECK(LegacyLongTextDraftScope("PROJ-12", "description") == "PROJ-12|description");
    CHECK(LongTextDraftScope("site-a", "PROJ-12", "description") != LegacyLongTextDraftScope("PROJ-12", "description"));
}

TEST_CASE("LegacyLongTextDraftAdoptable: a site-less draft comes back only when one site is open (#2504)") {
    using TicketFieldEditorLongTextPure::LegacyLongTextDraftAdoptable;
    // Every live pane is on the editor's site: no other site could have kept it.
    CHECK(LegacyLongTextDraftAdoptable({"site-a"}, "site-a"));
    CHECK(LegacyLongTextDraftAdoptable({"site-a", "site-a"}, "site-a"));
    // Two sites open: the draft could belong to either, so neither gets it.
    CHECK_FALSE(LegacyLongTextDraftAdoptable({"site-a", "site-b"}, "site-a"));
    CHECK_FALSE(LegacyLongTextDraftAdoptable({"site-a", "site-b"}, "site-b"));
    // The one live site is not the editor's.
    CHECK_FALSE(LegacyLongTextDraftAdoptable({"site-b"}, "site-a"));
    // No site to name, or no live context.
    CHECK_FALSE(LegacyLongTextDraftAdoptable({"site-a"}, ""));
    CHECK_FALSE(LegacyLongTextDraftAdoptable({}, "site-a"));
}

// Mention token (docs/plans/input-ux-w3-description-templates.md § S1): the long-text seed and round-trip preview
// keep a Jira mention instead of flattening it, so a save writes the mention back.
TEST_CASE("ComputeLongTextSeed / ComputeRoundTripPreview: a mention survives") {
    std::vector<std::string> dropped;
    bool rawMode = true;
    const std::string adf =
        R"({"type":"doc","version":1,"content":[{"type":"paragraph","content":[{"type":"text","text":"hi "},)"
        R"({"type":"mention","attrs":{"id":"557058:abc","text":"@Jo Doe"}}]}]})";
    const std::string seed = ComputeLongTextSeed(LongTextRichKind::Adf, adf, "fallback", dropped, rawMode);
    CHECK(seed == "hi [@Jo Doe](mention:557058:abc)");
    CHECK(dropped.empty());
    const RoundTripPreview rt = ComputeRoundTripPreview(LongTextRichKind::Adf, seed);
    CHECK(rt.Rendered == seed);
    CHECK_FALSE(rt.Lossy);
}

TEST_CASE("ClassifyRichValue: a non-string \"type\" is not ADF and does not throw" *
          doctest::test_suite("[high-risk]")) {
    // A tracker can return any JSON in a rich field. nlohmann's value() throws on a present key of
    // another type, and this function is called from the draw path with nothing to catch it.
    for (const char* rich : {R"({"type":5})", R"({"type":null})", R"({"type":["doc"]})", R"({"type":{"a":"doc"}})",
                             R"({"type":true})", R"(  {"type":1.5})"}) {
        CAPTURE(rich);
        LongTextRichKind kind = LongTextRichKind::Adf;
        CHECK_NOTHROW(kind = ClassifyRichValue(rich));
        CHECK(kind == LongTextRichKind::None);
        CHECK(TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown(rich, "plain") == "plain");
    }
    CHECK(ClassifyRichValue(R"({"type":"doc","content":[]})") == LongTextRichKind::Adf);
}

TEST_CASE("FitDraftToEditor: a kept edit stays in the mode it was typed in (#3314)") {
    const auto fit = [](const char* text, bool rawDraft, bool rawEditor) {
        const LongTextDraftFit out = FitDraftToEditor(text, rawDraft, rawEditor);
        return std::make_pair(out.Text, out.RawMode);
    };
    CHECK(fit("*a*", false, false) == std::make_pair(std::string("*a*"), false));
    CHECK(fit("x <b>a</b>", true, true) == std::make_pair(std::string("x <b>a</b>"), true));
    CHECK(fit("x <b>a</b>", true, false) == std::make_pair(std::string("x <b>a</b>"), true));
    CHECK(fit("*a*", false, true) == std::make_pair(std::string("<p><em>a</em></p>"), true));
    // Markdown that shows markup as text stays text, however much it looks like HTML.
    CHECK(fit("<img src=x> see </b>", false, false) == std::make_pair(std::string("<img src=x> see </b>"), false));
    CHECK(fit("<img src=x> see </b>", false, true).first.find("<img") == std::string::npos);
}

TEST_CASE("ComputeLongTextSeed: formatting that a save would remove needs an acknowledgement (#3313)") {
    std::vector<std::string> dropped;
    bool rawMode = false;
    const std::string adf = R"({"type":"doc","version":1,"content":[{"type":"panel"},{"type":"paragraph","content":[)"
                            R"({"type":"text","text":"x","marks":[{"type":"underline"}]}]}]})";
    CHECK(ComputeLongTextSeed(LongTextRichKind::Adf, adf, "", dropped, rawMode) == "x");
    CHECK(dropped == std::vector<std::string>{"panel", "underline"});

    CHECK(ComputeLongTextSeed(LongTextRichKind::Html, "<p style=\"text-align:center\"><u>x</u></p>", "", dropped,
                              rawMode) == "x\n\n");
    CHECK_FALSE(rawMode);
    CHECK(dropped == std::vector<std::string>{"alignment", "underline"});
    const auto fidelity =
        TicketFieldEditorLongTextPure::AssessLongTextSaveFidelity(rawMode, dropped, false, false, false);
    CHECK(fidelity.RequireAck);
    CHECK(fidelity.ToastSummary.find("alignment, underline") != std::string::npos);

    // Names come from the server: short and plain.
    const std::string oddMark = std::string(R"({"type":"doc","version":1,"content":[{"type":"paragraph","content":[)") +
                                R"({"type":"text","text":"x","marks":[{"type":"a\nb)" + std::string(500, 'c') +
                                R"("}]}]}]})";
    (void)ComputeLongTextSeed(LongTextRichKind::Adf, oddMark, "", dropped, rawMode);
    CHECK(dropped == std::vector<std::string>{"a?b" + std::string(37, 'c')});

    // Raw mode keeps the HTML, so nothing is lost there.
    (void)ComputeLongTextSeed(LongTextRichKind::Html, "<p><u>x</u><mark>y</mark></p>", "", dropped, rawMode);
    CHECK(rawMode);
    CHECK(dropped.empty());
}
