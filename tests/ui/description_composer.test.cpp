// Bucket-E (ImGui Test Engine) for the description composer — plan input-ux-w3-description-templates
// § Verification. S3: the Template picker fills an empty Quick Create description and appends after typed text;
// Ctrl+P swaps the box for the rendered preview and back, caret and text intact.
//
// Run: bash scripts/dev/test-ui-description-composer.sh (UI_TEST_FILTER=DescriptionComposer).

#include "ConfigManager.h"
#include "DraftStore.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <string>
#include <vector>

extern UiDrawSession g_ui;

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

        // Typed text: the next template goes after it, one blank line apart.
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->KeyChars(" typed");
        ctx->Yield(2);
        PickTemplate(ctx, "Beta");
        IM_CHECK_STR_EQ_NO_RET(DescText().c_str(), "ALPHA BODY typed\n\nBETA BODY");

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

} // namespace

extern "C" void SmatchetRegisterDescriptionComposerTests(ImGuiTestEngine* engine) {
    RegisterTemplatePicker(engine);
    RegisterPreviewToggle(engine);
}
