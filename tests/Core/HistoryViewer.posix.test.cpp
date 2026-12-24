// The History window's empty states: "none" only when the tracker answered (#3225).

#include <doctest/doctest.h>

#include "../support/HeadlessImGui.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Ui/SmatchetFieldViewerModalUi.h"

#include "imgui.h"

#include <string>

namespace {

/// The text the window shows for `ticket`'s history.
std::string ShownHistory(const CachedTicket& ticket) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::HeadlessImGui gui;
    AppController app;
    REQUIRE(OpenFieldViewerForField(app, ticket, "history"));
    std::string shown;
    for (int i = 0; i < 4; ++i) {
        gui.Frame([&]() {
            ImGui::LogToClipboard();
            RenderFieldViewerModal(app, false);
            ImGui::LogFinish();
        });
        shown = ImGui::GetClipboardText();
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
