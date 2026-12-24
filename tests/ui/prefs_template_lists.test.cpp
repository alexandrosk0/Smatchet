// prefs_template_lists.test.cpp — bucket-E coverage for the template list editors in Preferences > Editing: the
// move and delete buttons drawn on top of each row, and the id a new template gets.
//
// The page is the real DrawEditingPreferencesTab, drawn into a floating window with a session of its own (ItemClick is
// unreliable inside the docked Preferences window in the headless suite), so nothing here reaches g_ui.cfg or the
// profile on disk.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Config/ConfigManager.h"
#include "SmatchetUI.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h"
#include "../../Source/Core/src/Ui/SmatchetPreferencesUi_detail.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp> // UiDrawSession's vector<json> members need the complete type

#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

extern UiDrawSession g_ui;

namespace {

const char* const kWindow = "SmatchetTest::TemplateLists";
const char* const kListChild = "/QuickListChild_";

struct EditorState {
    UiDrawSession session;
    SmatchetPreferencesUiTemplateFlags flags;
};

// Non-null while a test runs; the GuiFunc draws nothing otherwise.
std::unique_ptr<EditorState> g_editor;

void DrawEditor(ImGuiTestContext*) {
    if (g_editor == nullptr) {
        return;
    }
    g_ui.appUpdateModalOpen = false; // the update modal inhibits clicks on everything under it
    ImGui::SetNextWindowPos(ImVec2(40.0f, 60.0f), ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(900.0f, 560.0f), ImGuiCond_Appearing);
    if (ImGui::Begin(kWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        DrawEditingPreferencesTab(g_editor->session, g_editor->flags);
    }
    ImGui::End();
}

CommentTemplate Template(const char* id) {
    CommentTemplate t;
    t.Id = id;
    t.Title = std::string("Title ") + id;
    t.Text = std::string("Text ") + id;
    return t;
}

// The ids of the quick-comment list, in order, joined with ",".
std::string QuickIds() {
    std::string out;
    for (const CommentTemplate& t : g_editor->session.cfg.QuickCommentTemplates) {
        out += (out.empty() ? "" : ",") + t.Id;
    }
    return out;
}

// Only the quick-comments section is open, so the list sits at the top of the window.
struct EditorScope {
    EditorScope(ImGuiTestContext* ctx, std::vector<CommentTemplate> templates) {
        SmatchetToastManager::Instance().DismissAllLive();
        g_editor = std::make_unique<EditorState>();
        UiDrawSession& d = g_editor->session;
        d.cfg.QuickCommentTemplates = std::move(templates);
        for (const char* section : {"editing.grid", "editing.time_estimates", "editing.work_log_templates",
                                    "editing.annotate_comments", "editing.description_templates"}) {
            d.prefsCollapsedSections.insert(section);
        }
        d.prefsCollapsedLoaded = true;
        ctx->Yield(3);
    }
    ~EditorScope() { g_editor.reset(); }
    EditorScope(const EditorScope&) = delete;
    EditorScope& operator=(const EditorScope&) = delete;
};

// Clicks the middle of a button in list row `row`, with the raw mouse: ItemClick looks for a spot where the item is
// hovered, and would find the one pixel line of the button that worked while the row covered the rest.
void ClickRowButton(ImGuiTestContext* ctx, int row, const char* label) {
    ImGuiWindow* list = nullptr;
    const ImGuiWindow* host = ImGui::FindWindowByName(kWindow);
    IM_CHECK(host != nullptr);
    for (ImGuiWindow* child : host->DC.ChildWindows) {
        if (std::strstr(child->Name, kListChild) != nullptr) {
            list = child;
        }
    }
    IM_CHECK(list != nullptr);
    ctx->SetRef(list);
    const ImGuiTestItemInfo item = ctx->ItemInfo(("$$" + std::to_string(row) + "/" + label).c_str());
    IM_CHECK(item.ID != 0);
    ctx->MouseMoveToPos(item.RectFull.GetCenter());
    ctx->MouseClick(ImGuiMouseButton_Left);
    ctx->Yield(2);
}

void RegisterRowButtons(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PrefsTemplateLists", "RowButtons_DoNotReactToClicks");
    t->GuiFunc = DrawEditor;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        EditorScope scope(ctx, {Template("a"), Template("b"), Template("c")});
        // Today the row's own click area covers the buttons: the click selects the row and moves nothing.
        ctx->SetRef(kWindow);
        IM_CHECK_NO_RET(!ctx->ItemExists("**/##EditQuickTitle"));
        ClickRowButton(ctx, 1, "\xE2\x96\xBC"); // down
        IM_CHECK_STR_EQ(QuickIds().c_str(), "a,b,c");
        ctx->SetRef(kWindow);
        IM_CHECK_NO_RET(ctx->ItemExists("**/##EditQuickTitle"));
        ClickRowButton(ctx, 2, "\xE2\x96\xB2"); // up
        IM_CHECK_STR_EQ(QuickIds().c_str(), "a,b,c");
    };
}

void RegisterAddUniqueId(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "PrefsTemplateLists", "AddTwice_GivesTheSameIdTwice");
    t->GuiFunc = DrawEditor;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        EditorScope scope(ctx, {});
        ctx->SetRef(kWindow);
        ctx->ItemClick("**/+ Add New Template");
        ctx->ItemClick("**/+ Add New Template");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(QuickIds().c_str(), "new_template,new_template");
    };
}

} // namespace

extern "C" void SmatchetRegisterPrefsTemplateListsTests(ImGuiTestEngine* engine) {
    RegisterRowButtons(engine);
    RegisterAddUniqueId(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
