// help_marker_keyboard_focus.test.cpp — bucket-E regression gate for GitHub
// Issue #1128 (a11y: keyboard-reachable (?) help-marker tooltips).
//
// Bug recap: ~38 long-form UI explanations live in hover-only
// tooltips behind a (?) glyph rendered by SmatchetHelpMarker::RenderText.
// Pre-fix the glyph was an ImGui::TextUnformatted item, which never
// participates in keyboard nav and never receives focus — so a keyboard-only
// user could Tab through a panel and never surface any (?) help text. The
// fix (Source/Core/src/Ui/SmatchetHelpMarker.cpp) renders the glyph over an
// InvisibleButton carrying ImGuiButtonFlags_EnableNav (a nav target that does
// NOT add a mouse tab-stop) and shows the tooltip on
// IsItemHovered() || IsItemFocused().
//
// This test drives the REAL production SmatchetHelpMarker::RenderText (the
// exact #1128 surface), uses KEYBOARD nav (Tab) to focus the marker, and
// asserts a tooltip is submitted on focus. A second self-check variant drives
// a pre-fix replica (TextUnformatted + hover-only) and asserts keyboard focus
// does NOT surface a tooltip — proving the observation methodology
// distinguishes the fix from the regression shape.
//
// Drift warning — IF YOU CHANGE SmatchetHelpMarker::RenderText's focusability
// (the InvisibleButton + ImGuiButtonFlags_EnableNav) or its tooltip-fire guard
// (IsItemHovered() || IsItemFocused()), UPDATE THIS TEST. The pre-fix replica
// below intentionally mirrors the OLD shape and must stay in lock-step as the
// negative control.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "IconsFontAwesome6.h"
#include "SmatchetHelpMarker.h"
#include "SmatchetImGuiFonts.h" // SmatchetSetFaIconsLoadedForTests

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

namespace {

// Long-form help body, mirrors the kind of text the ~38 call sites carry.
const char* kHelpBody = "This setting controls how the assistant resolves the active project scope "
                        "when multiple trackers are connected.";

struct HelpMarkerFocusState {
    // Set by GuiFunc every frame a tooltip window was submitted (g.TooltipPreviousWindow
    // is non-null on the frame BeginTooltip ran). TestFunc reads it after Tab+Yield.
    bool tooltipSubmittedThisFrame = false;
    // NavId after the marker was submitted — lets TestFunc confirm keyboard nav
    // actually landed on (focused) the marker item, not some other widget.
    ImGuiID markerId = 0;
    ImGuiID navIdThisFrame = 0;
    bool useRealMarker = true; // true: production RenderText; false: pre-fix replica.
    // When true, GuiFunc wraps the real marker in ImGui::BeginDisabled()/EndDisabled() so the
    // hover variant can prove the AllowWhenDisabled contract (tooltip stays reachable inside a
    // disabled group — e.g. the Assistant custom-endpoint block).
    bool renderInDisabledBlock = false;
};

HelpMarkerFocusState g_state;

// Pre-fix replica: the OLD marker shape — a TextUnformatted glyph with a
// hover-only tooltip and NO nav participation. Used as the negative control so
// we can prove keyboard focus surfaced nothing before the fix.
void DrawPreFixReplica(const char* fullText) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextUnformatted("(?)");
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (ImGui::BeginTooltip()) {
            ImGui::TextUnformatted(fullText);
            ImGui::EndTooltip();
        }
    }
}

void DrawHelpMarkerWindow(HelpMarkerFocusState& s) {
    ImGui::SetNextWindowPos(ImVec2(80, 80), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Always);
    if (ImGui::Begin("SmatchetTest::HelpMarkerKeyboardFocus", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        // A leading focusable item gives keyboard nav a deterministic landing
        // spot; one Tab from here advances onto the marker (the next nav item).
        ImGui::Button("Anchor##hmkf");

        if (s.useRealMarker) {
            // The exact #1128 surface — the shared marker all ~38 sites call. Optionally inside a
            // BeginDisabled() block so the hover variant exercises the AllowWhenDisabled contract.
            if (s.renderInDisabledBlock) {
                ImGui::BeginDisabled();
            }
            SmatchetHelpMarker::RenderText(kHelpBody);
            // The marker's nav item is the InvisibleButton with id PushID(fullText)
            // + "##helpmarker"; GetItemID() after the call is that button.
            s.markerId = ImGui::GetItemID();
            if (s.renderInDisabledBlock) {
                ImGui::EndDisabled();
            }
        } else {
            DrawPreFixReplica(kHelpBody);
            s.markerId = ImGui::GetItemID();
        }

        ImGuiContext& g = *ImGui::GetCurrentContext();
        s.tooltipSubmittedThisFrame = (g.TooltipPreviousWindow != nullptr);
        s.navIdThisFrame = g.NavId;
    }
    ImGui::End();
}

// Drive KEYBOARD nav focus onto the marker item by its id. NavMoveTo is the
// engine's keyboard-nav primitive — it moves NavId to the target exactly as a
// user pressing Tab/arrows would, exercising the nav path (not a mouse hover).
// For a non-nav item (the pre-fix TextUnformatted replica) NavMoveTo cannot
// land focus, which is precisely the regression we assert in variant 2.
void FocusMarkerViaKeyboard(ImGuiTestContext* ctx, ImGuiID markerId) {
    // Land nav on the Anchor first so a keyboard-nav session is active, then
    // move nav focus to the marker id.
    ctx->ItemClick("Anchor##hmkf");
    ctx->Yield();
    if (markerId != 0) {
        ctx->NavMoveTo(markerId);
    }
    ctx->Yield();
    ctx->Yield();
}

// Common per-variant TestFunc preamble: clear the frame-scoped probes, point the engine at the
// test window, and give GuiFunc two frames to draw + populate s->markerId. Each variant sets its
// own useRealMarker / renderInDisabledBlock before calling this.
void ResetHelpMarkerStateAndSettle(ImGuiTestContext* ctx, HelpMarkerFocusState* s) {
    s->tooltipSubmittedThisFrame = false;
    s->markerId = 0;
    s->navIdThisFrame = 0;
    ctx->SetRef("SmatchetTest::HelpMarkerKeyboardFocus");
    ctx->Yield();
    ctx->Yield();
}

void HelpMarkerGuiFunc(ImGuiTestContext* ctx) {
    DrawHelpMarkerWindow(*static_cast<HelpMarkerFocusState*>(ctx->Test->UserData));
}

// Variant 1 — production RenderText, keyboard focus surfaces the tooltip (#1128).
void RegisterKeyboardFocusRealMarkerTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "HelpMarker", "KeyboardFocus_RealMarker_ShowsTooltip");
    t->UserData = &g_state;
    t->GuiFunc = HelpMarkerGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<HelpMarkerFocusState*>(ctx->Test->UserData);
        s->useRealMarker = true;
        s->renderInDisabledBlock = false;
        ResetHelpMarkerStateAndSettle(ctx, s);

        // s->markerId is populated by GuiFunc once the window has drawn.
        FocusMarkerViaKeyboard(ctx, s->markerId);

        // The marker must be a real nav item (non-zero id) and keyboard nav must have landed on it.
        if (s->markerId == 0) {
            ctx->LogError("marker has no item id — RenderText emitted no nav-participating item");
            IM_CHECK(false);
        }
        if (s->navIdThisFrame != s->markerId) {
            ctx->LogError("keyboard nav did not focus the marker: NavId=0x%08X markerId=0x%08X — "
                          "InvisibleButton + ImGuiButtonFlags_EnableNav missing?",
                          s->navIdThisFrame, s->markerId);
            IM_CHECK(false);
        }
        // The #1128 assertion: a tooltip is submitted while the marker is keyboard-focused.
        if (!s->tooltipSubmittedThisFrame) {
            ctx->LogError("no tooltip submitted on keyboard focus — IsItemFocused() guard missing");
            IM_CHECK(false);
        }
    };
}

// Variant 2 — pre-fix replica self-check. Drives the OLD shape (TextUnformatted + hover-only) and
// asserts keyboard focus surfaces NO tooltip; a failure here would mean variant 1 could pass for
// the wrong reason.
void RegisterPreFixReplicaTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "HelpMarker", "KeyboardFocus_PreFixReplica_NoTooltip_RegressionShape");
    t->UserData = &g_state;
    t->GuiFunc = HelpMarkerGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<HelpMarkerFocusState*>(ctx->Test->UserData);
        s->useRealMarker = false;
        s->renderInDisabledBlock = false;
        ResetHelpMarkerStateAndSettle(ctx, s);

        // The pre-fix replica is a TextUnformatted glyph (non-nav id); passing it to NavMoveTo proves
        // nav cannot land focus on it, so no focus-tooltip fires.
        FocusMarkerViaKeyboard(ctx, s->markerId);
        if (s->tooltipSubmittedThisFrame) {
            ctx->LogError("self-check failure: pre-fix replica surfaced a tooltip on keyboard focus — "
                          "methodology cannot distinguish the regression (TextUnformatted should be unreachable)");
            IM_CHECK(false);
        }
    };
}

// Variant 3 — production RenderText inside BeginDisabled(): a MOUSE hover still surfaces the tooltip
// (the AllowWhenDisabled contract — help stays reachable in a disabled group, e.g. the Assistant
// custom-endpoint block). Closes half-(a) of the ui-help-marker-tooltips backlog.
void RegisterHoverInsideDisabledBlockTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "HelpMarker", "Hover_InsideDisabledBlock_ShowsTooltip");
    t->UserData = &g_state;
    t->GuiFunc = HelpMarkerGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<HelpMarkerFocusState*>(ctx->Test->UserData);
        s->useRealMarker = true;
        s->renderInDisabledBlock = true;
        ResetHelpMarkerStateAndSettle(ctx, s);

        if (s->markerId == 0) {
            ctx->LogError("marker has no item id inside BeginDisabled — RenderText emitted no item");
            IM_CHECK(false);
        }
        // Hover the marker; AllowWhenDisabled must let the tooltip fire even though the item is
        // inside a disabled block. The production guard uses ImGuiHoveredFlags_DelayShort, whose
        // timer only advances with real simulation time — Yield() alone is skipped in the engine's
        // Fast mode, so use SleepNoSkip to accumulate past the ~0.15s delay.
        ctx->MouseMove(s->markerId);
        ctx->SleepNoSkip(0.30f, 1.0f / 60.0f);
        bool submitted = false;
        for (int i = 0; i < 10 && !submitted; ++i) {
            ctx->Yield();
            submitted = s->tooltipSubmittedThisFrame;
        }
        if (!submitted) {
            ctx->LogError("no tooltip on hover inside BeginDisabled — AllowWhenDisabled hover flag missing");
            IM_CHECK(false);
        }

        // Restore so the shared g_state doesn't leak the disabled render into the other variants.
        s->renderInDisabledBlock = false;
        ctx->Yield();
    };
}

// Variant 4 — without the Font Awesome atlas the marker draws "(?)" instead of a missing-glyph box, and help
// still works. The glyph is painted, not submitted, so its size on the marker's item is what tells them apart.
void RegisterFallbackGlyphTest(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "HelpMarker", "NoIconFont_DrawsTextGlyphAndKeepsHelp");
    t->UserData = &g_state;
    t->GuiFunc = HelpMarkerGuiFunc;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<HelpMarkerFocusState*>(ctx->Test->UserData);
        s->useRealMarker = true;
        s->renderInDisabledBlock = false;
        const bool before = SmatchetAreFaIconsLoaded();
        for (const bool icons : {true, false}) {
            SmatchetSetFaIconsLoadedForTests(icons);
            ResetHelpMarkerStateAndSettle(ctx, s);
            const ImVec2 glyph = ImGui::CalcTextSize(icons ? ICON_FA_CIRCLE_QUESTION : "(?)");
            const ImVec2 drawn = ctx->ItemInfo(s->markerId).RectFull.GetSize();
            IM_CHECK_NO_RET(ImFabs(drawn.x - glyph.x) < 0.5f && ImFabs(drawn.y - glyph.y) < 0.5f);
        }
        FocusMarkerViaKeyboard(ctx, s->markerId);
        IM_CHECK_NO_RET(s->tooltipSubmittedThisFrame);
        SmatchetSetFaIconsLoadedForTests(before);
        // The two glyphs must differ in size, or the checks above prove nothing.
        IM_CHECK_NO_RET(ImGui::CalcTextSize(ICON_FA_CIRCLE_QUESTION).x != ImGui::CalcTextSize("(?)").x);
    };
}

void RegisterTests(ImGuiTestEngine* engine) {
    RegisterKeyboardFocusRealMarkerTest(engine);
    RegisterPreFixReplicaTest(engine);
    RegisterHoverInsideDisabledBlockTest(engine);
    RegisterFallbackGlyphTest(engine);
}

} // namespace

extern "C" void SmatchetRegisterHelpMarkerKeyboardFocusTests(ImGuiTestEngine* engine) { RegisterTests(engine); }

#endif // SMATCHET_BUILD_UI_TESTS
