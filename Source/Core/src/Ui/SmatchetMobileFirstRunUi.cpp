// First-run page of the mobile shell. Until a tracker connection has worked once (or the user chose to look
// around read-only), the shell shows this page in place of its bands: what Smatchet is, the tracker to choose,
// the sign-in fields and one Connect, with what happens next. The fields and the Connect action are the ones of
// Settings > Tracker (SmatchetPreferencesUi.cpp), so a connection made here is saved and verified the same way.
#include "SmatchetUI.h"
#include "SmatchetLocalization.h"
#include "SmatchetPreferencesUi_detail.h"
#include "SmatchetUiModeIds.h"
#include "SmatchetUiSession.h"
#include "imgui.h"
#include "imgui_internal.h"

void SmatchetUI::drawMobileFirstRunPage(AppController& app, UiDrawSession& d) {
    // The page edits the Preferences buffers, with no search narrowing its rows.
    loadPreferencesBuffers(d);
    d.prefsSearch.clear();
    d.prefsFilter.Update("", d.cfg.UiLanguage);

    const ImGuiStyle& style = ImGui::GetStyle();
    const float pad = style.FramePadding.x * 2.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    const bool open = ImGui::BeginChild("##MobileFirstRun", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    if (open) {
        ImGui::PushFont(nullptr, style.FontSizeBase * 1.3f);
        ImGui::TextWrapped("%s", SmatchetLocalization::T("mobile.first_run.title", "Connect your tracker"));
        ImGui::PopFont();
        ImGui::TextWrapped("%s", SmatchetLocalization::T("mobile.first_run.blurb",
                                                         "Smatchet shows your tickets in a fast grid. Sign in once "
                                                         "and they appear here."));
        ImGui::Spacing();
        SmatchetPreferencesUiDetail::DrawTrackerFirstRunSetup(*this, app, d);
        // Room to scroll Connect and what follows it clear of the on-screen keyboard.
        ImGui::Dummy(ImVec2(0.0f, ImMax(ImGui::GetFrameHeight(), SmatchetHostKeyboardHeight())));
    }
    ImGui::EndChild();
}
