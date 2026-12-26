// The History window: what it lists, and its empty states: "none" only when the tracker answered (#3225).

#include <doctest/doctest.h>

#include "../support/HeadlessImGui.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Ui/SmatchetFieldViewerModalUi.h"

#include "imgui.h"
#include "imgui_internal.h" // the draw lists and glyph tables DrawnText reads

#include <functional>
#include <map>
#include <string>
#include <utility>

namespace {

/// The text in the draw lists of the last frame, without spaces. The entries are drawn there directly, so ImGui's text
/// log does not have them.
std::string DrawnText() {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    std::map<std::pair<float, float>, char> glyphs; // by the corner of the glyph in the font texture
    ImStableVector<ImFontBaked, 32>& sizes = g.IO.Fonts->Builder->BakedPool;
    for (int i = 0; i < sizes.Size; ++i) {
        for (const ImFontGlyph& glyph : sizes[i].Glyphs) {
            if (glyph.Visible && glyph.Codepoint < 0x80) {
                glyphs[std::make_pair(glyph.U0, glyph.V0)] = static_cast<char>(glyph.Codepoint);
            }
        }
    }
    std::string text;
    for (const ImGuiWindow* window : g.Windows) {
        if (window->Active) {
            for (const ImDrawVert& vertex : window->DrawList->VtxBuffer) {
                const auto it = glyphs.find(std::make_pair(vertex.uv.x, vertex.uv.y));
                if (it != glyphs.end()) {
                    text += it->second;
                }
            }
        }
    }
    return text;
}

/// The text the window shows for `ticket`'s history. `afterOpen` runs between the open and the first frame.
std::string ShownHistory(const CachedTicket& ticket, const std::function<void()>& afterOpen = std::function<void()>()) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::HeadlessImGui gui;
    AppController app;
    REQUIRE(OpenFieldViewerForField(app, ticket, "history"));
    CHECK(GetFieldViewerSnapshotForTests().Title == "History");
    if (afterOpen) {
        afterOpen();
    }
    std::string shown;
    for (int i = 0; i < 4; ++i) {
        gui.Frame([&]() {
            ImGui::LogToClipboard();
            RenderFieldViewerModal(app, false);
            ImGui::LogFinish();
        });
        shown = std::string(ImGui::GetClipboardText()) + "\n" + DrawnText();
    }
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true); // the viewer's state outlives this ImGui context
    for (int i = 0; i < 3 && GetFieldViewerSnapshotForTests().Active; ++i) {
        gui.Frame([&]() { RenderFieldViewerModal(app, false); });
    }
    CHECK_FALSE(GetFieldViewerSnapshotForTests().Active);
    return shown;
}

} // namespace

TEST_CASE("History: a ticket cached without its history does not claim that there is none (#3225)") {
    CachedTicket ticket;
    ticket.id = "PROJ-1";
    const std::string shown = ShownHistory(ticket);
    CHECK(shown.find("No history recorded") == std::string::npos);
    CHECK(shown.find("not loaded") != std::string::npos);
}

TEST_CASE("History: an empty history the tracker sent reads as none") {
    CachedTicket ticket;
    ticket.id = "PROJ-1";
    ticket.fieldValues["history"] = "";
    CHECK(ShownHistory(ticket).find("No history recorded") != std::string::npos);
}

TEST_CASE("History: every entry is listed, in the order given, and neither empty state is shown") {
    CachedTicket ticket;
    ticket.id = "PROJ-1";
    ticket.fieldValues["history"] =
        "[Ada] 2026-01-02\nstatus: Open -> Done\n\n[Grace] 2026-01-01\npriority: Low -> High";
    const std::string shown = ShownHistory(ticket);
    const std::size_t ada = shown.find("Ada");
    const std::size_t grace = shown.find("Grace");
    REQUIRE(ada != std::string::npos);
    REQUIRE(grace != std::string::npos);
    CHECK(ada < grace);
    CHECK(shown.find("Done") != std::string::npos);
    CHECK(shown.find("High") != std::string::npos);
    CHECK(shown.find("No history recorded") == std::string::npos);
    CHECK(shown.find("not loaded") == std::string::npos);
}

TEST_CASE("History: the window keeps what it opened with when the ticket is rebuilt") {
    CachedTicket ticket;
    ticket.id = "PROJ-1";
    ticket.fieldValues["history"] = "[Ada] 2026-01-02\nstatus: Open -> Done";
    const std::string shown = ShownHistory(ticket, [&ticket]() { ticket.fieldValues.clear(); });
    CHECK(shown.find("Ada") != std::string::npos);
    CHECK(shown.find("not loaded") == std::string::npos);
}
