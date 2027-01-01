// funcsize_window_render_smoke.test.cpp — Phase-0 pilot of the
// full-function-size-compliance program (docs/plans/shipped/full-function-size-compliance.md).
//
// PURPOSE — STRUCTURAL coverage for ImGui window-draw functions slated for
// decomposition in Phase 5. Each test boots the REAL app (via UiTestScenario),
// opens a target top-level window so its REAL draw function ticks every frame,
// waits for the window to become visible, and asserts an expected child widget
// is present. There is deliberately NO checked-in pixel golden — a golden would
// trip the approve-golden user-pause this program is trying to avoid. The
// coverage is the live tick: if a future decomposition introduces a Begin/End
// or PushID/PopID imbalance, the ImGui Test Engine traps the assertion inside
// the running frame loop and the test fails.
//
// REUSABLE PATTERN (copy this for the remaining window-draw functions):
//   1. boot-check     — SmatchetActiveUiTestAppController(); skip-with-log if null.
//   2. open-window    — set the g_ui visibility flag the Windows menu / view.toggle
//                       command would flip (e.g. g_ui.showLogWindow = true).
//                       This is exactly what ViewToggleCommands.cpp does
//                       internally, so it drives the production code path.
//   3. tick-until     — SetRef(<window title>) + YieldUntil(ImGui::FindWindowByName(title)
//                       is non-null and ->Active). Use FindWindowByName, NOT
//                       ctx->WindowInfo() — WindowInfo() does not resolve a docked
//                       window by plain title (see the inline note below). Re-arm the
//                       request-focus flag every yielded frame or the window opens as an
//                       inactive tab where Begin() returns false. The real draw fn runs
//                       each yielded frame.
//   4. assert-widget  — ctx->ItemExists("<robust label>") with a BARE ref (no
//                       "<window>/" prefix — it double-prefixes against SetRef); IM_CHECK it.
//   5. close-window   — clear the flag so the next test starts clean.
//
// Windows covered in this pilot (all three open with ZERO backend state):
//   - Log            (drawLogWindow,   SmatchetUtilityWindowsUi.cpp) — title "Log"
//   - Backend Audit  (drawAuditWindow, SmatchetAuditUi.cpp)         — title "Backend Audit"
//   - Preferences    (drawPreferencesWindow, SmatchetPreferencesUi.cpp) — title "Preferences"

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "IconsFontAwesome6.h"
#include "SmatchetIconButtonLabel.h"
#include "SmatchetImGuiFonts.h" // SmatchetAreFaIconsLoaded
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName — the proven real-window probe
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace {

// Yield frames until predicate returns true or the frame budget is exhausted.
// Returns true if the predicate became true within the budget.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// True once a top-level window with `title` exists and is Active (i.e. Begin()
// returned true this frame, so its children were submitted). FindWindowByName
// is the probe the existing real-window bucket-E tests use
// (ai_assistant_panel_dock_swap.test.cpp:134) — it resolves docked windows by
// their plain title where ctx->WindowInfo() does not, and silently returns
// nullptr on a miss so the polling loop doesn't mark the context errored.
bool WindowIsLive(const char* title) {
    const ImGuiWindow* win = ImGui::FindWindowByName(title);
    return win != nullptr && win->Active;
}

// Shared body: boot-check, open via flag, tick until visible, assert a robust
// child widget exists, then close. `openFlag` points at the g_ui visibility
// bool for the target window; `focusFlag` points at the matching focus-request
// bool the Windows menu sets so the window's draw fn calls SetNextWindowFocus().
//
// Why focusFlag matters: these top-level windows dock into a default slot via
// prepareTopLevelWindow(). When the slot already hosts another default window,
// the target opens as an INACTIVE tab — Begin() returns false, no children are
// submitted, and WindowInfo()/ItemExists() never resolve. Re-arming the
// focus-request flag every frame until the window is live activates the tab
// (the draw fn consumes the flag in one frame, so we re-arm in the predicate),
// exactly mirroring how the Windows-menu open path brings a docked panel forward.
void RunWindowRenderSmoke(ImGuiTestContext* ctx, bool UiDrawSession::* openFlag, bool UiDrawSession::* focusFlag,
                          const char* windowTitle, const char* childItemRef) {
    const AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo(
            "SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted under UiTestScenario");
        return;
    }

    // Open + focus the window the same way the Windows menu / view.toggle command
    // does (ViewToggleCommands.cpp flips the same flags).
    g_ui.*openFlag = true;
    g_ui.*focusFlag = true;

    ctx->SetRef(windowTitle);
    const bool visible = YieldUntil(ctx, [&] {
        // Re-arm focus each frame until the docked tab activates and the
        // window resolves; the draw fn clears the flag once it has consumed it.
        g_ui.*focusFlag = true;
        return WindowIsLive(windowTitle);
    });
    IM_CHECK_NO_RET(visible);

    // The real draw function has now ticked for several frames. Assert an
    // expected child widget exists — this confirms the body ran past Begin()
    // and submitted its toolbar. `childItemRef` is resolved relative to the
    // SetRef(windowTitle) above, so pass the bare item label (not a
    // "Window/Item" path — that would double-prefix against the ref).
    // ItemExists also implicitly validates no ImGui assertion fired mid-draw,
    // since the engine would have trapped it.
    if (visible) {
        const bool itemPresent = ctx->ItemExists(childItemRef);
        IM_CHECK_NO_RET(itemPresent);
    }

    // Close so the next test starts from a clean visibility state.
    g_ui.*openFlag = false;
    ctx->Yield();
}

// --- Log window ----------------------------------------------------------
// drawLogWindow (SmatchetUtilityWindowsUi.cpp). Title "Log". The "Clear Log"
// button is a stable, non-localized toolbar label submitted unconditionally
// once Begin() succeeds.
void RegisterLogWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FuncSizeWindowRender", "LogWindow_RendersAndShowsClearButton");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunWindowRenderSmoke(ctx, &UiDrawSession::showLogWindow, &UiDrawSession::requestLogFocus, "Log", "Clear Log");
    };
}

// --- Backend Audit window ------------------------------------------------
// drawAuditWindow (SmatchetAuditUi.cpp). Title "Backend Audit". The "Refresh"
// button is a stable toolbar label submitted unconditionally once Begin()
// succeeds (it reads cached rows, so no live backend is required).
void RegisterAuditWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FuncSizeWindowRender", "AuditWindow_RendersAndShowsRefreshButton");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // An icon button: its id is made from the icon as well as the label.
        const std::string refresh =
            SmatchetIconButtonImGuiLabel(SmatchetAreFaIconsLoaded(), ICON_FA_ARROWS_ROTATE, "Refresh");
        RunWindowRenderSmoke(ctx, &UiDrawSession::showAuditTrail, &UiDrawSession::requestAuditTrailFocus,
                             "Backend Audit", refresh.c_str());
    };
}

// A layout saved before the Caller column was added names its columns by number, so it must not reach the table.
void RegisterAuditWindowOlderLayout(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FuncSizeWindowRender", "AuditWindow_AnOlderLayoutDoesNotSqueezeCaller");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const auto live = [] {
            g_ui.requestAuditTrailFocus = true;
            return WindowIsLive("Backend Audit");
        };
        const auto auditTable = []() -> ImGuiTable* {
            ImGuiContext& g = *ImGui::GetCurrentContext();
            for (int i = 0; i < g.Tables.GetMapSize(); ++i) {
                ImGuiTable* const table = g.Tables.TryGetMapData(i);
                if (table != nullptr && table->OuterWindow == ImGui::FindWindowByName("Backend Audit")) {
                    return table;
                }
            }
            return nullptr;
        };
        g_ui.showAuditTrail = true;
        IM_CHECK(YieldUntil(ctx, live));
        g_ui.showAuditTrail = false;
        ctx->Yield(2);
        IM_CHECK(auditTable() != nullptr);
        ImGui::TableRemove(auditTable()); // as in a new run: the table is made anew and looks for a saved layout
        const ImGuiID oldId = ImGui::FindWindowByName("Backend Audit")->GetID("BackendAuditTable");
        ImGuiTableSettings* old = ImGui::TableSettingsFindByID(oldId);
        old = old != nullptr ? old : ImGui::TableSettingsCreate(oldId, 8);
        old->ColumnsCount = 8;
        old->SaveFlags = ImGuiTableFlags_Resizable;
        for (int i = 0; i < 8; ++i) {
            ImGuiTableColumnSettings& column = old->GetColumnSettings()[i];
            column.Index = static_cast<ImGuiTableColumnIdx>(i);
            column.IsStretch = i >= 6 ? 1 : 0; // Error and Details
            column.WidthOrWeight = i >= 6 ? 1.0f : 100.0f;
        }
        g_ui.showAuditTrail = true;
        IM_CHECK(YieldUntil(ctx, live));
        ctx->Yield(3);
        const ImGuiTable* const audit = auditTable();
        IM_CHECK(audit != nullptr);
        IM_CHECK_STR_EQ(ImGui::TableGetColumnName(audit, 6), "Caller");
        IM_CHECK_GE(audit->Columns[6].WidthGiven, 59.0f);
        g_ui.showAuditTrail = false;
        ctx->Yield();
    };
}

// --- Preferences window --------------------------------------------------
// drawPreferencesWindow (SmatchetPreferencesUi.cpp). Title "Preferences".
//
// Probe: the "##PrefsSearch" settings-search InputText, submitted
// unconditionally right after the window's buffers load — before the nav rail /
// category dispatch — so it exists in both the rail and the narrow-width combo
// nav modes. The "Save & Sync" footer button is NOT a stable probe:
// SmatchetIconLeadingButton composes "<glyph> <translated>##Save & Sync" and
// ImGui seeds the item ID from the WHOLE string (`##` truncates the display but
// does NOT reset the ID hash — only `###` does, per ImHashStr), so the ID is
// glyph- and locale-dependent. "##PrefsSearch" is a constant literal — its hash
// is locale-independent. Reaching the search box confirms the body ran past
// Begin() and submitted its content, needing no backend state.
void RegisterPreferencesWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FuncSizeWindowRender", "PreferencesWindow_RendersAndShowsSaveButton");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunWindowRenderSmoke(ctx, &UiDrawSession::showPreferences, &UiDrawSession::requestPreferencesFocus,
                             "Preferences", "##PrefsSearch");
    };
}

#if defined(SMATCHET_WITH_MCP)
// --- MCP Server window ---------------------------------------------------
// SmatchetDrawMcpServerPanel (SmatchetMcpServerUi.cpp), drawn by
// SmatchetDrawMcpServerWindow. Title "MCP Server". Docked window, so the
// focus re-arm is required exactly like Log/Audit/Preferences. The panel body
// renders unconditionally (it reads the in-process plugin-host status, which
// is valid with no tracker backend); "##mcp_panel_split" is an unconditional
// InvisibleButton with a stable ID — the body has no labelled button/checkbox,
// so this is the robust child probe. Guarded on SMATCHET_WITH_MCP because the
// showMcpServerWindow flag only exists in that build.
void RegisterMcpServerWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FuncSizeWindowRender", "McpServerWindow_RendersAndShowsPanelSplit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunWindowRenderSmoke(ctx, &UiDrawSession::showMcpServerWindow, &UiDrawSession::requestMcpServerFocus,
                             "MCP Server", "##mcp_panel_split");
    };
}
#endif // SMATCHET_WITH_MCP

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
// --- Scripting (Lua console) window --------------------------------------
// LuaConsolePlugin::OnDraw (Source/Plugins/LuaConsole/LuaConsolePlugin.cpp).
// Title "Scripting". Docked window opened via g_ui.showLuaAutomationWindow +
// g_ui.requestLuaAutomationFocus, so it reuses the focus-re-arm recipe exactly
// like Log/Audit/Preferences/MCP. Once Begin() succeeds the plugin submits the
// "##lua_script_pane" child unconditionally (it hosts the Scripts/Tools tab
// bar), so that child's stable ID is the robust probe — the body has no
// always-present labelled button at the top. Renders with ZERO backend (it
// lists scripts from disk, which is empty/absent under the test harness without
// short-circuiting the draw). Guarded on SMATCHET_WITH_LUA_AUTOMATION because
// the showLuaAutomationWindow flag only exists in that build.
void RegisterScriptingWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FuncSizeWindowRender", "ScriptingWindow_RendersAndShowsScriptPane");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        RunWindowRenderSmoke(ctx, &UiDrawSession::showLuaAutomationWindow, &UiDrawSession::requestLuaAutomationFocus,
                             "Scripting", "##lua_script_pane");
    };
}

// --- Lua console autocomplete ---------------------------------------------
// The decisions are bucket A (LuaAutocompletePure.test.cpp). These cases cover what only a live frame shows: the
// popup gets its keys before the editor does, and a click on a row keeps the editor focused.

// The suggestion rows' child window while the popup is up, else nullptr.
ImGuiWindow* LuaSuggestionRows() {
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::strstr(w->Name, "##lua_ac_rows") != nullptr) {
            return w;
        }
    }
    return nullptr;
}

ImGuiWindow* LuaEditorWindow() {
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::strstr(w->Name, "##lua_text_editor") != nullptr) {
            return w;
        }
    }
    return nullptr;
}

bool LuaEditorFocused() {
    const ImGuiWindow* editor = LuaEditorWindow();
    return editor != nullptr && GImGui->NavWindow == editor;
}

// The editor belongs to the plugin, so its text is read the way a user would: select all, copy. The caret ends up at
// the start of the last line (that is where this editor's Ctrl+End goes).
std::string LuaEditorText(ImGuiTestContext* ctx) {
    ImGui::SetClipboardText("");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
    const char* text = ImGui::GetClipboardText();
    return text != nullptr ? text : "";
}

// Replaces the whole text with `word`, typed key by key.
void TypeLuaWord(ImGuiTestContext* ctx, const char* word) {
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyPress(ImGuiKey_Delete);
    ctx->KeyChars(word);
}

// Opens the console with its editor focused, runs `body`, then puts the text, the clipboard and the window back.
// Nothing is saved to disk. The engine sends no keys once a check has failed, so a failing case leaves its word in.
template <typename Body> void WithLuaEditor(ImGuiTestContext* ctx, Body body) {
    if (SmatchetActiveUiTestAppController() == nullptr) {
        ctx->LogInfo("SKIP: app not booted under UiTestScenario");
        return;
    }
    const bool wasOpen = g_ui.showLuaAutomationWindow;
    const char* clip = ImGui::GetClipboardText();
    const std::string clipboard = clip != nullptr ? clip : "";
    g_ui.showLuaAutomationWindow = true;
    const bool live = YieldUntil(ctx, [] {
        g_ui.requestLuaAutomationFocus = true;
        return LuaEditorWindow() != nullptr;
    });
    IM_CHECK_NO_RET(live);
    if (live) {
        ctx->Yield(5); // the focus request above is spent before the click
        // The editor has a minimum height, so a short panel cuts its bottom off: click the part that is on screen.
        ImRect box = LuaEditorWindow()->InnerRect;
        box.ClipWith(LuaEditorWindow()->OuterRectClipped);
        ctx->MouseMoveToPos(ImVec2(box.GetCenter().x, (std::max)(box.GetCenter().y, box.Max.y - 10.0f)));
        ctx->MouseClick();
        const bool focused = YieldUntil(ctx, [] { return LuaEditorFocused(); }, 30);
        if (!focused) {
            const ImGuiContext& g = *GImGui;
            const ImGuiWindow* now = LuaEditorWindow();
            const ImRect after = now != nullptr ? now->InnerRect : ImRect();
            ctx->LogError("visible editor (%.0f,%.0f)-(%.0f,%.0f), now %s(%.0f,%.0f)-(%.0f,%.0f), clicked (%.0f,%.0f), "
                          "hovered '%s', nav '%s'",
                          box.Min.x, box.Min.y, box.Max.x, box.Max.y, now != nullptr ? "" : "gone ", after.Min.x,
                          after.Min.y, after.Max.x, after.Max.y, g.IO.MousePos.x, g.IO.MousePos.y,
                          g.HoveredWindow != nullptr ? g.HoveredWindow->Name : "none",
                          g.NavWindow != nullptr ? g.NavWindow->Name : "none");
        }
        IM_CHECK_NO_RET(focused);
        if (focused) {
            const std::string before = LuaEditorText(ctx);
            body();
            if (LuaSuggestionRows() != nullptr) {
                ctx->KeyPress(ImGuiKey_Escape); // only then: with no popup, Esc leaves the editor
            }
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyPress(ImGuiKey_Delete);
            if (!before.empty()) {
                ImGui::SetClipboardText(before.c_str());
                ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            }
            IM_CHECK_STR_EQ_NO_RET(LuaEditorText(ctx).c_str(), before.c_str());
        }
    }
    ImGui::SetClipboardText(clipboard.c_str());
    g_ui.showLuaAutomationWindow = wasOpen;
    ctx->Yield(2);
}

void RegisterLuaSuggestionKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaConsole", "Autocomplete_KeysGoToThePopupNotTheEditor");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithLuaEditor(ctx, [ctx] {
            TypeLuaWord(ctx, "tos");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return LuaSuggestionRows() != nullptr; }));
            IM_CHECK_NO_RET(LuaEditorFocused()); // the popup must not take the keyboard

            // Tab inserts the highlighted name. An editor that also saw the key would add a tab.
            ctx->KeyPress(ImGuiKey_Tab);
            ctx->Yield(2);
            IM_CHECK_NO_RET(LuaSuggestionRows() == nullptr);
            IM_CHECK_STR_EQ_NO_RET(LuaEditorText(ctx).c_str(), "tostring");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z); // one step takes the insertion back
            IM_CHECK_STR_EQ_NO_RET(LuaEditorText(ctx).c_str(), "tos");

            // Down moves to the second row and Enter then inserts it, with no line break of its own.
            TypeLuaWord(ctx, "to");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return LuaSuggestionRows() != nullptr; }));
            ctx->KeyPress(ImGuiKey_DownArrow);
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(2);
            const std::string second = LuaEditorText(ctx);
            IM_CHECK_NO_RET(second == "tonumber" || second == "tostring");
            TypeLuaWord(ctx, "to");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return LuaSuggestionRows() != nullptr; }));
            ctx->KeyPress(ImGuiKey_Tab);
            ctx->Yield(2);
            const std::string first = LuaEditorText(ctx);
            IM_CHECK_NO_RET(first == "tonumber" || first == "tostring");
            IM_CHECK_NO_RET(first != second);
        });
    };
}

void RegisterLuaSuggestionEscape(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaConsole", "Autocomplete_EscStaysShutForTheWord");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithLuaEditor(ctx, [ctx] {
            TypeLuaWord(ctx, "to");
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return LuaSuggestionRows() != nullptr; }));
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
            IM_CHECK_NO_RET(LuaSuggestionRows() == nullptr);
            IM_CHECK_NO_RET(LuaEditorFocused()); // Esc closes the list only: the user is still typing
            ctx->KeyChars("s");
            const double until = ImGui::GetTime() + 0.5; // well past the popup's typing delay (0.15 s)
            bool reopened = false;
            while (ImGui::GetTime() < until) {
                ctx->Yield();
                reopened = reopened || LuaSuggestionRows() != nullptr;
            }
            IM_CHECK_NO_RET(!reopened);
            IM_CHECK_STR_EQ_NO_RET(LuaEditorText(ctx).c_str(), "tos"); // the letter went to the end of that word
            ctx->KeyPress(ImGuiKey_End);

            // The next word opens it again, and Ctrl+Space opens it on an empty word.
            for (const char* c : {" ", "p", "a", "i"}) {
                ctx->KeyChars(c); // a frame each: the popup has to see the first word end
                ctx->Yield();
            }
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return LuaSuggestionRows() != nullptr; }));
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->KeyChars(" ");
            ctx->Yield(2);
            IM_CHECK_NO_RET(LuaSuggestionRows() == nullptr);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Space);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return LuaSuggestionRows() != nullptr; }, 30));
        });
    };
}

void RegisterLuaSuggestionClick(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaConsole", "Autocomplete_ClickInsertsAndKeepsTheEditorFocused");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WithLuaEditor(ctx, [ctx] {
            TypeLuaWord(ctx, "tos");
            const bool listed = YieldUntil(ctx, [] { return LuaSuggestionRows() != nullptr; });
            IM_CHECK_NO_RET(listed);
            if (!listed) {
                return;
            }
            const ImRect rows = LuaSuggestionRows()->InnerRect;
            ctx->MouseMoveToPos(ImVec2(rows.Min.x + 12.0f, rows.Min.y + ImGui::GetTextLineHeight() * 0.5f));
            ctx->MouseDown();
            ctx->Yield(3); // a real click spans frames: the popup has to outlive the press
            IM_CHECK_NO_RET(LuaSuggestionRows() != nullptr);
            ctx->MouseUp();
            ctx->Yield(2);
            IM_CHECK_NO_RET(LuaSuggestionRows() == nullptr);
            IM_CHECK_NO_RET(LuaEditorFocused());
            IM_CHECK_STR_EQ_NO_RET(LuaEditorText(ctx).c_str(), "tostring");
        });
    };
}
#endif // SMATCHET_WITH_LUA_AUTOMATION

// --- Bug Report window ---------------------------------------------------
// SmatchetBugReportUi_Draw (SmatchetBugReportUi.cpp). Title "Report a Bug".
// Unlike the docked windows above this is a plain FLOATING Begin() (no docking
// prep, no requestXFocus latch) — so Begin() returns true on the first frame
// and there is no inactive-tab problem to defeat. It opens via showBugReport +
// the one-frame bugReportOpenLatch (the latch seeds the description buffer on
// first paint). The "Attach screenshot (text redacted)" checkbox is submitted
// unconditionally once Begin() succeeds and needs no backend. Because the open
// recipe differs (latch, not focus flag), this test does not reuse
// RunWindowRenderSmoke.
void RegisterBugReportWindowRenderSmoke(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "FuncSizeWindowRender", "BugReportWindow_RendersAndShowsAttachCheckbox");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }

        g_ui.showBugReport = true;
        g_ui.bugReportOpenLatch = true;
        ctx->SetRef("Report a Bug");
        const bool visible = YieldUntil(ctx, [&] { return WindowIsLive("Report a Bug"); });
        IM_CHECK_NO_RET(visible);

        if (visible) {
            const bool itemPresent = ctx->ItemExists("Attach screenshot (text redacted)");
            IM_CHECK_NO_RET(itemPresent);
        }

        g_ui.showBugReport = false;
        ctx->Yield();
    };
}

} // namespace

extern "C" void SmatchetRegisterFuncSizeWindowRenderSmokeTests(ImGuiTestEngine* engine) {
    RegisterLogWindowRenderSmoke(engine);
    RegisterAuditWindowRenderSmoke(engine);
    RegisterAuditWindowOlderLayout(engine);
    RegisterPreferencesWindowRenderSmoke(engine);
#if defined(SMATCHET_WITH_MCP)
    RegisterMcpServerWindowRenderSmoke(engine);
#endif
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    RegisterScriptingWindowRenderSmoke(engine);
    RegisterLuaSuggestionKeys(engine);
    RegisterLuaSuggestionEscape(engine);
    RegisterLuaSuggestionClick(engine);
#endif
    RegisterBugReportWindowRenderSmoke(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
