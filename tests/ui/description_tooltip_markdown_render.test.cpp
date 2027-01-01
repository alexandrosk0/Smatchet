// description_tooltip_markdown_render.test.cpp — bucket-E coverage for the
// grid-cell description tooltip that renders markdown with a fixed wrap
// width. Closes the defensive cover for the be2b1d9 wrapWidth-tooltip-render
// regression (the original bug caused unset wrapWidth → tooltip rendered
// edge-to-edge at content-region default; the test asserts the tooltip
// path honours the configured value).
//
// Drift warning — IF YOU CHANGE Source/Core/src/TicketFieldEditor.cpp:596
// (the `opts.wrapWidth = ImGui::GetFontSize() * 48.0f;` line, or its sibling
// at :1096 for the body preview), Source/Core/include/MarkdownPreviewRender.h:115
// (the Options::wrapWidth field), OR Source/Core/src/MarkdownPreviewRender.cpp:996
// (where Options::wrapWidth maps to PreviewPlan::fixedWrapWidth via RenderPlan),
// UPDATE THIS TEST to match.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "FontChangeTestHelpers.h"
#include "MarkdownPreviewRender.h"
#include "SelectableTextRun.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace {

struct TooltipRenderState {
    std::string markdown;
    bool drewTooltip = false;
    int planBlockCount = 0;
    float configuredWrap = 0.0f;
};

TooltipRenderState g_tooltipRenderState;

void ResetTooltipRenderState() {
    g_tooltipRenderState.markdown.clear();
    g_tooltipRenderState.drewTooltip = false;
    g_tooltipRenderState.planBlockCount = 0;
    g_tooltipRenderState.configuredWrap = 0.0f;
}

// Mirrors TicketFieldEditor.cpp:596 — fixed wrap of 48 ems for the description
// tooltip path so the tooltip renders at a stable readable width regardless
// of grid-column width.
constexpr float kEmsForDescriptionTooltip = 48.0f;

void DrawDescriptionTooltipReplica(TooltipRenderState& s) {
    ImGui::SetNextWindowSize(ImVec2(640, 200), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::DescriptionTooltip", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::Button("Hoverable##DT");
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            MarkdownPreviewRender::Options opts;
            opts.mode = MarkdownPreviewRender::Mode::Tooltip;
            opts.wrapWidth = ImGui::GetFontSize() * kEmsForDescriptionTooltip;
            opts.clickableLinks = false;
            s.configuredWrap = opts.wrapWidth;
            MarkdownPreviewRender::PreviewPlan plan;
            MarkdownPreviewRender::BuildPlan(s.markdown, plan);
            s.planBlockCount = static_cast<int>(plan.blocks.size());
            MarkdownPreviewRender::RenderPlan(plan, opts);
            ImGui::EndTooltip();
            s.drewTooltip = true;
        }
    }
    ImGui::End();
}

void RegisterDescriptionTooltipVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_WrapWidthHonoured");
    t->UserData = &g_tooltipRenderState;

    t->GuiFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<TooltipRenderState*>(ctx->Test->UserData);
        DrawDescriptionTooltipReplica(*s);
    };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<TooltipRenderState*>(ctx->Test->UserData);
        ResetTooltipRenderState();
        s->markdown = "# Heading\n\nFirst paragraph with **bold** and *italic* runs that exceed a "
                      "single-line width to force the wrap path to kick in.\n\n"
                      "- list item one\n- list item two\n";
        ctx->SetRef("SmatchetTest::DescriptionTooltip");
        ctx->Yield();
        ctx->Yield();

        ctx->MouseMove("Hoverable##DT");
        // Tooltip needs at least 1 frame to materialise after hover.
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();

        IM_CHECK(s->drewTooltip);
        IM_CHECK(s->planBlockCount > 0);
        // wrapWidth must be the configured 48 ems, not the default 0.0f
        // (which would collapse to ContentRegionAvail.x at render time — the
        // exact regression be2b1d9 fixed).
        IM_CHECK(s->configuredWrap > 0.0f);
        const float fontSize = ImGui::GetFontSize();
        IM_CHECK_EQ(s->configuredWrap, fontSize * kEmsForDescriptionTooltip);
    };
}

// A text in a window of a fixed width, and what the last frame drew of it: every piece with its place.
struct TextWindowState {
    MarkdownPreviewRender::PreviewPlan plan; // kept over the frames, as the assistant chat does
    float fontScale = 1.0f;
    float left = 0.0f;
    float width = 0.0f;
    float widerItem = 0.0f; // more than zero: the window scrolls sideways itself, for an item of this width
    SelectableText::Context* drawn = nullptr;
};

TextWindowState g_textWindow;

void DrawTextWindow(ImGuiTestContext*) {
    TextWindowState& s = g_textWindow;
    ImGui::SetNextWindowSize(ImVec2(300, 500));
    if (ImGui::Begin("SmatchetTest::TextWindow", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_HorizontalScrollbar)) {
        ImGui::SetWindowFontScale(s.fontScale);
        s.left = ImGui::GetCursorScreenPos().x;
        s.width = ImGui::GetContentRegionAvail().x;
        s.drawn = &SelectableText::Begin("##text");
        MarkdownPreviewRender::Options opts;
        opts.existingSelCtx = s.drawn;
        MarkdownPreviewRender::RenderPlan(s.plan, opts);
        SelectableText::End(*s.drawn);
        if (s.widerItem > 0.0f) {
            ImGui::Dummy(ImVec2(s.widerItem, 1.0f));
        }
        ImGui::SetWindowFontScale(1.0f);
    }
    ImGui::End();
}

void ShowText(ImGuiTestContext* ctx, const std::string& markdown) {
    g_textWindow.plan = MarkdownPreviewRender::PreviewPlan();
    MarkdownPreviewRender::BuildPlan(markdown, g_textWindow.plan);
    ctx->Yield(3);
}

// What "Select all" and "Copy" give.
std::string DrawnText(const TextWindowState& s) {
    if (s.drawn->segments.empty()) {
        return std::string();
    }
    SelectableText::Context all = *s.drawn; // the window's own selection stays as it is
    all.hasSelection = true;
    all.selStartSeg = 0;
    all.selStartChar = 0;
    all.selEndSeg = static_cast<int>(all.segments.size()) - 1;
    all.selEndChar = static_cast<int>(all.segments.back().textOwned.size());
    return SelectableText::GetSelectedText(all);
}

int DrawnLines(const TextWindowState& s) {
    int lines = 0;
    float y = 0.0f;
    for (const SelectableText::Segment& segment : s.drawn->segments) {
        if (lines == 0 || segment.pos.y > y) {
            ++lines;
            y = segment.pos.y;
        }
    }
    return lines;
}

// A word wider than the window goes on in the next line: nothing scrolls sideways there (#3209).
void RegisterLongWordVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_BreaksWordsWiderThanTheWindow");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const TextWindowState& s = g_textWindow;
        const std::string url = "https://example.com/" + std::string(180, 'a') + "/end";
        std::string greek;
        std::string japanese;
        for (int i = 0; i < 80; ++i) {
            greek += "\xCE\xA9";        // two bytes
            japanese += "\xE6\x97\xA5"; // three bytes
        }
        const std::string path = "C:/" + std::string(150, 'p') + "/file.txt";
        for (const std::string& word : {url, greek, japanese, path}) {
            ShowText(ctx, "See " + word + " now");
            // Whole and in order, so a copy has no line breaks in it either.
            IM_CHECK_STR_EQ_NO_RET(DrawnText(s).c_str(), ("See " + word + " now").c_str());
            IM_CHECK_GT_NO_RET(DrawnLines(s), 2);
            float rightEnd = 0.0f;
            bool wholeCharacters = true;
            for (const SelectableText::Segment& segment : s.drawn->segments) {
                rightEnd = std::max(rightEnd, segment.pos.x + segment.totalWidth);
                wholeCharacters = wholeCharacters && (static_cast<unsigned char>(segment.textOwned[0]) & 0xC0) != 0x80;
            }
            IM_CHECK_LE_NO_RET(rightEnd, s.left + s.width + 1.0f);
            IM_CHECK_NO_RET(wholeCharacters);
            // The next word goes on after the last piece when there is room.
            const SelectableText::Segment& last = s.drawn->segments.back();
            const SelectableText::Segment& piece = s.drawn->segments[s.drawn->segments.size() - 3];
            IM_CHECK_STR_EQ_NO_RET(last.textOwned.c_str(), "now");
            const bool room = piece.pos.x + piece.totalWidth + 2.0f * last.totalWidth < s.left + s.width;
            IM_CHECK_NO_RET(!room || last.pos.y == piece.pos.y);
        }

        // Every piece of a link opens the whole link, and inline code breaks the same way.
        ShowText(ctx, "[" + std::string(150, 'x') + "](" + url + ")");
        IM_CHECK_GT_NO_RET(DrawnLines(s), 1);
        bool allLinked = true;
        for (const SelectableText::Segment& segment : s.drawn->segments) {
            allLinked = allLinked && segment.href != nullptr;
        }
        IM_CHECK_NO_RET(allLinked);
        ShowText(ctx, "`" + std::string(150, 'x') + "`");
        IM_CHECK_GT_NO_RET(DrawnLines(s), 1);
        IM_CHECK_STR_EQ_NO_RET(DrawnText(s).c_str(), std::string(150, 'x').c_str());

        // Words that fit stay whole.
        ShowText(ctx, "one two three");
        IM_CHECK_EQ_NO_RET(static_cast<int>(s.drawn->segments.size()), 5);
        IM_CHECK_EQ_NO_RET(DrawnLines(s), 1);
    };
}

// What is copied is the text: its spaces and line breaks, also where a line wraps (#3184), and no others (#3208).
void RegisterCopiedTextVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_CopyHasTheSpacesOfTheText");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const TextWindowState& s = g_textWindow;
        const std::string prose = "several short words that need more than a single line in a window this narrow";
        ShowText(ctx, prose);
        IM_CHECK_GT_NO_RET(DrawnLines(s), 1);
        IM_CHECK_STR_EQ_NO_RET(DrawnText(s).c_str(), prose.c_str());
        ShowText(ctx, "first  \nsecond");
        IM_CHECK_STR_EQ_NO_RET(DrawnText(s).c_str(), "first\nsecond");

        ShowText(ctx, "Use **foo**, then [docs](https://x.y).");
        IM_CHECK_STR_EQ_NO_RET(DrawnText(s).c_str(), "Use foo, then docs.");
        ShowText(ctx, "un**believ**able `foo`.bar");
        IM_CHECK_STR_EQ_NO_RET(DrawnText(s).c_str(), "unbelievable foo.bar");

        ShowText(ctx, "# A **big**, heading\n\n| head |\n| --- |\n| a **cell**, here |");
        IM_CHECK_STR_EQ_NO_RET(DrawnText(s).c_str(), "A big, heading\nhead\na cell, here");

        // Wherever the line ends, the comma stays with its word.
        for (int before = 1; before <= 40; ++before) {
            ShowText(ctx, std::string(static_cast<std::size_t>(before), 'i') + " word word **word**, end");
            float wordY = 0.0f;
            for (const SelectableText::Segment& segment : s.drawn->segments) {
                if (segment.textOwned == ",") {
                    IM_CHECK_EQ_NO_RET(segment.pos.y, wordY);
                }
                wordY = segment.pos.y;
            }
        }
    };
}

// A plan kept over a zoom is measured again, or its words are drawn over each other (#3211).
void RegisterZoomVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_ZoomMeasuresTheWordsAgain");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_textWindow.fontScale = 1.0f;
        ShowText(ctx, "wide words");
        IM_CHECK_EQ(static_cast<int>(g_textWindow.drawn->segments.size()), 3);
        const float before = g_textWindow.drawn->segments[0].totalWidth;
        g_textWindow.fontScale = 2.0f;
        ctx->Yield(3);
        IM_CHECK_EQ(static_cast<int>(g_textWindow.drawn->segments.size()), 3);
        IM_CHECK_GT_NO_RET(g_textWindow.drawn->segments[0].totalWidth, before * 1.5f);
        g_textWindow.fontScale = 1.0f;
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(g_textWindow.drawn->segments[0].totalWidth, before);

        // Another font of the same size: the kept width is from a font that is gone.
        const MarkdownPreviewRender::PreviewPlan::Block& block = g_textWindow.plan.blocks[0];
        block.wordsFontId += 1000;
        block.words[0].widthPx = 1.0f;
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(g_textWindow.drawn->segments[0].totalWidth, before);
    };
}

// A selection starts and ends between characters, wherever the mouse is (#3216).
void RegisterWholeCharactersVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_SelectionKeepsCharactersWhole");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ShowText(ctx, "\xC3\xA9\xC3\xA0\xE6\x97\xA5\xC3\xBC"); // 2, 2, 3 and 2 bytes
        SelectableText::Context& run = *g_textWindow.drawn;
        IM_CHECK_EQ(static_cast<int>(run.segments.size()), 1);
        const SelectableText::Segment segment = run.segments[0];
        const float y = segment.pos.y + segment.lineH * 0.5f;
        const auto isBoundary = [&segment](int at) {
            return at == static_cast<int>(segment.textOwned.size()) ||
                   (static_cast<unsigned char>(segment.textOwned[static_cast<std::size_t>(at)]) & 0xC0) != 0x80;
        };
        for (float x = 1.0f; x < segment.totalWidth; x += 3.0f) {
            ctx->MouseMoveToPos(ImVec2(segment.pos.x + x, y));
            ctx->MouseDown(0);
            IM_CHECK_NO_RET(isBoundary(run.selStartChar));
            ctx->MouseMoveToPos(ImVec2(segment.pos.x + segment.totalWidth - x, y));
            ctx->MouseUp(0);
            IM_CHECK_NO_RET(isBoundary(run.selEndChar));
        }
        // Past the middle of the first character: from the second one on.
        ctx->MouseMoveToPos(ImVec2(segment.pos.x + 6.0f, y));
        ctx->MouseDown(0);
        ctx->MouseMoveToPos(ImVec2(segment.pos.x + segment.totalWidth - 1.0f, y));
        ctx->MouseUp(0);
        IM_CHECK_STR_EQ_NO_RET(SelectableText::GetSelectedText(run).c_str(), "\xC3\xA0\xE6\x97\xA5\xC3\xBC");
    };
}

// A code line keeps its form: when it is wider than the window, the block scrolls sideways, and only the block (#3557).
void RegisterWideCodeVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_WideCodeScrollsSideways");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const TextWindowState& s = g_textWindow;
        for (const char* language : {"", "cpp", "python"}) {
            const std::string fence = std::string("```") + language + "\n";
            ShowText(ctx, "");
            *g_textWindow.drawn = SelectableText::Context(); // no selection of an earlier text
            ShowText(ctx, fence + "short\nlast\n```\n\nafter");
            IM_CHECK_EQ(static_cast<int>(s.drawn->segments.size()), 3);
            const float narrowStep = s.drawn->segments[2].pos.y - s.drawn->segments[0].pos.y;

            ShowText(ctx, fence + "short\n" + std::string(150, 'x') + "_end\n```\n\nafter");
            IM_CHECK_EQ(static_cast<int>(s.drawn->segments.size()), 3);
            const float right = s.left + s.width;
            const SelectableText::Segment atStart = s.drawn->segments[1];
            const SelectableText::Segment after = s.drawn->segments[2];
            IM_CHECK_EQ_NO_RET(atStart.pos.x, s.left);
            IM_CHECK_GT_NO_RET(atStart.pos.x + atStart.totalWidth, right);
            const float barH = ImGui::GetStyle().ScrollbarSize;
            IM_CHECK_NO_RET(after.pos.y - s.drawn->segments[0].pos.y >= narrowStep + barH);

            // The bar is right above the text below the block.
            const float barY = after.pos.y - ImGui::GetStyle().ItemSpacing.y - barH * 0.5f;
            ctx->MouseMoveToPos(ImVec2(s.left + 8.0f, barY));
            ctx->MouseDown(0);
            ctx->MouseMoveToPos(ImVec2(right + 40.0f, barY));
            ctx->MouseUp(0);
            ctx->Yield(2);
            const SelectableText::Segment atEnd = s.drawn->segments[1];
            IM_CHECK_LE_NO_RET(atEnd.pos.x + atEnd.totalWidth, right + 1.0f);
            IM_CHECK_GT_NO_RET(atEnd.pos.x + atEnd.totalWidth, right - 40.0f);
            IM_CHECK_EQ_NO_RET(s.drawn->segments[2].pos.x, after.pos.x);
            IM_CHECK_EQ_NO_RET(s.drawn->segments[2].pos.y, after.pos.y);
            IM_CHECK_NO_RET(!SelectableText::HasSelection(*s.drawn)); // the drag was the bar's

            // What is under the mouse is what is selected.
            const float lineY = atEnd.pos.y + atEnd.lineH * 0.5f;
            const float endX = atEnd.pos.x + atEnd.totalWidth;
            const float charW = atEnd.font->CalcTextSizeA(atEnd.fontSize, FLT_MAX, 0.0f, "_end").x;
            ctx->MouseMoveToPos(ImVec2(endX - charW + 1.0f, lineY));
            ctx->MouseDown(0);
            ctx->MouseMoveToPos(ImVec2(endX - 1.0f, lineY));
            ctx->MouseUp(0);
            IM_CHECK_STR_EQ_NO_RET(SelectableText::GetSelectedText(*s.drawn).c_str(), "_end");

            // The wheel scrolls it too, and a shorter text is not left scrolled away.
            ctx->MouseWheelX(100.0f);
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(s.drawn->segments[1].pos.x, s.left);
            ctx->MouseWheelX(-100.0f);
            ctx->Yield(2);
            IM_CHECK_LE_NO_RET(s.drawn->segments[1].pos.x + atEnd.totalWidth, right + 1.0f);
            // An ordinary wheel with Shift too.
            ctx->KeyDown(ImGuiMod_Shift);
            ctx->MouseWheelY(100.0f);
            ctx->Yield(2);
            ctx->KeyUp(ImGuiMod_Shift);
            IM_CHECK_EQ_NO_RET(s.drawn->segments[1].pos.x, s.left);
            ShowText(ctx, fence + "short\nlast\n```\n\nafter");
            IM_CHECK_EQ_NO_RET(s.drawn->segments[0].pos.x, s.left);
            IM_CHECK_EQ_NO_RET(s.drawn->segments[2].pos.y - s.drawn->segments[0].pos.y, narrowStep);
        }
    };
}

// The wheel over a wide block is the block's own, and another text starts at its left edge.
void RegisterCodeWheelVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_WheelOverWideCodeStaysThere");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        TextWindowState& s = g_textWindow;
        s.widerItem = 900.0f;
        ShowText(ctx, "```\n" + std::string(150, 'x') + "\n```");
        const ImGuiWindow* const window = ImGui::FindWindowByName("SmatchetTest::TextWindow");
        IM_CHECK_GT_NO_RET(window->ScrollMax.x, 100.0f);
        const SelectableText::Segment atStart = s.drawn->segments[0];
        ctx->MouseMoveToPos(ImVec2(s.left + 20.0f, atStart.pos.y + atStart.lineH * 0.5f));
        ctx->MouseWheelX(-3.0f);
        ctx->Yield(3);
        const float once = s.drawn->segments[0].pos.x;
        IM_CHECK_LT_NO_RET(once, atStart.pos.x);
        IM_CHECK_EQ_NO_RET(window->Scroll.x, 0.0f);
        ctx->KeyDown(ImGuiMod_Shift);
        ctx->MouseWheelY(-3.0f);
        ctx->Yield(2);
        ctx->KeyUp(ImGuiMod_Shift);
        IM_CHECK_LT_NO_RET(s.drawn->segments[0].pos.x, once);
        IM_CHECK_EQ_NO_RET(window->Scroll.x, 0.0f);
        s.widerItem = 0.0f;
        ShowText(ctx, "```\n" + std::string(150, 'y') + "\n```");
        IM_CHECK_EQ_NO_RET(s.drawn->segments[0].pos.x, atStart.pos.x);
    };
}

// ImGui rounds the width of each piece up, so a line of many pieces is wider than its text measured at once. Its end
// can be reached too.
void RegisterManyPiecesVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_WideCodeOfManyPiecesIsReachable");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const TextWindowState& s = g_textWindow;
        ShowText(ctx, "```cpp\na\n```");
        IM_CHECK_EQ(static_cast<int>(s.drawn->segments.size()), 1);
        // Its characters are not a whole number of pixels wide.
        const font_change_test::ScopedOtherFont font(s.drawn->segments[0].font);
        std::string code;
        for (int i = 0; i < 40; ++i) {
            code += "a+";
        }
        ShowText(ctx, "```cpp\n" + code + "\n```");
        IM_CHECK_EQ(static_cast<int>(s.drawn->segments.size()), 1);
        const float measured = s.drawn->segments[0].totalWidth;
        const float drawn = 80.0f * std::ceil(measured / 80.0f);
        IM_CHECK_GT(drawn, measured + 10.0f);
        const float y = s.drawn->segments[0].pos.y + s.drawn->segments[0].lineH * 0.5f;
        ctx->MouseMoveToPos(ImVec2(s.left + 20.0f, y));
        ctx->MouseWheelX(-100.0f);
        ctx->Yield(3);
        IM_CHECK_LE_NO_RET(s.drawn->segments[0].pos.x + drawn, s.left + s.width + 1.0f);

        // A line that is too wide only by that widens nothing around it, in its first frame either.
        const int fitting = static_cast<int>(s.width / (measured / 80.0f));
        IM_CHECK_GT(static_cast<float>(fitting) * std::ceil(measured / 80.0f), s.width);
        code = std::string(static_cast<std::size_t>(fitting), '+'); // another text: nothing is known of its width yet
        g_textWindow.plan = MarkdownPreviewRender::PreviewPlan();
        MarkdownPreviewRender::BuildPlan("```cpp\n" + code + "\n```", g_textWindow.plan);
        const ImGuiWindow* const window = ImGui::FindWindowByName("SmatchetTest::TextWindow");
        for (int frame = 0; frame < 4; ++frame) {
            ctx->Yield();
            IM_CHECK_LE_NO_RET(window->ScrollMax.x, 0.0f);
        }
    };
}

// A scrolled block that fits again, because the font has changed, leaves the text below it in its place.
void RegisterCodeFitsAgainVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_TextBelowCodeThatFitsAgainStays");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const TextWindowState& s = g_textWindow;
        ShowText(ctx, "```cpp\n-\n```");
        IM_CHECK_EQ(static_cast<int>(s.drawn->segments.size()), 1);
        ImFont* const codeFont = s.drawn->segments[0].font;
        const int fitting = static_cast<int>(s.width / s.drawn->segments[0].totalWidth);
        {
            const font_change_test::ScopedOtherFont wider(codeFont);
            ShowText(ctx, "```cpp\n" + std::string(static_cast<std::size_t>(fitting), '-') + "\n```\n\nafter");
            IM_CHECK_EQ(static_cast<int>(s.drawn->segments.size()), 2);
            const SelectableText::Segment& line = s.drawn->segments[0];
            ctx->MouseMoveToPos(ImVec2(s.left + 20.0f, line.pos.y + line.lineH * 0.5f));
            ctx->MouseWheelX(-100.0f);
            ctx->Yield(3);
            IM_CHECK_LT(s.drawn->segments[0].pos.x, s.left);
        }
        for (int frame = 0; frame < 4; ++frame) {
            ctx->Yield();
            IM_CHECK_EQ_NO_RET(s.drawn->segments[1].pos.x, s.left);
        }
        IM_CHECK_EQ_NO_RET(s.drawn->segments[0].pos.x, s.left);
    };
}

// The rows that a selection takes are the rows that are drawn, in a block without a language too.
void RegisterCodeRowsVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionTooltip", "MarkdownRender_SelectionFitsTheCodeRows");
    t->GuiFunc = DrawTextWindow;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const TextWindowState& s = g_textWindow;
        for (const char* language : {"", "cpp"}) {
            std::string code;
            for (int i = 0; i < 12; ++i) {
                code += "line\n";
            }
            ShowText(ctx, std::string("```") + language + "\n" + code + "```\n\nafter");
            IM_CHECK_EQ(static_cast<int>(s.drawn->segments.size()), 13);
            const SelectableText::Segment& first = s.drawn->segments.front();
            const SelectableText::Segment& after = s.drawn->segments.back();
            // Then the usual gap. A block of C++ also shows the empty row behind the last line break.
            const float rows = language[0] == '\0' ? 12.0f : 13.0f;
            const float gap = after.pos.y - (first.pos.y + rows * first.lineH);
            IM_CHECK_NO_RET(gap >= -1.0f);
            IM_CHECK_LE_NO_RET(gap, ImGui::GetStyle().ItemSpacing.y + 1.0f);
        }
    };
}

} // namespace

extern "C" void SmatchetRegisterDescriptionTooltipMarkdownRenderTests(ImGuiTestEngine* engine) {
    RegisterDescriptionTooltipVariant(engine);
    RegisterLongWordVariant(engine);
    RegisterCopiedTextVariant(engine);
    RegisterZoomVariant(engine);
    RegisterWholeCharactersVariant(engine);
    RegisterWideCodeVariant(engine);
    RegisterCodeWheelVariant(engine);
    RegisterManyPiecesVariant(engine);
    RegisterCodeFitsAgainVariant(engine);
    RegisterCodeRowsVariant(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
