// Draws Markdown previews and selectable text in a headless ImGui context and checks where things land, what a copy
// puts on the clipboard, and which run answers Ctrl+A and Ctrl+C.

#include "MarkdownPreviewRender.h"
#include "SelectableTextRun.h"
#include "SmatchetTheme.h"
#include "SmatchetThemeIds.h"

#include "imgui.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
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

// Pins what the preview does today, wrong parts included, so a fix shows as a changed assertion.

TEST_CASE_FIXTURE(Rig, "Copied text: line breaks in the source and from wrapping") {
    // The space at a wrap and a hard line break are lost.
    CHECK(DrawSelected("alpha beta gamma delta", 90.0f).text == "alpha betagamma delta");
    CHECK(DrawSelected("one  \ntwo", 500.0f).text == "onetwo");
}

TEST_CASE_FIXTURE(Rig, "Spaces between words of different style") {
    // A change of style always adds a space, which the source does not have.
    CHECK(DrawSelected("un**believ**able", 900.0f).text == "un believ able");
    const Drawn d = DrawSelected("**foo**, x", 900.0f);
    CHECK(d.text == "foo , x");
    const SelectableText::Segment& foo = Find(d, "foo");
    CHECK(Find(d, ",").pos.x > foo.pos.x + foo.totalWidth);
    CHECK(DrawSelected("**a** b", 900.0f).text == "a b");
}

TEST_CASE_FIXTURE(Rig, "A word wider than the line") {
    const std::string url = "https://example.com/" + std::string(200, 'a');
    const Drawn d = DrawSelected("see " + url + " now", 300.0f);
    CHECK(LineCount(d) == 3);
    CHECK(Find(d, url).totalWidth > 300.0f); // one piece, running out of the view
    CHECK(d.text == "see" + url + "now");
}

TEST_CASE_FIXTURE(Rig, "Width of a table in a tooltip") {
    Options tooltip;
    tooltip.mode = MarkdownPreviewRender::Mode::Tooltip;
    tooltip.wrapWidth = 600.0f;
    const std::string table = "|a|b|c|d|\n|-|-|-|-|\n|1|2|3|4|";
    DrawSelected(table, 1400.0f, tooltip); // the first frame of a table only measures it
    const Drawn d = DrawSelected(table, 1400.0f, tooltip);
    CHECK(d.text == "a\nb\nc\nd\n1\n2\n3\n4");
    CHECK(d.size.x == doctest::Approx(1400.0f)); // all of the available width, not the wrap width
}

TEST_CASE_FIXTURE(Rig, "Word widths when the font size changes") {
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan("alpha beta", *plan);
    const auto alphaWidth = [&](float scale) {
        Context sel;
        Options opts;
        opts.existingSelCtx = &sel;
        ImGui::GetStyle().FontScaleMain = scale;
        Frame([&] {
            Window("w", ImVec2(0, 0), ImVec2(900, 900), [&] { MarkdownPreviewRender::RenderPlan(*plan, opts); });
        });
        REQUIRE(sel.segments.size() == 3);
        return sel.segments[0].totalWidth;
    };
    const float normal = alphaWidth(1.0f);
    CHECK(normal > 0.0f);
    CHECK(alphaWidth(2.0f) == normal); // the width of the first frame stays
}

TEST_CASE_FIXTURE(Rig, "Indent of nested lists") {
    const Drawn d = DrawSelected("- L0\n  - L1\n    - L2\n      - L3\n        - L4\n", 900.0f);
    const float first = Find(d, "L0").pos.x;
    // Each level adds its own depth, so the steps grow: 1, 2, 3, 4.
    CHECK(Find(d, "L1").pos.x - first == doctest::Approx(16.0f));
    CHECK(Find(d, "L2").pos.x - first == doctest::Approx(48.0f));
    CHECK(Find(d, "L3").pos.x - first == doctest::Approx(96.0f));
    CHECK(Find(d, "L4").pos.x - first == doctest::Approx(160.0f));
}

TEST_CASE_FIXTURE(Rig, "A line break tag in a table cell") {
    CHECK(DrawSelected("|h|\n|-|\n|one<br>two|", 900.0f).text == "h\none<br>two"); // shown as text
}

TEST_CASE_FIXTURE(Rig, "Blank lines in coloured code") {
    SmatchetTheme::ApplyStyle(ThemeId::SmatchetDark);
    const Drawn d = DrawSelected("```python\na = 1\n\n\nb = 2\n```\nafter", 900.0f);
    CHECK(d.text == "a = 1\n\n\nb = 2\n\nafter");
    // The selection counts the blank lines and the drawing does not, so the last code row lies below the next text.
    CHECK(Find(d, "b = 2\n").pos.y > Find(d, "after").pos.y);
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

TEST_CASE_FIXTURE(Rig, "Which run answers Ctrl+C") {
    TwoPanels ui;
    ui.Step();
    ui.Step();
    ui.Click(Off(ui.textA, 0, 5), Off(ui.textA, 30, 5));
    ui.Press(ImGuiKey_C);
    const std::string selected = Clipboard();
    CHECK_FALSE(selected.empty());
    CHECK(std::string("alpha words").find(selected) == 0);

    // An old selection answers wherever the keyboard is.
    Clipboard() = "row";
    Frame([&] {
        ui.Draw();
        ImGui::SetWindowFocus("grid");
    });
    ui.Step();
    ui.Press(ImGuiKey_C);
    CHECK(Clipboard() == selected);
    Clipboard() = "cells";
    ui.Click(Off(ui.textB, 200, 200), Off(ui.textB, 200, 200));
    CHECK(SelectableText::HasSelection(*ui.runA));
    ui.Press(ImGuiKey_C);
    CHECK(Clipboard() == selected);
}

TEST_CASE_FIXTURE(Rig, "Ctrl+A over a run while another window has the keyboard") {
    TwoPanels ui;
    ui.Step();
    ui.Step();
    ui.Click(ui.gridPos, ui.gridPos);
    MouseTo(Off(ui.textA, 5, 5));
    ui.Step();
    ui.Press(ImGuiKey_A);
    CHECK(SelectableText::GetSelectedText(*ui.runA) == "alpha words"); // hovering is enough
    CHECK_FALSE(SelectableText::HasSelection(*ui.runB));
}

namespace {

/// A chat-like list of turns in one run, some of them not drawn.
Context& DrawTurns(const std::vector<std::string>& turns, const std::vector<bool>& visible) {
    Context* used = nullptr;
    Rig::Frame([&] {
        Rig::Window("chat", ImVec2(0, 0), ImVec2(800, 800), [&] {
            Context& ctx = SelectableText::Begin("##turns");
            used = &ctx;
            Options opts;
            opts.existingSelCtx = &ctx;
            for (std::size_t i = 0; i < turns.size(); ++i) {
                if (visible[i])
                    MarkdownPreviewRender::Render(turns[i], opts);
            }
            SelectableText::End(ctx);
        });
    });
    REQUIRE(used != nullptr);
    return *used;
}

} // namespace

TEST_CASE_FIXTURE(Rig, "A selection when the text around it changes") {
    const std::vector<std::string> turns = {"one first", "two second", "three third", "four fourth"};
    Context& ctx = DrawTurns(turns, {true, true, true, true});
    ctx.hasSelection = true;
    ctx.selStartSeg = 5; // "second"
    ctx.selEndSeg = 5;
    ctx.selEndChar = 6;
    CHECK(SelectableText::GetSelectedText(ctx) == "second");
    // A place in the run, not a text: a turn above that is no longer drawn moves it to another turn.
    DrawTurns(turns, {false, true, true, true});
    CHECK(SelectableText::GetSelectedText(ctx) == "third");
    DrawTurns({"one first", "two other", "three third", "four fourth"}, {true, true, true, true});
    CHECK(SelectableText::GetSelectedText(ctx) == "other");
}
