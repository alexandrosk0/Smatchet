// Draws Markdown previews and selectable text in a headless ImGui context and checks where things land, what a copy
// puts on the clipboard, and which run answers Ctrl+A and Ctrl+C.

#include "CodeColorView.h"
#include "MarkdownPreviewRender.h"
#include "SelectableTextRun.h"
#include "SelectableTextRun_detail.h"
#include "SmatchetTheme.h"
#include "SmatchetThemeIds.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace {

using MarkdownPreviewRender::Options;
using SelectableText::Context;

std::string& Clipboard() {
    static std::string s_text;
    return s_text;
}

struct Rig {
    Rig() : ctx(ImGui::CreateContext()) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1600.0f, 1200.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.Fonts->AddFontDefault();
        ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
            Clipboard() = text;
        };
        Clipboard().clear();
    }
    ~Rig() { ImGui::DestroyContext(ctx); }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    static void Frame(const std::function<void()>& draw) {
        ImGui::NewFrame();
        draw();
        ImGui::Render();
    }
    /// Draws `draw` in a window of its own.
    static void Window(const char* name, ImVec2 pos, ImVec2 size, const std::function<void()>& draw) {
        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(size);
        if (ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
            draw();
        }
        ImGui::End();
    }
    static void MouseTo(ImVec2 pos) { ImGui::GetIO().AddMousePosEvent(pos.x, pos.y); }
    static void Button(bool down) { ImGui::GetIO().AddMouseButtonEvent(0, down); }
    static void Chord(ImGuiKey key, bool down) {
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, down);
        ImGui::GetIO().AddKeyEvent(key, down);
    }

    ImGuiContext* ctx;
};

/// A preview drawn at one width with everything selected.
struct Drawn {
    std::vector<SelectableText::Segment> segments;
    std::string text;
    ImVec2 size;
    float left = 0.0f;
};

Drawn DrawSelected(const std::string& md, float width, Options opts = Options()) {
    Drawn out;
    Context sel;
    opts.existingSelCtx = &sel;
    Rig::Frame([&] {
        Rig::Window("w", ImVec2(0, 0), ImVec2(1500, 1100), [&] {
            ImGui::BeginChild("c", ImVec2(width, 0.0f));
            out.left = ImGui::GetCursorScreenPos().x;
            ImGui::BeginGroup();
            MarkdownPreviewRender::Render(md, opts);
            ImGui::EndGroup();
            out.size = ImGui::GetItemRectSize();
            ImGui::EndChild();
        });
    });
    if (!sel.segments.empty()) {
        sel.hasSelection = true;
        sel.selStartSeg = 0;
        sel.selEndSeg = sel.segments.back().docOrder;
        sel.selEndChar = static_cast<int>(sel.segments.back().textOwned.size());
    }
    out.segments = sel.segments;
    out.text = SelectableText::GetSelectedText(sel);
    return out;
}

int LineCount(const Drawn& d) {
    std::vector<float> rows;
    for (const SelectableText::Segment& s : d.segments) {
        if (std::find(rows.begin(), rows.end(), s.pos.y) == rows.end())
            rows.push_back(s.pos.y);
    }
    return static_cast<int>(rows.size());
}

float RightEdge(const Drawn& d) {
    float right = 0.0f;
    for (const SelectableText::Segment& s : d.segments)
        right = (std::max)(right, s.pos.x + s.totalWidth - d.left);
    return right;
}

const SelectableText::Segment& Find(const Drawn& d, const std::string& text) {
    const auto it = std::find_if(d.segments.begin(), d.segments.end(),
                                 [&](const SelectableText::Segment& s) { return s.textOwned == text; });
    REQUIRE(it != d.segments.end());
    return *it;
}

} // namespace

TEST_CASE_FIXTURE(Rig, "Copied text keeps the spaces and line breaks at the ends of its lines (#3184)") {
    const std::string md = "alpha beta gamma delta";
    const Drawn wrapped = DrawSelected(md, 90.0f);
    REQUIRE(LineCount(wrapped) >= 2);
    CHECK(wrapped.text == md);
    CHECK(DrawSelected("one  \ntwo", 500.0f).text == "one\ntwo");
}

TEST_CASE_FIXTURE(Rig, "Words are drawn and copied without spaces the source does not have (#3208)") {
    CHECK(DrawSelected("Use **foo**, then see [docs](https://x.y).", 900.0f).text == "Use foo, then see docs.");
    CHECK(DrawSelected("un**believ**able", 900.0f).text == "unbelievable");
    CHECK(DrawSelected("`foo`.bar", 900.0f).text == "foo.bar");
    CHECK(DrawSelected("**a** b", 900.0f).text == "a b");
    const Drawn d = DrawSelected("**foo**, x", 900.0f);
    const SelectableText::Segment& foo = Find(d, "foo");
    CHECK(Find(d, ",").pos.x == doctest::Approx(foo.pos.x + foo.totalWidth));
    // A comma never starts a line: it stays with the word it belongs to.
    for (float width = 60.0f; width < 200.0f; width += 7.0f) {
        CAPTURE(width);
        const Drawn narrow = DrawSelected("aaa bbb ccc **ddd**, eee", width);
        CHECK(Find(narrow, ",").pos.y == Find(narrow, "ddd").pos.y);
        CHECK(narrow.text == "aaa bbb ccc ddd, eee");
    }
}

TEST_CASE_FIXTURE(Rig, "A word wider than the line goes on over several lines (#3209)") {
    const std::string url = "https://example.com/" + std::string(200, 'a');
    const Drawn d = DrawSelected("see " + url + " now", 300.0f);
    CHECK(d.text == "see " + url + " now");
    CHECK(RightEdge(d) <= 300.0f);
    CHECK(LineCount(d) >= 3);
    int linked = 0;
    for (const SelectableText::Segment& s : d.segments)
        linked += s.href != nullptr ? 1 : 0;
    CHECK(linked >= 3); // every piece opens the link

    std::string cyrillic;
    for (int i = 0; i < 120; ++i)
        cyrillic += "\xD0\xB6";
    const Drawn c = DrawSelected(cyrillic, 200.0f);
    CHECK(c.text == cyrillic);
    CHECK(RightEdge(c) <= 200.0f);
    for (const SelectableText::Segment& s : c.segments)
        CHECK(s.textOwned.size() % 2 == 0); // cut between characters
}

TEST_CASE_FIXTURE(Rig, "A line narrower than one character still ends (#3209)") {
    CHECK(DrawSelected("wide **words**", 1.0f).text == "wide words");
}

TEST_CASE_FIXTURE(Rig, "Tables in a tooltip fit the wrap width (#3210)") {
    Options tooltip;
    tooltip.mode = MarkdownPreviewRender::Mode::Tooltip;
    tooltip.wrapWidth = 600.0f;
    const Drawn small = DrawSelected("|a|b|c|d|\n|-|-|-|-|\n|1|2|3|4|", 1400.0f, tooltip);
    (void)small; // the first frame of a table only measures it
    const Drawn d = DrawSelected("|a|b|c|d|\n|-|-|-|-|\n|1|2|3|4|", 1400.0f, tooltip);
    CHECK(d.size.x < 300.0f);
    const std::string words = "many words in one single cell that have to be wrapped to fit the tooltip width at all";
    const std::string wide = "|" + words + "|" + words + "|\n|-|-|\n|" + words + "|x|";
    DrawSelected(wide, 1400.0f, tooltip);
    CHECK(DrawSelected(wide, 1400.0f, tooltip).size.x <= 602.0f);
    CHECK(DrawSelected("short", 1400.0f, tooltip).size.x < 100.0f);
    // Many columns: an even share is too narrow for a word, which is drawn whole all the same.
    std::string columns = "|";
    std::string rule = "|";
    for (int i = 0; i < 12; ++i) {
        columns += "Responsible|";
        rule += "-|";
    }
    Find(DrawSelected(columns + "\n" + rule, 1400.0f, tooltip), "Responsible");
}

TEST_CASE_FIXTURE(Rig, "Word widths follow the font size (#3211)") {
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan("alpha beta", *plan);
    const auto betaOffset = [&](float scale) {
        Context sel;
        Options opts;
        opts.existingSelCtx = &sel;
        ImGui::GetStyle().FontScaleMain = scale;
        Frame([&] {
            Window("w", ImVec2(0, 0), ImVec2(900, 900), [&] { MarkdownPreviewRender::RenderPlan(*plan, opts); });
        });
        REQUIRE(sel.segments.size() == 3);
        return sel.segments[2].pos.x - sel.segments[0].pos.x;
    };
    const float normal = betaOffset(1.0f);
    CHECK(betaOffset(2.0f) == doctest::Approx(normal * 2.0f).epsilon(0.05));
    CHECK(betaOffset(1.0f) == normal);
}

TEST_CASE_FIXTURE(Rig, "Each nested list adds one step of indent, up to a limit (#3212)") {
    std::string md;
    for (int i = 0; i < 5; ++i)
        md += std::string(static_cast<std::size_t>(i) * 2, ' ') + "- L" + std::to_string(i) + "\n";
    const Drawn d = DrawSelected(md, 900.0f);
    const float first = Find(d, "L0").pos.x;
    for (int i = 1; i < 5; ++i)
        CHECK(Find(d, "L" + std::to_string(i)).pos.x - first == doctest::Approx(16.0f * static_cast<float>(i)));

    // 16000 levels in 32 KB took over half a second in every frame.
    std::string hostile;
    for (int i = 0; i < 16000; ++i)
        hostile += "- ";
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(hostile + "x", *plan);
    int indents = 0;
    for (const MarkdownPreviewRender::PreviewPlan::Block& b : plan->blocks)
        indents += b.indent && b.kind == MarkdownPreviewRender::PreviewPlan::Block::kListItemBegin ? 1 : 0;
    CHECK(indents < MarkdownPreviewRender::kMaxIndentedNesting);
}

TEST_CASE_FIXTURE(Rig, "Nested quotes end where they began") {
    std::string quotes(200, '>');
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(quotes + " x\n\nafter", *plan);
    int open = 0;
    for (const MarkdownPreviewRender::PreviewPlan::Block& b : plan->blocks) {
        if (b.indent)
            open += b.kind == MarkdownPreviewRender::PreviewPlan::Block::kQuoteBegin ? 1 : -1;
        CHECK(open <= MarkdownPreviewRender::kMaxIndentedNesting);
    }
    CHECK(open == 0);
}

TEST_CASE_FIXTURE(Rig, "Line breaks and lists in a table cell are drawn as such (#3293)") {
    const Drawn d = DrawSelected("|h|\n|-|\n|one<br>two<br/>three<br>- item<br>2. num|", 900.0f);
    CHECK(d.text == "h\none\ntwo\nthree\n\xE2\x80\xA2 item\n2. num");
    CHECK(DrawSelected("|h|\n|-|\n|a \\<br> b|", 900.0f).text == "h\na <br> b");
    CHECK(DrawSelected("a &lt; b &amp; c", 900.0f).text == "a < b & c");
}

TEST_CASE_FIXTURE(Rig, "Code rows line up with their selection, blank lines included (#3202)") {
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    for (const char* lang : {"python", ""}) {
        CAPTURE(lang);
        const Drawn d = DrawSelected(std::string("```") + lang + "\na = 1\n\n\nb = 2\n```\nafter", 900.0f);
        const float rows = (Find(d, "after").pos.y - Find(d, "a = 1\n").pos.y);
        const float step = Find(d, "b = 2\n").pos.y - Find(d, "a = 1\n").pos.y;
        // Three steps down to `b`, then its own row (and one empty row after coloured code) before the next text.
        CHECK(rows >= step / 3.0f * 4.0f - 1.0f);
        CHECK(rows <= step / 3.0f * 5.0f + 1.0f);
    }
}

TEST_CASE_FIXTURE(Rig, "Tokens cached for one text are never used for a text of another length (#3203)") {
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    smatchet::code_color::ResetCacheForTest();
    using smatchet::code_color::CodeLang;
    constexpr std::uint64_t kSharedHash = 42; // an author can prepare two texts with the same hash
    const std::string longer = "x = 1 # and more";
    const std::string shorter = "y = 2";
    const auto whole = smatchet::code_color::TokenizeCachedWithHashForTest(longer.data(), longer.size(),
                                                                           CodeLang::Python, kSharedHash);
    const auto part = smatchet::code_color::TokenizeCachedWithHashForTest(shorter.data(), shorter.size(),
                                                                          CodeLang::Python, kSharedHash);
    REQUIRE(!whole->empty());
    REQUIRE(!part->empty());
    CHECK(part->back().start + part->back().length <= static_cast<int>(shorter.size()));
}

TEST_CASE_FIXTURE(Rig, "Drawing more code lines than the cache holds tokenizes each one once (#3193)") {
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    smatchet::code_color::ResetCacheForTest();
    constexpr int kLines = 400; // over the default cap of 256
    const auto drawAll = [&] {
        Frame([&] {
            Window("w", ImVec2(0, 0), ImVec2(900, 900), [&] {
                for (int i = 0; i < kLines; ++i)
                    smatchet::code_color::DrawColoredCode(("local v" + std::to_string(i) + " = 1").c_str(),
                                                          smatchet::code_color::CodeLang::Json);
            });
        });
    };
    drawAll();
    const std::size_t built = smatchet::code_color::GetCacheRebuildCountForTest();
    CHECK(built == static_cast<std::size_t>(kLines));
    drawAll();
    drawAll();
    CHECK(smatchet::code_color::GetCacheRebuildCountForTest() == built);

    // A new text drawn first, before the ones that are already cached, does not push them out one after another.
    const auto withNewLine = [&] {
        smatchet::code_color::DrawColoredCode("local fresh = 1", smatchet::code_color::CodeLang::Json);
        for (int i = 0; i < kLines; ++i)
            smatchet::code_color::DrawColoredCode(("local v" + std::to_string(i) + " = 1").c_str(),
                                                  smatchet::code_color::CodeLang::Json);
    };
    Frame([&] { Window("w", ImVec2(0, 0), ImVec2(900, 900), withNewLine); });
    CHECK(smatchet::code_color::GetCacheRebuildCountForTest() == built + 1);
}

namespace {

ImVec2 Off(ImVec2 p, float x, float y) { return ImVec2(p.x + x, p.y + y); }

/// Two windows with one selectable run each and a text field in the second, and a window without any run.
struct TwoPanels {
    char field[32] = "field";
    ImVec2 textA;
    ImVec2 textB;
    ImVec2 fieldPos;
    ImVec2 emptyA;
    ImVec2 gridPos;
    ImVec2 scrollbarA;
    Context* runA = nullptr;
    Context* runB = nullptr;

    void Draw() {
        Rig::Window("grid", ImVec2(0, 400), ImVec2(400, 300), [&] {
            gridPos = Off(ImGui::GetCursorScreenPos(), 5, 5);
            ImGui::Selectable("cell");
        });
        Rig::Window("A", ImVec2(0, 0), ImVec2(400, 300), [&] {
            textA = ImGui::GetCursorScreenPos();
            emptyA = ImVec2(textA.x + 200.0f, textA.y + 200.0f);
            runA = &DrawRun("##runA", "alpha words");
            ImGui::Dummy(ImVec2(10.0f, 2000.0f)); // the window scrolls
            const ImRect bar = ImGui::GetWindowScrollbarRect(ImGui::GetCurrentWindow(), ImGuiAxis_Y);
            scrollbarA = ImVec2(bar.GetCenter().x, bar.Min.y + 5.0f);
        });
        Rig::Window("B", ImVec2(500, 0), ImVec2(400, 300), [&] {
            textB = ImGui::GetCursorScreenPos();
            runB = &DrawRun("##runB", "bravo words");
            fieldPos = ImGui::GetCursorScreenPos();
            ImGui::InputText("##field", field, sizeof(field));
        });
    }
    static Context& DrawRun(const char* id, const char* text) {
        Context& ctx = SelectableText::Begin(id);
        Options opts;
        opts.existingSelCtx = &ctx;
        MarkdownPreviewRender::Render(text, opts);
        SelectableText::End(ctx);
        return ctx;
    }
    void Step() {
        Rig::Frame([&] { Draw(); });
    }
    void Click(ImVec2 at, ImVec2 dragTo) {
        Rig::MouseTo(at);
        Step();
        Rig::Button(true);
        Step();
        Rig::MouseTo(dragTo);
        Step();
        Rig::Button(false);
        Step();
        Step();
    }
    void Press(ImGuiKey key) {
        Rig::Chord(key, true);
        Step();
        Rig::Chord(key, false);
        Step();
    }
};

} // namespace

TEST_CASE_FIXTURE(Rig, "Ctrl+C copies from the run the user works in, not from an old selection (#3183)") {
    TwoPanels ui;
    ui.Step();
    ui.Step();
    ui.Click(Off(ui.textA, 0, 5), Off(ui.textA, 30, 5));
    ui.Press(ImGuiKey_C);
    CHECK_FALSE(Clipboard().empty());
    CHECK(std::string("alpha words").find(Clipboard()) == 0);

    // The keyboard moves to another window without a click: the selection stays, but the keys are not this run's.
    Clipboard() = "row";
    Frame([&] {
        ui.Draw();
        ImGui::SetWindowFocus("grid");
    });
    ui.Step();
    ui.Press(ImGuiKey_C);
    CHECK(SelectableText::HasSelection(*ui.runA));
    CHECK(Clipboard() == "row");

    // Scrolling to look at the rest keeps the selection.
    ui.Click(ui.scrollbarA, ui.scrollbarA);
    CHECK(SelectableText::HasSelection(*ui.runA));

    // A click in the other panel's empty part takes the keyboard away and drops the selection.
    Clipboard() = "cells";
    ui.Click(Off(ui.textB, 200, 200), Off(ui.textB, 200, 200));
    CHECK_FALSE(SelectableText::HasSelection(*ui.runA));
    ui.Press(ImGuiKey_C);
    CHECK(Clipboard() == "cells");
}

TEST_CASE_FIXTURE(Rig, "A text field keeps Ctrl+C and Ctrl+A for itself (#3183, #3218)") {
    TwoPanels ui;
    ui.Step();
    ui.Step();
    ui.Click(Off(ui.textB, 0, 5), Off(ui.textB, 30, 5));
    ui.Click(Off(ui.fieldPos, 5, 5), Off(ui.fieldPos, 5, 5));
    MouseTo(Off(ui.textB, 5, 5));
    ui.Press(ImGuiKey_A);
    Clipboard().clear();
    ui.Press(ImGuiKey_C);
    CHECK(Clipboard() == "field");
}

TEST_CASE_FIXTURE(Rig, "Ctrl+A over a run does nothing while another window has the keyboard (#3218)") {
    TwoPanels ui;
    ui.Step();
    ui.Step();
    ui.Click(ui.gridPos, ui.gridPos); // the grid has the keyboard
    MouseTo(Off(ui.textA, 5, 5));
    ui.Step();
    ui.Press(ImGuiKey_A);
    CHECK_FALSE(SelectableText::HasSelection(*ui.runA));
    Clipboard() = "rows";
    ui.Press(ImGuiKey_C);
    CHECK(Clipboard() == "rows");

    // In its own window the hovered run takes it.
    ui.Click(ui.emptyA, ui.emptyA);
    MouseTo(Off(ui.textA, 5, 5));
    ui.Step();
    ui.Press(ImGuiKey_A);
    CHECK(SelectableText::GetSelectedText(*ui.runA) == "alpha words");
    CHECK_FALSE(SelectableText::HasSelection(*ui.runB));
}

TEST_CASE_FIXTURE(Rig, "Ctrl+C works while the run's own menu is open") {
    TwoPanels ui;
    ui.Step();
    ui.Step();
    ui.Click(Off(ui.textA, 0, 5), Off(ui.textA, 30, 5));
    const std::string selected = SelectableText::GetSelectedText(*ui.runA);
    REQUIRE_FALSE(selected.empty());
    ImGui::GetIO().AddMouseButtonEvent(1, true);
    ui.Step();
    ImGui::GetIO().AddMouseButtonEvent(1, false);
    ui.Step();
    ui.Step();
    REQUIRE(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
    Clipboard().clear();
    ui.Press(ImGuiKey_C);
    CHECK(Clipboard() == selected);
}

TEST_CASE_FIXTURE(Rig, "Selection ends lie between characters, never inside one (#3216)") {
    SelectableText::Segment s;
    s.textOwned = "\xC3\xA9"
                  "a\xE4\xB8\xAD";
    Frame([&] {
        s.font = ImGui::GetFont();
        s.fontSize = ImGui::GetFontSize();
        s.totalWidth = ImGui::CalcTextSize(s.textOwned.c_str()).x;
        std::vector<int> seen;
        for (float x = -2.0f; x < s.totalWidth + 5.0f; x += 0.5f) {
            const int at = SelectableText::detail::HitTestCharOffset(s, x);
            CHECK((at == 0 || at == 2 || at == 3 || at == 6));
            CHECK((seen.empty() || at >= seen.back()));
            seen.push_back(at);
        }
        CHECK(seen.front() == 0);
        CHECK(seen.back() == 6);
    });
}

namespace {

/// A chat-like list of turns in one run, some of them skipped.
Context& DrawTurns(const std::vector<std::string>& turns, const std::vector<bool>& visible) {
    Context* used = nullptr;
    Rig::Frame([&] {
        Rig::Window("chat", ImVec2(0, 0), ImVec2(800, 800), [&] {
            Context& ctx = SelectableText::Begin("##turns");
            used = &ctx;
            Options opts;
            opts.existingSelCtx = &ctx;
            for (std::size_t i = 0; i < turns.size(); ++i) {
                if (!visible[i] && !SelectableText::WantsAllSegments(ctx)) {
                    SelectableText::SkipSegments(ctx, 3); // "word", space, "word"
                    continue;
                }
                MarkdownPreviewRender::Render(turns[i], opts);
            }
            SelectableText::End(ctx);
        });
    });
    REQUIRE(used != nullptr);
    return *used;
}

} // namespace

TEST_CASE_FIXTURE(Rig, "A selection stays on its text when turns above are skipped, and a copy is complete (#3217)") {
    const std::vector<std::string> turns = {"one first", "two second", "three third", "four fourth"};
    const std::vector<bool> all(4, true);
    Context& ctx = DrawTurns(turns, all);
    // "second" to "third"
    ctx.hasSelection = true;
    ctx.selStartSeg = 5;
    ctx.selStartChar = 0;
    ctx.selStartText = "second";
    ctx.selEndSeg = 8;
    ctx.selEndChar = 5;
    ctx.selEndText = "third";
    CHECK(SelectableText::GetSelectedText(ctx) == "second\nthree third");
    DrawTurns(turns, {false, true, true, true});
    CHECK(SelectableText::GetSelectedText(ctx) == "second\nthree third");

    // Select all, with turns off screen at both ends, then copy.
    DrawTurns(turns, {false, true, false, false});
    SelectableText::detail::SelectAllSegments(ctx, SelectableText::detail::DocSegmentCount(ctx));
    REQUIRE_FALSE(ctx.segments.empty());
    const ImVec2 onText = ctx.segments.front().pos;
    MouseTo(ImVec2(onText.x + 2.0f, onText.y + 2.0f));
    DrawTurns(turns, {false, true, false, false});
    Button(true); // gives the run the keyboard
    DrawTurns(turns, {false, true, false, false});
    Button(false);
    DrawTurns(turns, {false, true, false, false});
    Chord(ImGuiKey_A, true);
    DrawTurns(turns, {false, true, false, false});
    Chord(ImGuiKey_A, false);
    DrawTurns(turns, {false, true, false, false});
    Chord(ImGuiKey_C, true);
    DrawTurns(turns, {false, true, false, false});
    CHECK(ctx.copyPending); // not everything is registered, so the copy waits a frame
    DrawTurns(turns, {false, true, false, false});
    CHECK(Clipboard() == "one first\ntwo second\nthree third\nfour fourth");
    CHECK_FALSE(ctx.copyPending);
}

TEST_CASE_FIXTURE(Rig, "A selection is dropped when its text is replaced (#3217)") {
    Context& ctx = DrawTurns({"one first", "two second"}, {true, true});
    ctx.hasSelection = true;
    ctx.selStartSeg = 3;
    ctx.selStartText = "two";
    ctx.selEndSeg = 5;
    ctx.selEndChar = 3;
    ctx.selEndText = "seco";
    DrawTurns({"one first", "two second"}, {true, true}); // a longer last word, as while streaming, is no change
    CHECK(ctx.hasSelection);
    DrawTurns({"one first", "zzz second"}, {true, true});
    CHECK_FALSE(ctx.hasSelection);
}
