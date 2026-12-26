// mobile_views_confirm_modal.test.cpp — bucket-E regression coverage for #1117.
//
// PURPOSE — drive the REAL Mobile-mode shell render path and prove the
// "Discard changes?" view-switch confirm modal renders at SHELL level even
// after the drawer that initiated the switch has closed. This is the exact
// regression #1117 fixed: pre-fix the modal was nested in the drawer body, so a
// dirty view-switch (which closes the drawer) latched viewsShowDiscardConfirm to
// a modal that never rendered — the switch became unresolvable. The fix moved the
// modal renderer (drawMobileViewsModals) to drawMobileShell, called every frame
// AFTER the shell window's End() and AFTER the drawer, so the popup renders at
// root scope regardless of drawer state.
//
// DRIVE SEAM — drawResolveUiMode (SmatchetMobileShellUi.cpp) pins Mobile when
// cfg.UiMode == UiMode::Mobile with NO viewport-width dependency, so setting that
// flag forces drawMobileShell under the test's window size. drawMobileViewsModals
// is called unconditionally each frame from drawMobileShell (line ~162).
//
// SEEDING SEAM — under the minimal UiTestScenario boot ViewState is empty, and
// drawMobileViewsModals early-returns when GetActiveView() is null. Views::
// ApplyTrackerFromConfig re-bootstraps a default workspace (always >=1 view with
// ActiveViewId set, via MakeDefaultViewWorkspaceForBackend) whenever the backend
// key CHANGES. Flipping cfg.TrackerType to a fresh key ("Plane") therefore forces
// a non-null active view deterministically. (This writes the default workspace to
// disk via SavePersistentViewsToDisk — a pure local write — so teardown restores
// the original TrackerType.)
//
// PROBE — the modal is opened by setting the same latch the drawer's
// requestActivate closure sets on a dirty switch (viewsShowDiscardConfirm +
// viewsPendingActivateId) while forcing mobileDrawerOpen = false (the drawer-closed
// state the #1117 guard produces). WindowIsLive("Discard changes?") being true with
// the drawer closed is the regression assertion: it can only be true if the
// shell-level renderer consumed the latch independent of the drawer.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "SmatchetUiModeIds.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetToast.h"

#include <string>

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName — proven real-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

namespace {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// True once a top-level window with `title` exists and is Active (Begin()
// returned true this frame). FindWindowByName resolves by the full title buffer
// and returns nullptr on a miss without erroring the context.
bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

// ============================================================================
// Mobile view-switch discard-confirm modal renders at shell level (#1117).
// ============================================================================
void RegisterMobileViewsConfirmModalRendersAtShellLevel(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "MobileViewsConfirmModal", "DiscardConfirm_RendersAtShellLevel_WithDrawerClosed");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        // Save state we mutate so the test leaves g_ui as it found it.
        const UiMode origUiMode = g_ui.cfg.UiMode;
        const std::string origTracker = g_ui.cfg.TrackerType;
        const bool origReachable = g_ui.cfg.BackendHasBeenReachable;
        const MobilePage origPage = g_ui.mobilePage;

        // Pin Mobile mode (no viewport-width dependency) + flip the backend key to a
        // fresh value so ViewState re-bootstraps a non-null default active view.
        g_ui.cfg.UiMode = UiMode::Mobile;
        g_ui.cfg.TrackerType = "Plane";
        g_ui.cfg.BackendHasBeenReachable = true;
        g_ui.mobilePage = MobilePage::Views;

        const char* kShellId = "##MobileShell";
        ctx->SetRef(kShellId);
        const bool shellLive = YieldUntil(ctx, [&] { return WindowIsLive(kShellId); });
        IM_CHECK_NO_RET(shellLive);

        if (shellLive) {
            // Reproduce the drawer's dirty-switch latch: requestActivate sets
            // viewsShowDiscardConfirm + viewsPendingActivateId and closes the drawer
            // (the #1117 guard keeps it open only while the confirm is pending — here
            // we force the closed state to prove the shell-level renderer is what
            // surfaces the modal, not the drawer body).
            g_ui.viewsDirty = true;
            g_ui.viewsPendingActivateId = "smatchet_test_other_view";
            g_ui.viewsShowDiscardConfirm = true;
            g_ui.mobileDrawerOpen = false;

            // The regression assertion: the modal renders at shell level even with
            // the drawer closed. Pre-#1117 this window never materialised.
            const char* kModalTitle = "Discard changes?";
            const bool modalLive = YieldUntil(ctx, [&] { return WindowIsLive(kModalTitle); });
            IM_CHECK_NO_RET(modalLive);

            // The drawer stayed closed throughout — the modal is NOT drawer-nested.
            IM_CHECK_NO_RET(!g_ui.mobileDrawerOpen);

            // Teardown: dismiss via Cancel if it resolved, else clear the latch by hand.
            if (modalLive && ctx->ItemExists("Cancel")) {
                ctx->ItemClick("Cancel");
                ctx->Yield();
            }
        }

        // Restore every mutated field. Clearing the latch + the confirm flag and
        // flipping UiMode back stops drawMobileViewsModals, which auto-closes any
        // still-open popup on the next frame.
        g_ui.viewsShowDiscardConfirm = false;
        g_ui.viewsPendingActivateId.clear();
        g_ui.viewsDirty = false;
        g_ui.mobileDrawerOpen = false;
        g_ui.mobilePage = origPage;
        g_ui.cfg.UiMode = origUiMode;
        g_ui.cfg.TrackerType = origTracker;
        g_ui.cfg.BackendHasBeenReachable = origReachable;
        ctx->Yield();
    };
}

// ============================================================================
// Dialog contract (input-ux-w2-dialog-contract; audit #85 #86 #88). The Views confirms draw through
// smatchet::ui::ConfirmFooter, so they are the probe for the shared footer and for the shortcut mute. Their confirm
// destroys nothing, so a destructive one is drawn by the test itself.
// Same Mobile-shell seam as above: drawMobileViewsModals runs every frame and needs an active view.
// ============================================================================

// Pins Mobile mode with a fresh active view, and restores what it changed on destruction.
struct MobileViewsModalSeam {
    UiMode origUiMode = g_ui.cfg.UiMode;
    std::string origTracker = g_ui.cfg.TrackerType;
    bool origReachable = g_ui.cfg.BackendHasBeenReachable;
    MobilePage origPage = g_ui.mobilePage;

    MobileViewsModalSeam() {
        g_ui.cfg.UiMode = UiMode::Mobile;
        g_ui.cfg.TrackerType = "Plane";
        g_ui.cfg.BackendHasBeenReachable = true;
        g_ui.mobilePage = MobilePage::Views;
    }
    ~MobileViewsModalSeam() {
        g_ui.viewsShowDiscardConfirm = false;
        g_ui.viewsPendingActivateId.clear();
        g_ui.viewsDirty = false;
        g_ui.mobileDrawerOpen = false;
        g_ui.mobilePage = origPage;
        g_ui.cfg.UiMode = origUiMode;
        g_ui.cfg.TrackerType = origTracker;
        g_ui.cfg.BackendHasBeenReachable = origReachable;
    }
};

// Opens "Discard changes?" for a switch to a view id that does not exist, and lets the opening focus land: it waits
// for a frame where the dialog owns the keyboard.
bool OpenDiscardConfirm(ImGuiTestContext* ctx) {
    g_ui.viewsDirty = true;
    g_ui.viewsPendingActivateId = "smatchet_test_dialog_contract_other";
    g_ui.viewsShowDiscardConfirm = true;
    const bool live = YieldUntil(ctx, [] { return WindowIsLive("Discard changes?"); });
    ctx->Yield(4);
    return live;
}

// A destructive confirm of the test's own, through the same shared calls as every confirm in the app.
const char* const kDestructiveProbe = "Delete the probe?";
bool g_openDestructiveProbe = false;
smatchet::dialogkeys::ConfirmPick g_destructiveProbePick = smatchet::dialogkeys::ConfirmPick::None;

void DrawDestructiveProbe(ImGuiTestContext* /*ctx*/) {
    static smatchet::ui::DialogScopeState s_dialog;
    if (g_openDestructiveProbe) {
        g_openDestructiveProbe = false;
        ImGui::OpenPopup(kDestructiveProbe);
    }
    if (smatchet::ui::BeginDialog(s_dialog, kDestructiveProbe, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Nothing is deleted.");
        const smatchet::dialogkeys::ConfirmPick pick =
            smatchet::ui::ConfirmFooter(s_dialog, smatchet::ui::DestructiveFooter("Delete"));
        if (pick != smatchet::dialogkeys::ConfirmPick::None) {
            g_destructiveProbePick = pick;
        }
        smatchet::ui::EndDialog(s_dialog);
    }
}

bool OpenDestructiveProbe(ImGuiTestContext* ctx) {
    g_destructiveProbePick = smatchet::dialogkeys::ConfirmPick::None;
    g_openDestructiveProbe = true;
    const bool live = YieldUntil(ctx, [] { return WindowIsLive(kDestructiveProbe); });
    ctx->Yield(4);
    return live;
}

void RegisterDestructiveConfirmKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DialogContract", "DestructiveConfirm_SafeButtonFocused_EnterAndEscCancel");
    t->GuiFunc = DrawDestructiveProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        for (const ImGuiKey key : {ImGuiKey_Enter, ImGuiKey_Escape}) {
            // On open the keyboard is on Cancel, not on the destructive Delete (#86); Esc cancels too (#85).
            IM_CHECK(OpenDestructiveProbe(ctx));
            ctx->SetRef(kDestructiveProbe);
            IM_CHECK_EQ_NO_RET(GImGui->NavId, ctx->GetID("Cancel"));
            ctx->KeyPress(key);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !WindowIsLive(kDestructiveProbe); }, 30));
            IM_CHECK_NO_RET(g_destructiveProbePick == smatchet::dialogkeys::ConfirmPick::Cancel);
        }
    };
}

// The footer's buttons name the key that runs them (#95), and only where the key really does.
void RegisterFooterKeyHints(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DialogContract", "FooterButtonsNameTheirKeys");
    t->GuiFunc = DrawDestructiveProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr - app not booted");
            return;
        }
        using smatchet::ui::KeyHintDrawnForTest;
        MobileViewsModalSeam seam;
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("##MobileShell"); }));
        IM_CHECK(OpenDestructiveProbe(ctx));
        IM_CHECK_STR_EQ_NO_RET(KeyHintDrawnForTest("Cancel").c_str(), smatchet::ui::EscKeyName());
        IM_CHECK_STR_EQ_NO_RET(KeyHintDrawnForTest("Delete").c_str(), ""); // Enter would cancel here
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK(YieldUntil(ctx, [] { return !WindowIsLive(kDestructiveProbe); }, 30));

        IM_CHECK(OpenDiscardConfirm(ctx));
        IM_CHECK_STR_EQ_NO_RET(KeyHintDrawnForTest("Save & switch").c_str(), smatchet::ui::EnterKeyName());
        IM_CHECK_STR_EQ_NO_RET(KeyHintDrawnForTest("Cancel").c_str(), smatchet::ui::EscKeyName());
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK(YieldUntil(ctx, [] { return !WindowIsLive("Discard changes?"); }, 30));
        ctx->Yield();
    };
}

void RegisterDiscardConfirmEsc(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DialogContract", "DiscardChangesConfirm_EscCancelsAndKeepsView");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr - app not booted");
            return;
        }
        MobileViewsModalSeam seam;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return WindowIsLive("##MobileShell"); }));
        IM_CHECK_NO_RET(OpenDiscardConfirm(ctx));
        // Saving is not destructive, so the action button holds the keyboard on open.
        ctx->SetRef("Discard changes?");
        IM_CHECK_EQ_NO_RET(GImGui->NavId, ctx->GetID("Save & switch"));

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !WindowIsLive("Discard changes?"); }, 30));
        // Cancelled: no switch is queued and the unsaved changes are still there.
        IM_CHECK_NO_RET(g_ui.viewsPendingActivateId.empty());
        IM_CHECK_NO_RET(g_ui.viewsDirty);
        ctx->Yield();
    };
}

void RegisterOpeningEnterDoesNotAnswer(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DialogContract", "OpeningEnterDoesNotAnswerConfirm");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr - app not booted");
            return;
        }
        MobileViewsModalSeam seam;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return WindowIsLive("##MobileShell"); }));

        // The confirm opens on the frame Enter goes down, as it does when Enter on a view row or a button
        // opened it. ImGui focuses a new popup at once; that Enter must not also answer the dialog (here: save and
        // switch).
        g_ui.viewsDirty = true;
        g_ui.viewsPendingActivateId = "smatchet_test_dialog_contract_other";
        g_ui.viewsShowDiscardConfirm = true;
        ctx->KeyPress(ImGuiKey_Enter);
        for (int i = 0; i < 4; ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(WindowIsLive("Discard changes?"));
        IM_CHECK_NO_RET(!g_ui.viewsPendingActivateId.empty());
        IM_CHECK_NO_RET(g_ui.viewsDirty);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !WindowIsLive("Discard changes?"); }, 30));
        ctx->Yield();
    };
}

void RegisterMouseOnNonDefaultButton(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DialogContract", "DiscardChangesConfirm_MouseClickOnCancelWorks");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr - app not booted");
            return;
        }
        MobileViewsModalSeam seam;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return WindowIsLive("##MobileShell"); }));
        IM_CHECK_NO_RET(OpenDiscardConfirm(ctx));
        // A click on a button that does not hold the keyboard registers: the opening focus is placed once,
        // not again on every frame, so it does not take the press away from the clicked button.
        // A toast drawn over the button would be focused by the engine to clear the way, which closes the modal
        // unanswered.
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
        ctx->SetRef("Discard changes?");
        ctx->ItemClick("Cancel");
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !WindowIsLive("Discard changes?"); }, 30));
        IM_CHECK_NO_RET(g_ui.viewsPendingActivateId.empty());
        IM_CHECK_NO_RET(g_ui.viewsDirty);
        ctx->Yield();
    };
}

void RegisterShortcutsMutedUnderModal(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DialogContract", "AppShortcutsMutedWhileConfirmOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr - app not booted");
            return;
        }
        MobileViewsModalSeam seam;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return WindowIsLive("##MobileShell"); }));
        const char* kPalette = "##cmdpalette";
        const ImGuiKeyChord kPaletteChord = ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_P;

        // Control: with no dialog up, the palette chord opens the palette, so the key does reach the dispatch.
        ctx->KeyPress(kPaletteChord);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return WindowIsLive(kPalette); }, 30));
        ctx->KeyPress(kPaletteChord); // toggles it closed again
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !WindowIsLive(kPalette); }, 30));

        // With "Discard changes?" up, the same chord does nothing (#88).
        IM_CHECK_NO_RET(OpenDiscardConfirm(ctx));
        ctx->KeyPress(kPaletteChord);
        for (int i = 0; i < 6; ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(!WindowIsLive(kPalette));
        IM_CHECK_NO_RET(WindowIsLive("Discard changes?"));

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !WindowIsLive("Discard changes?"); }, 30));
        ctx->Yield();
    };
}

} // namespace

extern "C" void SmatchetRegisterMobileViewsConfirmModalTests(ImGuiTestEngine* engine) {
    RegisterMobileViewsConfirmModalRendersAtShellLevel(engine);
    RegisterDestructiveConfirmKeys(engine);
    RegisterFooterKeyHints(engine);
    RegisterDiscardConfirmEsc(engine);
    RegisterShortcutsMutedUnderModal(engine);
    RegisterOpeningEnterDoesNotAnswer(engine);
    RegisterMouseOnNonDefaultButton(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
