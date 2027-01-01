// The Plan Docs window in a headless ImGui context (the posix-core-check archive links the Ui code). Covers:
//   #3261  a long document draws the blocks in view, not all of it, and lays out as if it had drawn them all
//   #3263  opening the shown document again reads it again

#include <doctest/doctest.h>

#include "../support/HeadlessImGui.h"
#include "../support/OfflineQueueTestEnv.h"

#include "Ui/MarkdownPreviewRender.h"
#include "Ui/SelectableTextRun.h"
#include "Ui/SmatchetPlanDocViewerUi.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

using smatchet_tests::HeadlessImGui;

std::string LongDocument(int sections) {
    std::string md;
    for (int i = 0; i < sections; ++i) {
        const std::string n = std::to_string(i);
        md += "## Section " + n + "\n\nSome *styled* prose with `code` and a [link](https://example.com/" + n +
              ") that is long enough to wrap in a narrow window, more than once if need be.\n\n";
        md += "- item one of " + n + "\n- item two\n\n> quoted " + n + "\n\n";
        md += "| a | b |\n|---|---|\n| a cell with enough words in it to wrap over several lines | " + n +
              " and some more words that need a second line as well |\n\n```cpp\nint value" + n +
              " = 0;\nreturn value" + n + ";\n```\n\n";
    }
    return md;
}

/// One child window that shows `plan`, as the viewer's body does.
struct PlanWindow {
    const MarkdownPreviewRender::PreviewPlan& plan;
    MarkdownPreviewRender::PlanLayout* layout;
    float scrollY = -1.0f; // >= 0: scroll there in the next frame
    float width = 500.0f;
    int vertices = 0;
    float scrollNow = 0.0f;
    float scrollMax = 0.0f;
    std::size_t blocksAbove = 0; // blocks above the view, by the sizes the frame starts with
    ImVec2 contentSize = ImVec2(0, 0);
    bool countWords = false; // instead of making the text selectable
    std::size_t words = 0;

    void Frame(HeadlessImGui& gui) {
        gui.Frame([this]() {
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(width, 400.0f));
            ImGui::Begin("doc", nullptr, ImGuiWindowFlags_HorizontalScrollbar);
            if (scrollY >= 0.0f) {
                ImGui::SetScrollY(scrollY);
                scrollY = -1.0f;
            }
            MarkdownPreviewRender::Options opts;
            SelectableText::Context counted;
            opts.selectableId = "##sel";
            opts.existingSelCtx = countWords ? &counted : nullptr;
            opts.layout = layout;
            scrollNow = ImGui::GetScrollY();
            scrollMax = ImGui::GetScrollMaxY();
            blocksAbove = 0;
            float y = 0.0f;
            while (layout != nullptr && blocksAbove < layout->blocks.size() && y < scrollNow) {
                y += layout->blocks[blocksAbove++].height;
            }
            MarkdownPreviewRender::RenderPlan(plan, opts);
            words = counted.segments.size();
            vertices = ImGui::GetWindowDrawList()->VtxBuffer.Size;
            contentSize = ImGui::GetCurrentWindow()->ContentSize;
            ImGui::End();
        });
    }
    void Settle(HeadlessImGui& gui) {
        for (int i = 0; i < 60; ++i) {
            Frame(gui);
        }
    }
};

bool WriteFile(const std::string& path, const std::string& text) {
    ghc::filesystem::ofstream out(ghc::filesystem::path(path), std::ios::binary | std::ios::trunc);
    out << text;
    return out.good();
}

/// Height of what the viewer's body shows; 0 while it shows nothing.
float BodyHeight() {
    for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (std::strstr(window->Name, "##plan_doc_body") != nullptr) {
            return window->ContentSize.y;
        }
    }
    return 0.0f;
}

} // namespace

TEST_CASE("RenderPlan with a layout: draws what is in view and keeps the full layout (#3261)") {
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(LongDocument(200), *plan);
    MarkdownPreviewRender::PlanLayout layout;
    PlanWindow all{*plan, nullptr};
    PlanWindow culled{*plan, &layout};

    {
        // A context of its own: ImGui remembers the column widths of a table it has seen.
        HeadlessImGui other;
        all.Settle(other);
    }
    HeadlessImGui gui;
    culled.Settle(gui);
    REQUIRE(all.vertices > 0);
    CHECK(culled.vertices > 0);
    CHECK(culled.contentSize.y == doctest::Approx(all.contentSize.y));
    CHECK(culled.contentSize.x == doctest::Approx(all.contentSize.x));

    // The same picture anywhere in the document: ImGui clips the glyphs of the full render to the same view.
    for (const float at : {0.25f, 0.5f, 1.0f}) {
        const float scrollMax = all.contentSize.y - 300.0f;
        culled.scrollY = at * scrollMax;
        culled.Frame(gui);
        culled.Frame(gui);
        CHECK(culled.vertices > 0);
        CHECK(culled.contentSize.y == doctest::Approx(all.contentSize.y));
    }
}

TEST_CASE("RenderPlan with a layout: a long table draws the rows in view only, in the same place") {
    std::string md = "| a | b |\n|---|---|\n";
    for (int i = 0; i < 1500; ++i) {
        const std::string n = std::to_string(i);
        md += "| row " + n + " | " + (i % 3 == 0 ? "enough words in this one to need a second line or a third " : "") +
              n + " |\n";
    }
    md += "\nafter the table\n";
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(md, *plan);
    struct Seen {
        float scroll;
        ImVec2 contentSize;
        int vertices;
        std::size_t words;
    };
    const auto look = [&plan](MarkdownPreviewRender::PlanLayout* layout) {
        HeadlessImGui gui; // of its own: ImGui remembers the column widths of a table it has seen
        PlanWindow window{*plan, layout};
        window.countWords = true;
        std::vector<Seen> seen;
        for (const float width : {500.0f, 260.0f}) {
            window.width = width;
            window.Settle(gui);
            for (const float at : {0.0f, 0.3f, 0.71f, 1.0f}) {
                window.scrollY = at * window.scrollMax;
                window.Frame(gui);
                window.Frame(gui);
                seen.push_back({window.scrollNow, window.contentSize, window.vertices, window.words});
            }
        }
        return seen;
    };
    MarkdownPreviewRender::PlanLayout layout;
    const std::vector<Seen> all = look(nullptr);
    const std::vector<Seen> culled = look(&layout);
    REQUIRE(all.size() == culled.size());
    for (std::size_t i = 0; i < all.size(); ++i) {
        CAPTURE(i);
        CHECK(culled[i].scroll == doctest::Approx(all[i].scroll));
        CHECK(culled[i].contentSize.y == doctest::Approx(all[i].contentSize.y));
        CHECK(culled[i].contentSize.x == doctest::Approx(all[i].contentSize.x));
        CHECK(culled[i].vertices == all[i].vertices); // ImGui drops the glyphs of the full table that are out of view
        CHECK(all[i].words > 3000);
        CHECK(culled[i].words > 10);
        CHECK(culled[i].words < 600);
    }
}

TEST_CASE("RenderPlan with a layout: a long table that scrolls back into view does not draw all its rows again") {
    std::string md = "| a | b |\n|---|---|\n";
    for (int i = 0; i < 1500; ++i) {
        md += "| row " + std::to_string(i) + " | some words |\n";
    }
    for (int i = 0; i < 100; ++i) {
        md += "\nparagraph " + std::to_string(i) + "\n";
    }
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(md, *plan);
    MarkdownPreviewRender::PlanLayout layout;
    HeadlessImGui gui;
    PlanWindow window{*plan, &layout};
    window.countWords = true;
    window.Settle(gui);
    const std::size_t tableWords = window.words;
    CHECK(tableWords < 600);
    window.scrollY = window.scrollMax;
    for (int i = 0; i < 5; ++i) {
        window.Frame(gui);
    }
    CHECK(window.words != tableWords); // the table is out of view
    window.scrollY = 0.0f;
    for (int i = 0; i < 5; ++i) {
        window.Frame(gui);
        CHECK(window.words < 600);
    }
    CHECK(window.words == tableWords);
}

TEST_CASE("RenderPlan with a layout: a new width lays the document out again (#3261)") {
    HeadlessImGui gui;
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(LongDocument(60), *plan);
    MarkdownPreviewRender::PlanLayout layout;
    PlanWindow culled{*plan, &layout};
    culled.Settle(gui);
    culled.width = 260.0f;
    culled.Settle(gui);

    PlanWindow all{*plan, nullptr};
    all.width = 260.0f;
    all.Settle(gui);
    CHECK(culled.contentSize.y == doctest::Approx(all.contentSize.y));
}

TEST_CASE("RenderPlan with a layout: measuring what is above the view does not move the text in it (#3261)") {
    HeadlessImGui gui;
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(LongDocument(300), *plan);
    MarkdownPreviewRender::PlanLayout layout;
    PlanWindow culled{*plan, &layout};
    culled.Frame(gui);
    culled.Frame(gui);
    culled.scrollY = culled.contentSize.y * 0.8f;
    culled.Frame(gui);
    culled.Frame(gui);
    const float scrollBefore = culled.scrollNow;
    const std::size_t before = culled.blocksAbove;
    culled.Settle(gui);
    CHECK(culled.scrollNow > scrollBefore * 1.2f); // the estimates above were too small
    CHECK(culled.blocksAbove == before);

    // At the end of the document, too.
    MarkdownPreviewRender::PlanLayout fresh;
    PlanWindow atEnd{*plan, &fresh};
    HeadlessImGui other;
    atEnd.Frame(other);
    atEnd.Frame(other);
    atEnd.scrollY = 1.0e9f;
    atEnd.Settle(other);
    CHECK(atEnd.scrollMax > 0.0f);
    CHECK(atEnd.scrollNow == atEnd.scrollMax);
}

TEST_CASE("RenderPlan with a layout: dragging the scrollbar draws only what is in view (#3261)") {
    HeadlessImGui gui;
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(LongDocument(200), *plan);
    MarkdownPreviewRender::PlanLayout layout;
    PlanWindow culled{*plan, &layout};
    culled.Settle(gui);
    const auto drawnNow = [&]() {
        std::size_t n = 0;
        for (const MarkdownPreviewRender::PlanLayout::BlockSize& size : layout.blocks) {
            n += size.drawnFrame == ImGui::GetFrameCount() ? 1u : 0u;
        }
        return n;
    };
    culled.Frame(gui);
    const std::size_t idle = drawnNow();
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(497.0f, 200.0f); // the vertical scrollbar
    culled.Frame(gui);
    io.AddMouseButtonEvent(0, true);
    culled.Frame(gui);
    culled.Frame(gui);
    CHECK(drawnNow() < idle * 3u);
    io.AddMouseButtonEvent(0, false);
    culled.Frame(gui);

    io.AddMousePosEvent(60.0f, 200.0f); // the text: a selection may start here
    culled.Frame(gui);
    io.AddMouseButtonEvent(0, true);
    culled.Frame(gui);
    CHECK(drawnNow() > idle * 10u);
}

TEST_CASE("RenderPlan with a layout: Ctrl+A, Ctrl+C copies the text that is out of view too (#3261)") {
    HeadlessImGui gui;
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(LongDocument(100), *plan);
    MarkdownPreviewRender::PlanLayout layout;
    PlanWindow culled{*plan, &layout};
    culled.Settle(gui);

    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(60.0f, 60.0f); // over the text
    culled.Frame(gui);
    for (const ImGuiKey key : {ImGuiKey_A, ImGuiKey_C}) {
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(key, true);
        culled.Frame(gui);
        culled.Frame(gui);
        io.AddKeyEvent(key, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        culled.Frame(gui);
        culled.Frame(gui);
    }
    const std::string copied = ImGui::GetClipboardText();
    // The code lines stand for the text: the prose fonts are not loaded in this context, so prose is not selectable.
    CHECK(copied.find("int value0 = 0;") != std::string::npos);
    CHECK(copied.find("int value50 = 0;") != std::string::npos);
    CHECK(copied.find("return value99;") != std::string::npos);
}

TEST_CASE("RenderPlan: each level of a nested list is one step further in, down to a limit (#3212)") {
    // The x position of the first space of each line, the one after the bullet. (Words are not recorded here: this
    // program has no preview fonts.)
    const auto linesAt = [](const std::string& md) {
        MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
        MarkdownPreviewRender::BuildPlan(md, *plan);
        HeadlessImGui gui;
        std::vector<float> xs;
        for (int frame = 0; frame < 3; ++frame) {
            gui.Frame([&]() {
                ImGui::SetNextWindowSize(ImVec2(500.0f, 400.0f));
                ImGui::Begin("list");
                SelectableText::Context words;
                MarkdownPreviewRender::Options opts;
                opts.selectableId = "##sel";
                opts.existingSelCtx = &words;
                MarkdownPreviewRender::RenderPlan(*plan, opts);
                xs.clear();
                float lineY = -1.0f;
                for (const auto& segment : words.segments) {
                    if (segment.textOwned == " " && segment.pos.y != lineY) {
                        lineY = segment.pos.y;
                        xs.push_back(segment.pos.x);
                    }
                }
                ImGui::End();
            });
        }
        return xs;
    };

    const std::vector<float> five = linesAt("- a\n  - b\n    - c\n      - d\n        - e\n");
    REQUIRE(five.size() == 5);
    for (std::size_t i = 1; i < five.size(); ++i) {
        CAPTURE(i);
        CHECK(five[i] - five[i - 1] == doctest::Approx(16.0f));
    }

    std::string deep;
    for (int i = 0; i < 300; ++i) {
        deep += "- ";
    }
    // Every level but the last one is a bullet without a text.
    const std::vector<float> limited = linesAt(deep + "x\n\n---\n\n- again\n");
    REQUIRE(limited.size() == 2);
    CHECK(limited[0] > five[4]);
    CHECK(limited[0] - five[0] < 300.0f); // still in the window
    CHECK(limited[1] == five[0]);
}

constexpr float kTooltipWrap = 400.0f;

/// The tooltip of a text, as the grid shows it for one ticket after the other.
struct PlanTooltip {
    float width = 0.0f;
    std::vector<ImVec2> spaces; // where the spaces of the text are, from the left edge of the tooltip

    void Show(HeadlessImGui& gui, const std::string& md, int frames) {
        MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
        MarkdownPreviewRender::BuildPlan(md, *plan);
        for (int frame = 0; frame < frames; ++frame) {
            gui.Frame([&]() {
                ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
                ImGui::BeginTooltip();
                SelectableText::Context words;
                MarkdownPreviewRender::Options opts;
                opts.mode = MarkdownPreviewRender::Mode::Tooltip;
                opts.wrapWidth = kTooltipWrap;
                opts.selectableId = "##sel";
                opts.existingSelCtx = &words;
                MarkdownPreviewRender::RenderPlan(*plan, opts);
                const ImGuiWindow& window = *ImGui::GetCurrentWindow();
                spaces.clear();
                for (const auto& segment : words.segments) {
                    if (segment.textOwned == " ") {
                        spaces.emplace_back(segment.pos.x - window.DC.CursorStartPos.x, segment.pos.y);
                    }
                }
                width = window.ContentSize.x;
                ImGui::EndTooltip();
            });
        }
    }
};

TEST_CASE("RenderPlan in a tooltip: a table is as wide as the text around it (#3210)") {
    const std::string words = "enough words to need several lines of this tooltip, so that the text has to wrap here ";
    HeadlessImGui gui;
    PlanTooltip tooltip;
    tooltip.Show(
        gui, "Some words above.\n\n| a | b | c | d |\n|---|---|---|---|\n| one | two | three | " + words + "|\n", 10);
    REQUIRE(!tooltip.spaces.empty());
    float lastSpace = 0.0f;
    for (const ImVec2& at : tooltip.spaces) {
        lastSpace = (std::max)(lastSpace, at.x);
    }
    CHECK(lastSpace > kTooltipWrap * 0.5f);
    CHECK(lastSpace <= kTooltipWrap);
    CHECK(tooltip.width <= kTooltipWrap + 1.0f);
}

TEST_CASE("RenderPlan in a tooltip: the text below a table wraps where the text above it does (#3210)") {
    std::string text;
    for (int i = 0; i < 60; ++i) {
        text += "word ";
    }
    HeadlessImGui gui;
    PlanTooltip tooltip;
    // The code line makes the tooltip wider than its text.
    tooltip.Show(gui, "```\n" + std::string(150, 'w') + "\n```\n\n| a |\n|---|\n| b |\n\n" + text + "\n", 10);
    CHECK(tooltip.width > 2.0f * kTooltipWrap);
    REQUIRE(tooltip.spaces.size() >= 59);
    for (const ImVec2& at : tooltip.spaces) {
        CHECK(at.x <= kTooltipWrap);
    }
}

TEST_CASE("RenderPlan in a tooltip: a table has room for all its columns after one with fewer (#3210)") {
    HeadlessImGui gui;
    PlanTooltip tooltip;
    tooltip.Show(gui, "| a | b |\n|---|---|\n| c d | e f |\n", 5);
    REQUIRE(tooltip.spaces.size() == 2);
    // One space in each cell of the only row that has any. The first frame counts too: the tooltip takes its height.
    for (const int frames : {1, 1, 5}) {
        CAPTURE(frames);
        tooltip.Show(gui, "| a | b | c | d |\n|---|---|---|---|\n| e f | g h | i j | k l |\n", frames);
        REQUIRE(tooltip.spaces.size() == 4);
        for (std::size_t i = 1; i < 4; ++i) {
            CAPTURE(i);
            CHECK(tooltip.spaces[i].x - tooltip.spaces[i - 1].x == doctest::Approx(100.0f).epsilon(0.05));
        }
    }
}

TEST_CASE("RenderPlan without preview fonts: a word wider than the window goes on in the next line (#3209)") {
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan(std::string(400, 'w'), *plan);
    PlanWindow window{*plan, nullptr};
    HeadlessImGui gui;
    window.Settle(gui);
    CHECK(window.contentSize.y > 3.0f * 13.0f); // the built-in font is 13 px high
    CHECK(window.contentSize.x <= window.width);
}

TEST_CASE("Plan Docs: opening the shown document again shows what it says now (#3263)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    HeadlessImGui gui;
    UiDrawSession session;
    const std::string path = (ghc::filesystem::absolute(env.Dir()) / "notes.md").generic_string();
    const auto drawUntil = [&](float minHeight) {
        for (int i = 0; i < 500; ++i) {
            gui.Frame([&]() { smatchet::DrawPlanDocViewer(session); });
            if (BodyHeight() > minHeight) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };

    REQUIRE(WriteFile(path, "one line\n"));
    smatchet::PlanDocViewerOpenExternalFile(session, path);
    REQUIRE(drawUntil(5.0f));
    const float before = BodyHeight();

    std::string longer;
    for (int i = 0; i < 40; ++i) {
        longer += "paragraph\n\n";
    }
    REQUIRE(WriteFile(path, longer));
    smatchet::PlanDocViewerOpenExternalFile(session, path);
    CHECK(drawUntil(before * 10.0f));
}

TEST_CASE("Plan Docs: a shown document that was deleted is reported once, and opens when it is back") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    HeadlessImGui gui;
    UiDrawSession session;
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.DismissAllLive();
    toasts.ClearHistory();
    const std::string path = (ghc::filesystem::absolute(env.Dir()) / "comes-back.md").generic_string();
    // The viewer keeps the files of earlier tests, which are gone by now too.
    const auto reports = [&toasts]() {
        const std::vector<ToastHistoryEntry>& all = toasts.History();
        return std::count_if(all.begin(), all.end(), [](const ToastHistoryEntry& entry) {
            return entry.Message.find("comes-back.md") != std::string::npos;
        });
    };
    const auto drawUntil = [&](const std::function<bool()>& done) {
        for (int i = 0; i < 500; ++i) {
            gui.Frame([&]() { smatchet::DrawPlanDocViewer(session); });
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };
    REQUIRE(WriteFile(path, "one line\n"));
    smatchet::PlanDocViewerOpenExternalFile(session, path);
    REQUIRE(drawUntil([]() { return BodyHeight() > 5.0f; }));

    REQUIRE(ghc::filesystem::remove(path));
    smatchet::PlanDocViewerOpenExternalFile(session, path);
    REQUIRE(drawUntil([&]() { return reports() > 0; }));
    int frames = 0;
    drawUntil([&]() { return ++frames == 20; });
    CHECK(reports() == 1); // not read again on every frame

    std::string longer;
    for (int i = 0; i < 40; ++i) {
        longer += "paragraph\n\n";
    }
    const float other = BodyHeight(); // of the scanned document shown instead, when there is one
    REQUIRE(WriteFile(path, longer));
    smatchet::PlanDocViewerOpenExternalFile(session, path);
    CHECK(drawUntil([other]() { return BodyHeight() > 200.0f && BodyHeight() != other; }));
    CHECK(reports() == 1);
    toasts.DismissAllLive();
    toasts.ClearHistory();
}
