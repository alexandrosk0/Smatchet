// The frame that a bug report's screenshot is taken from (SmatchetImGuiFonts.h, SmatchetPushRedactionFonts): what a
// reader of the picture can still see of the text and the images on screen. Headless ImGui, the font set of this OS.

#include <doctest/doctest.h>

#include "Commands/IAppThreading.h"
#include "Diagnostics/BugReportService.h"
#include "Interfaces/IAppMeta.h"
#include "Ui/MarkdownPreviewRender.h"
#include "Ui/ScreenshotRequest.h"
#include "Ui/SmatchetBugReportUi.h"
#include "Ui/SmatchetImGuiFonts.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace {

struct HeadlessImGui {
    HeadlessImGui() : Context(ImGui::CreateContext()) {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(800.0f, 600.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        SmatchetApplyImGuiDefaultFontWithExtendedGlyphs(io);
    }
    ~HeadlessImGui() {
        SmatchetPopRedactionFonts();
        ImGui::DestroyContext(Context);
    }
    HeadlessImGui(const HeadlessImGui&) = delete;
    HeadlessImGui& operator=(const HeadlessImGui&) = delete;
    ImGuiContext* Context;
};

// A font from the host, for as long as this lives: the app's own icon font, which has Latin letters too.
struct HostFont {
    HostFont() {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - unit test reading a font file, no UI thread here
        std::ifstream in(SMATCHET_TESTS_REPO_ROOT "/assets/fonts/fa-solid-900.ttf", std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        REQUIRE(bytes.size() > 100);
        SmatchetSetInjectedFontBytes(bytes.data(), static_cast<int>(bytes.size()), 16.0f);
        SmatchetApplyImGuiDefaultFontWithExtendedGlyphs(ImGui::GetIO());
    }
    ~HostFont() {
        SmatchetSetInjectedFontBytes(nullptr, 0, 0.0f);
        SmatchetPopRedactionFonts();
        SmatchetApplyImGuiDefaultFontWithExtendedGlyphs(ImGui::GetIO());
    }
    HostFont(const HostFont&) = delete;
    HostFont& operator=(const HostFont&) = delete;
};

// Counts the tasks and never runs them, so no report is sent.
struct CountedTasks final : IAppThreading {
    int Launched = 0;
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()>) override {}
    void LaunchBackgroundTask(std::function<void()>) override { ++Launched; }
};

struct NoMeta final : IAppMeta {
    std::string GetAppVersion() const override { return std::string(); }
    std::string GetGitHubReleaseRepo() const override { return std::string(); }
    void RequestAppQuit() const override {}
    AppUpdateInfo CheckForAppUpdate(bool) const override { return AppUpdateInfo(); }
    void OpenUrl(const std::string&) const override {}
};

// Whether text drawn now shows the shape of `c`, rather than a block or nothing.
bool ShowsLetter(ImWchar c) { return ImGui::GetFontBaked()->FindGlyph(c)->Codepoint == static_cast<unsigned int>(c); }

} // namespace

TEST_CASE("Report screenshot: text on the captured frame") {
    HeadlessImGui gui;
    REQUIRE(SmatchetPushRedactionFonts());
    ImGui::NewFrame();
    // Characters inside and outside the ranges that the app asks for: Latin, Cyrillic, Han, an emoji.
    for (const unsigned int c : {0x41u, 0x37u, 0x3Fu, 0xE9u, 0x416u, 0x6F22u, 0x1F600u}) {
        CAPTURE(c);
        CHECK_FALSE(ShowsLetter(static_cast<ImWchar>(c)));
        CHECK(ImGui::GetFontBaked()->FindGlyph(static_cast<ImWchar>(c))->AdvanceX > 0.0f); // the layout stays
    }
    for (ImFont* font : {SmatchetGetPreviewFonts().Bold, SmatchetGetPreviewFonts().Mono}) {
        ImGui::PushFont(font);
        CHECK_FALSE(ShowsLetter('A'));
        ImGui::PopFont();
    }
    ImGui::EndFrame();
}

TEST_CASE("Report screenshot: a document's text keeps its size on the captured frame") {
    HeadlessImGui gui;
    const auto sizes = [] {
        std::vector<float> all;
        ImGui::NewFrame();
        for (ImFont* font : {SmatchetGetPreviewFonts().Regular, SmatchetGetPreviewFonts().Mono}) {
            ImGui::PushFont(font);
            all.push_back(ImGui::GetFontSize());
            ImGui::PopFont();
        }
        ImGui::EndFrame();
        return all;
    };
    const std::vector<float> normal = sizes();
    REQUIRE(SmatchetPushRedactionFonts());
    CHECK(sizes() == normal);
}

TEST_CASE("Report screenshot: text on the captured frame, with a font from the host") {
    HeadlessImGui gui;
    HostFont font;
    REQUIRE(SmatchetPushRedactionFonts());
    ImGui::NewFrame();
    CHECK_FALSE(ShowsLetter('A'));
    ImGui::EndFrame();
}

TEST_CASE("Report screenshot: the blocks of a document do not have the widths of its words") {
    HeadlessImGui gui;
    HostFont font;
    MarkdownPreviewRender::PreviewPlanPtr plan = MarkdownPreviewRender::MakePlan();
    MarkdownPreviewRender::BuildPlan("iiii WWWW", *plan);
    const auto widthDifference = [&plan]() {
        ImGui::NewFrame();
        ImGui::Begin("document");
        MarkdownPreviewRender::RenderPlan(*plan, MarkdownPreviewRender::Options());
        ImGui::End();
        ImGui::EndFrame();
        std::vector<float> widths;
        for (const MarkdownPreviewRender::PlanWord& word : plan->blocks.at(0).words) {
            if (word.text.find_first_not_of(' ') != std::string::npos) {
                widths.push_back(word.widthPx);
            }
        }
        REQUIRE(widths.size() == 2);
        return widths[1] - widths[0];
    };
    const float readable = widthDifference();
    REQUIRE(readable > 1.0f);
    REQUIRE(SmatchetPushRedactionFonts());
    CHECK(widthDifference() == 0.0f);
    SmatchetPopRedactionFonts();
    CHECK(widthDifference() == readable);
}

TEST_CASE("Report screenshot: only a redacted picture that was written for this report is attached") {
    struct Row {
        const char* What;
        const char* Written;
        bool IsRedacted;
        const char* Error;
        bool IsAttached;
    };
    for (const Row& row :
         {Row{"redacted", "/r/shot.png", true, "", true},
          Row{"the frame was not redacted", "/r/shot.png", false, "", false},
          Row{"the file could not be written", "/r/shot.png", true, "disk full", false},
          Row{"another capture replaced it", "/r/other.png", true, "", false}, Row{"no file", "", true, "", false}}) {
        CAPTURE(std::string(row.What));
        UiDrawSession d;
        d.bugReportStagedShotPath = "/r/shot.png";
        smatchet::ui::FinishBugReportShot(d, row.Written, row.IsRedacted, row.Error);
        CHECK(d.bugReportShotReady);
        CHECK(d.bugReportShotRedacted == row.IsAttached);
        CHECK(d.bugReportStagedShotPath == (row.IsAttached ? "/r/shot.png" : ""));
    }
}

TEST_CASE("Report screenshot: with font files, icons stay and text does not") {
    HeadlessImGui gui;
    // The icon font has Latin letters too, so it also shows that a body font's own glyphs are not used.
    const std::string path = SMATCHET_TESTS_REPO_ROOT "/assets/fonts/fa-solid-900.ttf";
    ImFont* const font = SmatchetAddRedactionFont(*ImGui::GetIO().Fonts, path, path, 16.0f);
    REQUIRE(font != nullptr);
    ImGui::NewFrame();
    ImGui::PushFont(font);
    CHECK(ShowsLetter(static_cast<ImWchar>(0xF002))); // the magnifier icon
    CHECK_FALSE(ShowsLetter('A'));
    CHECK_FALSE(ShowsLetter('7'));
    ImGui::PopFont();
    ImGui::EndFrame();
}

TEST_CASE("Report screenshot: images are left out, text and shapes are drawn") {
    HeadlessImGui gui;
    ImTextureData image;
    image.Create(ImTextureFormat_RGBA32, 8, 8);
    REQUIRE(SmatchetPushRedactionFonts());
    ImGui::NewFrame();
    ImDrawList* const list = ImGui::GetForegroundDrawList();
    list->AddText(ImVec2(10.0f, 10.0f), IM_COL32_WHITE, "text");
    list->AddImage(image.GetTexRef(), ImVec2(50.0f, 50.0f), ImVec2(90.0f, 90.0f));
    list->AddImage(ImTextureRef(static_cast<ImTextureID>(7)), ImVec2(100.0f, 50.0f), ImVec2(140.0f, 90.0f));
    list->AddRectFilled(ImVec2(200.0f, 50.0f), ImVec2(240.0f, 90.0f), IM_COL32_WHITE);
    ImGui::Render();
    const auto countDrawn = [&image](bool images) {
        unsigned int elements = 0;
        for (const ImDrawList* drawn : ImGui::GetDrawData()->CmdLists) {
            for (const ImDrawCmd& cmd : drawn->CmdBuffer) {
                const bool isImage = cmd.TexRef._TexData == &image || cmd.TexRef._TexID == static_cast<ImTextureID>(7);
                elements += (isImage == images) ? cmd.ElemCount : 0u;
            }
        }
        return elements;
    };
    REQUIRE(countDrawn(true) == 12);
    const unsigned int others = countDrawn(false);
    REQUIRE(others > 0);
    SmatchetHideImagesForRedaction(ImGui::GetDrawData());
    CHECK(countDrawn(true) == 0);
    CHECK(countDrawn(false) == others);
}

TEST_CASE("Report screenshot: a report whose screenshot failed is not sent, and the dialog says so") {
    HeadlessImGui gui;
    for (const bool isRedacted : {true, false}) {
        CAPTURE(isRedacted);
        UiDrawSession d;
        d.bugReportInFlight = true;
        d.bugReportShotPending = true;
        d.bugReportShotReady = true;
        d.bugReportShotRedacted = isRedacted;
        d.bugReportStagedShotPath = isRedacted ? "/r/shot.png" : "";
        d.requestScreenshot = true; // a command's own capture, asked for in the same frame
        CountedTasks tasks;
        NoMeta meta;
        SmatchetBugReportUi_Draw(tasks, meta, d); // the dialog is closed: only the capture steps run
        CHECK(tasks.Launched == (isRedacted ? 1 : 0));
        CHECK(d.bugReportInFlight == isRedacted);
        CHECK((d.bugReportResult != nullptr) == !isRedacted);
        CHECK(d.requestScreenshot);
    }
}

TEST_CASE("Report screenshot: a capture that never arrives ends the submit without a report") {
    HeadlessImGui gui;
    UiDrawSession d;
    d.bugReportInFlight = true;
    d.bugReportShotPending = true;
    d.bugReportShotDeadline = ImGui::GetTime() - 1.0;
    d.requestScreenshot = true;
    d.requestScreenshotBugReport = true;
    CountedTasks tasks;
    NoMeta meta;
    SmatchetBugReportUi_Draw(tasks, meta, d); // the dialog is closed: only the capture steps run
    CHECK(tasks.Launched == 0);
    CHECK_FALSE(d.bugReportInFlight);
    CHECK_FALSE(d.bugReportShotPending);
    CHECK_FALSE(d.requestScreenshot); // withdrawn, so a later frame does not take it
    CHECK_FALSE(d.requestScreenshotBugReport);
    REQUIRE(d.bugReportResult != nullptr);
    CHECK_FALSE(d.bugReportResult->Error.empty());
}

TEST_CASE("Report screenshot: Submit captures the second redacted frame, not the first") {
    HeadlessImGui gui;
    UiDrawSession d;
    d.cfg.BugReportRelayUrl = "https://127.0.0.1:9"; // Submit needs a destination; the task is never run
    d.showBugReport = true;
    d.bugReportOpenLatch = true;
    d.bugReportInclScreenshot = true;
    CountedTasks tasks;
    NoMeta meta;
    const auto draw = [&]() {
        ImGui::NewFrame();
        SmatchetBugReportUi_Draw(tasks, meta, d);
        ImGui::EndFrame();
    };
    draw();
    REQUIRE_FALSE(d.bugReportDescBuf.empty());
    d.bugReportDescBuf[0] = 'x';
    draw();
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
    for (int i = 0; i < 3 && !d.bugReportShotPending; ++i) {
        draw();
    }
    REQUIRE(d.bugReportShotPending);
    CHECK(d.requestRedactFontThisFrame);
    d.requestRedactFontThisFrame = false; // the host took it
    draw();
    CHECK(d.requestRedactFontThisFrame);
    CHECK_FALSE(d.requestScreenshot);
    d.requestRedactFontThisFrame = false;
    draw();
    CHECK_FALSE(d.requestRedactFontThisFrame);
    CHECK(d.requestScreenshotBugReport);
    CHECK(d.requestScreenshotPath == d.bugReportStagedShotPath);
    CHECK(tasks.Launched == 0);
}

TEST_CASE("Report screenshot: a window that fits its text does not keep the text's width") {
    HeadlessImGui gui;
    HostFont font;
    const auto widthDifference = []() {
        float widths[2] = {};
        ImGui::NewFrame();
        const char* const texts[] = {"iiiiiiii", "WWWWWWWW"};
        for (int i = 0; i < 2; ++i) {
            ImGui::Begin(i == 0 ? "narrow" : "wide", nullptr,
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar);
            ImGui::TextUnformatted(texts[i]);
            widths[i] = ImGui::GetWindowWidth();
            ImGui::End();
        }
        ImGui::EndFrame();
        return widths[1] - widths[0];
    };
    widthDifference();
    widthDifference();
    REQUIRE(widthDifference() > 1.0f);
    REQUIRE(SmatchetPushRedactionFonts());
    widthDifference();
    SmatchetPopRedactionFonts(); // as the host does after each frame
    REQUIRE(SmatchetPushRedactionFonts());
    CHECK(widthDifference() == 0.0f);
}

TEST_CASE("Report screenshot: text is normal again on the next frame") {
    HeadlessImGui gui;
    SmatchetPushRedactionFonts();
    SmatchetPopRedactionFonts();
    ImGui::NewFrame();
    CHECK(ShowsLetter('A'));
    ImGui::EndFrame();
}
