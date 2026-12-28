// startup_config_toast.test.cpp - bucket-E for the startup toasts about a settings file (#2646) and about the saved
// views and panes files (#2898) that could not be opened: the app raises each, and its text is drawn whole and inside
// the toast in English and in French. scripts/dev/test-ui-startup-config-toast.sh starts the app on all three files
// over the 64 MiB read cap, which no platform opens; without that launch the cases skip. When a warning is raised and
// which text is chosen are covered in tests/Core/ConfigUnreadableFile.test.cpp, LayoutFileUnreadable.test.cpp and
// AppControllerUnreadableConfig.posix.test.cpp.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "ConfigManager.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "Ui/StartupConfigWarningText.h"

#include "imgui.h"
#include "imgui_internal.h" // FindWindowByName, ImGuiViewportP::BgFgDrawLists
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cfloat>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

bool StartedOnUnreadableFiles() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* v = std::getenv("SMATCHET_UITEST_UNREADABLE_FILES");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return v != nullptr && std::strcmp(v, "1") == 0;
}

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 900) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

std::string SettingsWarningText() {
    ConfigManager::StartupConfigWarning warning;
    warning.FileName = "smatchet_config.json";
    warning.Unreadable = true;
    return smatchet::ui::StartupConfigWarningText(warning);
}

std::string LayoutWarningText(const char* fileName, bool unreadable) {
    ConfigManager::StartupConfigWarning warning;
    warning.FileName = fileName;
    warning.Unreadable = unreadable;
    return smatchet::ui::LayoutFileWarningText(warning);
}

bool HistoryHas(const std::string& message, ToastType type) {
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        if (entry.Message == message && entry.Type == type) {
            return true;
        }
    }
    return false;
}

/// Characters that leave a glyph on screen: UTF-8 code points except spaces.
int VisibleCharacters(const std::string& text) {
    int count = 0;
    for (const char c : text) {
        const bool continuationByte = (static_cast<unsigned char>(c) & 0xC0u) == 0x80u;
        if (!continuationByte && c != ' ') {
            ++count;
        }
    }
    return count;
}

struct DrawnText {
    int Glyphs = 0;
    ImRect Bounds = ImRect(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
};

/// The glyphs of a toast message in the last frame's foreground list, found by the message's own colour.
DrawnText DrawnToastMessage() {
    DrawnText drawn;
    const ImGuiViewportP* const viewport = static_cast<const ImGuiViewportP*>(ImGui::GetMainViewport());
    const ImDrawList* const list = viewport->BgFgDrawLists[1];
    if (list == nullptr) {
        return drawn;
    }
    const ImVec4 text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const ImU32 messageColor = ImGui::GetColorU32(ImVec4(text.x, text.y, text.z, 0.8f));
    int vertices = 0;
    for (const ImDrawVert& v : list->VtxBuffer) {
        if (v.col == messageColor) {
            drawn.Bounds.Add(v.pos);
            ++vertices;
        }
    }
    drawn.Glyphs = vertices / 4; // one quad each
    return drawn;
}

/// Shows `message` as the only toast and checks that all of it is drawn, inside the toast, inside the main window.
void CheckToastShowsAllOf(ImGuiTestContext* ctx, const std::string& message) {
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.DismissAllLive();
    toasts.Push(SmatchetLocalization::T("toast.settings", "Settings"), message, ToastType::Warning, 60000);
    const int expected = VisibleCharacters(message);
    // The colour matches once the fade-in is over.
    IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return DrawnToastMessage().Glyphs == expected; }));
    const DrawnText drawn = DrawnToastMessage();
    IM_CHECK_EQ(drawn.Glyphs, expected);

    const ImGuiWindow* const toast = ImGui::FindWindowByName("##toast_hit_0");
    IM_CHECK(toast != nullptr);
    const ImRect toastRect = toast->Rect();
    IM_CHECK(toastRect.Contains(drawn.Bounds));
    const ImGuiViewport* const viewport = ImGui::GetMainViewport();
    const ImRect workArea(viewport->WorkPos, viewport->WorkPos + viewport->WorkSize);
    IM_CHECK(workArea.Contains(toastRect));
}

/// Checks the toast of `text()` in English, then in French. Leaves the app in English with no toast up.
template <typename Text> void CheckToastInBothLanguages(ImGuiTestContext* ctx, Text text) {
    const std::string english = text();
    CheckToastShowsAllOf(ctx, english);
    SmatchetLocalization::SetLanguage("fr");
    const std::string french = text();
    IM_CHECK_NO_RET(french != english);
    CheckToastShowsAllOf(ctx, french);
    SmatchetLocalization::SetLanguage("en");
    SmatchetToastManager::Instance().DismissAllLive();
}

/// False, with a skip in the log, when the app was not started by the driver script.
bool ReadyOnUnreadableFiles(ImGuiTestContext* ctx) {
    if (StartedOnUnreadableFiles()) {
        return true;
    }
    ctx->LogInfo("SKIP: not started on unreadable files — run scripts/dev/test-ui-startup-config-toast.sh");
    return false;
}

void RegisterUnreadableSettingsToast(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "StartupConfigToast", "UnreadableSettingsToastShowsItsWholeText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!ReadyOnUnreadableFiles(ctx)) {
            return;
        }
        // Asked of the history: a slow launch may have used up the toast's 12 s already.
        const std::string raised = SettingsWarningText();
        IM_CHECK(YieldUntil(ctx, [&] { return HistoryHas(raised, ToastType::Warning); }));
        CheckToastInBothLanguages(ctx, SettingsWarningText);
    };
}

void RegisterUnreadableLayoutToasts(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "StartupConfigToast", "UnreadableViewsAndPanesToastsShowTheirWholeText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!ReadyOnUnreadableFiles(ctx)) {
            return;
        }
        for (const char* const fileName : {"smatchet_views.json", "smatchet_panes.json"}) {
            ctx->LogInfo("%s", fileName);
            const std::string raised = LayoutWarningText(fileName, true);
            IM_CHECK(YieldUntil(ctx, [&] { return HistoryHas(raised, ToastType::Warning); }));
            CheckToastInBothLanguages(ctx, [&] { return LayoutWarningText(fileName, true); });
            // The damaged-file text is only drawn here: this launch does not raise it.
            CheckToastInBothLanguages(ctx, [&] { return LayoutWarningText(fileName, false); });
        }
    };
}

} // namespace

extern "C" void SmatchetRegisterStartupConfigToastTests(ImGuiTestEngine* engine) {
    RegisterUnreadableSettingsToast(engine);
    RegisterUnreadableLayoutToasts(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
