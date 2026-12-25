// tracker_first_run_setup.test.cpp — bucket-E coverage for the Preferences
// Tracker tab's first-run setup surface (docs/plans/
// dev-onboarding-first-run-quickstart.md, slice 2).
//
// TWO things the pure bucket-A rig (tests/Core/TrackerSetupPure.test.cpp)
// cannot reach, because both live inside live ImGui frames:
//
//  1. DrawTrackerFirstRunExplainer (SmatchetPreferencesUi.cpp) — the warning-
//     coloured explainer drawn while TrackerSetupPure::NeedsSetup(d.cfg) reads
//     true. It PushStyleColor()s before the text and PopStyleColor()s after, and
//     early-returns BEFORE the push when setup is done. An imbalance in either
//     branch corrupts the ImGui style stack for every widget drawn after it. The
//     test ticks the Tracker tab body in BOTH states so the engine traps the
//     in-frame IM_ASSERT either way.
//
//  2. The verified-credential pin (UiDrawSession::trackerPrefsTestVerifiedFingerprint)
//     staleness contract — resetPreferencesWindowState must clear it when the
//     Preferences window closes. If it survived a close, reopening and pressing
//     Save & Sync would clear first-run read-only on a verdict that is no longer
//     on screen. This drives the REAL close path (drawPreferencesWindow's
//     show-gate), not a replica.
//
// APP-STATE-COUPLED, like preferences_tracker_switch.test.cpp: assertions read
// g_ui / config state rather than ImGui item labels. Two reasons — the docked
// Preferences window opens with a short content region in the headless app, so
// lower widgets clip out of the Test Engine item table (documented in
// funcsize_preferences_tabs.test.cpp), and the explainer is TextWrapped, which
// registers no addressable item ID at all.
//
//  3. Keyboard entry into the tab (docs/audits/INPUT_UX_AUDIT.md #72, #73): an
//     asked-for open puts the keyboard in the first blank credential field (or the
//     settings search box once the tracker is set up), a merely restored window
//     takes nothing, and a bare Enter in a credential field runs Test connection.
//
//  4. The shared text field (Ui/SmatchetInput.h, audit § 4.2, plan
//     docs/plans/input-ux-w2-text-field.md). Group "TextField": a self-contained probe
//     window draws the REAL SmatchetInput::Text / TextBuf / Multiline with the option set
//     the Preferences credential rows use, and pins the behaviours the audit asks for:
//     a click selects the value (#9), a long paste is kept whole (#2, #132), Esc reverts
//     and Enter / Tab / a click away commit and trim (§ 3), the caret stays for the next
//     entry after Enter (#4), a field that appears takes the caret (#5), and the multiline
//     keys (Enter newline, Ctrl+Enter submit, first Esc leaves the field). In the real
//     Preferences window, the Email row trims on Enter and reverts on Esc.
//
//  5. Save & Sync's work gate (audit #75): it has work only while a page holds a staged edit or a
//     verified pin, Ctrl+S with nothing staged starts no sync, and a save that changes no tracker
//     field commits without a backend re-sync. Plus the bounded number box (#84) in "TextField".
//
//  6. First-run setup end to end (group "JiraDeterministic", fixture boot only): a green probe,
//     the save it allows and the read-only unlock.
//
// 1-5: no backend, no network, no fixture env: the explainer reads only d.cfg and the
// pin is set/cleared by UI-thread code. Registered under its own group so
// scripts/dev/test-ui-tracker-first-run-setup.sh can filter it.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "ConfigManager.h"
#include "FakeNetworkSwitch.h"
#include "FakeTrackerClient.h" // the fixture boot's tracker
#include "ITrackerBackend.h"
#include "DictationInsertionRouter.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "TrackerSetupPure.h"
#include "Ui/SmatchetDialogScope.h" // the dialog contract (piece 4.1) the field must work inside
#include "Ui/SmatchetInput.h"       // the shared text field under test
#include "Ui/SmatchetSecretInput.h" // SmatchetTextInputCommittedWithEnter — the real Enter-commit signal
// Private companion header of the Preferences split TUs, not on this target's include path.
#include "../../Source/Core/src/Ui/SmatchetPreferencesUi_detail.h" // DrawCommentTemplateBodyField

#include "prefs_test_fixture.h" // OpenPreferences, ArmPreferencesFrame, YieldUntil, WindowIsLive
#include "ui_test_skip.h"       // SmatchetUiTestIsHeadlessSoftwareGl

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName — the proven real-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using prefs_test::OpenPreferences;
using prefs_test::WindowIsLive;
using prefs_test::YieldUntil;

// Tracker is the default PreferencesCategory, so it is selected on open with no
// click needed, and the dispatch switch draws its body every frame the window
// is live — observing the category is the "the body is ticking" signal.
bool TrackerTabBodyRan() { return g_ui.preferencesCategory == PreferencesCategory::Tracker; }

// Set while a test resolves a widget in the Tracker body (prefs_test_fixture.h, trap 1).
bool g_keepTrackerBodyLive = false;

void KeepTrackerBodyLive() {
    if (g_keepTrackerBodyLive) {
        prefs_test::ArmPreferencesFrame();
    }
}

// The engine's `**/label` wildcard does not resolve into the PrefsBody child window, so build the
// id the draw code uses: PrefsBody seeds the stack, PrefsSection pushes the section id and each
// widget hashes its label under that. 0 while the body has not been drawn.
ImGuiID TrackerBackendSectionItemId(const char* label) {
    const ImGuiContext* g = ImGui::GetCurrentContext();
    for (int i = 0; i < g->Windows.Size; ++i) {
        const ImGuiWindow* win = g->Windows[i];
        if (std::strstr(win->Name, "PrefsBody") != nullptr) {
            return ImHashStr(label, 0, ImHashStr("tracker.backend", 0, win->ID));
        }
    }
    return 0;
}

ImGuiID TrackerTestConnectionButtonId() {
    return TrackerBackendSectionItemId(SmatchetLocalization::T("prefs.tracker.test.button", "Test connection"));
}

// A credential text row. `sourceLabel` is the English label the draw code passes; the localized
// InputText wrapper turns it into the submitted label the same way.
ImGuiID TrackerCredentialFieldId(const char* sourceLabel) {
    return TrackerBackendSectionItemId(SmatchetLocalization::LabelFromSource(sourceLabel));
}

// The settings search box, the first widget of the Preferences window itself.
ImGuiID PrefsSearchBoxId() {
    const ImGuiWindow* win = ImGui::FindWindowByName("Preferences");
    return win != nullptr ? ImHashStr(SmatchetLocalization::LabelFromSource("##PrefsSearch"), 0, win->ID) : 0;
}

// Closes Preferences through the real close gate and waits for resetPreferencesWindowState, so
// the next open is a fresh open edge. Sets the reachability latch first: without it the first-run
// lock re-opens the window on every frame. The staged buffers must still match cfg, or the gate
// raises the unsaved-changes modal instead of closing.
bool ClosePreferences(ImGuiTestContext* ctx) {
    g_ui.cfg.BackendHasBeenReachable = true;
    g_ui.showPreferences = false;
    return YieldUntil(ctx, [] { return !g_ui.showPreferences && !g_ui.preferencesBuffersLoaded; });
}

// Blank Jira credentials: with the reachability latch set, NeedsSetup still reads true (a
// required field is blank) and the first blank field is Domain.
void BlankJiraCredentials(TrackerConfig& cfg) {
    cfg.TrackerType = "Jira";
    cfg.JiraBackends.clear();
    cfg.Domain.clear();
    cfg.Email.clear();
    cfg.ApiToken.clear();
}

// Shared teardown for the open-focus tests: release any text field still being edited, undo
// what the test typed, close through the gate while the buffers still match the test's cfg, and
// only then put the original cfg back (restoring first would re-arm the first-run lock, or make
// the buffers read dirty). Every caller clears JiraBackends, so cfg.Domain is what the Domain
// buffer was loaded from.
void CloseAndRestore(ImGuiTestContext* ctx, const TrackerConfig& cfgBackup, PreferencesCategory categoryBackup) {
    g_keepTrackerBodyLive = false;
    ImGui::ClearActiveID();
    ctx->Yield();
    g_ui.prefsSearchBuf[0] = '\0';
    std::snprintf(g_ui.domainBuf, sizeof(g_ui.domainBuf), "%s", g_ui.cfg.Domain.c_str());
    // A buffer left differing from cfg would raise the unsaved-changes modal here instead of
    // closing, and leave it up for every test that follows.
    const bool closedClean = ClosePreferences(ctx);
    IM_CHECK_NO_RET(closedClean);
    g_ui.cfg = cfgBackup;
    g_ui.preferencesCategory = categoryBackup;
}

// A config the credential-completeness half of NeedsSetup is satisfied by, so
// BackendHasBeenReachable alone decides the predicate.
void FillJiraCredentials(TrackerConfig& cfg) {
    cfg.TrackerType = "Jira";
    cfg.Domain = "example.invalid";
    cfg.Email = "ui-test@example.com";
    cfg.ApiToken = "ui-test-token";
}

} // namespace

// ---------------------------------------------------------------------------
// TrackerFirstRun_ExplainerBranchesRenderInBothStates
// Ticks the Tracker tab body with NeedsSetup true (explainer drawn: push text
// colour, two TextWrapped lines, separator, pop) and then false (early return
// before the push). Restores the original config before closing so the buffers
// still match cfg and the unsaved-edits close guard does not fire.
// ---------------------------------------------------------------------------
static void RegisterExplainerBranches(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "ExplainerBranchesRenderInBothStates");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        const TrackerConfig cfgBackup = g_ui.cfg;

        const bool prefsLive = OpenPreferences(ctx);
        IM_CHECK_NO_RET(prefsLive);
        if (!prefsLive) {
            g_ui.cfg = cfgBackup;
            g_ui.showPreferences = false;
            return;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return TrackerTabBodyRan(); }));

        // Branch 1 — still being set up. The reachability latch alone forces the
        // predicate true, so this holds no matter what credentials the host
        // config carries.
        g_ui.cfg.BackendHasBeenReachable = false;
        IM_CHECK_NO_RET(TrackerSetupPure::NeedsSetup(g_ui.cfg));
        for (int i = 0; i < 5; ++i) {
            ctx->Yield(); // explainer path: PushStyleColor .. PopStyleColor
        }
        IM_CHECK_NO_RET(TrackerTabBodyRan());

        // Branch 2 — setup complete. The explainer early-returns before touching
        // the style stack; the rest of the tab must draw identically.
        FillJiraCredentials(g_ui.cfg);
        g_ui.cfg.BackendHasBeenReachable = true;
        IM_CHECK_NO_RET(!TrackerSetupPure::NeedsSetup(g_ui.cfg));
        for (int i = 0; i < 5; ++i) {
            ctx->Yield(); // early-return path
        }
        IM_CHECK_NO_RET(TrackerTabBodyRan());

        // Restore BEFORE closing: the staged text buffers were loaded from the
        // original cfg, and closing with buffers that differ opens the unsaved-
        // tracker-changes guard modal instead of resetting the window state.
        g_ui.cfg = cfgBackup;
        g_ui.showPreferences = false;
        ctx->Yield();
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_VerifiedPinClearsOnWindowClose
// A green "Test connection" verdict pins the fingerprint of the exact
// credentials it probed. Closing Preferences must drop that pin — a verdict
// that is no longer on screen must not unlock first-run read-only on a later
// Save & Sync.
// ---------------------------------------------------------------------------
static void RegisterVerifiedPinClearsOnClose(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "VerifiedPinClearsOnWindowClose");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        if (SmatchetUiTestIsHeadlessSoftwareGl()) {
            // Under llvmpipe the Preferences close path never drops the pin within
            // the yield budget (deterministic on every CI run; passes on real GL).
            ctx->LogInfo("SKIP: render/timing-dependent under headless software GL (see ui_test_skip.h)");
            return;
        }

        const bool prefsLive = OpenPreferences(ctx);
        IM_CHECK_NO_RET(prefsLive);
        if (!prefsLive) {
            g_ui.showPreferences = false;
            return;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return TrackerTabBodyRan(); }));

        // Stand in for a completed green probe. The value only has to be
        // non-empty — Save & Sync compares it to a freshly computed digest, so
        // any surviving pin is a bug regardless of what it holds.
        g_ui.trackerPrefsTestVerifiedFingerprint = "deadbeefdeadbeef";
        ctx->Yield();
        IM_CHECK_NO_RET(!g_ui.trackerPrefsTestVerifiedFingerprint.empty());

        // No credential buffer was touched, so the close gate takes the plain
        // resetPreferencesWindowState path rather than the guard modal. The reachability
        // latch has to be set for the close to go through at all: on a fresh profile the
        // first-run lock puts the window back on every frame.
        const bool reachableBackup = g_ui.cfg.BackendHasBeenReachable;
        g_ui.cfg.BackendHasBeenReachable = true;
        g_ui.showPreferences = false;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.trackerPrefsTestVerifiedFingerprint.empty(); }));
        g_ui.cfg.BackendHasBeenReachable = reachableBackup;
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_TestConnectionClickKeepsDisabledStackBalanced
// Crash regression: DrawTrackerTestConnection re-read d.trackerPrefsTestInFlight
// for its EndDisabled() AFTER the click had set it true, popping a disabled scope
// it never pushed — IM_ASSERT "Calling EndDisabled() too many times!" aborted the
// app on the first "Test connection" click. Activating the REAL button exercises the
// exact frame; a regression trips the in-frame IM_ASSERT.
// ---------------------------------------------------------------------------
static void RegisterTestConnectionClickBalanced(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "TestConnectionClickKeepsDisabledStackBalanced");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        // Test connection waits for the required fields (audit #76), so give it a Jira site that never
        // resolves (reserved .invalid TLD) and a token. Set on cfg before the open, so the buffers
        // load them and the close below raises no unsaved-changes modal.
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }
        BlankJiraCredentials(g_ui.cfg);
        g_ui.cfg.Domain = "probe.invalid";
        g_ui.cfg.ApiToken = "ui-test-token";
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        g_keepTrackerBodyLive = true;
        const bool prefsLive = OpenPreferences(ctx) && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
        IM_CHECK_NO_RET(prefsLive);
        if (!prefsLive) {
            CloseAndRestore(ctx, cfgBackup, categoryBackup);
            return;
        }
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return TrackerTabBodyRan(); }));
        IM_CHECK_NO_RET(!g_ui.trackerPrefsTestInFlight);

        // The activation frame flips trackerPrefsTestInFlight false -> true between the
        // BeginDisabled and EndDisabled decisions — the crashing transition. Nav-activate,
        // not ItemClick: the body sits in a dock node the engine cannot move to clear a
        // mouse path, and Button() returns true for a nav activation exactly as for a click.
        const ImGuiTestRef buttonRef(TrackerTestConnectionButtonId());
        IM_CHECK_NO_RET(buttonRef.ID != 0);
        // Opening Preferences puts the keyboard in a text field (the first blank credential, or
        // the search box). A text field that is being edited keeps the activation key for
        // itself, so release it first — what a user does by pressing Tab or clicking away.
        ImGui::ClearActiveID();
        ctx->Yield();
        const int genBefore = g_ui.trackerPrefsTestGen;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        ctx->ItemNavActivate(buttonRef);
        YieldUntil(ctx, [genBefore] { return g_ui.trackerPrefsTestGen != genBefore; }, 30);
        IM_CHECK_NO_RET(g_ui.trackerPrefsTestGen == genBefore + 1); // the activation reached the handler

        // Let the throwaway probe settle so no verdict lands after the window closes;
        // a probe that outlives the budget is dropped by the close path's gen bump.
        YieldUntil(ctx, [] { return !g_ui.trackerPrefsTestInFlight; }, 600);
        CloseAndRestore(ctx, cfgBackup, categoryBackup);
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_OpenFocusesBlankCredentialAndEnterRunsTest
// Opening Preferences while the tracker still needs setting up puts the keyboard in the first
// blank credential field, so the user can type without clicking. Enter in a credential field
// then runs Test connection. Both used to need the mouse: nothing took focus on open, and Enter
// in the fields did nothing.
// ---------------------------------------------------------------------------
static void RegisterOpenFocusesBlankCredential(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "OpenFocusesBlankCredentialAndEnterRunsTest");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }

        BlankJiraCredentials(g_ui.cfg);
        g_ui.cfg.ApiToken = "ui-test-token"; // Domain stays the first (and only) blank required field
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        g_ui.prefsSearchBuf[0] = '\0';
        g_keepTrackerBodyLive = true;
        const bool opened = OpenPreferences(ctx) && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
        IM_CHECK_NO_RET(opened);

        // No click: the open itself must have activated the Domain field.
        const bool domainFocused = YieldUntil(
            ctx,
            [] {
                const ImGuiID domainId = TrackerCredentialFieldId("Domain");
                return domainId != 0 && ImGui::GetActiveID() == domainId;
            },
            60);
        IM_CHECK_NO_RET(domainFocused);
        if (domainFocused) {
            ctx->KeyChars("zq");
            ctx->Yield();
            IM_CHECK_NO_RET(std::strcmp(g_ui.domainBuf, "zq") == 0); // typed keys land in the field

            // Blank it again: with a required field empty, Enter runs no probe (audit #76: a probe
            // of a blank field only fails with a transport message that does not name the field).
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyPress(ImGuiKey_Delete);
            ctx->Yield();
            IM_CHECK_NO_RET(g_ui.domainBuf[0] == '\0');
            const int genBlank = g_ui.trackerPrefsTestGen;
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(5);
            IM_CHECK_NO_RET(g_ui.trackerPrefsTestGen == genBlank);

            // Filled, Enter runs exactly one probe. The reserved .invalid TLD never resolves.
            ctx->ItemClick(ImGuiTestRef(TrackerCredentialFieldId("Domain")));
            ctx->Yield();
            ctx->KeyChars("probe.invalid");
            ctx->Yield();
            IM_CHECK_NO_RET(std::strcmp(g_ui.domainBuf, "probe.invalid") == 0);
            const int genBefore = g_ui.trackerPrefsTestGen;
            ctx->KeyPress(ImGuiKey_Enter);
            YieldUntil(ctx, [genBefore] { return g_ui.trackerPrefsTestGen != genBefore; }, 30);
            IM_CHECK_NO_RET(g_ui.trackerPrefsTestGen == genBefore + 1); // Enter ran exactly one probe
            YieldUntil(ctx, [] { return !g_ui.trackerPrefsTestInFlight; }, 600);
        }

        CloseAndRestore(ctx, cfgBackup, categoryBackup);
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_OpenFocusesSearchBoxOnceSetUp
// With the tracker set up there is no blank credential to fill, so an explicit open puts the
// keyboard in the settings search box: typing narrows the settings straight away.
// ---------------------------------------------------------------------------
static void RegisterOpenFocusesSearchBox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "OpenFocusesSearchBoxOnceSetUp");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }

        g_ui.cfg.JiraBackends.clear();
        FillJiraCredentials(g_ui.cfg);
        IM_CHECK_NO_RET(!TrackerSetupPure::NeedsSetup(g_ui.cfg));
        // The Tracker page is showing, so a blank credential WOULD be the target; none is blank.
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        g_ui.prefsSearchBuf[0] = '\0';
        g_keepTrackerBodyLive = true;
        const bool opened = OpenPreferences(ctx) && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
        IM_CHECK_NO_RET(opened);

        const bool searchFocused = YieldUntil(
            ctx,
            [] {
                const ImGuiID searchId = PrefsSearchBoxId();
                return searchId != 0 && ImGui::GetActiveID() == searchId;
            },
            60);
        IM_CHECK_NO_RET(searchFocused);
        if (searchFocused) {
            ctx->KeyChars("zzqq");
            ctx->Yield();
            IM_CHECK_NO_RET(std::strcmp(g_ui.prefsSearchBuf, "zzqq") == 0);
        }

        CloseAndRestore(ctx, cfgBackup, categoryBackup);
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_RestoredOpenLeavesKeyboardAlone
// A Preferences window that is merely shown — restored with the saved layout at startup, with no
// one asking for it — must not take the keyboard: the user's first keys belong to the grid.
// ---------------------------------------------------------------------------
static void RegisterRestoredOpenLeavesKeyboardAlone(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "RestoredOpenLeavesKeyboardAlone");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }

        // Set up, so an ASKED-FOR open would focus the search box (the sibling test above).
        g_ui.cfg.JiraBackends.clear();
        FillJiraCredentials(g_ui.cfg);
        g_ui.prefsSearchBuf[0] = '\0';
        ImGui::ClearActiveID();
        g_ui.requestPreferencesFocus = false;
        g_ui.showPreferences = true; // shown, not requested: what the startup layout restore does

        const bool drawn = YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; }, 120);
        if (!drawn) {
            // Docked behind a sibling tab with nothing selecting it: the body never draws, so
            // there is no open edge to observe on this host.
            ctx->LogInfo("SKIP: the restored Preferences tab never became visible on this host");
        } else {
            // Nothing in the window may activate: not the search box, and not a credential field
            // either. Scoped to the Preferences window, so an unrelated active item elsewhere in
            // the app is not read as a steal.
            bool prefsTookKeyboard = false;
            for (int i = 0; i < 10; ++i) {
                ctx->Yield();
                const ImGuiContext& g = *GImGui;
                const ImGuiWindow* prefs = ImGui::FindWindowByName("Preferences");
                prefsTookKeyboard = prefsTookKeyboard || (g.ActiveId != 0 && g.ActiveIdWindow != nullptr &&
                                                          prefs != nullptr && g.ActiveIdWindow->RootWindow == prefs);
            }
            IM_CHECK_NO_RET(!prefsTookKeyboard);
        }

        CloseAndRestore(ctx, cfgBackup, categoryBackup);
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_CredentialEnterCommit_BareEnterOnly
// Drives the REAL Enter-commit signal the credential rows feed into Test connection, in a
// self-contained window (the docked Preferences body clips its lower rows out of the engine's
// item table). Only a bare Enter is a commit: Enter with Ctrl, Shift or Alt held also deactivates
// a single-line input, and so do Esc and clicking away, but none of them may start a probe.
// ---------------------------------------------------------------------------
namespace {

struct EnterProbeState {
    char plain[64];
    char secret[64];
    int plainEnters;
    int secretEnters;
};

EnterProbeState g_enterProbe;

} // namespace

static void RegisterCredentialEnterCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "CredentialEnterCommit_BareEnterOnly");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) {
        ImGui::SetNextWindowSize(ImVec2(520, 140), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::CredentialEnter", nullptr,
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
            ImGui::InputText("##PlainProbe", g_enterProbe.plain, sizeof(g_enterProbe.plain));
            if (SmatchetTextInputCommittedWithEnter()) {
                ++g_enterProbe.plainEnters;
            }
            bool secretEnter = false;
            SmatchetSecretInputText("##SecretProbe", g_enterProbe.secret, sizeof(g_enterProbe.secret), nullptr,
                                    &secretEnter);
            if (secretEnter) {
                ++g_enterProbe.secretEnters;
            }
            ImGui::Button("Sink##CredentialEnter"); // focus target: click to leave a field
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_enterProbe = EnterProbeState{};
        ctx->SetRef("SmatchetTest::CredentialEnter");
        ctx->Yield(2);

        ctx->ItemClick("##SecretProbe");
        ctx->KeyChars("abc");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        IM_CHECK_EQ(g_enterProbe.secretEnters, 1);
        IM_CHECK_STR_EQ(g_enterProbe.secret, "abc"); // the commit keeps the typed value
        IM_CHECK_EQ(g_enterProbe.plainEnters, 0);    // reported for the field that was committed only

        ctx->ItemClick("##SecretProbe");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield();
        ctx->ItemClick("##SecretProbe");
        ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_Enter);
        ctx->Yield();
        ctx->ItemClick("##SecretProbe");
        ctx->KeyPress(ImGuiMod_Alt | ImGuiKey_Enter);
        ctx->Yield();
        ctx->ItemClick("##SecretProbe");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield();
        ctx->ItemClick("##SecretProbe");
        ctx->ItemClick("Sink##CredentialEnter");
        ctx->Yield();
        IM_CHECK_EQ(g_enterProbe.secretEnters, 1); // none of those is a commit

        ctx->ItemClick("##SecretProbe");
        ctx->KeyPress(ImGuiKey_KeypadEnter);
        ctx->Yield();
        IM_CHECK_EQ(g_enterProbe.secretEnters, 2);

        ctx->ItemClick("##PlainProbe");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        IM_CHECK_EQ(g_enterProbe.plainEnters, 1);
        IM_CHECK_EQ(g_enterProbe.secretEnters, 2);
    };
}

// ---------------------------------------------------------------------------
// Group "TextField" — the shared text field in a self-contained probe window.
//
// The probe draws the production widgets (SmatchetInput::Text / TextBuf / Multiline) with the
// same option sets the Preferences rows use, so a regression in the widget fails here without
// needing a live Preferences body (whose lower rows clip out of the engine's item table).
// ---------------------------------------------------------------------------
namespace {

struct TextFieldProbe {
    std::string str;      // Text: replace-the-value field (selectAllOnFocus + trimOnCommit)
    char buf[16] = {};    // TextBuf: the fixed-buffer variant the Preferences rows use
    std::string add;      // Text: add-another field (refocusAfterEnter)
    std::string focusVal; // Text: focusOnAppear field, drawn only while showFocusField
    std::string composer; // Multiline
    bool showFocusField = false;
    int strCommits = 0;
    int strEnters = 0;
    int strReverts = 0;
    int bufCommits = 0;
    int mlSubmits = 0;
    int mlLeft = 0;
    int addEdits = 0;
    int mlEdits = 0;
    std::vector<std::string> addLog; // each value Enter added
};

TextFieldProbe g_textProbe;

void DrawTextFieldProbe() {
    TextFieldProbe& p = g_textProbe;
    ImGui::SetNextWindowSize(ImVec2(520, 320), ImGuiCond_Appearing);
    if (!ImGui::Begin("SmatchetTest::TextField", nullptr,
                      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::End();
        return;
    }
    // The Preferences credential rows' option set (CredentialInputText).
    SmatchetInput::TextOptions replaceOpts;
    replaceOpts.hint = "e.g. value";
    replaceOpts.selectAllOnFocus = true;
    replaceOpts.trimOnCommit = true;

    const SmatchetInput::TextResult str = SmatchetInput::Text("##StrField", p.str, replaceOpts);
    p.strCommits += str.committed ? 1 : 0;
    p.strEnters += str.enterCommitted ? 1 : 0;
    p.strReverts += str.reverted ? 1 : 0;

    const SmatchetInput::TextResult buf = SmatchetInput::TextBuf("##BufField", p.buf, sizeof(p.buf), replaceOpts);
    p.bufCommits += buf.committed ? 1 : 0;

    SmatchetInput::TextOptions addOpts;
    addOpts.refocusAfterEnter = true;
    const SmatchetInput::TextResult add = SmatchetInput::Text("##AddField", p.add, addOpts);
    p.addEdits += add.edited ? 1 : 0;
    if (add.enterCommitted) {
        p.addLog.push_back(p.add);
        p.add.clear();
    }

    if (p.showFocusField) {
        SmatchetInput::TextOptions focusOpts;
        focusOpts.focusOnAppear = true;
        SmatchetInput::Text("##FocusField", p.focusVal, focusOpts);
    }

    SmatchetInput::MultilineOptions mlOpts;
    mlOpts.hint = "Ctrl+Enter to send";
    const SmatchetInput::MultilineResult ml =
        SmatchetInput::Multiline("##Composer", p.composer, ImVec2(300, 60), mlOpts);
    p.mlSubmits += ml.submitted ? 1 : 0;
    p.mlLeft += ml.leftField ? 1 : 0;
    p.mlEdits += ml.edited ? 1 : 0;

    ImGui::Button("Sink##TextField"); // click target that takes the keyboard away from a field
    ImGui::End();
}

// Opens the probe window and focuses it (the focus-on-appear rule only takes the caret in the
// focused window).
void BeginTextFieldProbe(ImGuiTestContext* ctx) {
    g_textProbe = TextFieldProbe{};
    ctx->SetRef("SmatchetTest::TextField");
    ctx->Yield(2);
    // By window id: a name passed to WindowFocus is resolved relative to the ref set above and would
    // not find this window.
    const ImGuiWindow* probe = ImGui::FindWindowByName("SmatchetTest::TextField");
    IM_CHECK_NO_RET(probe != nullptr);
    if (probe != nullptr) {
        ctx->WindowFocus(probe->ID);
    }
    ctx->Yield();
}

} // namespace

// A click into a field that holds a value selects it, so the first thing typed replaces it (#9).
static void RegisterTextFieldClickSelectsAndReplaces(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "ClickSelectsValueSoTypingReplacesIt");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        g_textProbe.str = "old value";
        std::snprintf(g_textProbe.buf, sizeof(g_textProbe.buf), "%s", "seed");
        ctx->Yield();

        ctx->ItemClick("##StrField");
        ctx->KeyChars("new");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "new"); // replaced, not "old valuenew"

        ctx->ItemClick("##BufField"); // the fixed-buffer variant selects too
        ctx->KeyChars("ab");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.buf, "ab");
    };
}

// A paste far past any old fixed buffer is kept whole in a std::string field (#2, #132), and a
// fixed-buffer field stays bounded and NUL-terminated rather than overflowing.
static void RegisterTextFieldLongPasteIsKept(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "LongPasteIsKeptInStringFieldAndBoundedInBuffer");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        const std::string longText(600, 'A'); // past the old 512 B grid / 260 B path buffers
        ImGui::SetClipboardText(longText.c_str());

        ctx->ItemClick("##StrField");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        IM_CHECK_EQ(static_cast<int>(g_textProbe.str.size()), 600); // nothing clipped
        IM_CHECK(g_textProbe.str == longText);

        ctx->ItemClick("##BufField");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        const std::size_t bufLen = std::strlen(g_textProbe.buf);
        IM_CHECK(bufLen <= sizeof(g_textProbe.buf) - 1u); // ImGui bounds it; still NUL-terminated
        IM_CHECK_EQ(g_textProbe.buf[sizeof(g_textProbe.buf) - 1], '\0');
        IM_CHECK_EQ(static_cast<int>(bufLen), static_cast<int>(sizeof(g_textProbe.buf) - 1u));
    };
}

// How an edit ends (§ 3 single-line row): Esc reverts; Enter, Ctrl+Enter, Tab and a click away
// commit; only a bare Enter is the field's Enter; a commit trims.
static void RegisterTextFieldEnterEscCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "EscRevertsAndEnterTabClickAwayCommitAndTrim");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        g_textProbe.str = "keep";
        ctx->Yield();

        // Esc: back to the value the field had when it was activated; nothing committed.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("X");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "X");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "keep");
        IM_CHECK_EQ(g_textProbe.strReverts, 1);
        IM_CHECK_EQ(g_textProbe.strCommits, 0);

        // Bare Enter: committed, the field's Enter, and the edge whitespace is dropped.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("  Y  ");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "Y");
        IM_CHECK_EQ(g_textProbe.strCommits, 1);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // A click elsewhere commits too, but it is not the field's Enter.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("Z");
        ctx->ItemClick("Sink##TextField");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "Z");
        IM_CHECK_EQ(g_textProbe.strCommits, 2);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // Ctrl+Enter commits and stays the dialog's Save key: not the field's Enter.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("W");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "W");
        IM_CHECK_EQ(g_textProbe.strCommits, 3);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // Tab commits too and moves on to the next field: not the field's Enter either.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("  V  ");
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "V"); // committed and trimmed
        IM_CHECK_EQ(g_textProbe.strCommits, 4);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // The fixed-buffer variant trims on commit as well.
        ctx->ItemClick("##BufField");
        ctx->KeyChars("  k  ");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.buf, "k");
        IM_CHECK_EQ(g_textProbe.bufCommits, 1);
    };
}

// After a bare Enter in an add-another field the caret is still in it: the next entry needs no click (#4).
static void RegisterTextFieldRefocusAfterEnter(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "EnterKeepsTheCaretForTheNextEntry");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);

        ctx->ItemClick("##AddField");
        ctx->KeyChars("one");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        // No click: the keyboard is still in the field, so the second entry types straight in.
        ctx->KeyChars("two");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);

        IM_CHECK_EQ(static_cast<int>(g_textProbe.addLog.size()), 2);
        if (g_textProbe.addLog.size() == 2u) {
            IM_CHECK_STR_EQ(g_textProbe.addLog[0].c_str(), "one");
            IM_CHECK_STR_EQ(g_textProbe.addLog[1].c_str(), "two");
        }
    };
}

// A field that appears (a Rename swapped it in, a popup opened) takes the caret on its first
// frame, every time it appears, with no click (#5).
static void RegisterTextFieldFocusOnAppear(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "FieldThatAppearsTakesTheCaret");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        ImGui::ClearActiveID();
        ctx->Yield();

        g_textProbe.showFocusField = true;
        ctx->Yield(3);
        const ImGuiID focusId = ctx->ItemInfo("##FocusField", ImGuiTestOpFlags_NoError).ID;
        IM_CHECK(focusId != 0);
        IM_CHECK_EQ(ImGui::GetActiveID(), focusId);
        ctx->KeyChars("ab");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.focusVal.c_str(), "ab"); // typed with no click

        // Gone, then back: a new appearance takes the caret again.
        g_textProbe.showFocusField = false;
        ctx->Yield(3);
        ImGui::ClearActiveID();
        ctx->Yield();
        g_textProbe.showFocusField = true;
        ctx->Yield(3);
        IM_CHECK_EQ(ImGui::GetActiveID(), ctx->ItemInfo("##FocusField", ImGuiTestOpFlags_NoError).ID);

        // Staying drawn does not keep taking it back: click away and the caret stays away.
        ctx->ItemClick("Sink##TextField");
        ctx->Yield(3);
        IM_CHECK(ImGui::GetActiveID() != ctx->ItemInfo("##FocusField", ImGuiTestOpFlags_NoError).ID);
        g_textProbe.showFocusField = false;
        ctx->Yield(2);
    };
}

// § 3 multiline row: Enter types a newline, Ctrl+Enter submits, the first Esc leaves the field and
// keeps what was typed.
static void RegisterTextFieldMultilineKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "MultilineEnterNewlineCtrlEnterSubmitsEscKeepsText");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);

        ctx->ItemClick("##Composer");
        ctx->KeyChars("a");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->KeyChars("b");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), "a\nb"); // Enter typed a newline
        IM_CHECK_EQ(g_textProbe.mlSubmits, 0);

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_textProbe.mlSubmits, 1);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), "a\nb"); // no stray newline from the submit

        // The first Esc leaves the field and KEEPS the text (ImGui alone would revert the edit).
        ctx->ItemClick("##Composer");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End); // caret at the end whatever the line height is
        ctx->KeyChars("c");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_EQ(g_textProbe.mlLeft, 1);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), "a\nbc");
        IM_CHECK(ImGui::GetActiveID() != ctx->ItemInfo("##Composer", ImGuiTestOpFlags_NoError).ID);
    };
}

// The comment-template Body box of Preferences > Editing (#2503). The docked Preferences body clips its lower
// rows out of the engine's item table and the editor's selection is a function-static, so the probe hosts the
// same function the editor calls.
namespace {
struct TemplateBodyProbe {
    std::string body;
    int edits = 0; // frames the field reported a change: each one is copied to cfg and autosaved
};
TemplateBodyProbe g_templateBody;

void DrawTemplateBodyProbe() {
    ImGui::SetNextWindowSize(ImVec2(520, 160), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::TemplateBody", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (SmatchetPreferencesUiDetail::DrawCommentTemplateBodyField("##TemplateBody", g_templateBody.body)) {
            ++g_templateBody.edits;
        }
    }
    ImGui::End();
}
} // namespace

static void RegisterTextFieldTemplateBodyEscKeepsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "CommentTemplateBodyEscKeepsTypedText");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTemplateBodyProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_templateBody = TemplateBodyProbe{};
        g_templateBody.body = "Seed for {key}";
        ctx->SetRef("SmatchetTest::TemplateBody");
        ctx->Yield(2);
        const ImGuiWindow* probe = ImGui::FindWindowByName("SmatchetTest::TemplateBody");
        IM_CHECK_NO_RET(probe != nullptr);
        if (probe != nullptr) {
            ctx->WindowFocus(probe->ID);
        }
        ctx->Yield();

        ctx->ItemClick("##TemplateBody");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End); // caret at the end wherever the click landed
        ctx->KeyChars(" typed");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_templateBody.body.c_str(), "Seed for {key} typed");
        const int editsBeforeEsc = g_templateBody.edits;
        IM_CHECK(editsBeforeEsc > 0);

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_templateBody.body.c_str(), "Seed for {key} typed"); // kept, not reverted to the seed
        IM_CHECK_EQ(g_templateBody.edits, editsBeforeEsc);                    // Esc is not an edit: nothing to save
        IM_CHECK(ImGui::GetActiveID() != ctx->ItemInfo("##TemplateBody", ImGuiTestOpFlags_NoError).ID); // left the box
    };
}

// A text field inside a dialog scope (piece 4.1): DialogReadKeys takes the first Esc, leaves the field
// and keeps what was typed, before the field is drawn. ImGui then never runs its own revert, so the
// field must report a commit (trimmed, saved by a caller that saves on `committed`), not a revert.
namespace {

struct DialogFieldProbe {
    bool requestOpen = false;
    bool requestClose = false;
    std::string value;
    int commits = 0;
    int reverts = 0;
};

DialogFieldProbe g_dialogField;
smatchet::ui::DialogScopeState g_dialogFieldScope;

void DrawDialogFieldProbe() {
    DialogFieldProbe& p = g_dialogField;
    ImGui::SetNextWindowSize(ImVec2(420, 200), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::TextFieldDialogHost", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (p.requestOpen) {
            p.requestOpen = false;
            ImGui::OpenPopup("Probe dialog###TextFieldDialogProbe");
        }
        if (smatchet::ui::BeginDialog(g_dialogFieldScope, "Probe dialog###TextFieldDialogProbe", nullptr,
                                      ImGuiWindowFlags_NoSavedSettings)) {
            smatchet::ui::DialogReadKeys(g_dialogFieldScope, false); // typed text: the first Esc leaves the field
            smatchet::ui::DialogFocusHere(g_dialogFieldScope);
            SmatchetInput::TextOptions opts;
            opts.trimOnCommit = true;
            const SmatchetInput::TextResult r = SmatchetInput::Text("##DialogField", p.value, opts);
            p.commits += r.committed ? 1 : 0;
            p.reverts += r.reverted ? 1 : 0;
            if (p.requestClose) {
                p.requestClose = false;
                ImGui::CloseCurrentPopup();
            }
            smatchet::ui::EndDialog(g_dialogFieldScope);
        }
    }
    ImGui::End();
}

} // namespace

#if defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper
// Dictated text lands at the end of the std::string field that has the caret, while it is being edited, and typing
// goes on after it. The other fields stay as they are.
static void RegisterTextFieldTakesDictation(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "StringFieldsTakeDictation");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        // Longer than the string's first capacity, so the value has to move its storage.
        const std::string spoken = " and a dictated sentence that is longer than any small string buffer";
        const auto dictate = [ctx](const std::string& text) {
            g_dictationRouter.InsertIntoFocusedInputText(text, ImGui::GetActiveID());
            ctx->Yield(2);
        };
        ctx->ItemClick("##AddField");
        ctx->KeyChars("typed");
        ctx->Yield();
        g_textProbe.addEdits = 0;
        dictate(spoken);
        IM_CHECK_EQ(g_textProbe.addEdits, 1); // callers save on `edited`
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), ("typed" + spoken).c_str());
        ctx->KeyChars("!");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), ("typed" + spoken + "!").c_str());

        ctx->ItemClick("##Composer");
        ctx->KeyChars("line");
        ctx->Yield();
        g_textProbe.mlEdits = 0;
        dictate(spoken);
        IM_CHECK_EQ(g_textProbe.mlEdits, 1);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), ("line" + spoken).c_str());
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), ("typed" + spoken + "!").c_str());

        // Dictated on the very frame Esc leaves the field: kept, with what was typed before it.
        ctx->ItemClick("##Composer");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->KeyChars("?");
        ctx->Yield();
        g_dictationRouter.InsertIntoFocusedInputText("late", ImGui::GetActiveID());
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), ("line" + spoken + "?late").c_str());

        ctx->ItemClick("Sink##TextField"); // no field has the caret: the text goes nowhere, now or later
        ctx->Yield();
        dictate("lost");
        ctx->ItemClick("##Composer");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), ("line" + spoken + "?late").c_str());
    };
}
#endif

static void RegisterTextFieldInsideDialogScope(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "EscTakenByTheDialogScopeKeepsTextAndReportsCommit");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawDialogFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_dialogField = DialogFieldProbe{};
        ctx->SetRef("SmatchetTest::TextFieldDialogHost");
        ctx->Yield(2);
        ImGui::ClearActiveID();
        g_dialogField.requestOpen = true;
        for (int i = 0; i < 30 && ImGui::GetCurrentContext()->OpenPopupStack.Size == 0; ++i) {
            ctx->Yield();
        }
        ctx->Yield(3);
        // The dialog's own opening focus put the caret in the field: no click.
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        IM_CHECK(g.ActiveId != 0 && ImGui::GetInputTextState(g.ActiveId) != nullptr);

        ctx->KeyChars("  hi  ");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(g_dialogField.value.c_str(), "hi"); // kept, and trimmed as the edit ended
        IM_CHECK_EQ(g_dialogField.commits, 1);
        IM_CHECK_EQ(g_dialogField.reverts, 0);
        IM_CHECK(g.OpenPopupStack.Size > 0); // the first Esc only left the field; the dialog stays

        g_dialogField.requestClose = true;
        ctx->Yield(3);
        IM_CHECK_EQ(g.OpenPopupStack.Size, 0);
    };
}

// The shared text field in the REAL Preferences window: the Email row (a Jira credential row, drawn
// through CredentialInputText) reverts on Esc and trims on Enter. Both tests open Preferences with only
// Email blank, so the open puts the caret straight in it: no click, no Tab.
namespace {

// Opens Preferences on the Jira tab with the caret in the Email row. Domain is filled, so Email is the
// first blank credential and the open itself puts the caret there (no Tab, no click). The token is filled
// too: Test connection waits for every required field (audit #76), and Email is not one. The probe (run by
// Enter) cannot reach a real server: the host is on the reserved .invalid TLD, which never resolves. False
// (with the checks already recorded) when a step did not land; the caller then still runs CloseAndRestore.
bool OpenPreferencesAtEmail(ImGuiTestContext* ctx) {
    BlankJiraCredentials(g_ui.cfg);
    g_ui.cfg.Domain = "probe.invalid";
    g_ui.cfg.ApiToken = "ui-test-token";
    // With every required field filled, only a never-reached backend keeps NeedsSetup (and so the open's
    // caret placement) on; CloseAndRestore latches reachability again before it closes.
    g_ui.cfg.BackendHasBeenReachable = false;
    g_ui.preferencesCategory = PreferencesCategory::Tracker;
    g_ui.prefsSearchBuf[0] = '\0';
    g_keepTrackerBodyLive = true;
    const bool opened = OpenPreferences(ctx) && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
    IM_CHECK_RETV(opened, false);
    const bool emailFocused = YieldUntil(
        ctx,
        [] {
            const ImGuiID emailId = TrackerCredentialFieldId("Email");
            return emailId != 0 && ImGui::GetActiveID() == emailId;
        },
        60);
    IM_CHECK_RETV(emailFocused, false);
    return true;
}

// Registers one Email-row test; `body` runs with the caret already in Email.
template <typename Body> void RegisterEmailRowTest(ImGuiTestEngine* engine, const char* name, Body body) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", name);
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = body;
}

} // namespace

static void RegisterPreferencesEmailEscReverts(ImGuiTestEngine* engine) {
    RegisterEmailRowTest(engine, "PreferencesEmailRevertsOnEsc", [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }
        if (OpenPreferencesAtEmail(ctx)) {
            ctx->KeyChars("zz");
            ctx->Yield();
            IM_CHECK_NO_RET(std::strcmp(g_ui.emailBuf, "zz") == 0);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.emailBuf[0] == '\0'); // back to what the field held when it was activated
        }
        CloseAndRestore(ctx, cfgBackup, categoryBackup);
    });
}

static void RegisterPreferencesEmailEnterTrims(ImGuiTestEngine* engine) {
    RegisterEmailRowTest(engine, "PreferencesEmailTrimsOnEnterAndRunsTest", [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }
        if (OpenPreferencesAtEmail(ctx)) {
            ctx->KeyChars("  me@x.io  ");
            ctx->Yield();
            IM_CHECK_NO_RET(std::strcmp(g_ui.emailBuf, "  me@x.io  ") == 0); // untouched while typing
            const int genBefore = g_ui.trackerPrefsTestGen;
            ctx->KeyPress(ImGuiKey_Enter);
            YieldUntil(ctx, [genBefore] { return g_ui.trackerPrefsTestGen != genBefore; }, 30);
            IM_CHECK_NO_RET(std::strcmp(g_ui.emailBuf, "me@x.io") == 0); // trimmed as the edit ended
            IM_CHECK_NO_RET(g_ui.trackerPrefsTestGen == genBefore + 1);  // and Enter ran one probe
            YieldUntil(ctx, [] { return !g_ui.trackerPrefsTestInFlight; }, 600);
            g_ui.emailBuf[0] = '\0'; // match the blank cfg so closing raises no unsaved-changes modal
        }
        CloseAndRestore(ctx, cfgBackup, categoryBackup);
    });
}

// ---------------------------------------------------------------------------
// TextField_BoundedIntCommitsOnlyWhenTheEditEnds (audit #84)
// The number box the Preferences day/interval/limit settings use. A half-typed number never reaches
// the bound value; Enter commits it clamped to the range, and a step button commits at once.
// ---------------------------------------------------------------------------
namespace {

int g_boundedValue = 10;
int g_boundedChanges = 0;

void DrawBoundedIntProbe() {
    ImGui::SetNextWindowSize(ImVec2(420, 120), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::BoundedInt", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        g_boundedChanges += SmatchetInput::BoundedInt("##BoundedProbe", g_boundedValue, 1, 365, 1) ? 1 : 0;
        ImGui::Button("Sink##BoundedInt");
    }
    ImGui::End();
}

} // namespace

static void RegisterTextFieldBoundedInt(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "BoundedIntCommitsOnlyWhenTheEditEnds");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawBoundedIntProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_boundedValue = 10;
        g_boundedChanges = 0;
        ctx->SetRef("SmatchetTest::BoundedInt");
        ctx->Yield(2);

        // InputInt's text field takes the id of the label itself (it submits "" under PushID(label)).
        ctx->ItemClick("##BoundedProbe");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("999");
        ctx->Yield();
        IM_CHECK_EQ(g_boundedValue, 10); // still typing: nothing committed, nothing clamped
        IM_CHECK_EQ(g_boundedChanges, 0);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 365); // committed, clamped to the top of the range
        IM_CHECK_EQ(g_boundedChanges, 1);

        ctx->ItemClick("##BoundedProbe");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("0");
        ctx->ItemClick("Sink##BoundedInt"); // a click away ends the edit too
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 1); // clamped to the bottom

        ctx->ItemClick("##BoundedProbe/+");
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 2); // a step commits at once

        g_boundedValue = 50; // a change from outside shows while the box is idle
        ctx->Yield(2);
        ctx->ItemClick("##BoundedProbe/-");
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 49);
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_UndoneDomainEditAndReadOnlyToggleStageNothing (#2848, #2849)
// A Domain saved as a full URL is rewritten to its host once an edit is typed back: the same site, so nothing is
// staged. Read-only mode saves at once, so its toggle stages nothing either and its row says the change is saved.
// ---------------------------------------------------------------------------
static void RegisterUndoneEditStagesNothing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "UndoneDomainEditAndReadOnlyToggleStageNothing");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        using SmatchetPreferencesUiDetail::PrefsSaveAndSyncHasWork;
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        ConfigManager::InvalidateCache();
        const TrackerConfig diskBackup = ConfigManager::Load();
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }
        FillJiraCredentials(g_ui.cfg);
        g_ui.cfg.JiraBackends.clear();
        g_ui.cfg.Domain = "https://probe.invalid/";
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        g_ui.prefsSearchBuf[0] = '\0';
        g_keepTrackerBodyLive = true;
        const bool opened = OpenPreferences(ctx) && YieldUntil(ctx, [] {
                                return g_ui.preferencesBuffersLoaded && TrackerCredentialFieldId("Domain") != 0;
                            });
        IM_CHECK_NO_RET(opened);
        if (opened) {
            ctx->Yield(2);
            IM_CHECK_NO_RET(!PrefsSaveAndSyncHasWork(g_ui));
            ctx->ItemClick(TrackerCredentialFieldId("Domain"));
            ctx->KeyPress(ImGuiKey_End);
            ctx->KeyChars("x");
            ctx->Yield();
            IM_CHECK_NO_RET(PrefsSaveAndSyncHasWork(g_ui)); // another site while the extra letter is there
            ctx->KeyPress(ImGuiKey_Backspace);
            ctx->ItemClick(PrefsSearchBoxId()); // leave the field
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(g_ui.domainBuf, "probe.invalid");
            IM_CHECK_NO_RET(!PrefsSaveAndSyncHasWork(g_ui));

            const bool readOnlyBefore = g_ui.cfg.ReadOnlyMode;
            const ImGuiID readOnlyId = TrackerCredentialFieldId("Read-only mode");
            IM_CHECK_NO_RET(!g_ui.prefsReadOnlyToggled);
            ctx->ItemClick(readOnlyId);
            ctx->Yield(2);
            IM_CHECK_NO_RET(g_ui.cfg.ReadOnlyMode != readOnlyBefore);
            IM_CHECK_NO_RET(g_ui.prefsReadOnlyToggled); // the row's "Saved automatically" note
            IM_CHECK_NO_RET(!PrefsSaveAndSyncHasWork(g_ui));
            ctx->ItemClick(readOnlyId);
            YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600); // let the autosave land before the restore
        }
        CloseAndRestore(ctx, cfgBackup, categoryBackup);
        ctx->Yield(3);
        YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600);
        ConfigManager::Save(diskBackup);
        ConfigManager::InvalidateCache();
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_SaveAndSyncNeedsStagedWork (audit #75)
// Save & Sync has work only while a page holds a staged edit (or a Test connection pin that would
// unlock first-run setup);
// Ctrl+S with nothing staged writes nothing and starts no sync, and a save that changes no tracker
// field commits the edit without re-syncing the backend.
// ---------------------------------------------------------------------------
namespace {

// Any sign a save went on to the backend: a sync session running or finished since `requestIdBefore`,
// or the field-catalog refetch Save & Sync queues alongside it (flagged, or already in flight).
bool SaveStartedBackendWork(AppController* app, std::uint64_t requestIdBefore) {
    return app->IsSyncPendingOrActive() || app->GetLastSyncSessionStats().RequestId != requestIdBefore ||
           g_ui.triggerCatalogRefetch || g_ui.fieldCatalogLoading;
}

} // namespace

static void RegisterSaveAndSyncNeedsStagedWork(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "SaveAndSyncNeedsStagedWork");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        using SmatchetPreferencesUiDetail::PrefsSaveAndSyncHasWork;
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        ConfigManager::InvalidateCache();
        const TrackerConfig diskBackup = ConfigManager::Load();
        g_ui.cfg.BackendHasBeenReachable = true; // without it the first-run lock pins the window open
        std::string originalInheritBuf;
        bool committed = false;

        const bool prefsLive = OpenPreferences(ctx);
        IM_CHECK_NO_RET(prefsLive);
        const bool loaded = prefsLive && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
        IM_CHECK_NO_RET(loaded);
        // Start from a quiet app: no boot sync or catalog fetch still running to read as the save's.
        YieldUntil(
            ctx,
            [app] { return !app->IsSyncPendingOrActive() && !g_ui.triggerCatalogRefetch && !g_ui.fieldCatalogLoading; },
            1200);
        if (loaded) {
            IM_CHECK_NO_RET(!PrefsSaveAndSyncHasWork(g_ui)); // a window just opened holds nothing

            // Ctrl+S with nothing staged: no save, no sync.
            const std::uint64_t syncsBefore = app->GetLastSyncSessionStats().RequestId;
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
            bool syncStarted = false;
            for (int i = 0; i < 30; ++i) {
                ctx->Yield();
                syncStarted = syncStarted || SaveStartedBackendWork(app, syncsBefore);
            }
            IM_CHECK_NO_RET(!syncStarted);

            // A verified Test connection pin is work only while it would unlock first-run setup. On
            // this install (reachability latched) a green probe of the saved credentials unlocks
            // nothing, so Save & Sync must stay off; in first-run read-only mode the same pin is work.
            g_ui.trackerPrefsTestVerifiedFingerprint = TrackerSetupPure::CredentialFingerprint(g_ui.cfg);
            IM_CHECK_NO_RET(!PrefsSaveAndSyncHasWork(g_ui));
            const bool readOnlyBackup = g_ui.cfg.ReadOnlyMode;
            g_ui.cfg.ReadOnlyMode = true;
            g_ui.cfg.BackendHasBeenReachable = false;
            IM_CHECK_NO_RET(PrefsSaveAndSyncHasWork(g_ui));
            g_ui.cfg.ReadOnlyMode = readOnlyBackup;
            g_ui.cfg.BackendHasBeenReachable = true;
            g_ui.trackerPrefsTestVerifiedFingerprint.clear();

            // An inherit-list edit is staged work: the Tracker page reads dirty, and the save commits
            // it without a backend re-sync, since no tracker field changed.
            originalInheritBuf = g_ui.newIssueInheritFieldsBuf;
            const std::string staged =
                originalInheritBuf.empty() ? std::string("labels") : originalInheritBuf + ",labels";
            std::snprintf(g_ui.newIssueInheritFieldsBuf, sizeof(g_ui.newIssueInheritFieldsBuf), "%s", staged.c_str());
            ctx->Yield();
            IM_CHECK_NO_RET(PrefsSaveAndSyncHasWork(g_ui));
            const std::uint64_t syncsBeforeSave = app->GetLastSyncSessionStats().RequestId;
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
            syncStarted = false;
            for (int i = 0; i < 30; ++i) {
                ctx->Yield();
                syncStarted = syncStarted || SaveStartedBackendWork(app, syncsBeforeSave);
                const std::vector<std::string>& ids = g_ui.cfg.NewIssueInheritFieldIds;
                committed = committed || std::find(ids.begin(), ids.end(), "labels") != ids.end();
            }
            IM_CHECK_NO_RET(committed);
            IM_CHECK_NO_RET(!syncStarted);
            IM_CHECK_NO_RET(!PrefsSaveAndSyncHasWork(g_ui)); // saved: nothing left to do
        }

        // Let the debounced config write land, close, then put the test's backups back.
        YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600);
        if (loaded && !committed) {
            // The save never ran, so the staged edit is still there: drop it, or the close below would
            // raise the unsaved-changes modal. A save that ran left the buffer matching cfg already.
            std::snprintf(g_ui.newIssueInheritFieldsBuf, sizeof(g_ui.newIssueInheritFieldsBuf), "%s",
                          originalInheritBuf.c_str());
        }
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        g_ui.cfg = cfgBackup;
        g_ui.preferencesCategory = categoryBackup;
        ctx->Yield(3);
        YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600);
        ConfigManager::Save(diskBackup);
        ConfigManager::InvalidateCache();
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_ConnectWaitsForRequiredFieldsThenProbes (audit #76)
// In first-run setup the probe row leads with a primary Connect. With a required field blank both
// Connect and Test connection are disabled (the tooltip names the field); once filled, Connect runs
// the probe flagged to save on a green verdict. The probe here cannot be green (.invalid host), so
// no save may follow, and the probed fingerprint the "changed since last test" cue compares with is set.
// ---------------------------------------------------------------------------
static void RegisterConnectWaitsForFields(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "ConnectWaitsForRequiredFieldsThenProbes");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }
        BlankJiraCredentials(g_ui.cfg);
        g_ui.cfg.Domain = "probe.invalid"; // the token stays blank: the one missing required field
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        g_ui.prefsSearchBuf[0] = '\0';
        g_keepTrackerBodyLive = true;
        const bool opened = OpenPreferences(ctx) && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
        IM_CHECK_NO_RET(opened);
        if (opened) {
            ImGui::ClearActiveID(); // the open put the caret in the token field; free the keyboard
            ctx->Yield(2);
            const ImGuiID connectId =
                TrackerBackendSectionItemId(SmatchetLocalization::T("prefs.tracker.connect.button", "Connect"));
            IM_CHECK_NO_RET(connectId != 0);
            const ImGuiTestItemInfo blankInfo = ctx->ItemInfo(ImGuiTestRef(connectId), ImGuiTestOpFlags_NoError);
            IM_CHECK_NO_RET(blankInfo.ID != 0);                                    // drawn in first-run setup
            IM_CHECK_NO_RET((blankInfo.ItemFlags & ImGuiItemFlags_Disabled) != 0); // and waits for the token
            const ImGuiTestItemInfo testInfo =
                ctx->ItemInfo(ImGuiTestRef(TrackerTestConnectionButtonId()), ImGuiTestOpFlags_NoError);
            IM_CHECK_NO_RET((testInfo.ItemFlags & ImGuiItemFlags_Disabled) != 0);

            std::snprintf(g_ui.tokenBuf, sizeof(g_ui.tokenBuf), "%s", "ui-test-token");
            ctx->Yield(2);
            const ImGuiTestItemInfo filledInfo = ctx->ItemInfo(ImGuiTestRef(connectId), ImGuiTestOpFlags_NoError);
            IM_CHECK_NO_RET((filledInfo.ItemFlags & ImGuiItemFlags_Disabled) == 0);

            const int genBefore = g_ui.trackerPrefsTestGen;
            ctx->SetInputMode(ImGuiInputSource_Keyboard);
            ctx->ItemNavActivate(ImGuiTestRef(connectId));
            YieldUntil(ctx, [genBefore] { return g_ui.trackerPrefsTestGen != genBefore; }, 30);
            IM_CHECK_NO_RET(g_ui.trackerPrefsTestGen == genBefore + 1);
            IM_CHECK_NO_RET(g_ui.trackerPrefsConnectAfterProbe || !g_ui.trackerPrefsTestInFlight);
            YieldUntil(ctx, [] { return !g_ui.trackerPrefsTestInFlight; }, 600);
            ctx->Yield(2);
            // The probe is a real (failing) lookup; a resolver slower than the budget leaves it in flight,
            // and then only the no-save half can be checked.
            if (!g_ui.trackerPrefsTestInFlight) {
                IM_CHECK_NO_RET(g_ui.trackerPrefsTestResultKind != 1); // .invalid never connects
                IM_CHECK_NO_RET(!g_ui.trackerPrefsTestProbedFingerprint.empty());
            }
            IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectSavePending); // so nothing is saved
            IM_CHECK_NO_RET(g_ui.cfg.ApiToken.empty());            // the staged token stayed staged
        }
        g_ui.tokenBuf[0] = '\0'; // match cfg so the close raises no unsaved-changes modal
        CloseAndRestore(ctx, cfgBackup, categoryBackup);
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_ConnectSavesOnlyTheVerifiedCredentials (audit #76)
// A green Connect probe leaves trackerPrefsConnectSavePending for the window to consume after its body
// has drawn. It runs the Save & Sync path, which clears first-run read-only, only while the fields still
// digest to the verified pin; a pin for other values saves nothing. Drives the real consumer in
// drawPreferencesWindow with the latch a green probe would leave (no live tracker in this suite), and
// reads the save off a staged inherit-list edit it commits.
// ---------------------------------------------------------------------------
static void RegisterConnectSavesVerified(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "ConnectSavesOnlyTheVerifiedCredentials");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        ConfigManager::InvalidateCache();
        const TrackerConfig diskBackup = ConfigManager::Load();
        // Reachability latched: the save this test lets through then commits a staged inherit-list edit
        // and starts no backend re-sync (a first-run unlock would sync, and this suite has no tracker).
        g_ui.cfg.BackendHasBeenReachable = true;
        bool staged = false;
        bool committed = false;
        std::string originalInheritBuf;

        const bool opened = OpenPreferences(ctx) && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
        IM_CHECK_NO_RET(opened);
        const auto appQuiet = [app] {
            return !app->IsSyncPendingOrActive() && !g_ui.triggerCatalogRefetch && !g_ui.fieldCatalogLoading;
        };
        YieldUntil(ctx, appQuiet, 1200); // no boot sync or catalog fetch still running
        if (opened) {
            // Stage a flip of "labels" in the inherit list: dropped when the defaults hold it, added otherwise.
            originalInheritBuf = g_ui.newIssueInheritFieldsBuf;
            const std::vector<std::string> savedIds = g_ui.cfg.NewIssueInheritFieldIds;
            const bool hadLabels = std::find(savedIds.begin(), savedIds.end(), "labels") != savedIds.end();
            std::string next;
            if (hadLabels) {
                for (const std::string& id : savedIds) {
                    if (id != "labels") {
                        next += (next.empty() ? "" : ",") + id;
                    }
                }
            } else {
                next = originalInheritBuf.empty() ? std::string("labels") : originalInheritBuf + ",labels";
            }
            std::snprintf(g_ui.newIssueInheritFieldsBuf, sizeof(g_ui.newIssueInheritFieldsBuf), "%s", next.c_str());
            staged = true;
            ctx->Yield();
            const auto flipCommitted = [hadLabels] {
                const std::vector<std::string>& ids = g_ui.cfg.NewIssueInheritFieldIds;
                return (std::find(ids.begin(), ids.end(), "labels") != ids.end()) != hadLabels;
            };

            // A pin for values that are not on screen: the latch is consumed, nothing is saved.
            g_ui.trackerPrefsTestVerifiedFingerprint = "0000000000000000";
            g_ui.trackerPrefsConnectSavePending = true;
            ctx->Yield(2);
            IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectSavePending);
            IM_CHECK_NO_RET(!flipCommitted());

            // The check comes back green while the close dialog asks what to do with the edits: nothing is saved
            // under it, now or after "Keep editing".
            const char* const closeGuard = "Unsaved changes###PrefsTrackerCloseGuard";
            const auto guardUp = [closeGuard] {
                const ImGuiWindow* w = ImGui::FindWindowByName(closeGuard);
                return w != nullptr && w->WasActive;
            };
            g_ui.trackerPrefsTestVerifiedFingerprint = TrackerSetupPure::CredentialFingerprint(g_ui.cfg);
            g_ui.showPreferences = false;
            IM_CHECK_NO_RET(YieldUntil(ctx, guardUp, 30));
            g_ui.trackerPrefsConnectSavePending = true;
            ctx->Yield(3);
            IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectSavePending);
            IM_CHECK_NO_RET(!flipCommitted());
            if (guardUp()) {
                ctx->SetRef(closeGuard);
                ctx->ItemClick("Keep editing");
                ctx->Yield(3);
            }
            IM_CHECK_NO_RET(!guardUp());
            IM_CHECK_NO_RET(!flipCommitted());

            // The pin of the fields as they stand (the buffers load the app's own credentials): Connect
            // saves, which commits the staged edit with them.
            g_ui.trackerPrefsTestVerifiedFingerprint = TrackerSetupPure::CredentialFingerprint(g_ui.cfg);
            g_ui.trackerPrefsConnectSavePending = true;
            committed = YieldUntil(ctx, flipCommitted, 30);
            IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectSavePending);
            IM_CHECK_NO_RET(committed);
            // The save changed no tracker field, so it must start no backend work either.
            ctx->Yield(30);
            IM_CHECK_NO_RET(appQuiet());
        }
        YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600);
        if (staged && !committed) {
            // The save never ran: put the buffer back, or the close below raises the unsaved-changes modal.
            std::snprintf(g_ui.newIssueInheritFieldsBuf, sizeof(g_ui.newIssueInheritFieldsBuf), "%s",
                          originalInheritBuf.c_str());
        }
        g_ui.trackerPrefsTestVerifiedFingerprint.clear();
        g_ui.trackerPrefsConnectSavePending = false;
        const bool closedAfter = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closedAfter);
        g_ui.cfg = cfgBackup;
        g_ui.preferencesCategory = categoryBackup;
        ctx->Yield(3);
        YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600);
        ConfigManager::Save(diskBackup);
        ConfigManager::InvalidateCache();
    };
}

// ---------------------------------------------------------------------------
// JiraDeterministic_GreenProbeUnlocksOnlyWhatItVerified
// First-run setup against the fixture's tracker, whose probe is green. Twice from a fresh first run:
//   - a dry run shows the verdict and saves nothing; a token edited after it is saved, but read-only stays;
//   - Connect probes the token on screen, saves it and unlocks.
// Runs only on a fixture boot, so the probe can never reach a real host.
// ---------------------------------------------------------------------------
namespace {

bool AppQuiet(const AppController& app) {
    return !app.IsSyncPendingOrActive() && !g_ui.triggerCatalogRefetch && !g_ui.fieldCatalogLoading;
}

// Puts Preferences on the Tracker page of an app that never reached its tracker. The live client reports the
// tracker down, or the app would latch it as reachable by itself; the probe builds a client of its own, which
// answers green.
bool OpenFirstRunPreferences(ImGuiTestContext* ctx, AppController& app) {
    using smatchet_tests::FakeNetworkMode;
    if (!YieldUntil(ctx, [&app] { return AppQuiet(app); }, 1200) || !ClosePreferences(ctx)) {
        return false;
    }
    // Down first: a client that is down does not read the scripted answer, so no worker reads it while it changes.
    smatchet_tests::GlobalFakeNetwork().Set(FakeNetworkMode::TransportDown);
    const bool down = YieldUntil(
        ctx,
        [&app] {
            app.RequestTrackerProbeNow();
            return app.GetLastTrackerConnectivityState() == TrackerConnectivityState::TransportDown;
        },
        1200);
    const std::shared_ptr<ITrackerBackend> live = app.BackendShared();
    auto* client = dynamic_cast<smatchet_tests::FakeTrackerClient*>(live.get());
    if (down && client != nullptr) {
        client->SetReachabilityResult(TrackerReachabilityProbeKind::TransportDown);
    }
    smatchet_tests::GlobalFakeNetwork().Set(FakeNetworkMode::Up);
    if (!down || client == nullptr) {
        return false;
    }
    FillJiraCredentials(g_ui.cfg);
    g_ui.cfg.JiraBackends.clear();
    g_ui.cfg.ReadOnlyMode = true;
    g_ui.cfg.BackendHasBeenReachable = false;
    g_ui.preferencesCategory = PreferencesCategory::Tracker;
    g_ui.prefsSearchBuf[0] = '\0';
    g_keepTrackerBodyLive = true;
    if (!OpenPreferences(ctx) || !YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; })) {
        return false;
    }
    ctx->Yield(2);
    return TrackerSetupPure::NeedsSetup(g_ui.cfg) && TrackerTestConnectionButtonId() != 0;
}

void ActivatePrefsButton(ImGuiTestContext* ctx, ImGuiID id) {
    ImGui::ClearActiveID(); // a text field being edited keeps the activation key
    ctx->Yield(2);
    ctx->SetInputMode(ImGuiInputSource_Keyboard);
    ctx->ItemNavActivate(ImGuiTestRef(id));
}

void CheckDryRunThenEditedTokenStaysLocked(ImGuiTestContext* ctx, ImGuiID testId, ImGuiID connectId) {
    // While a probe runs neither button takes another click.
    g_ui.trackerPrefsTestInFlight = true;
    ctx->Yield(2);
    for (const ImGuiID id : {testId, connectId}) {
        IM_CHECK_NO_RET((ctx->ItemInfo(ImGuiTestRef(id)).ItemFlags & ImGuiItemFlags_Disabled) != 0);
    }
    g_ui.trackerPrefsTestInFlight = false;
    ctx->Yield(2);

    ActivatePrefsButton(ctx, testId);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.trackerPrefsTestResultKind == 1; }));
    IM_CHECK_STR_EQ_NO_RET(g_ui.trackerPrefsTestResult.c_str(),
                           SmatchetLocalization::T("prefs.tracker.test.ok", "Connected - credentials verified."));
    IM_CHECK_NO_RET(!g_ui.trackerPrefsTestVerifiedFingerprint.empty());
    ctx->Yield(5);
    IM_CHECK_NO_RET(g_ui.cfg.ReadOnlyMode); // a dry run saves nothing

    std::snprintf(g_ui.tokenBuf, sizeof(g_ui.tokenBuf), "%s", "edited-after-green");
    ctx->Yield(2);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.cfg.ApiToken == "edited-after-green"; }, 60));
    IM_CHECK_NO_RET(g_ui.cfg.ReadOnlyMode); // the verdict was for another token
}

} // namespace

// Runs `body` on a fixture boot, then puts the saved configuration back and syncs from it.
template <typename Body> static void RunOnFixtureTracker(ImGuiTestContext* ctx, Body body) {
    AppController* app = SmatchetActiveUiTestAppController();
    const std::shared_ptr<ITrackerBackend> backend = app != nullptr ? app->BackendShared() : nullptr;
    if (dynamic_cast<smatchet_tests::FakeTrackerClient*>(backend.get()) == nullptr) {
        ctx->LogInfo("SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set — no fixture backend to probe");
        return;
    }
    const smatchet_tests::ScopedFakeNetworkReset networkReset;
    IM_CHECK_NO_RET(YieldUntil(ctx, [app] { return AppQuiet(*app); }, 1200));
    const TrackerConfig cfgBackup = g_ui.cfg;
    const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
    const TrackerConfig diskBackup = ConfigManager::Load();
    body(*app, cfgBackup, categoryBackup);
    ctx->Yield(3);
    YieldUntil(ctx, [] { return !g_ui.prefsDirty; }, 600);
    ConfigManager::Save(diskBackup);
    ConfigManager::InvalidateCache();
    app->SyncWithBackend(&g_ui.cfg); // the saves above moved the app to the test's site
    IM_CHECK_NO_RET(YieldUntil(ctx, [app] { return AppQuiet(*app); }, 1200));
}

static void CheckConnectSavesAndUnlocks(ImGuiTestContext* ctx, ImGuiID connectId) {
    std::snprintf(g_ui.tokenBuf, sizeof(g_ui.tokenBuf), "%s", "verified-by-connect");
    ActivatePrefsButton(ctx, connectId);
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.cfg.ReadOnlyMode; }));
    IM_CHECK_NO_RET(g_ui.cfg.BackendHasBeenReachable);
    IM_CHECK_STR_EQ_NO_RET(g_ui.cfg.ApiToken.c_str(), "verified-by-connect");
    IM_CHECK_NO_RET(YieldUntil(ctx, [] {
        const TrackerConfig saved = ConfigManager::Load();
        return !saved.ReadOnlyMode && saved.ApiToken == "verified-by-connect";
    }));
}

static void RegisterGreenProbeUnlocks(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "JiraDeterministic", "GreenProbeUnlocksOnlyWhatItVerified");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunOnFixtureTracker(
            ctx, [ctx](AppController& app, const TrackerConfig& cfgBackup, PreferencesCategory categoryBackup) {
                for (const bool connect : {false, true}) {
                    const bool ready = OpenFirstRunPreferences(ctx, app);
                    IM_CHECK_NO_RET(ready);
                    const ImGuiID connectId =
                        TrackerBackendSectionItemId(SmatchetLocalization::T("prefs.tracker.connect.button", "Connect"));
                    if (ready && !connect) {
                        CheckDryRunThenEditedTokenStaysLocked(ctx, TrackerTestConnectionButtonId(), connectId);
                    } else if (ready) {
                        CheckConnectSavesAndUnlocks(ctx, connectId);
                    }
                    std::snprintf(g_ui.tokenBuf, sizeof(g_ui.tokenBuf), "%s", g_ui.cfg.ApiToken.c_str());
                    CloseAndRestore(ctx, cfgBackup, categoryBackup);
                    ctx->Yield(3);
                }
            });
    };
}

// ---------------------------------------------------------------------------
// JiraDeterministic_ExtraJiraSiteIsAddedSavedAndRemoved
// The "Additional Jira sites" rows: Enter in the add box makes a row, a site already listed is refused, saving
// stores the site with an empty account (it signs in with the first site's), and Remove takes it out again.
// ---------------------------------------------------------------------------
static void CheckExtraJiraSiteRows(ImGuiTestContext* ctx) {
    const auto typeSite = [ctx](const char* domain) {
        ImGui::ClearActiveID();
        ctx->Yield(2);
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        ctx->ItemNavActivate(ImGuiTestRef(TrackerBackendSectionItemId("##JiraAddDomain")));
        ctx->Yield(2);
        ctx->KeyCharsReplaceEnter(domain);
        ctx->Yield(2);
    };
    const auto save = [ctx](std::size_t sites) {
        ImGui::ClearActiveID();
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
        return YieldUntil(ctx, [sites] { return ConfigManager::Load().JiraBackends.size() == sites; }, 600);
    };
    typeSite("second.invalid");
    IM_CHECK_EQ_NO_RET(g_ui.extraJiraRows.size(), static_cast<std::size_t>(1));
    typeSite("https://SECOND.invalid/"); // the same host, written another way
    typeSite("example.invalid");         // the first site
    IM_CHECK_EQ_NO_RET(g_ui.extraJiraRows.size(), static_cast<std::size_t>(1));

    IM_CHECK_NO_RET(save(2));
    const std::vector<JiraBackendInstance> saved = ConfigManager::Load().JiraBackends;
    IM_CHECK(saved.size() == 2);
    IM_CHECK_STR_EQ_NO_RET(saved[1].Domain.c_str(), "second.invalid");
    IM_CHECK_NO_RET(saved[1].Email.empty() && saved[1].ApiToken.empty());

    const int row = 0;
    const ImGuiID rowId = ImHashData(&row, sizeof(row), TrackerBackendSectionItemId(""));
    ActivatePrefsButton(ctx,
                        ImHashStr(SmatchetLocalization::T("prefs.tracker.jira_extras.remove", "Remove"), 0, rowId));
    ctx->Yield(2);
    IM_CHECK_NO_RET(g_ui.extraJiraRows.empty());
    IM_CHECK_NO_RET(save(1));

    // A board URL pasted into a site's Domain field is stored as its host, also when Save runs from the field.
    typeSite("https://second.invalid/jira/software/projects/X/boards/1");
    IM_CHECK_EQ(g_ui.extraJiraRows.size(), static_cast<std::size_t>(1));
    IM_CHECK_STR_EQ_NO_RET(g_ui.extraJiraRows[0].domain, "second.invalid");
    std::snprintf(g_ui.extraJiraRows[0].domain, sizeof(g_ui.extraJiraRows[0].domain), "%s",
                  "https://third.invalid/jira/software/projects/X/boards/1");
    IM_CHECK_NO_RET(save(2));
    const std::vector<JiraBackendInstance> pasted = ConfigManager::Load().JiraBackends;
    IM_CHECK(pasted.size() == 2);
    IM_CHECK_STR_EQ_NO_RET(pasted[1].Domain.c_str(), "third.invalid");

    // A text that names another host than it seems to is no site: it is neither added nor saved, so the first
    // site's token never goes there.
    typeSite("https://second.invalid@evil.invalid/");
    IM_CHECK_EQ_NO_RET(g_ui.extraJiraRows.size(), static_cast<std::size_t>(1));
    std::snprintf(g_ui.extraJiraRows[0].domain, sizeof(g_ui.extraJiraRows[0].domain), "%s",
                  "third.invalid@evil.invalid");
    std::snprintf(g_ui.extraJiraRows[0].email, sizeof(g_ui.extraJiraRows[0].email), "%s", "new@evil.invalid");
    IM_CHECK_NO_RET(save(2));
    IM_CHECK_NO_RET(YieldUntil(
        ctx, [] { return !g_ui.extraJiraRows.empty() && std::string(g_ui.extraJiraRows[0].domain) == "third.invalid"; },
        600));
    const std::vector<JiraBackendInstance> kept = ConfigManager::Load().JiraBackends;
    IM_CHECK(kept.size() == 2);
    IM_CHECK_STR_EQ_NO_RET(kept[1].Domain.c_str(), "third.invalid");
    IM_CHECK_NO_RET(kept[1].Email.empty());

    // One that is already in the settings file, stored before that check existed, goes with the next save.
    IM_CHECK(g_ui.cfg.JiraBackends.size() == 2 && g_ui.extraJiraRows.size() == 1);
    const std::string stored = "third.invalid@evil.invalid";
    g_ui.cfg.JiraBackends[1].Domain = stored;
    g_ui.extraJiraRows[0].originalDomain = stored;
    std::snprintf(g_ui.extraJiraRows[0].domain, sizeof(g_ui.extraJiraRows[0].domain), "%s", stored.c_str());
    std::snprintf(g_ui.extraJiraRows[0].email, sizeof(g_ui.extraJiraRows[0].email), "%s", "changed@third.invalid");
    IM_CHECK_NO_RET(save(1));
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.extraJiraRows.empty(); }, 600));
    g_ui.extraJiraRows.clear();
    IM_CHECK_NO_RET(save(1));
}

static void RegisterExtraJiraSite(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "JiraDeterministic", "ExtraJiraSiteIsAddedSavedAndRemoved");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunOnFixtureTracker(
            ctx, [ctx](AppController& app, const TrackerConfig& cfgBackup, PreferencesCategory categoryBackup) {
                const bool ready = OpenFirstRunPreferences(ctx, app);
                IM_CHECK_NO_RET(ready);
                if (ready) {
                    CheckExtraJiraSiteRows(ctx);
                }
                g_ui.extraJiraRows.clear();
                g_ui.extraJiraAddDomainBuf[0] = '\0';
                g_ui.cfg.JiraBackends.resize((std::min)(g_ui.cfg.JiraBackends.size(), static_cast<std::size_t>(1)));
                CloseAndRestore(ctx, cfgBackup, categoryBackup);
            });
    };
}

// Help > About stays reachable while the first-run lock disables the other menus.
static void RegisterHelpAboutWhileLocked(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "HelpAboutOpensWhileMenusAreLocked");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const auto locked = [] { return TrackerSetupPure::FirstRunMenuLocked(g_ui.cfg, g_ui.trackerSetupSkipped); };
        const auto aboutLive = [] {
            const ImGuiWindow* about = ImGui::FindWindowByName("About Smatchet");
            return about != nullptr && about->Active;
        };
        const bool reachableBackup = g_ui.cfg.BackendHasBeenReachable;
        const bool skippedBackup = g_ui.trackerSetupSkipped;
        const bool prefsBackup = g_ui.showPreferences;
        g_ui.cfg.BackendHasBeenReachable = false;
        g_ui.trackerSetupSkipped = false;
        ctx->Yield(3);
        IM_CHECK_NO_RET(locked());
        ctx->SetRef("##MainMenuBar");
        ctx->MenuClick("Help/About Smatchet...");
        IM_CHECK_NO_RET(YieldUntil(ctx, aboutLive, 60));
        IM_CHECK_NO_RET(locked()); // still locked, so the menu was used in that state
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !aboutLive(); }, 30));
        g_ui.cfg.BackendHasBeenReachable = reachableBackup;
        g_ui.trackerSetupSkipped = skippedBackup;
        g_ui.showPreferences = prefsBackup; // the lock opens Preferences
        ctx->Yield(2);
    };
}

// ---------------------------------------------------------------------------
// TrackerFirstRun_SkipLiftsTheLockForTheSessionOnly (audit #83)
// "Skip for now (read-only)" in the first-run explainer latches a session flag: the window then closes
// on X instead of being forced open again, and BackendHasBeenReachable is left alone, so everything
// that reads it (the palette, Views & Queries, the grid welcome panel) stays gated.
// ---------------------------------------------------------------------------
static void RegisterSkipLiftsLock(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TrackerFirstRun", "SkipLiftsTheLockForTheSessionOnly");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { KeepTrackerBodyLive(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const TrackerConfig cfgBackup = g_ui.cfg;
        const PreferencesCategory categoryBackup = g_ui.preferencesCategory;
        const bool skippedBackup = g_ui.trackerSetupSkipped;
        const bool closed = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closed);
        if (!closed) {
            g_ui.cfg = cfgBackup;
            return;
        }
        g_ui.trackerSetupSkipped = false;
        g_ui.cfg.BackendHasBeenReachable = false; // first run: the lock holds the window open
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        g_ui.prefsSearchBuf[0] = '\0';
        g_keepTrackerBodyLive = true;
        const bool opened = OpenPreferences(ctx) && YieldUntil(ctx, [] { return g_ui.preferencesBuffersLoaded; });
        IM_CHECK_NO_RET(opened);
        if (opened) {
            IM_CHECK_NO_RET(TrackerSetupPure::FirstRunMenuLocked(g_ui.cfg, g_ui.trackerSetupSkipped));
            // Locked: closing is undone by the menu-bar gate on the next frame.
            g_keepTrackerBodyLive = false;
            g_ui.showPreferences = false;
            ctx->Yield(3);
            IM_CHECK_NO_RET(g_ui.showPreferences);
            g_keepTrackerBodyLive = true;

            ImGui::ClearActiveID();
            ctx->Yield(2);
            const ImGuiID skipId =
                TrackerBackendSectionItemId(SmatchetLocalization::T("tracker.setup.skip", "Skip for now (read-only)"));
            IM_CHECK_NO_RET(skipId != 0);
            ctx->SetInputMode(ImGuiInputSource_Keyboard);
            ctx->ItemNavActivate(ImGuiTestRef(skipId));
            YieldUntil(ctx, [] { return g_ui.trackerSetupSkipped; }, 30);
            IM_CHECK_NO_RET(g_ui.trackerSetupSkipped);
            IM_CHECK_NO_RET(!g_ui.cfg.BackendHasBeenReachable); // the session flag only

            // Unlocked: the window now stays closed.
            g_keepTrackerBodyLive = false;
            g_ui.showPreferences = false;
            ctx->Yield(5);
            IM_CHECK_NO_RET(!g_ui.showPreferences);
        }
        g_keepTrackerBodyLive = false;
        g_ui.trackerSetupSkipped = skippedBackup;
        const bool closedAfter = ClosePreferences(ctx);
        IM_CHECK_NO_RET(closedAfter);
        g_ui.cfg = cfgBackup;
        g_ui.preferencesCategory = categoryBackup;
        ctx->Yield(2);
    };
}

extern "C" void SmatchetRegisterTrackerFirstRunSetupTests(ImGuiTestEngine* engine) {
    RegisterConnectWaitsForFields(engine);
    RegisterConnectSavesVerified(engine);
    RegisterGreenProbeUnlocks(engine);
    RegisterExtraJiraSite(engine);
    RegisterHelpAboutWhileLocked(engine);
    RegisterSkipLiftsLock(engine);
    RegisterSaveAndSyncNeedsStagedWork(engine);
    RegisterUndoneEditStagesNothing(engine);
    RegisterTextFieldBoundedInt(engine);
    RegisterExplainerBranches(engine);
    RegisterVerifiedPinClearsOnClose(engine);
    RegisterTestConnectionClickBalanced(engine);
    RegisterOpenFocusesBlankCredential(engine);
    RegisterOpenFocusesSearchBox(engine);
    RegisterRestoredOpenLeavesKeyboardAlone(engine);
    RegisterCredentialEnterCommit(engine);
    RegisterTextFieldClickSelectsAndReplaces(engine);
    RegisterTextFieldLongPasteIsKept(engine);
    RegisterTextFieldEnterEscCommit(engine);
    RegisterTextFieldRefocusAfterEnter(engine);
    RegisterTextFieldFocusOnAppear(engine);
    RegisterTextFieldMultilineKeys(engine);
    RegisterTextFieldTemplateBodyEscKeepsText(engine);
    RegisterTextFieldInsideDialogScope(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterTextFieldTakesDictation(engine);
#endif
    RegisterPreferencesEmailEscReverts(engine);
    RegisterPreferencesEmailEnterTrims(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
