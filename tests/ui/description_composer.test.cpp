// Bucket-E (ImGui Test Engine) for the description composer — plan input-ux-w3-description-templates
// § Verification. S3: the Template picker fills an empty Quick Create description and appends after typed text;
// Ctrl+P swaps the box for the rendered preview and back, caret and text intact. S4: typing `@name` lists people;
// the keys, a click, the live search, the offline list and the inline New Issue row. S5: the same people in the
// Comments post box. The people tests need the offline-first fixture backend (the script sets it): they fail when
// the fixture is asked for and its backend is missing, and skip only when SMATCHET_TEST_JIRA_BACKEND_FIXTURE is
// unset.
//
// Run: bash scripts/dev/test-ui-description-composer.sh (UI_TEST_FILTER=DescriptionComposer).

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "DraftStore.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h"
#include "IssueDraft.h"
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h"
#include "SmatchetCommentsModalUi.h"
#include "SmatchetUiSession.h"
#include "Sync/PendingCreateHold.h"
#include "TicketGridModel.h"
#include "Ui/SmatchetBottomPanelDrag.h"
#include "Ui/SmatchetDockNodeIds.h"
#include "Ui/SmatchetFieldViewerModalUi.h"
#include "Ui/SmatchetGridUiSupport.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetUI.h"
#include "UiTestWriteScope.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

extern "C" void SmatchetUiTestMarkKeybindingsDirty(); // Ui/SmatchetUI_Keybindings.cpp, UI-test builds only

namespace {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        if (pred()) {
            return true;
        }
        ctx->Yield();
    }
    return pred();
}

std::string DescText() {
    return g_ui.quickCreateDescBuf.empty() ? std::string() : std::string(g_ui.quickCreateDescBuf.data());
}

void EraseQuickCreateDrafts() {
    smatchet::drafts::Erase("quickcreate.summary", "popup");
    smatchet::drafts::Erase("quickcreate.description", "popup");
    smatchet::drafts::Erase("quickcreate.maybe_created", "popup");
    smatchet::drafts::Erase("quickcreate.mention_site", "popup");
    smatchet::drafts::Erase("quickcreate.saved_by_command", "popup");
}

// Open Quick Create the way issue.quick_create.open does, with two known templates and nothing kept.
bool OpenQuickCreate(ImGuiTestContext* ctx) {
    g_ui.cfg.DescriptionTemplates = {{"tpl_one", "Alpha template", "ALPHA BODY", ""},
                                     {"tpl_two", "Beta template", "BETA BODY", ""}};
    g_ui.quickCreateArgSummary.clear();
    g_ui.quickCreateArgDescription.clear();
    EraseQuickCreateDrafts();
    g_ui.showQuickCreateIssue = true;
    g_ui.quickCreateOpenLatch = true;
    return YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch && GImGui->ActiveId != 0; }, 30);
}

void CloseQuickCreate(ImGuiTestContext* ctx) {
    ImGui::ClearActiveID();
    g_ui.showQuickCreateIssue = false;
    ctx->Yield(2);
    EraseQuickCreateDrafts();
    g_ui.cfg.DescriptionTemplates = GetDefaultDescriptionTemplates();
}

// Open the Template picker, narrow it to `filter`, and pick the highlighted row with Enter.
void PickTemplate(ImGuiTestContext* ctx, const char* filter) {
    ctx->SetRef("Quick Create Issue");
    ctx->ItemClick("##composer_template");
    ctx->Yield(2);
    ctx->KeyChars(filter);
    ctx->Yield(2);
    ctx->KeyPress(ImGuiKey_Enter);
    ctx->Yield(3);
}

void RegisterTemplatePicker(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_TemplateReplacesThenAppends");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "");

        // Empty box: the template fills it.
        PickTemplate(ctx, "Beta");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "BETA BODY");
        IM_CHECK_NO_RET(g_ui.quickCreateDescUserEdited); // the context prefill must not overwrite it

        // Still the unedited template: the next one replaces it.
        PickTemplate(ctx, "Alpha");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "ALPHA BODY");

        // Typed text: the next template goes after it, one blank line apart. A mention in a template goes in as a name.
        g_ui.cfg.DescriptionTemplates[1].Text = "BETA [@Bob](mention:acc-bob)";
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->KeyChars(" typed");
        ctx->Yield(2);
        PickTemplate(ctx, "Beta");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "ALPHA BODY typed\n\nBETA @Bob");

        CloseQuickCreate(ctx);
    };
}

std::string SummaryText() {
    return g_ui.quickCreateSummaryBuf.empty() ? std::string() : std::string(g_ui.quickCreateSummaryBuf.data());
}

std::string KeptQuickCreate(const char* surface) {
    smatchet::drafts::DraftEntry kept;
    return smatchet::drafts::Get(surface, "popup", kept) ? kept.Text : std::string();
}

// What draft.save keeps.
void SaveDraftAsACommand() {
    smatchet::drafts::Put("quickcreate.summary", "popup", "From a command");
    smatchet::drafts::Put("quickcreate.description", "popup", "Its text");
    smatchet::drafts::Put("quickcreate.saved_by_command", "popup", "1");
}

void RegisterCommandDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_CommandDraftShowsInTheOpenWindow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        SaveDraftAsACommand();
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "From a command");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "Its text");

        // An edit keeps the note: most of the text is still not the user's.
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyPress(ImGuiKey_End);
        ctx->KeyChars("!");
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.summary").c_str(), "From a command!");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.saved_by_command").c_str(), "1");

        // The warning wraps inside the window and Clear starts a line of its own below it. (After the plain "restored"
        // line, Clear follows on the same line.) With the second warning too, Clear moves down.
        const ImRect oneWarning = ctx->ItemInfo("Clear").RectFull;
        IM_CHECK_EQ_NO_RET(oneWarning.Min.x, ctx->ItemInfo("##quickcreate_desc").RectFull.Min.x);
        smatchet::drafts::Put("quickcreate.maybe_created", "popup", "1");
        ctx->Yield(2);
        IM_CHECK_GT_NO_RET(ctx->ItemInfo("Clear").RectFull.Min.y, oneWarning.Min.y);

        // Clear drops the draft and the note, so what is typed next is the user's own.
        ctx->ItemClick("Clear");
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.summary").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.description").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.saved_by_command").c_str(), "");
        CloseQuickCreate(ctx);
    };

    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_CommandDraftShowsAfterFieldsEmptiedByHand");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyChars("x");
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Backspace);
        ctx->Yield(3);
        IM_CHECK_NO_RET(g_ui.quickCreateDescUserEdited);
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.description").c_str(), "");
        SaveDraftAsACommand();
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "From a command");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "Its text");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.saved_by_command").c_str(), "1");

        // Emptied by hand again, this time a restored draft.
        ctx->ItemInputValue("##quickcreate_summary", "");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiKey_Backspace);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.saved_by_command").c_str(), "");
        SaveDraftAsACommand();
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "From a command");
        CloseQuickCreate(ctx);
    };

    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_ShowsTheDraftOfAWindowThatHasEnded");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // The store works on its own thread, in real time: the engine's sleep only advances the test's clock.
        const auto waitReally = [ctx](std::chrono::milliseconds time) {
            const auto deadline = std::chrono::steady_clock::now() + time;
            while (std::chrono::steady_clock::now() < deadline) {
                ctx->Yield();
            }
        };
        // What a second window kept, which no longer runs.
        const auto leaveBehind = [&waitReally] {
            smatchet::drafts::Put("quickcreate.summary", "popup.2", "Left behind");
            smatchet::drafts::Put("quickcreate.maybe_created", "popup.2", "1"); // it ended during a create
            // Until the store has written it: another window's is read from the file.
            waitReally(std::chrono::milliseconds(2500));
        };
        const auto comesUp = [ctx] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (SummaryText().empty() && std::chrono::steady_clock::now() < deadline) {
                ctx->Yield();
            }
            return SummaryText() == "Left behind";
        };
        const auto stillThere = [] {
            smatchet::drafts::DraftEntry entry;
            return smatchet::drafts::Get("quickcreate.summary", "popup.2", entry);
        };

        // An open that passes its own text neither shows it nor costs it, also once that text was edited.
        leaveBehind();
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        g_ui.quickCreateArgSummary = "From the caller";
        ctx->Yield(5);
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyPress(ImGuiKey_End);
        ctx->KeyChars("!");
        waitReally(std::chrono::milliseconds(1500));
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "From the caller!");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiKey_Backspace);
        waitReally(std::chrono::milliseconds(1500));
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), ""); // nor after the user emptied the field
        IM_CHECK_NO_RET(stillThere());
        CloseQuickCreate(ctx);

        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        IM_CHECK_NO_RET(comesUp());
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.summary").c_str(), "Left behind");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.maybe_created").c_str(), "1"); // so the window warns
        IM_CHECK_NO_RET(!stillThere());
        CloseQuickCreate(ctx);
        smatchet::drafts::Erase("quickcreate.summary", "popup.2");
        smatchet::drafts::Erase("quickcreate.maybe_created", "popup.2");
    };

    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_LateDraftShowsInTheOpenWindow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // The drafts file could be read only after the window was open: yesterday's draft turns up under it.
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        smatchet::drafts::Put("quickcreate.summary", "popup", "Yesterday");
        smatchet::drafts::Put("quickcreate.description", "popup", "Its text");
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "Yesterday");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "Its text");
        CloseQuickCreate(ctx);

        // It turns up under typed text, and that text is then removed: only what the window showed may go.
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("x");
        ctx->Yield(3);
        smatchet::drafts::Put("quickcreate.description", "popup", "Never shown");
        smatchet::drafts::Put("quickcreate.maybe_created", "popup", "1");
        ctx->KeyPress(ImGuiKey_Backspace);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.description").c_str(), "Never shown");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.maybe_created").c_str(), "1");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "Never shown");
        CloseQuickCreate(ctx);

        // The same with a draft a command saved.
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("x");
        ctx->Yield(3);
        smatchet::drafts::Put("quickcreate.description", "popup", "From a command");
        smatchet::drafts::Put("quickcreate.saved_by_command", "popup", "1");
        ctx->KeyPress(ImGuiKey_Backspace);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.description").c_str(), "From a command");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "From a command");
        CloseQuickCreate(ctx);
    };

    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_CommandDraftIsNotSentUnseen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // The key goes down in the frame the draft comes up, first in an open window, then as the window opens.
        for (const bool opening : {false, true}) {
            IM_CHECK_NO_RET(OpenQuickCreate(ctx));
            if (opening) {
                ImGui::ClearActiveID();
                g_ui.showQuickCreateIssue = false;
                ctx->Yield(2);
                g_ui.showQuickCreateIssue = true;
                g_ui.quickCreateOpenLatch = true;
            }
            g_ui.quickCreateDraft.ProjectKey = "PROJ";
            SaveDraftAsACommand();
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
            IM_CHECK_NO_RET(!g_ui.quickCreateInFlight);
            IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "");
            IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "From a command");
            IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.summary").c_str(), "From a command");
            CloseQuickCreate(ctx);
        }

        // A note without a text (a full store drops the oldest entries) leaves the caret where it is.
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        smatchet::drafts::Put("quickcreate.saved_by_command", "popup", "1");
        ctx->Yield(3);
        IM_CHECK_NO_RET(GImGui->ActiveId != 0);
        CloseQuickCreate(ctx);
    };

    // The shortcut brings an open Quick Create window to the front, but not over a dialog: that would close the dialog.
    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_OpenedAgainLeavesADialogOpen");
    static bool s_openDialog = false;
    static bool s_dialogShown = false;
    t->GuiFunc = [](ImGuiTestContext*) {
        if (s_openDialog) {
            s_openDialog = false;
            ImGui::OpenPopup("Dialog over Quick Create");
        }
        s_dialogShown = ImGui::BeginPopupModal("Dialog over Quick Create");
        if (s_dialogShown) {
            ImGui::TextUnformatted("A dialog");
            ImGui::EndPopup();
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        s_openDialog = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return s_dialogShown; }, 30));
        g_ui.quickCreateOpenLatch = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch; }, 30));
        ctx->Yield(3);
        IM_CHECK_NO_RET(s_dialogShown);
        ImGui::ClosePopupToLevel(0, true); // also after a failed check, unlike PopupCloseAll
        ctx->Yield(2);
        CloseQuickCreate(ctx);
    };

    // #3555: hiding the bottom panel hides the window, and does not close it.
    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_HiddenWithItsPanelKeepsTheIssue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const auto openAgain = [ctx] {
            g_ui.showQuickCreateIssue = true;
            g_ui.quickCreateOpenLatch = true;
            return YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch; }, 30);
        };
        using SmatchetDockNodeIds::kBottomPanel;
        // The panel and the reset below move other windows: later cases find the layout as it was.
        struct LayoutRestore {
            explicit LayoutRestore(ImGuiTestContext* c) : Ctx(c), Ini(ImGui::SaveIniSettingsToMemory()) {}
            ~LayoutRestore() {
                ImGui::LoadIniSettingsFromMemory(Ini.c_str(), Ini.size());
                Ctx->Yield(8);
            }
            LayoutRestore(const LayoutRestore&) = delete;
            LayoutRestore& operator=(const LayoutRestore&) = delete;
            ImGuiTestContext* Ctx;
            std::string Ini;
        } const layout(ctx);
        const bool panelBefore = SmatchetBottomPanelDrag::IsPanelVisible();
        if (ImGui::DockBuilderGetNode(kBottomPanel) == nullptr) {
            SmatchetUI_ResetLayoutToDefault(g_ui); // an earlier case can leave a layout without the panel
            IM_CHECK(YieldUntil(ctx, [] { return ImGui::DockBuilderGetNode(kBottomPanel) != nullptr; }, 120));
        }
        SmatchetBottomPanelDrag::Expand(g_ui, 0.0f);
        IM_CHECK(YieldUntil(ctx, [] { return SmatchetBottomPanelDrag::IsPanelVisible(); }, 120));
        ctx->Yield(4); // the panel's own tab takes the focus first
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        ImGuiWindow* const window = ImGui::FindWindowByName("Quick Create Issue");
        IM_CHECK(window != nullptr);
        const ImVec2 oldPos = window->Pos;
        const ImVec2 oldSize = window->SizeFull;
        ImGui::SetWindowDock(window, kBottomPanel, ImGuiCond_Always);
        IM_CHECK_NO_RET(YieldUntil(
            ctx, [window] { return window->DockNode != nullptr && window->DockNode->ID == kBottomPanel; }, 30));

        const auto pick = [ctx] {
            g_ui.quickCreateDraft.ProjectKey = "PICKED";
            g_ui.quickCreateDraft.IssueTypeName = "Picked type";
            g_ui.quickCreateError = "Why it failed";
            ctx->Yield(2);
        };
        const auto hide = [ctx] {
            SmatchetBottomPanelDrag::Collapse(g_ui);
            ctx->Yield(3);
            IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        };
        // The shortcut shows the hidden window as it was.
        pick();
        hide();
        IM_CHECK_NO_RET(openAgain());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "PICKED");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), "Picked type");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "Why it failed");

        // "Create another": the create ends while the window is hidden. The next issue goes on, with what was chosen.
        ctx->Yield(2);
        pick();
        g_ui.quickCreateError.clear();
        const bool createAnotherBefore = g_ui.cfg.CreateAnotherIssue;
        g_ui.cfg.CreateAnotherIssue = true;
        const std::string next = "typed for the next issue";
        IM_CHECK(g_ui.quickCreateSummaryBuf.size() > next.size());
        std::copy(next.c_str(), next.c_str() + next.size() + 1, g_ui.quickCreateSummaryBuf.begin());
        std::promise<IssueCreateResult> running;
        g_ui.quickCreateFuture = running.get_future();
        g_ui.quickCreateInFlight = true;
        hide();
        IssueCreateResult created;
        created.Ok = true;
        created.IssueKey = "OFF-78";
        running.set_value(created);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 30));
        g_ui.cfg.CreateAnotherIssue = createAnotherBefore;
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        IM_CHECK_NO_RET(openAgain());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "PICKED");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), "Picked type");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateSummaryBuf.data(), next.c_str());

        // Shown with its panel and then closed: the next open starts over.
        ctx->Yield(2);
        pick();
        hide();
        SmatchetBottomPanelDrag::Expand(g_ui, 0.0f);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.showQuickCreateIssue; }, 30));
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "PICKED");
        g_ui.showQuickCreateIssue = false; // what its close button does
        ctx->Yield(2);
        IM_CHECK_NO_RET(openAgain());
        IM_CHECK_STR_NE_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "PICKED");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "");

        ctx->Yield(2);
        ImGui::DockContextQueueUndockWindow(GImGui, window);
        ctx->Yield(3);
        ImGui::SetWindowPos("Quick Create Issue", oldPos);
        ImGui::SetWindowSize("Quick Create Issue", oldSize);
        CloseQuickCreate(ctx);
        if (!panelBefore) {
            SmatchetBottomPanelDrag::Collapse(g_ui);
        }
        ctx->Yield(2);
    };

    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_OpenedAgainKeepsTheChosenProject");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const auto openAgain = [ctx] {
            g_ui.showQuickCreateIssue = true;
            g_ui.quickCreateOpenLatch = true;
            return YieldUntil(ctx, [] { return !g_ui.quickCreateOpenLatch; }, 30);
        };
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));

        // Chosen before anything is typed: kept as well (#3097).
        g_ui.quickCreateDraft.ProjectKey = "PICKED";
        g_ui.quickCreateDraft.IssueTypeName = "Picked type";
        IM_CHECK_NO_RET(openAgain());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "PICKED");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), "Picked type");

        // A window without a project takes the one an open would start with (none in a run without tickets). A type
        // picked first keeps its name, and its id only while there is no project that could have another one.
        const AppController* const app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        const std::string seededProject = app->BuildDraftFromLastTicket(g_ui.cfg).ProjectKey;
        std::string typeName = "Picked type";
        const auto catalog = app->GetAvailableFields();
        for (const TrackerField& field : *catalog) {
            if (field.Id == "issuetype" && !field.AllowedValueOptions.empty()) {
                typeName = field.AllowedValueOptions.back().Value;
            }
        }
        g_ui.quickCreateDraft = IssueDraft();
        g_ui.quickCreateDraft.IssueTypeId = "id-elsewhere";
        g_ui.quickCreateDraft.IssueTypeName = typeName;
        g_ui.quickCreateLastFetchedProjectKey = "EARLIER";
        IM_CHECK_NO_RET(openAgain());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), seededProject.c_str());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), typeName.c_str());
        IM_CHECK_NO_RET((g_ui.quickCreateDraft.IssueTypeId == "id-elsewhere") == seededProject.empty());
        // The project filled in has its catalog fetched, for its types and required fields.
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateLastFetchedProjectKey.c_str(),
                               seededProject.empty() ? "EARLIER" : seededProject.c_str());

        g_ui.quickCreateDraft.ProjectKey = "PICKED";
        g_ui.quickCreateDraft.IssueTypeName = "Picked type";
        g_ui.quickCreateError = "Why it failed";
        ctx->Yield(2); // the caret asked for lands
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("Typed");
        ctx->Yield(2);
        // Hidden behind another tab: it comes to the front again.
        ImGuiWindow* const window = ImGui::FindWindowByName("Quick Create Issue");
        const ImGuiWindow* const grid = ImGui::FindWindowByName("Smatchet - Active Project");
        IM_CHECK(window != nullptr && grid != nullptr);
        const ImVec2 oldPos = window->Pos;
        const ImVec2 oldSize = window->SizeFull;
        const ImGuiID gridDockId = grid->DockId;
        const ImGuiDockNode* const oldNode = ImGui::DockBuilderGetNode(gridDockId);
        const ImGuiDockNodeFlags oldNodeFlags = oldNode != nullptr ? oldNode->LocalFlags : 0;
        ctx->DockInto("//Quick Create Issue", "//Smatchet - Active Project");
        ctx->WindowFocus("//Smatchet - Active Project");
        ctx->Yield(2);
        IM_CHECK_NO_RET(window->Hidden || window->SkipItems);

        // The shortcut in an open window: the caret goes to the summary, and nothing that was chosen changes.
        IM_CHECK_NO_RET(openAgain());
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "PICKED");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), "Picked type");
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "Why it failed");
        IM_CHECK_STR_EQ_NO_RET(SummaryText().c_str(), "Typed");
        IM_CHECK_NO_RET(GImGui->ActiveId != 0 &&
                        GImGui->ActiveId == ctx->ItemInfo("##quickcreate_summary", ImGuiTestOpFlags_NoError).ID);
        IM_CHECK_NO_RET(!window->Hidden && !window->SkipItems);
        // The layout as it was, for the tests after this one. Without the mouse: a banner can cover the tab.
        ImGui::DockContextQueueUndockWindow(GImGui, window);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!window->DockIsActive);
        ImGui::SetWindowPos("Quick Create Issue", oldPos);
        ImGui::SetWindowSize("Quick Create Issue", oldSize);
        if (ImGuiDockNode* const node = ImGui::DockBuilderGetNode(gridDockId)) {
            node->SetLocalFlags(oldNodeFlags);
        }
        ctx->Yield(2);

        // Opened for a project: that one is taken.
        g_ui.quickCreateArgProject = "ASKED";
        IM_CHECK_NO_RET(openAgain());
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "ASKED");

        // Closed and opened: a new issue, which starts from the last one's project again.
        g_ui.quickCreateDraft.ProjectKey = "PICKED";
        CloseQuickCreate(ctx);
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        IM_CHECK_NO_RET(g_ui.quickCreateDraft.ProjectKey != "PICKED");
        CloseQuickCreate(ctx);
    };

    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_CommandDraftNeverMixesWithTypedText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        // Both in one frame: the user's first text, and the command's draft. (With the caret in the field, ImGui would
        // write its own copy over text put in from outside.)
        ImGui::ClearActiveID();
        std::strncpy(g_ui.quickCreateSummaryBuf.data(), "Typed", g_ui.quickCreateSummaryBuf.size() - 1);
        SaveDraftAsACommand();
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.summary").c_str(), "Typed");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.description").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(KeptQuickCreate("quickcreate.saved_by_command").c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "");
        CloseQuickCreate(ctx);
    };
}

void RegisterPreviewToggle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_CtrlPPreviewAndBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyChars("# Title");
        ctx->Yield(2);
        const ImGuiID descId = GImGui->ActiveId;
        IM_CHECK_NO_RET(descId != 0);

        // Ctrl+P in the box: the box gives way to the rendered preview.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!ctx->ItemExists("##quickcreate_desc"));
        IM_CHECK_NO_RET(GImGui->ActiveId != descId);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "# Title");

        // Ctrl+P in the preview: the box is back with the caret in it and the text intact.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P);
        ctx->Yield(3);
        IM_CHECK_NO_RET(ctx->ItemExists("##quickcreate_desc"));
        IM_CHECK_NO_RET(YieldUntil(ctx, [descId] { return GImGui->ActiveId == descId; }, 10));
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "# Title");

        // Preview on again, then Ctrl+P typed in Summary: the key belongs to the box or the preview only, so the
        // preview stays.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!ctx->ItemExists("##quickcreate_desc"));
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!ctx->ItemExists("##quickcreate_desc"));

        CloseQuickCreate(ctx);
    };
}

// The people popup's key rules stand on these facts about the vendored ImGui (plan § Open questions Q5), so an ImGui
// upgrade that changes one fails here. A claim is SetKeyOwner(key, id, LockThisFrame), made every frame before the
// multiline field draws.
struct KeyClaimProbe {
    char buf[256];
    bool claim;
    bool pinCaret; ///< the callback puts the caret back where it was before the field's own Up / Down
    int caret;
    int pinTo;
    int foreignReads; ///< owner-less IsKeyPressed reads that saw a claimed key after the claim
    ImGuiID inputId;
};
KeyClaimProbe s_probe;

int KeyClaimProbeCallback(ImGuiInputTextCallbackData* data) {
    if (s_probe.pinCaret && s_probe.pinTo >= 0) {
        data->CursorPos = data->SelectionStart = data->SelectionEnd = s_probe.pinTo;
    }
    s_probe.caret = data->CursorPos;
    return 0;
}

void RegisterKeyClaimProbe(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "KeyClaim_HoldsOnMultilineField");
    t->GuiFunc = [](ImGuiTestContext*) {
        const ImGuiKey keys[] = {ImGuiKey_Enter, ImGuiKey_Tab, ImGuiKey_Escape, ImGuiKey_UpArrow, ImGuiKey_DownArrow};
        ImGui::SetNextWindowSize(ImVec2(400, 300));
        ImGui::Begin("Key Claim Probe", nullptr, ImGuiWindowFlags_NoSavedSettings);
        s_probe.pinTo = -1;
        if (s_probe.claim) {
            const ImGuiID owner = ImGui::GetID("##claim");
            for (ImGuiKey key : keys) {
                ImGui::SetKeyOwner(key, owner, ImGuiInputFlags_LockThisFrame);
                if (ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat, owner) &&
                    (key == ImGuiKey_UpArrow || key == ImGuiKey_DownArrow)) {
                    s_probe.pinTo = s_probe.caret;
                }
                s_probe.foreignReads += ImGui::IsKeyPressed(key, false) ? 1 : 0;
            }
        }
        ImGui::InputTextMultiline("##probe", s_probe.buf, sizeof(s_probe.buf), ImVec2(300, 120),
                                  ImGuiInputTextFlags_CallbackAlways, KeyClaimProbeCallback);
        s_probe.inputId = ImGui::GetItemID();
        static char s_next[16] = "";
        ImGui::InputText("##next", s_next, sizeof(s_next));
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        s_probe = KeyClaimProbe();
        ctx->SetRef("Key Claim Probe");
        ctx->ItemClick("##probe");
        ctx->KeyChars("ab");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->KeyChars("cd");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(s_probe.buf, "ab\ncd"); // unclaimed: Enter is the field's
        IM_CHECK_EQ_NO_RET(s_probe.caret, 5);

        s_probe.claim = true;
        ctx->Yield(2);
        const ImGuiKey taken[] = {ImGuiKey_Enter, ImGuiKey_Tab, ImGuiKey_Escape};
        for (ImGuiKey key : taken) {
            ctx->KeyPress(key);
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(s_probe.buf, "ab\ncd");
            IM_CHECK_EQ_NO_RET(s_probe.caret, 5);
            IM_CHECK_NO_RET(GImGui->ActiveId == s_probe.inputId);
        }
        IM_CHECK_EQ_NO_RET(s_probe.foreignReads, 0);

        // The field takes Up and Down back while it is active, whatever was claimed before it: the caret moves.
        ctx->KeyPress(ImGuiKey_UpArrow);
        ctx->Yield(2);
        IM_CHECK_LE_NO_RET(s_probe.caret, 2); // somewhere on the first line
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(s_probe.caret, 5);

        // So the input callback holds the caret in place on those frames.
        s_probe.pinCaret = true;
        ctx->KeyPress(ImGuiKey_UpArrow);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(s_probe.caret, 5);
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(s_probe.caret, 5);
        ctx->KeyChars("e");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(s_probe.buf, "ab\ncde");
        IM_CHECK_EQ_NO_RET(s_probe.foreignReads, 0);
        ImGui::ClearActiveID();
    };
}

const char* const kPeopleWindow = "##composer_people";

bool PeopleOpen() {
    const ImGuiWindow* w = ImGui::FindWindowByName(kPeopleWindow);
    return w != nullptr && w->Active;
}

TrackerUser Person(const char* id, const char* name) {
    TrackerUser u;
    u.AccountId = id;
    u.DisplayName = name;
    u.AccountType = "atlassian";
    return u;
}

// The fixture's fake tracker with mentions on and a known saved people list, restored on the way out. `Ready()` is
// false when the app was not booted with the fixture.
class PeopleFixture {
  public:
    explicit PeopleFixture(ImGuiTestContext* ctx) : app_(SmatchetActiveUiTestAppController()) {
        if (app_ != nullptr) {
            backend_ = app_->BackendShared();
            fake_ = dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend_.get());
        }
        if (fake_ == nullptr) {
            // Asked for and not there is a failure: a skip counts as a pass.
            IM_CHECK_NO_RET(std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE") == nullptr);
            ctx->LogInfo("SKIP: fixture backend absent (SMATCHET_TEST_JIRA_BACKEND_FIXTURE)");
            return;
        }
        fake_->EnableCollaboration(true);
        fake_->SetSupportsMentions(true);
        savedUsers_ = app_->GetAvailableUsers();
        app_->SetAvailableUsers({Person("acc-ana", "Ana Offline"), Person("acc-bob", "Bob Offline")});
    }
    ~PeopleFixture() {
        if (fake_ != nullptr) {
            fake_->SetSupportsMentions(false);
            app_->SetAvailableUsers(savedUsers_);
        }
    }
    PeopleFixture(const PeopleFixture&) = delete;
    PeopleFixture& operator=(const PeopleFixture&) = delete;

    bool Ready() const { return fake_ != nullptr; }
    AppController& App() { return *app_; }
    smatchet_tests::FakeTrackerClient& Fake() { return *fake_; }

    bool WaitForConnectivity(ImGuiTestContext* ctx, TrackerConnectivityState want) {
        return YieldUntil(
            ctx,
            [this, want] {
                if (app_->GetLastTrackerConnectivityState() == want) {
                    return true;
                }
                app_->RequestTrackerProbeNow();
                return false;
            },
            600);
    }

  private:
    AppController* app_;
    std::shared_ptr<ITrackerBackend> backend_;
    smatchet_tests::FakeTrackerClient* fake_ = nullptr;
    std::vector<TrackerUser> savedUsers_;
};

// Quick Create with the caret in the description and `text` typed into it.
void TypeInQuickCreateDescription(ImGuiTestContext* ctx, const char* text) {
    IM_CHECK_NO_RET(OpenQuickCreate(ctx));
    ctx->SetRef("Quick Create Issue");
    ctx->ItemClick("##quickcreate_desc");
    ctx->KeyChars(text);
    ctx->Yield(2);
}

// INPUT_UX_AUDIT #52, "Create another": the popup after its issue was sent. All checks are _NO_RET, so the tick, the
// kept drafts and the network come back whatever failed.
std::string QuickCreateSummary() {
    return g_ui.quickCreateSummaryBuf.empty() ? std::string() : std::string(g_ui.quickCreateSummaryBuf.data());
}

class CreateAnotherTick {
  public:
    explicit CreateAnotherTick(bool on) : saved_(g_ui.cfg.CreateAnotherIssue) { g_ui.cfg.CreateAnotherIssue = on; }
    ~CreateAnotherTick() { g_ui.cfg.CreateAnotherIssue = saved_; }
    CreateAnotherTick(const CreateAnotherTick&) = delete;
    CreateAnotherTick& operator=(const CreateAnotherTick&) = delete;

  private:
    bool saved_;
};

// Types a summary into the focused box, picks the project and presses Ctrl+Enter; returns once the create is settled.
void SendQuickCreate(ImGuiTestContext* ctx, const char* summary) {
    ctx->KeyChars(summary);
    g_ui.quickCreateDraft.ProjectKey = "OFF";
    g_ui.quickCreateDraft.IssueTypeId = "77";
    g_ui.quickCreateDraft.IssueTypeName = "Kept type";
    ctx->Yield(2);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
    ctx->Yield(3);
}

void CheckReadyForTheNextIssue(ImGuiTestContext* ctx) {
    IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
    IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateError.c_str(), "");
    IM_CHECK_STR_EQ_NO_RET(QuickCreateSummary().c_str(), "");
    IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "OFF");
    IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeId.c_str(), "77");
    IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.IssueTypeName.c_str(), "Kept type");
    ctx->KeyChars("Second"); // no click needed
    ctx->Yield(2);
    IM_CHECK_STR_EQ_NO_RET(QuickCreateSummary().c_str(), "Second");
}

void RegisterCreateAnother(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "CreateAnother_StaysOpenForTheNextIssue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // a fresh profile is read-only
        {
            const CreateAnotherTick on(true);
            const std::size_t before = people.Fake().CreateIssueCalls().size();
            IM_CHECK_NO_RET(OpenQuickCreate(ctx));
            SendQuickCreate(ctx, "First");
            IM_CHECK_EQ_NO_RET(people.Fake().CreateIssueCalls().size(), before + 1);
            CheckReadyForTheNextIssue(ctx);
            CloseQuickCreate(ctx);
            ctx->Yield(3);
        }
        const CreateAnotherTick off(false);
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        SendQuickCreate(ctx, "Third");
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        CloseQuickCreate(ctx);
    };
}

// Offline the issue goes to the queue, and the popup is ready for the next one just the same (Quality Pillar 6).
void RegisterCreateAnotherOffline(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "CreateAnother_StaysOpenWhenQueuedOffline");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // a fresh profile is read-only
        const CreateAnotherTick on(true);
        std::vector<std::int64_t> earlier;
        for (const PendingCreate& row : people.App().GetPendingCreates()) {
            earlier.push_back(row.Id);
        }
        {
            smatchet_tests::ScopedFakeNetworkReset reset;
            smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
            IM_CHECK_NO_RET(people.WaitForConnectivity(ctx, TrackerConnectivityState::TransportDown));
            IM_CHECK_NO_RET(OpenQuickCreate(ctx));
            SendQuickCreate(ctx, "Queued first");
            CheckReadyForTheNextIssue(ctx);
            // Dropped again while still offline, so the queue does not send it into the shared fixture.
            std::vector<std::int64_t> added;
            for (const PendingCreate& row : people.App().GetPendingCreates()) {
                if (std::find(earlier.begin(), earlier.end(), row.Id) == earlier.end()) {
                    added.push_back(row.Id);
                }
            }
            IM_CHECK_EQ_NO_RET(added.size(), static_cast<std::size_t>(1));
            people.App().DeletePendingCreates(added);
            CloseQuickCreate(ctx);
        }
        IM_CHECK_NO_RET(people.WaitForConnectivity(ctx, TrackerConnectivityState::AuthenticatedReachable));
    };
}

char s_elsewhere[64] = "";

void DrawElsewhere(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(260.0f, 80.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("Create another elsewhere", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::InputText("##elsewhere", s_elsewhere, sizeof(s_elsewhere));
    }
    ImGui::End();
}

// A create lands while the user types in another window, or after the popup was closed: neither takes the keyboard.
// A draft kept from before an open that passed its own text is not put into the next issue.
void RegisterCreateAnotherLeavesTheRestAlone(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "CreateAnother_LeavesOtherFieldsAndDraftsAlone");
    t->GuiFunc = DrawElsewhere;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // a fresh profile is read-only
        const CreateAnotherTick on(true);
        s_elsewhere[0] = '\0';
        // A finishing create empties only the text it sent: send it once for real, then again as a create that waits.
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        SendQuickCreate(ctx, "First");
        CloseQuickCreate(ctx);
        ctx->Yield(3);
        const auto send = [](std::promise<IssueCreateResult>& sent) {
            g_ui.quickCreateFuture = sent.get_future();
            g_ui.quickCreateInFlight = true; // what Submit does
        };
        IssueCreateResult landed;
        landed.Ok = true;
        landed.IssueKey = "TEST-3";

        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        ctx->KeyChars("First");
        {
            std::promise<IssueCreateResult> sent;
            send(sent);
            ctx->ItemClick("//Create another elsewhere/##elsewhere");
            ctx->KeyChars("typed ");
            sent.set_value(landed);
            ctx->Yield(4);
            ctx->KeyChars("on");
            ctx->Yield(2);
        }
        IM_CHECK_STR_EQ_NO_RET(s_elsewhere, "typed on");
        IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummary().c_str(), "");
        CloseQuickCreate(ctx);
        ctx->Yield(3);

        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        {
            std::promise<IssueCreateResult> sent;
            send(sent);
            ImGui::ClearActiveID();
            g_ui.showQuickCreateIssue = false;
            ctx->Yield(2);
            sent.set_value(landed);
            ctx->Yield(4);
        }
        IM_CHECK_NO_RET(!g_ui.showQuickCreateIssue);
        CloseQuickCreate(ctx);
        ctx->Yield(3);

        smatchet::drafts::Put("quickcreate.summary", "popup", "Mine");
        smatchet::drafts::Put("quickcreate.description", "popup", "My text");
        g_ui.quickCreateArgSummary = "First";
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        ctx->Yield(4);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummary().c_str(), "First");
        {
            std::promise<IssueCreateResult> sent;
            send(sent);
            sent.set_value(landed);
            ctx->Yield(4);
        }
        IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
        IM_CHECK_STR_EQ_NO_RET(QuickCreateSummary().c_str(), "");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "");
        smatchet::drafts::DraftEntry kept;
        IM_CHECK_NO_RET(smatchet::drafts::Get("quickcreate.summary", "popup", kept) && kept.Text == "Mine");
        CloseQuickCreate(ctx);
        ctx->Yield(3);
    };
}

void RegisterPeopleKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_KeysInsertAndDismiss");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        // Down moves the highlight, not the caret; Enter inserts the person and no new line.
        TypeInQuickCreateDescription(ctx, "hi @o");
        const ImGuiID descId = GImGui->ActiveId;
        IM_CHECK_NO_RET(PeopleOpen());
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "hi [@Bob Offline](mention:acc-bob) ");
        IM_CHECK_NO_RET(!PeopleOpen());
        // The caret stays in the box, after the person; Tab accepts too.
        IM_CHECK_NO_RET(GImGui->ActiveId == descId);
        ctx->KeyChars("@ana");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(),
                               "hi [@Bob Offline](mention:acc-bob) [@Ana Offline](mention:acc-ana) ");
        IM_CHECK_NO_RET(GImGui->ActiveId == descId);

        // Esc closes the popup only: Quick Create, the text and the caret stay, and it stays closed for this name.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->KeyChars("@an");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen());
        const int popups = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!PeopleOpen());
        IM_CHECK_NO_RET(g_ui.showQuickCreateIssue);
        IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, popups);
        IM_CHECK_NO_RET(GImGui->ActiveId == descId);
        ctx->KeyChars("a");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!PeopleOpen());
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "@ana\n");

        // Nobody to pick: Enter types a new line.
        ctx->KeyChars("@zzz");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen());
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "@ana\n@zzz\n");
        IM_CHECK_NO_RET(!PeopleOpen());

        // Ctrl+Enter with the popup open still submits: with no Summary, Quick Create says what is missing.
        ctx->KeyChars("@an");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen());
        g_ui.quickCreateError.clear();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.quickCreateError.empty());
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "@ana\n@zzz\n@an");

        CloseQuickCreate(ctx);
    };
}

void RegisterPeopleLiveSearch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_LiveSearchAndClick");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        IM_CHECK_NO_RET(people.WaitForConnectivity(ctx, TrackerConnectivityState::AuthenticatedReachable));
        people.Fake().SetUserSearchResult("zoe", {Person("acc-zoe", "Zoe Live")});
        const std::size_t before = people.Fake().UserSearchCallCount();

        TypeInQuickCreateDescription(ctx, "@zoe");
        const ImGuiID descId = GImGui->ActiveId;
        const std::string row = std::string("//") + kPeopleWindow + "/$$0/##person";
        IM_CHECK_NO_RET(YieldUntil(ctx, [ctx, &row] { return ctx->ItemExists(row.c_str()); }, 600));
        IM_CHECK_EQ_NO_RET(people.Fake().UserSearchCallCount(), before + 1); // one search for the settled name

        // A click accepts, and the caret goes back to the box.
        ctx->ItemClick(row.c_str());
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return DescText() == "[@Zoe Live](mention:acc-zoe) "; }, 30));
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "[@Zoe Live](mention:acc-zoe) ");
        IM_CHECK_NO_RET(YieldUntil(ctx, [descId] { return GImGui->ActiveId == descId; }, 10));
        ctx->KeyChars("x");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "[@Zoe Live](mention:acc-zoe) x");
        CloseQuickCreate(ctx);
    };
}

void RegisterPeopleOffline(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_OfflineListsSavedPeople");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        smatchet_tests::ScopedFakeNetworkReset reset;
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(people.WaitForConnectivity(ctx, TrackerConnectivityState::TransportDown));
        const std::size_t before = people.Fake().UserSearchCallCount();

        TypeInQuickCreateDescription(ctx, "@ana");
        // Past the search's wait for a pause in typing.
        const double until = ImGui::GetTime() + 0.5;
        YieldUntil(ctx, [until] { return ImGui::GetTime() > until; }, 600);
        IM_CHECK_NO_RET(PeopleOpen());
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "[@Ana Offline](mention:acc-ana) ");
        IM_CHECK_EQ_NO_RET(people.Fake().UserSearchCallCount(), before);
        CloseQuickCreate(ctx);
    };
}

void RegisterPeopleOffWithoutMentions(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_NoPopupWithoutMentionSupport");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        people.Fake().SetSupportsMentions(false);
        TypeInQuickCreateDescription(ctx, "@ana");
        IM_CHECK_NO_RET(!PeopleOpen());
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "@ana\n");
        CloseQuickCreate(ctx);
    };
}

void RegisterPeopleSend(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_CreateSendsToken");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // a fresh profile is read-only
        const std::size_t before = people.Fake().CreateIssueCalls().size();
        TypeInQuickCreateDescription(ctx, "@bob");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("Ask Bob");
        g_ui.quickCreateDraft.ProjectKey = "OFF";
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        IM_CHECK_EQ_NO_RET(people.Fake().CreateIssueCalls().size(), before + 1);
        if (people.Fake().CreateIssueCalls().size() > before) {
            const auto& sent = people.Fake().LastCreateFieldValues();
            const auto it = sent.find("description");
            IM_CHECK_STR_EQ_NO_RET(it == sent.end() ? "(none)" : it->second.c_str(),
                                   "[@Bob Offline](mention:acc-bob) ");
        } else {
            ctx->LogError("not sent: %s", g_ui.quickCreateError.c_str());
        }
        CloseQuickCreate(ctx);
    };
}

// Quick Create closes on success, so its toast is the only place that says the status was refused (#2939).
void RegisterRefusedStatusToast(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_ToastNamesRefusedStatus");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable; // a fresh profile is read-only
        SmatchetToastManager::Instance().DismissAllLive();
        TypeInQuickCreateDescription(ctx, "text");
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("With a status");
        g_ui.quickCreateDraft.ProjectKey = "OFF";
        g_ui.quickCreateDraft.FieldValues["status"] = "Done";
        people.Fake().ClearIssueReplies();
        people.Fake().EnqueueCreateIssueSuccess("OFF-77");
        people.Fake().EnqueueUpdateIssueFieldsError(TrackerErrorInvalidRequest("no such transition"));
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().HasLive(
            "Quick create", "Created OFF-77, but 1 field(s) not set: Status (Done): no such transition"));
        SmatchetToastManager::Instance().DismissAllLive();
        CloseQuickCreate(ctx);
    };
}

// The New Issue row in a table of its own. The test sets read-only while it runs, so the live grid does not draw the
// same row (one draft, one composer) a second time.
bool s_drawRowHost = false;
bool s_rowHostHasDescription = true;

void DrawRowHost(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (!s_drawRowHost || app == nullptr) {
        return;
    }
    std::vector<TicketGridColumn> cols(3);
    cols[0].ColumnKind = TicketGridColumn::Kind::Id;
    cols[0].FieldId = "id";
    cols[1].ColumnKind = TicketGridColumn::Kind::FieldValue;
    cols[1].FieldId = "summary";
    cols[2].ColumnKind = TicketGridColumn::Kind::FieldValue;
    cols[2].FieldId = "description";
    ImGui::SetNextWindowSize(ImVec2(900.0f, 400.0f), ImGuiCond_Appearing);
    if (ImGui::Begin("Composer row host", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        if (!s_rowHostHasDescription) {
            cols.pop_back();
        }
        static char s_filter[32] = ""; // stands in for the grid's filter box above the table
        ImGui::InputText("##row_host_filter", s_filter, sizeof(s_filter));
        if (ImGui::BeginTable("row_host", static_cast<int>(cols.size()), ImGuiTableFlags_Borders)) {
            RenderNewIssueDraftRow(*app, g_ui, cols, g_ui.cfg, nullptr);
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

std::string RowDescText() {
    const auto it = g_ui.newIssueDraftEditBufs.find("description");
    return it == g_ui.newIssueDraftEditBufs.end() || it->second.empty() ? std::string()
                                                                        : std::string(it->second.data());
}

void ClearRow(AppController& app) {
    g_ui.newIssueDraftActive = false;
    g_ui.newIssueDraft = IssueDraft{};
    g_ui.newIssueDraftEditBufs.clear();
    g_ui.newIssueMissingFieldIds.clear();
    g_ui.gridEditError.clear();
    ForgetNewIssueRowDraft();
    smatchet::drafts::Erase("newissue.row", NewIssueRowDraftScope(app));
    smatchet::drafts::Erase("newissue.row.maybe_created", NewIssueRowDraftScope(app));
}

void RegisterPeopleInNewIssueRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_NewIssueRow");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        ClearRow(people.App());
        const bool readOnlyBefore = g_ui.cfg.ReadOnlyMode;
        g_ui.cfg.ReadOnlyMode = true;
        s_drawRowHost = true;
        ctx->Yield(2);
        ctx->WindowFocus("//Composer row host");
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraftActive = true;
        g_ui.newIssueFocusSummaryPending = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60));
        ctx->KeyPress(ImGuiKey_Tab); // Summary -> Description
        ctx->KeyChars("@an");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen());

        // Esc closes the popup; the row does not ask about discarding.
        const int popups = GImGui->OpenPopupStack.Size;
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!PeopleOpen());
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);
        IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, popups);
        IM_CHECK_STR_EQ_NO_RET(RowDescText().c_str(), "@an");

        ctx->KeyChars(" x @bo");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen());
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(RowDescText().c_str(), "@an x [@Bob Offline](mention:acc-bob) ");

        ImGui::ClearActiveID();
        ClearRow(people.App());
        s_drawRowHost = false;
        g_ui.cfg.ReadOnlyMode = readOnlyBefore;
        ctx->Yield(2);
    };
}

bool DiscardConfirmOpen() {
    const ImGuiPopupData* top = GImGui->OpenPopupStack.Size > 0 ? &GImGui->OpenPopupStack.back() : nullptr;
    return top != nullptr && top->Window != nullptr && top->Window->ParentWindow != nullptr &&
           std::strcmp(top->Window->ParentWindow->Name, "Composer row host") == 0;
}

// Audit #55: Ctrl+B and Ctrl+I mark the selection in a description box. In the inline row, which is not a dialog, the
// app's own bindings on those chords must not run as well, and still run from any other field.
void RegisterFormatKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QuickCreate_CtrlBAndCtrlIMarkTheSelection");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyChars("one two");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_LeftArrow);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "one **two**");
        // The word stays selected: italic goes inside the bold, and each second press takes its marks off again.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_I);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "one ***two***");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_I);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "one two");
        // One undo step per press.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "one *two*");
        CloseQuickCreate(ctx);
    };

    t = IM_REGISTER_TEST(engine, "DescriptionComposer", "NewIssueRow_CtrlBIsTheBoxsAlone");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: the app did not boot");
            return;
        }
        ClearRow(*app);
        const bool readOnlyBefore = g_ui.cfg.ReadOnlyMode;
        const bool reachableBefore = g_ui.cfg.BackendHasBeenReachable;
        const std::vector<Keybinding> bindingsBefore = g_ui.cfg.Keybindings.Bindings;
        g_ui.cfg.ReadOnlyMode = true; // see s_drawRowHost
        g_ui.cfg.BackendHasBeenReachable = true;
        // The palette stands in for the side bar: whether a binding ran is plain to see.
        Keybinding palette;
        palette.CommandId = "ui.command_palette";
        palette.Hotkeys = {"Ctrl+B", "Ctrl+I"};
        g_ui.cfg.Keybindings.Bindings = {palette};
        SmatchetUiTestMarkKeybindingsDirty();
        const auto paletteOpen = [] {
            const ImGuiWindow* w = ImGui::FindWindowByName("##cmdpalette");
            return w != nullptr && w->Active;
        };
        s_drawRowHost = true;
        ctx->Yield(2);
        ctx->WindowFocus("//Composer row host");
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraftActive = true;
        g_ui.newIssueFocusSummaryPending = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60));
        ctx->SetRef("Composer row host");
        ctx->ItemClick("row_host/description/##input");
        ctx->KeyChars("word");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(RowDescText().c_str(), "**word**");
        IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.FieldValues["description"].c_str(), "**word**");
        IM_CHECK_NO_RET(!paletteOpen());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_I);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(RowDescText().c_str(), "***word***");
        IM_CHECK_NO_RET(!paletteOpen());

        // From another field the binding runs and the description stays.
        ctx->ItemClick("##row_host_filter");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        ctx->Yield(3);
        IM_CHECK_NO_RET(paletteOpen());
        IM_CHECK_STR_EQ_NO_RET(RowDescText().c_str(), "***word***");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);

        g_ui.cfg.Keybindings.Bindings = bindingsBefore;
        SmatchetUiTestMarkKeybindingsDirty();
        ImGui::ClearActiveID();
        ClearRow(*app);
        s_drawRowHost = false;
        g_ui.cfg.BackendHasBeenReachable = reachableBefore;
        g_ui.cfg.ReadOnlyMode = readOnlyBefore;
        ctx->Yield(2);
    };
}

// The row's own keys around the template picker and the preview. Quick Create has other key handling, so its cases
// say nothing about the row.
void RegisterRowTemplateAndPreviewKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "NewIssueRow_TemplatePreviewAndEsc");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: the app did not boot");
            return;
        }
        ClearRow(*app);
        // An earlier case's toasts can cover the description box: the runner's desktop narrows the app window, and an
        // error toast stays until it is dismissed.
        SmatchetToastManager::Instance().DismissAllLive();
        const bool readOnlyBefore = g_ui.cfg.ReadOnlyMode;
        g_ui.cfg.ReadOnlyMode = true; // see s_drawRowHost
        g_ui.cfg.DescriptionTemplates = {{"tpl_one", "Alpha template", "ALPHA BODY", ""},
                                         {"tpl_two", "Beta template", "BETA BODY", ""}};
        s_drawRowHost = true;
        ctx->Yield(2);
        ctx->WindowFocus("//Composer row host");
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraftActive = true;
        g_ui.newIssueFocusSummaryPending = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60));
        ctx->SetRef("Composer row host");

        // A picked template is the draft's description, not only text on screen.
        ctx->ItemClick("row_host/description/##composer_template");
        ctx->Yield(2);
        ctx->KeyChars("Beta");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(g_ui.newIssueDraft.FieldValues["description"].c_str(), "BETA BODY");

        // Ctrl+P in the box shows the preview.
        IM_CHECK_NO_RET(ctx->ItemExists("row_host/description/##input"));
        ctx->ItemClick("row_host/description/##input");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!ctx->ItemExists("row_host/description/##input"));

        // Esc in the open Template list closes the list only.
        ctx->ItemClick("row_host/description/##composer_template");
        ctx->Yield(2);
        const int popups = GImGui->OpenPopupStack.Size;
        IM_CHECK_NO_RET(popups > 0);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(GImGui->OpenPopupStack.Size, popups - 1);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);

        // Ctrl+P and Esc typed in the filter box are not the row's.
        ctx->ItemClick("##row_host_filter");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!ctx->ItemExists("row_host/description/##input"));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!DiscardConfirmOpen());
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive);

        // Esc with the preview focused asks about the draft, as it does in the box.
        const ImGuiWindow* preview = nullptr;
        for (const ImGuiWindow* w : GImGui->Windows) {
            if (w->Active && std::strstr(w->Name, "Composer row host") != nullptr &&
                std::strstr(w->Name, "preview") != nullptr) {
                preview = w;
            }
        }
        IM_CHECK_NO_RET(preview != nullptr);
        if (preview != nullptr) {
            ctx->MouseMoveToPos(preview->InnerRect.GetCenter());
            ctx->MouseClick();
            ctx->Yield(2);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(3);
            IM_CHECK_NO_RET(DiscardConfirmOpen());
            IM_CHECK_NO_RET(g_ui.newIssueDraftActive); // asked, not discarded
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
        }

        ImGui::ClearActiveID();
        ClearRow(*app);
        s_drawRowHost = false;
        g_ui.cfg.ReadOnlyMode = readOnlyBefore;
        g_ui.cfg.DescriptionTemplates = GetDefaultDescriptionTemplates();
        ctx->Yield(2);
    };
}

std::string SentDescription(PeopleFixture& people) {
    const auto& sent = people.Fake().LastCreateFieldValues();
    const auto it = sent.find("description");
    return it == sent.end() ? std::string("(none)") : it->second;
}

const char* const kBobToken = "Ask [@Bob Offline](mention:acc-bob)";

// A kept Quick Create text comes back on whatever pane has the focus: its mentions stay only on the pane it was
// written for.
void RegisterPeopleRestoredDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_RestoredDraftKeepsItsSite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        const std::string here = people.App().FocusedCacheBackendKey();
        IM_CHECK_NO_RET(!here.empty());
        const struct {
            std::string Site;
            const char* Want;
        } cases[] = {{here, kBobToken}, {"jira|other.example|acc", "Ask @Bob Offline"}, {"", "Ask @Bob Offline"}};
        for (const auto& c : cases) {
            CloseQuickCreate(ctx);
            smatchet::drafts::Put("quickcreate.description", "popup", kBobToken);
            smatchet::drafts::Put("quickcreate.mention_site", "popup", c.Site);
            g_ui.quickCreateOpenLatch = true;
            g_ui.showQuickCreateIssue = true;
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), c.Want);
        }
        CloseQuickCreate(ctx);
    };
}

// Neither create surface sends a token to a tracker without mentions.
void RegisterPeopleSendsPlainName(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_CreateSendsPlainNameWithoutMentions");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        people.Fake().SetSupportsMentions(false);
        BucketE::UiTestWriteScope writable; // a fresh profile is read-only

        std::size_t before = people.Fake().CreateIssueCalls().size();
        TypeInQuickCreateDescription(ctx, kBobToken);
        ctx->ItemClick("##quickcreate_summary");
        ctx->KeyChars("Ask Bob");
        g_ui.quickCreateDraft.ProjectKey = "OFF";
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.quickCreateInFlight; }, 600));
        IM_CHECK_EQ_NO_RET(people.Fake().CreateIssueCalls().size(), before + 1);
        IM_CHECK_STR_EQ_NO_RET(SentDescription(people).c_str(), "Ask @Bob Offline");
        CloseQuickCreate(ctx);

        ClearRow(people.App());
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        s_drawRowHost = true;
        ctx->Yield(2);
        ctx->WindowFocus("//Composer row host");
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraft.FieldValues["description"] = kBobToken;
        g_ui.newIssueDraft.IssueTypeName = "Task";
        g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
        g_ui.newIssueDraftActive = true;
        g_ui.newIssueFocusSummaryPending = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60));
        ctx->KeyChars("Ask Bob in the row");
        before = people.Fake().CreateIssueCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
        IM_CHECK_EQ_NO_RET(people.Fake().CreateIssueCalls().size(), before + 1);
        IM_CHECK_STR_EQ_NO_RET(SentDescription(people).c_str(), "Ask @Bob Offline");
        if (people.Fake().CreateIssueCalls().size() == before) {
            ctx->LogError("row: %s", g_ui.gridEditError.c_str());
        }
        ImGui::ClearActiveID();
        ClearRow(people.App());
        s_drawRowHost = false;
        ctx->Yield(2);
    };
}

const char* const kGridHost = "Smatchet - Active Project";
const char* const kRowHost = "Composer row host";

// Queues a create whose description mentions Bob for the site `backendKey`, then opens it with the queue row's menu
// item. The tracker is down meanwhile, so the row is not replayed; it is deleted again before the tracker is back.
// With `updates` the entry changes that issue instead: true when it was refused as a new issue.
// `beforeClick` runs while the mouse button is down on the menu item, so what it does is new to the frame that opens.
bool OpenQueuedCreateAsDraft(ImGuiTestContext* ctx, PeopleFixture& people, const std::string& backendKey,
                             const std::function<void()>& beforeClick = std::function<void()>(),
                             const std::string& updates = std::string()) {
    smatchet_tests::ScopedFakeNetworkReset reset;
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    IM_CHECK_RETV(people.WaitForConnectivity(ctx, TrackerConnectivityState::TransportDown), false);
    IssueDraft queued;
    queued.ProjectKey = "OFF";
    queued.IssueTypeName = "Task";
    queued.FieldValues["summary"] = "Queued for Bob";
    queued.FieldValues["description"] = kBobToken;
    queued.ExistingIssueKey = updates;
    std::string error;
    const std::int64_t id = people.App().QueueCreateOffline(queued, backendKey, error);
    if (id <= 0) {
        ctx->LogError("not queued: %s", error.c_str());
    }
    IM_CHECK_RETV(id > 0, false);

    ctx->SetRef(kGridHost);
    ctx->ScrollToTop(""); // a row sent before this one left the grid scrolled past the queue
    const char* row = nullptr;
    YieldUntil(ctx, [ctx, &row] {
        g_ui.requestActiveProjectFocus = true;
        for (const char* ref : {"**/Queued", "**/Held"}) {
            if (ctx->ItemExists(ref)) {
                row = ref;
            }
        }
        return row != nullptr;
    });
    g_ui.requestActiveProjectFocus = false;
    if (row != nullptr) {
        ctx->ItemClick(row, ImGuiMouseButton_Right);
        ctx->Yield(2);
        ctx->MouseMove("//$FOCUSED/Open draft Issue Editor...");
        ctx->MouseDown();
        if (beforeClick) {
            beforeClick();
        }
        ctx->MouseUp();
        ctx->Yield(2);
    }
    const std::shared_ptr<const smatchet::sync::PendingCreateHold> hold = g_ui.newIssueDraft.ReplacesPending;
    if (updates.empty()) {
        // The draft keeps the row from being sent too (#3256).
        IM_CHECK_NO_RET(hold != nullptr && hold->PendingId() == id);
    } else {
        IM_CHECK_NO_RET(hold == nullptr); // not opened, so its row is still sent
    }
    people.App().DeletePendingCreates({id});
    IM_CHECK_RETV(row != nullptr, false);
    if (updates.empty()) {
        IM_CHECK_RETV(g_ui.newIssueDraft.FieldValues["summary"] == "Queued for Bob", false);
    } else {
        IM_CHECK_RETV(!g_ui.newIssueDraftActive, false);
        IM_CHECK_RETV(g_ui.offlineQueuePanelStatus.find(updates) != std::string::npos, false);
    }
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
    return people.WaitForConnectivity(ctx, TrackerConnectivityState::AuthenticatedReachable);
}

// Sends the open row, drawn in `window`, with Ctrl+Enter in its summary; returns the description the tracker got.
std::string SendRow(ImGuiTestContext* ctx, PeopleFixture& people, const char* window) {
    ctx->WindowFocus((std::string("//") + window).c_str());
    ImGui::ClearActiveID();
    g_ui.newIssueScrollDraftRowIntoViewPending = true;
    ctx->Yield(3);
    g_ui.newIssueFocusSummaryPending = true;
    IM_CHECK_RETV(
        YieldUntil(ctx, [] { return GImGui->ActiveId != 0 && !g_ui.newIssueFocusSummaryPending; }, 60), std::string());
    const std::size_t before = people.Fake().CreateIssueCalls().size();
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
    ctx->Yield(2);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.newIssueCreateInFlight; }, 600));
    if (people.Fake().CreateIssueCalls().size() != before + 1) {
        ctx->LogError("row not sent: %s", g_ui.gridEditError.c_str());
        return "(not sent)";
    }
    return SentDescription(people);
}

// A view without a description column never draws the box, but the row still sends the description it holds: the
// pane is latched as the row opens, so the mentions in it stay.
void RegisterPeopleRowWithoutColumn(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_RowWithoutDescriptionColumn");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writable;
        ClearRow(people.App());
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        s_drawRowHost = true;
        s_rowHostHasDescription = false;
        ctx->Yield(2);
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraft.IssueTypeName = "Task";
        g_ui.newIssueDraft.FieldValues["issuetype"] = "Task";
        g_ui.newIssueDraft.FieldValues["summary"] = "Ask Bob without the column";
        g_ui.newIssueDraft.FieldValues["description"] = kBobToken;
        g_ui.newIssueDraftActive = true;
        IM_CHECK_STR_EQ_NO_RET(SendRow(ctx, people, kRowHost).c_str(), kBobToken);
        IM_CHECK_NO_RET(RowDescText().empty());
        ImGui::ClearActiveID();
        ClearRow(people.App());
        s_drawRowHost = false;
        s_rowHostHasDescription = true;
        ctx->Yield(2);
    };
}

// "Open as draft" from the offline queue: the queued mentions stay only for the site the create was queued for, and
// opening it over a row that is already open starts a new composer.
void RegisterPeopleQueuedCreate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_QueuedCreateKeepsItsSite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        people.App().SyncWithBackend(); // the queue is drawn inside the grid window, which needs loaded tickets
        IM_CHECK_NO_RET(YieldUntil(ctx, [&people] { return !people.App().IsSyncPendingOrActive(); }, 600));
        BucketE::UiTestWriteScope writable;
        ClearRow(people.App());
        ctx->Yield(2);
        const std::string here = people.App().FocusedCacheBackendKey();

        if (OpenQueuedCreateAsDraft(ctx, people, here)) {
            IM_CHECK_STR_EQ_NO_RET(SendRow(ctx, people, kGridHost).c_str(), kBobToken);
        }
        ClearRow(people.App());
        if (OpenQueuedCreateAsDraft(ctx, people, "Jira@other.example#1")) {
            IM_CHECK_STR_EQ_NO_RET(SendRow(ctx, people, kGridHost).c_str(), "Ask @Bob Offline");
        }

        // #2938: a queued change of an existing issue is not opened as a new one.
        ClearRow(people.App());
        ctx->Yield(2);
        IM_CHECK_NO_RET(OpenQueuedCreateAsDraft(ctx, people, here, std::function<void()>(), "OFF-9"));

        // A row is open, latched while the tracker had mentions. The queued create replaces it without a closed frame
        // in between; what that row had latched must not vouch for this one.
        ClearRow(people.App());
        ctx->Yield(2);
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraftActive = true;
        ctx->Yield(2);
        people.Fake().SetSupportsMentions(false);
        if (OpenQueuedCreateAsDraft(ctx, people, here)) {
            IM_CHECK_STR_EQ_NO_RET(SendRow(ctx, people, kGridHost).c_str(), "Ask @Bob Offline");
        }

        ImGui::ClearActiveID();
        ClearRow(people.App());
        ctx->Yield(2);
    };
}

// The row's own create finishes in the very frame "Open as draft" replaces the row: its result is still reported and
// settled, not thrown away with the row.
void RegisterQueuedCreateOverAFinishedOne(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "QueuedCreate_OpenedAsTheRowsCreateFinishes");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        people.App().SyncWithBackend();
        IM_CHECK_NO_RET(YieldUntil(ctx, [&people] { return !people.App().IsSyncPendingOrActive(); }, 600));
        BucketE::UiTestWriteScope writable;
        ClearRow(people.App());
        ctx->Yield(2);
        SmatchetToastManager::Instance().ClearHistory();
        std::promise<IssueCreateResult> running;
        const auto startAndFinish = [&running] {
            g_ui.newIssueCreateFuture = running.get_future();
            g_ui.newIssueCreateInFlight = true;
            IssueCreateResult created;
            created.Ok = true;
            created.IssueKey = "OFF-77";
            running.set_value(created);
        };
        IM_CHECK_NO_RET(OpenQueuedCreateAsDraft(ctx, people, people.App().FocusedCacheBackendKey(), startAndFinish));
        IM_CHECK_NO_RET(!g_ui.newIssueCreateInFlight);
        IM_CHECK_NO_RET(g_ui.newIssueDraftActive); // the queued draft, not a row the finished create closed
        const auto reported = [] {
            const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
            return g_ui.gridEditSuccess.find("OFF-77") != std::string::npos ||
                   std::any_of(history.begin(), history.end(), [](const ToastHistoryEntry& entry) {
                       return entry.Message.find("OFF-77") != std::string::npos;
                   });
        };
        IM_CHECK_NO_RET(YieldUntil(ctx, reported, 60));
        ImGui::ClearActiveID();
        ClearRow(people.App());
        ctx->Yield(2);
    };
}

// Opens OFF-1's comments with the caret in the post box. False when the caret did not land.
bool OpenCommentsWithCaret(ImGuiTestContext* ctx, PeopleFixture& people) {
    OpenCommentsModal(people.App(), "OFF-1", std::string(), CommentsOpenFocus::Composer);
    const bool caret = YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }, 60);
    ctx->Yield(3);
    return caret;
}

// Esc until the viewer is gone (the box is empty, so no discard question).
void CloseCommentsWithEsc(ImGuiTestContext* ctx) {
    for (int i = 0; i < 4 && GetFieldViewerSnapshotForTests().Active; ++i) {
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
    }
    IM_CHECK_NO_RET(!GetFieldViewerSnapshotForTests().Active);
}

// Waits until the post in flight has settled and emptied the box. False when it did not.
bool WaitPostSettled(ImGuiTestContext* ctx) {
    return YieldUntil(
        ctx,
        [] {
            const CommentsModalSnapshot snap = GetCommentsModalSnapshotForTests();
            return !snap.PostInFlight && snap.PostDraft.empty();
        },
        600);
}

// S5: the Comments post box lists people as Quick Create does. Down then Enter inserts the person (the box gives the
// composer its callback); Esc with the list up closes only the list; the person survives closing and reopening the
// viewer (the kept draft); the posted comment carries the mention.
void RegisterPeopleInComments(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_CommentsPostBox");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writeScope; // a read-only profile disables the post box
        smatchet::drafts::ResetForTests();
        const auto caretInBox = [] { return GetCommentsModalSnapshotForTests().ComposerActive; };
        const auto draft = [] { return GetCommentsModalSnapshotForTests().PostDraft; };
        OpenCommentsModal(people.App(), "OFF-1", std::string(), CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(YieldUntil(ctx, caretInBox, 60));

        ctx->KeyChars("hi @o");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen());
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        const std::string withPerson = "hi [@Bob Offline](mention:acc-bob) ";
        IM_CHECK_STR_EQ_NO_RET(draft().c_str(), withPerson.c_str());
        IM_CHECK_NO_RET(!PeopleOpen());
        IM_CHECK_NO_RET(caretInBox());

        // Esc with the list up is the list's: the viewer, the caret and the text stay.
        ctx->KeyChars("@an");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen());
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!PeopleOpen());
        IM_CHECK_NO_RET(GetFieldViewerSnapshotForTests().Active);
        IM_CHECK_NO_RET(caretInBox());
        IM_CHECK_STR_EQ_NO_RET(draft().c_str(), (withPerson + "@an").c_str());
        ctx->KeyPress(ImGuiKey_Backspace, 3);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(draft().c_str(), withPerson.c_str());

        // Another issue replaces the viewer; back on OFF-1 the kept draft still holds the person.
        OpenCommentsModal(people.App(), "OFF-2", std::string(), CommentsOpenFocus::Composer);
        ctx->Yield(5);
        IM_CHECK_NO_RET(draft().empty());
        OpenCommentsModal(people.App(), "OFF-1", std::string(), CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(YieldUntil(ctx, caretInBox, 60));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(draft().c_str(), withPerson.c_str());
        IM_CHECK_NO_RET(GetCommentsModalSnapshotForTests().DraftRestored);

        // Ctrl+B marks here too: a pair of marks around the caret, and off again.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(draft().c_str(), (withPerson + "****").c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_B);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(draft().c_str(), withPerson.c_str());

        const std::size_t postsBefore = people.Fake().AddCommentCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(WaitPostSettled(ctx));
        IM_CHECK_EQ_NO_RET(people.Fake().AddCommentCalls().size(), postsBefore + 1);
        if (people.Fake().AddCommentCalls().size() == postsBefore + 1) {
            IM_CHECK_STR_EQ_NO_RET(people.Fake().AddCommentCalls().back().IssueKey.c_str(), "OFF-1");
            IM_CHECK_STR_EQ_NO_RET(people.Fake().AddCommentCalls().back().Body.c_str(), withPerson.c_str());
        }

        // The box is empty again: Esc closes the viewer.
        CloseCommentsWithEsc(ctx);
        smatchet::drafts::ResetForTests();
    };
}

// Ctrl+Enter posts from the third frame the caret is in the box: on a first open, and when the viewer comes back with
// the kept draft after another issue's comments replaced it. Dear ImGui drops the key on the first two: a text field
// reads no keys on the frame it becomes active, asks for its shortcuts on the next, and gets them on the one after.
void RegisterCommentsCtrlEnterRightAfterOpen(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "Comments_CtrlEnterPostsRightAfterTheCaretLands");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writeScope; // a read-only profile disables the post box
        smatchet::drafts::ResetForTests();
        const auto open = [&](const char* issueId, const char* prefill) {
            OpenCommentsModal(people.App(), issueId, prefill, CommentsOpenFocus::Composer);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }, 60));
            ctx->Yield();
        };
        const auto postWithCtrlEnter = [&](const char* expectedBody) {
            const std::size_t postsBefore = people.Fake().AddCommentCalls().size();
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(WaitPostSettled(ctx));
            const std::size_t posts = people.Fake().AddCommentCalls().size();
            IM_CHECK_EQ_NO_RET(posts, postsBefore + 1);
            if (posts > postsBefore) {
                IM_CHECK_STR_EQ_NO_RET(people.Fake().AddCommentCalls().back().IssueKey.c_str(), "OFF-1");
                IM_CHECK_STR_EQ_NO_RET(people.Fake().AddCommentCalls().back().Body.c_str(), expectedBody);
            }
        };

        open("OFF-1", "first");
        postWithCtrlEnter("first");

        open("OFF-1", "");
        ctx->KeyChars("kept");
        ctx->Yield(2);
        open("OFF-2", "");
        open("OFF-1", "");
        postWithCtrlEnter("kept");

        CloseCommentsWithEsc(ctx);
        smatchet::drafts::ResetForTests();
    };
}

// S5: a tracker without mentions gets a plain name. A token typed by hand into the post box goes out as `@Name`.
void RegisterCommentsPlainWithoutMentions(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_CommentsPostPlainNameWithoutMentions");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        smatchet::drafts::ResetForTests();
        people.Fake().SetSupportsMentions(false);
        OpenCommentsModal(people.App(), "OFF-1", std::string(), CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }, 60));
        ctx->Yield(3);
        ctx->KeyChars("cc [@Bob Offline](mention:acc-bob)");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!PeopleOpen());
        const std::size_t postsBefore = people.Fake().AddCommentCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(WaitPostSettled(ctx));
        IM_CHECK_EQ_NO_RET(people.Fake().AddCommentCalls().size(), postsBefore + 1);
        if (people.Fake().AddCommentCalls().size() == postsBefore + 1) {
            IM_CHECK_STR_EQ_NO_RET(people.Fake().AddCommentCalls().back().Body.c_str(), "cc @Bob Offline");
        }
        CloseCommentsWithEsc(ctx);
        smatchet::drafts::ResetForTests();
    };
}

// S5: offline, the comment is saved to the queue with the person in it, and the box empties.
void RegisterCommentsQueuedOffline(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_CommentsQueuedOfflineKeepsPerson");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        smatchet::drafts::ResetForTests();
        smatchet_tests::ScopedFakeNetworkReset reset;
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        IM_CHECK_NO_RET(people.WaitForConnectivity(ctx, TrackerConnectivityState::TransportDown));
        IM_CHECK_NO_RET(OpenCommentsWithCaret(ctx, people));
        ctx->KeyChars("hi @o");
        ctx->Yield(2);
        IM_CHECK_NO_RET(PeopleOpen()); // the saved people, offline
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        const std::string withPerson = "hi [@Bob Offline](mention:acc-bob) ";
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), withPerson.c_str());

        const std::size_t postsBefore = people.Fake().AddCommentCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(WaitPostSettled(ctx));
        IM_CHECK_EQ_NO_RET(people.Fake().AddCommentCalls().size(), postsBefore);
        std::vector<std::int64_t> queuedIds;
        std::string queuedBody;
        const std::shared_ptr<const PendingActionsSnapshot> snap = people.App().GetPendingActionsSnapshot();
        if (snap) {
            for (const PendingActionRecord& r : snap->Pending) {
                std::string body;
                std::int64_t created = 0;
                if (r.Kind != "comment_add" || r.IssueKey != "OFF-1") {
                    continue;
                }
                queuedIds.push_back(r.Id); // discarded below even when a check fails, so nothing replays later
                if (smatchet::pendingaction::ParseCommentActionPayload(r.PayloadJson, body, created)) {
                    queuedBody = body;
                }
            }
        }
        IM_CHECK_EQ_NO_RET(queuedIds.size(), static_cast<std::size_t>(1));
        IM_CHECK_STR_EQ_NO_RET(queuedBody.c_str(), withPerson.c_str());
        // Not replayed into the next test once the network is back.
        people.App().DiscardPendingActions(queuedIds);
        CloseCommentsWithEsc(ctx);
        // Online again before the next test: a post there must be sent, not queued.
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(people.WaitForConnectivity(ctx, TrackerConnectivityState::AuthenticatedReachable));
        smatchet::drafts::ResetForTests();
    };
}

// S5: Ctrl+Enter in the comments preview posts what the box holds, as it does in the box.
void RegisterCommentsPostFromPreview(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_CommentsPostFromPreview");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        smatchet::drafts::ResetForTests();
        IM_CHECK_NO_RET(OpenCommentsWithCaret(ctx, people));
        ctx->KeyChars("from the preview");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!GetCommentsModalSnapshotForTests().ComposerActive);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "from the preview");
        const std::size_t postsBefore = people.Fake().AddCommentCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(WaitPostSettled(ctx));
        IM_CHECK_EQ_NO_RET(people.Fake().AddCommentCalls().size(), postsBefore + 1);
        if (people.Fake().AddCommentCalls().size() == postsBefore + 1) {
            IM_CHECK_STR_EQ_NO_RET(people.Fake().AddCommentCalls().back().Body.c_str(), "from the preview");
        }
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_P); // back to the box
        ctx->Yield(3);
        CloseCommentsWithEsc(ctx);
        smatchet::drafts::ResetForTests();
    };
}

// S5: a quick-comment template belongs to no site, so a mention token in it opens as a plain name, even on a pane
// with mentions, and is posted that way.
void RegisterCommentsPrefillPlainName(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "People_CommentsTemplatePrefillPlainName");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        smatchet::drafts::ResetForTests();
        OpenCommentsModal(people.App(), "OFF-1", "cc [@Bob Offline](mention:acc-bob)", CommentsOpenFocus::Composer);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return GetCommentsModalSnapshotForTests().ComposerActive; }, 60));
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(GetCommentsModalSnapshotForTests().PostDraft.c_str(), "cc @Bob Offline");
        const std::size_t postsBefore = people.Fake().AddCommentCalls().size();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(WaitPostSettled(ctx));
        IM_CHECK_EQ_NO_RET(people.Fake().AddCommentCalls().size(), postsBefore + 1);
        if (people.Fake().AddCommentCalls().size() == postsBefore + 1) {
            IM_CHECK_STR_EQ_NO_RET(people.Fake().AddCommentCalls().back().Body.c_str(), "cc @Bob Offline");
        }
        CloseCommentsWithEsc(ctx);
        smatchet::drafts::ResetForTests();
    };
}

// Picking a project in Quick Create, or changing the row's, loads that project's fields, so the form can mark what it
// requires before the send.
void RegisterProjectChangeLoadsCatalog(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DescriptionComposer", "Project_ChangeLoadsItsFields");
    t->GuiFunc = DrawRowHost;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PeopleFixture people(ctx);
        if (!people.Ready()) {
            return;
        }
        AppController& app = people.App();
        IM_CHECK_NO_RET(app.RefreshFieldCatalog(ConfigManager::Load(), "OFF"));

        IM_CHECK_NO_RET(OpenQuickCreate(ctx));
        g_ui.quickCreateDraft.ProjectKey = "OFF";
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("quick_create_project/##projectpicker");
        ctx->Yield(10); // the project list arrives from a worker
        ctx->KeyChars("SIDE");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_ui.quickCreateDraft.ProjectKey.c_str(), "SIDE");
        IM_CHECK_NO_RET(YieldUntil(ctx, [&app] { return app.IsFieldCatalogScopedToProject("SIDE"); }, 600));
        CloseQuickCreate(ctx);

        ClearRow(app);
        const bool readOnlyBefore = g_ui.cfg.ReadOnlyMode;
        g_ui.cfg.ReadOnlyMode = true; // only the test's own table draws the row
        s_drawRowHost = true;
        g_ui.newIssueDraftLastFetchedProjectKey = "SIDE";
        g_ui.newIssueDraft.ProjectKey = "OFF";
        g_ui.newIssueDraftActive = true;
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&app] { return app.IsFieldCatalogScopedToProject("OFF"); }, 600));
        ClearRow(app);
        s_drawRowHost = false;
        g_ui.cfg.ReadOnlyMode = readOnlyBefore;
        ctx->Yield(2);
        IM_CHECK_NO_RET(app.RefreshFieldCatalog(ConfigManager::Load())); // the catalog the next case starts with
    };
}

} // namespace

extern "C" void SmatchetRegisterDescriptionComposerTests(ImGuiTestEngine* engine) {
    RegisterCommentsPrefillPlainName(engine);
    RegisterCommentsQueuedOffline(engine);
    RegisterCommentsPostFromPreview(engine);
    RegisterPeopleInComments(engine);
    RegisterCommentsCtrlEnterRightAfterOpen(engine);
    RegisterCommentsPlainWithoutMentions(engine);
    RegisterPeopleKeys(engine);
    RegisterPeopleLiveSearch(engine);
    RegisterPeopleOffline(engine);
    RegisterPeopleOffWithoutMentions(engine);
    RegisterRefusedStatusToast(engine);
    RegisterPeopleSend(engine);
    RegisterPeopleInNewIssueRow(engine);
    RegisterRowTemplateAndPreviewKeys(engine);
    RegisterPeopleRestoredDraft(engine);
    RegisterPeopleSendsPlainName(engine);
    RegisterPeopleRowWithoutColumn(engine);
    RegisterPeopleQueuedCreate(engine);
    RegisterQueuedCreateOverAFinishedOne(engine);
    RegisterKeyClaimProbe(engine);
    RegisterCreateAnother(engine);
    RegisterCreateAnotherOffline(engine);
    RegisterCreateAnotherLeavesTheRestAlone(engine);
    RegisterTemplatePicker(engine);
    RegisterCommandDraft(engine);
    RegisterPreviewToggle(engine);
    RegisterFormatKeys(engine);
    RegisterProjectChangeLoadsCatalog(engine);
}
