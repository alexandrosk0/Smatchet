// Mobile UI shell (dual-ui-mode-desktop-mobile plan, slice 3).
// Central architectural bet (see the plan): the host layer never learns about mobile
// mode. Every host keeps creating its empty viewport dockspace; the mobile shell is a
// single fullscreen NoDocking / NoTitleBar / NoSavedSettings window drawn on top, which
// fully occludes that dockspace. The shell is three fixed vertical bands — top app bar,
// flex page-content, bottom nav — plus an overlay drawer. Slice 3 ships the bare shell
// (app bar + bottom nav + empty page); page bodies reuse the desktop draw helpers from
// slice 4 onward. drawResolveUiMode + the Auto-mode width-hysteresis consts also live
// here so the whole mobile/Auto surface stays in one TU.
#include "SmatchetUI.h"
#include "Ui/MobileBackPure.h"
#include "Ui/SmatchetToast.h"
#include "AppController.h"
#include "ConfigManager.h"
#include "GridPane.h"
#include "SmatchetUiSession.h"
#include "SmatchetUiModeIds.h"
#include "TicketFieldEditorDescriptionPure.h"
#include "TicketFieldEditorLongTextPure.h"
#include "TrackerSetupPure.h"
#include "Ui/MarkdownPreviewRender.h"
#include "Ui/SmatchetTheme.h"
#include "Ui/SmatchetGridPaneWindows.h"
#include "Logger.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace
// (matches SmatchetUI.cpp). Positional-layout primitives use the ::ImGui:: real API.
#define ImGui SmatchetLocalizedImGui

#include <ghc/filesystem.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace {

// Auto-mode width-hysteresis consts + resolveAutoEffectiveUiMode now live in SmatchetUiModeIds.h
// (pure + unit-tested); drawResolveUiMode below feeds them a DPI-independent logical width.

// Smallest band heights, device-independent px. A band is as tall as the row of buttons it holds and no taller:
// every pixel above that is taken from the ticket list. The bottom nav keeps Android's 48 dp touch target.
constexpr float kBandMinHeightPx = 40.0f;
constexpr float kBottomNavMinHeightPx = 48.0f;

float BandHeight(float minDp) {
    const float density = SmatchetTheme::HostDensityScale();
    const float floorPx = minDp * (density > 0.0f ? density : 1.0f);
    const float row = ::ImGui::GetFrameHeight();
    return row > floorPx ? row : floorPx;
}

const char* const kListWindow = "Issues###MobileGridList";
const char* const kDetailWindow = "Details###MobileGridDetail";

// A pane that is alone in its dock slot shows no tab strip: the strip repeats the title under the app bar and costs a
// ticket row. A slot the user filled with both panes keeps its tabs, the only way to reach the second one.
void HideTabBarOfLonePane(const char* windowName) {
    const ::ImGuiWindow* window = ::ImGui::FindWindowByName(windowName);
    const bool shared = window != nullptr && window->DockNode != nullptr && window->DockNode->Windows.Size > 1;
    ::ImGuiWindowClass paneClass;
    if (!shared) {
        paneClass.DockNodeFlagsOverrideSet = ImGuiDockNodeFlags_NoTabBar;
    }
    ::ImGui::SetNextWindowClass(&paneClass); // in both cases: a window keeps the class it was given last
}

// Takes the caret as a tap beside the field does, and the text stays. An open cell editor is told that it was Back, so
// it saves what was typed.
void EndTyping(UiDrawSession& d) {
    SpreadsheetState& gs = d.focusedPane().gridState;
    gs.BackEndsEdit = !gs.EditingId.empty(); // the caret may be in any other field
    ::ImGui::ClearActiveID();
}

// A description is stored as rich text: the pane shows it formatted, as the tooltip of its cell on the desktop does.
// Parsed once per text, not per frame. UI thread only.
void DrawDescriptionValue(const std::string& fieldId, const std::string& rich, const std::string& plain) {
    struct ParsedText {
        std::uint64_t hash = 0;
        MarkdownPreviewRender::PreviewPlanPtr plan;
    };
    static std::map<std::string, ParsedText> s_byField;
    ParsedText& parsed = s_byField[fieldId];
    const std::uint64_t hash = MarkdownPreviewRender::HashContent(rich.empty() ? plain : rich);
    if (!parsed.plan || parsed.hash != hash) {
        parsed.plan = MarkdownPreviewRender::MakePlan();
        parsed.hash = hash;
        MarkdownPreviewRender::BuildPlan(TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown(rich, plain),
                                         *parsed.plan);
    }
    ::ImGui::PushID(fieldId.c_str());
    MarkdownPreviewRender::RenderPlan(*parsed.plan, MarkdownPreviewRender::Options());
    ::ImGui::PopID();
}

} // namespace

// A6 (Chromebook) host UI-mode hint — declared in SmatchetUiModeIds.h. TU-local storage so it lives
// in the one place that reads it (drawResolveUiMode below). The host sets it once at startup; it is
// read once per frame. External-linkage functions (no -Wunused-function risk); the flag is only ever
// set true by the ChromeOS/ARC host, so phone/tablet/desktop behaviour is unchanged.
static bool s_hostPrefersDesktopUi = false;
void SmatchetSetHostPrefersDesktopUi(bool prefers) { s_hostPrefersDesktopUi = prefers; }
bool SmatchetHostPrefersDesktopUi() { return s_hostPrefersDesktopUi; }

static float s_hostKeyboardHeight = 0.0f;
void SmatchetSetHostKeyboardHeight(float px) { s_hostKeyboardHeight = px > 0.0f ? px : 0.0f; }
float SmatchetHostKeyboardHeight() { return s_hostKeyboardHeight; }

// Resolves cfg.UiMode -> d.effectiveUiMode once per frame, delegating the decision to the pure,
// unit-tested resolveEffectiveUiMode (SmatchetUiModeIds.h): an explicit Desktop/Mobile pin wins; a
// host "prefers desktop" hint (A6 / ChromeOS) overrides Auto; otherwise the width hysteresis decides.
// The logical width is the raw io.DisplaySize.x (physical surface px on the Android EGL host) divided
// by the host density scale — without this divide a high-DPI phone's large pixel count (e.g. 1080 px
// at 2.6x) reads as a wide desktop and Auto never resolves Mobile. Desktop density is 1.0, so logical
// == physical there. d.effectiveUiMode is both the output AND the cross-frame hysteresis carry.
void SmatchetUI::drawResolveUiMode(UiDrawSession& d) {
    const float density = SmatchetTheme::HostDensityScale();
    const float logicalWidth = ::ImGui::GetIO().DisplaySize.x / (density > 0.0f ? density : 1.0f);
    d.effectiveUiMode =
        resolveEffectiveUiMode(d.cfg.UiMode, SmatchetHostPrefersDesktopUi(), logicalWidth, d.effectiveUiMode);
}

// The phone's Back key (Ui/MobileBackPure.h has the order). A host calls it between frames; false means the key is the
// system's: nothing was left to close, or this is the desktop layout.
bool SmatchetUI::HandleBack() {
    UiDrawSession& d = g_ui;
    if (d.effectiveUiMode != EffectiveUiMode::Mobile || ::ImGui::GetCurrentContext() == nullptr) {
        return false;
    }
    ::ImGuiContext& g = *::ImGui::GetCurrentContext();
    const bool firstRun = TrackerSetupPure::FirstRunMenuLocked(d.cfg, d.trackerSetupSkipped);
    const MobilePage home = mobilePageFromString(d.cfg.MobileHomePage);
    smatchet::ui::BackState state;
    state.popupOpen = g.OpenPopupStack.Size > 0;
    state.textActive = g.ActiveId != 0 && g.ActiveId == g.InputTextState.ID;
    state.drawerOpen = d.mobileDrawerOpen;
    state.detailsOpen = !firstRun && d.mobilePage == MobilePage::Grid && d.mobileDetailsOpen;
    state.homePage = firstRun || d.mobilePage == home;
    switch (smatchet::ui::DecideBack(state)) {
    case smatchet::ui::BackLayer::Popup:
        // The caret goes first: a field that has it would take an Esc for itself, and a one-line field would drop
        // what was typed.
        if (state.textActive) {
            EndTyping(d);
        }
        // A menu or a list closes as a tap beside it closes it. A dialog gets Esc, so it keeps its own answer to it
        // (a question about unsaved text included).
        if (g.OpenPopupStack.back().Window == nullptr ||
            (g.OpenPopupStack.back().Window->Flags & ImGuiWindowFlags_Modal) == 0) {
            ::ImGui::ClosePopupToLevel(g.OpenPopupStack.Size - 1, true);
            return true;
        }
        g.IO.AddKeyEvent(ImGuiKey_Escape, true);
        g.IO.AddKeyEvent(ImGuiKey_Escape, false);
        return true;
    case smatchet::ui::BackLayer::TextField:
        EndTyping(d);
        return true;
    case smatchet::ui::BackLayer::Drawer:
        d.mobileDrawerOpen = false;
        return true;
    case smatchet::ui::BackLayer::Details:
        d.mobileDetailsOpen = false;
        return true;
    case smatchet::ui::BackLayer::Page:
        d.mobilePage = home;
        return true;
    case smatchet::ui::BackLayer::Leave:
        break;
    }
    return false;
}

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E hook, the pattern of SmatchetUiTestRequestSaveBeforeSuspend: no test holds the live SmatchetUI.
namespace {
int g_uiTestBack = 0; // 0 idle, 1 requested, 2 ran and was not consumed, 3 ran and was consumed
bool g_uiTestBackSentEscape = false;
} // namespace
extern "C" void SmatchetUiTestRequestBack() { g_uiTestBack = 1; }
extern "C" int SmatchetUiTestBackResult() { return g_uiTestBack < 2 ? -1 : g_uiTestBack - 2; }
// The test engine empties the input queue before each frame, so a test cannot see the Esc arrive; it can ask for it.
extern "C" bool SmatchetUiTestBackSentEscape() { return g_uiTestBackSentEscape; }
void SmatchetUI::serviceUiTestBackRequest() {
    if (g_uiTestBack == 1) {
        const int queuedBefore = ::ImGui::GetCurrentContext()->InputEventsQueue.Size;
        g_uiTestBack = HandleBack() ? 3 : 2;
        const ::ImVector<::ImGuiInputEvent>& queue = ::ImGui::GetCurrentContext()->InputEventsQueue;
        g_uiTestBackSentEscape = queue.Size == queuedBefore + 2 && queue.back().Type == ImGuiInputEventType_Key &&
                                 queue.back().Key.Key == ImGuiKey_Escape && !queue.back().Key.Down;
    }
}
#endif

// Fullscreen mobile shell: occludes the host viewport dockspace with one borderless
// window holding the three fixed bands + the overlay drawer. Owns its own Begin/End and
// all style-var push/pop pairs.
void SmatchetUI::drawMobileShell(AppController& app, UiDrawSession& d) {
    // One-time seed of the active page from the persisted home page.
    if (!d.mobilePageSeeded) {
        d.mobilePage = mobilePageFromString(d.cfg.MobileHomePage);
        d.mobilePageSeeded = true;
    }

    // Desktop->Mobile edge (slice 5): detach io.IniFilename + load imgui_mobile.ini so the
    // mobile content-dock layout persists separately and the desktop imgui.ini is untouched.
    drawMobileEnsureIniAttached(d);

    // "Open Preferences" (the grid's welcome and error states, the toolbar, a command) asks for the desktop
    // window, which this shell never draws: here it means the Settings page.
    // First run: nothing but the setup page until a connection has worked or the user chose to look around.
    const bool firstRun = TrackerSetupPure::FirstRunMenuLocked(d.cfg, d.trackerSetupSkipped);
    if (d.requestPreferencesFocus) {
        d.requestPreferencesFocus = false;
        d.showPreferences = false;
        // On the setup page the request has nowhere to go; it must not pick the page the user lands on later.
        if (!firstRun) {
            d.mobilePage = MobilePage::Settings;
            d.mobileDrawerOpen = false;
        }
    }

    const float appBarH = BandHeight(kBandMinHeightPx);
    const float navH = BandHeight(kBottomNavMinHeightPx);
    SmatchetToastManager::Instance().SetPhoneLayout(true, firstRun ? 0.0f : navH);

    const ::ImGuiViewport* vp = ::ImGui::GetMainViewport();
    ::ImGui::SetNextWindowPos(vp->WorkPos);
    ::ImGui::SetNextWindowSize(vp->WorkSize);
    ::ImGui::SetNextWindowViewport(vp->ID);

    // Deliberately NO NoBringToFrontOnFocus: that flag pins a window to ImGui's back layer,
    // the same layer as the host DockSpaceOverViewport window. The host's empty central dock
    // node fills that layer with the dark ImGuiCol_DockingEmptyBg, which then paints OVER the
    // shell and renders it invisible (blank dark screen). The shell must occlude the host
    // viewport, so it stays in the normal (front) layer. NoNavFocus is kept (keyboard-nav only).
    const ImGuiWindowFlags kShellFlags =
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    ::ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ::ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ::ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ::ImVec2(0.0f, 0.0f));
    const bool open = ::ImGui::Begin("##MobileShell", nullptr, kShellFlags);
    ::ImGui::PopStyleVar(3);

    // The Grid page hosts a local DockSpace (list / detail split); other pages stay a single
    // fill child. The dockspace id is captured here and its windows submitted AFTER the shell
    // window closes (docked windows are top-level — the imgui_demo dockspace-host pattern).
    const bool gridPage = !firstRun && (d.mobilePage == MobilePage::Grid);
    unsigned int gridDockId = 0;
    if (open && firstRun) {
        drawMobileFirstRunPage(app, d);
    } else if (open) {
        const float totalH = ::ImGui::GetContentRegionAvail().y;
        // Bands are placed edge to edge: the item spacing ImGui adds between them would be empty screen.
        float bandY = ::ImGui::GetCursorPosY();
        // The pages about one view, the list and its editor, carry the view tabs between the app bar and the
        // content; other pages reserve no height for them.
        const bool viewTabs = gridPage || d.mobilePage == MobilePage::Views;
        const float switcherH = viewTabs ? BandHeight(kBandMinHeightPx) : 0.0f;
        const float contentH = totalH - appBarH - navH - switcherH;

        if (::ImGui::BeginChild("##MobileAppBar", ::ImVec2(0.0f, appBarH), false, ImGuiWindowFlags_NoScrollbar)) {
            drawMobileTopAppBar(app, d);
        }
        ::ImGui::EndChild();

        bandY += appBarH;
        ::ImGui::SetCursorPosY(bandY);

        if (viewTabs) {
            drawMobileViewQuickSwitcher(app, d, switcherH);
            bandY += switcherH;
            ::ImGui::SetCursorPosY(bandY);
        }

        const float pageH = contentH > 0.0f ? contentH : 0.0f;
        if (gridPage) {
            gridDockId = ::ImGui::GetID("MobileContentDock");
            ::ImGui::DockSpace(gridDockId, ::ImVec2(0.0f, pageH), ImGuiDockNodeFlags_None);
        } else {
            // Pages of text and fields keep clear of the screen edge; the shell window itself has no padding.
            if (::ImGui::BeginChild("##MobilePage", ::ImVec2(0.0f, pageH), ImGuiChildFlags_AlwaysUseWindowPadding)) {
                drawMobilePageContent(app, d);
            }
            ::ImGui::EndChild();
        }

        bandY += pageH;
        ::ImGui::SetCursorPosY(bandY);
        if (::ImGui::BeginChild("##MobileNav", ::ImVec2(0.0f, navH), false, ImGuiWindowFlags_NoScrollbar)) {
            drawMobileBottomNav(app, d);
        }
        ::ImGui::EndChild();
    }
    ::ImGui::End();

    // Grid dock windows are top-level (submitted after the shell window) so they dock into
    // MobileContentDock rather than nesting inside the shell.
    if (gridPage && gridDockId != 0) {
        drawMobileGridDockWindows(app, d, gridDockId);
    }

    // Every frame, whatever page is shown: the embedded grid only enqueues cell edits, and the desktop
    // pump lives in drawGridPaneWindows, which the mobile shell never runs — without this an edit made
    // here would sit in memory, never sent or saved to the offline queue.
    pumpGridFieldEditsOncePerFrame(app, d, app.GetTrackerConnectivityBannerForUi(nullptr));

    // Drawer is an overlay drawn after (above) the shell window.
    if (firstRun) {
        d.mobileDrawerOpen = false;
    }
    drawMobileDrawer(app, d);

    // Views confirm modals at shell level — must run every frame, not inside the drawer body:
    // a dirty view-switch latches the discard-confirm flag AND closes the drawer (#1117), so a
    // drawer-nested modal would never render and the switch would latch unresolvably. Submitted
    // after the drawer so the popup overlays on top; same-frame consume of the just-set flag.
    drawMobileViewsModals(app, d);

    // Persist mobile dock geometry: with io.IniFilename detached, ImGui raises
    // WantSaveIniSettings on a dirty layout instead of auto-writing imgui.ini — route it to
    // imgui_mobile.ini. Local sub-ms write, mirrors the desktop imgui.ini save path (Pillar 2).
    ::ImGuiIO& io = ::ImGui::GetIO();
    if (io.WantSaveIniSettings) {
        ::ImGui::SaveIniSettingsToDisk(ConfigManager::GetMobileImGuiSettingsPath().c_str());
        io.WantSaveIniSettings = false;
    }
}

// Top app bar: hamburger toggles the drawer; the active page name is the title.
void SmatchetUI::drawMobileTopAppBar(AppController& app, UiDrawSession& d) {
    (void)app;
    ::ImGui::AlignTextToFramePadding();
    // The menu button is drawn as three lines: the Android font has no U+2630, which showed as a "?" box.
    const float side = ::ImGui::GetFrameHeight();
    if (::ImGui::Button("##MobileMenu", ::ImVec2(side, side))) {
        d.mobileDrawerOpen = !d.mobileDrawerOpen;
    }
    {
        const ::ImVec2 lo = ::ImGui::GetItemRectMin();
        const ::ImVec2 hi = ::ImGui::GetItemRectMax();
        const float inset = side * 0.28f;
        const float thickness = (side * 0.07f) > 1.5f ? (side * 0.07f) : 1.5f;
        const ::ImU32 col = ::ImGui::GetColorU32(ImGuiCol_Text);
        for (int i = 0; i < 3; ++i) {
            const float y = lo.y + side * (0.32f + 0.18f * static_cast<float>(i));
            ::ImGui::GetWindowDrawList()->AddLine(::ImVec2(lo.x + inset, y), ::ImVec2(hi.x - inset, y), col, thickness);
        }
    }
    ::ImGui::SameLine();
    ::ImGui::Text("Smatchet \xe2\x80\x94 %s", mobileNavPageLabel(mobilePageToString(d.mobilePage)).c_str());
}

// Resolve the focused grid pane for the mobile paths (slice 5/10). The desktop
// drawGridPaneWindows loop is skipped in mobile mode, so ensure panes are loaded and
// pick the focused pane (fallback to the front pane, persisting its id). Returns null
// only when there are no panes at all.
GridPane* SmatchetUI::ensureFocusedMobileGridPane(UiDrawSession& d) {
    SmatchetGridPaneWindows::EnsurePanesLoaded(d);
    GridPane* focused = FindGridPaneById(d.gridPanes, d.focusedPaneId);
    if (focused == nullptr && !d.gridPanes.empty()) {
        focused = &d.gridPanes.front();
        d.focusedPaneId = focused->id;
    }
    return focused;
}

// Mark the resolved pane focused, point AppController's focused-context delegators at it,
// kick its active-view sync, and draw the embedded grid body against it (the shared grid
// helpers — header/cells/new-issue — route through activePaneForDraw). Mirrors the desktop
// drawGridPaneWindows per-frame setup; shared by the single-fill Grid page + the dockspace
// Tickets window so the setup lives in exactly one place.
void SmatchetUI::drawEmbeddedFocusedGrid(AppController& app, UiDrawSession& d, GridPane& focused) {
    for (GridPane& p : d.gridPanes) {
        p.focused = (p.id == focused.id);
    }
    app.SetFocusedPane(focused.id);
    syncFocusedPaneWithActiveView(app, d, focused, false);
    const TrackerConnectivityBannerForUi trackerBanner = app.GetTrackerConnectivityBannerForUi(nullptr);
    d.activePaneForDraw = &focused;
    drawActiveProjectWindow(app, d, focused, trackerBanner, /*embedded=*/true);
    d.activePaneForDraw = nullptr;
    // A grid.search.focus request the header did not take this frame counts down and expires,
    // as in the desktop pane loop.
    if (focused.gridSearchFocusFramesLeft > 0) {
        --focused.gridSearchFocusFramesLeft;
    }
    // The mobile shell never runs drawGridPaneWindows, so it owns this drain itself. Skipping
    // it would not merely drop a search-box Enter: the latch is session state, so it would sit
    // set until a later desktop frame applied it stale (the hazard DrawNewPaneMenu's
    // embedded-suppression comment documents for paneAddRequest).
    drainPaneDeferredActions(app, d);
}

// Page content (slice 4): single-panel fill. Each page draws one desktop helper with
// embedded=true, which suppresses that helper's dock-window chrome (Begin/End/focus/
// open-gate/persist) so its body fills the mobile page child. The desktop draw paths are
// untouched (embedded defaults to false at every desktop call-site).
void SmatchetUI::drawMobilePageContent(AppController& app, UiDrawSession& d) {
    switch (d.mobilePage) {
    case MobilePage::Grid: {
        // Single-panel fill: resolve the focused pane (shared with the dockspace path)
        // then draw the embedded grid body against it.
        GridPane* focused = ensureFocusedMobileGridPane(d);
        if (focused != nullptr) {
            drawEmbeddedFocusedGrid(app, d, *focused);
        }
        break;
    }
    case MobilePage::Views:
        drawViewsDashboardWindow(app, d, /*embedded=*/true);
        break;
    case MobilePage::Log:
        drawLogWindow(d, /*embedded=*/true);
        break;
    case MobilePage::Settings:
        drawPreferencesWindow(app, d, /*embedded=*/true);
        break;
    case MobilePage::Ai:
#if defined(SMATCHET_WITH_AI)
        drawAiAssistantPanel(app, d, /*embedded=*/true);
#else
        (void)app;
        ::ImGui::PushTextWrapPos(0.0f);
        ::ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("mobile.ai.not_built", "AI assistant is not built in this configuration."));
        ::ImGui::PopTextWrapPos();
#endif
        break;
    }
}

// Bottom nav: one equal-width button per configured page; the active page is highlighted.
void SmatchetUI::drawMobileBottomNav(AppController& app, UiDrawSession& d) {
    (void)app;
    const std::vector<std::string>& pages = d.cfg.MobileNavPages;
    const int count = static_cast<int>(pages.size());
    if (count <= 0) {
        return;
    }
    const float spacing = ::ImGui::GetStyle().ItemSpacing.x;
    // The same room at both ends as between two buttons.
    const float avail = ::ImGui::GetContentRegionAvail().x - spacing * 2.0f;
    ::ImGui::SetCursorPosX(::ImGui::GetCursorPosX() + spacing);
    const float btnW = (avail - spacing * static_cast<float>(count - 1)) / static_cast<float>(count);
    const float btnH = ::ImGui::GetContentRegionAvail().y;

    // One font size for the whole row, small enough that the longest label fits its button: five pages on a
    // phone cut "Settings" short at the base size.
    const float textRoom = btnW - ::ImGui::GetStyle().FramePadding.x * 2.0f;
    float widest = 0.0f;
    for (int i = 0; i < count; ++i) {
        const float w = ::ImGui::CalcTextSize(mobileNavPageLabel(pages[static_cast<std::size_t>(i)]).c_str()).x;
        widest = w > widest ? w : widest;
    }
    const float fit = (widest > textRoom && widest > 0.0f && textRoom > 0.0f) ? (textRoom / widest) : 1.0f;
    // PushFont takes the size before the global scale, so the base size is scaled here, not GetFontSize().
    ::ImGui::PushFont(nullptr, ::ImGui::GetStyle().FontSizeBase * fit);

    for (int i = 0; i < count; ++i) {
        if (i > 0) {
            ::ImGui::SameLine();
        }
        const MobilePage page = mobilePageFromString(pages[static_cast<std::size_t>(i)]);
        const bool active = (page == d.mobilePage);
        if (active) {
            ::ImGui::PushStyleColor(ImGuiCol_Button, ::ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        ::ImGui::PushID(i);
        if (::ImGui::Button(mobileNavPageLabel(pages[static_cast<std::size_t>(i)]).c_str(), ::ImVec2(btnW, btnH))) {
            d.mobilePage = page;
            d.mobileDrawerOpen = false;
        }
        ::ImGui::PopID();
        if (active) {
            ::ImGui::PopStyleColor();
        }
    }
    ::ImGui::PopFont();
}

// Overlay drawer (slide-in left panel). Slice 3 minimal: a dimmed full-screen catcher
// that closes on outside-click + a left panel listing the nav pages. Real drawer content
// (account, theme, mode toggle) lands later.
void SmatchetUI::drawMobileDrawer(AppController& app, UiDrawSession& d) {
    if (!d.mobileDrawerOpen) {
        return;
    }
    const ::ImGuiViewport* vp = ::ImGui::GetMainViewport();
    const float drawerW = vp->WorkSize.x * 0.72f;

    // Full-screen dim catcher behind the panel.
    ::ImGui::SetNextWindowPos(vp->WorkPos);
    ::ImGui::SetNextWindowSize(vp->WorkSize);
    ::ImGui::SetNextWindowViewport(vp->ID);
    ::ImGui::SetNextWindowBgAlpha(0.45f);
    const ImGuiWindowFlags kScrimFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
                                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
    ::ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ::ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (::ImGui::Begin("##MobileDrawerScrim", nullptr, kScrimFlags)) {
        if (::ImGui::IsWindowHovered() && ::ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            d.mobileDrawerOpen = false;
        }
    }
    ::ImGui::End();
    ::ImGui::PopStyleVar(2);

    // Left panel.
    ::ImGui::SetNextWindowPos(vp->WorkPos);
    ::ImGui::SetNextWindowSize(::ImVec2(drawerW, vp->WorkSize.y));
    ::ImGui::SetNextWindowViewport(vp->ID);
    const ImGuiWindowFlags kPanelFlags =
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNavFocus;
    const bool panelBegin = ::ImGui::Begin("##MobileDrawerPanel", nullptr, kPanelFlags);
    if (panelBegin) {
        ::ImGui::TextDisabled("%s", SmatchetLocalization::T("mobile.drawer.pages", "Pages"));
        ::ImGui::Separator();
        // Full 5-page universe (not just the visible MobileNavPages subset) so a
        // page hidden from the bottom nav stays reachable from the drawer.
        static const char* const kAllPageIds[] = {"grid", "views", "log", "settings", "ai"};
        for (const char* id : kAllPageIds) {
            const bool selected = (mobilePageFromString(id) == d.mobilePage);
            if (::ImGui::Selectable(mobileNavPageLabel(id).c_str(), selected)) {
                d.mobilePage = mobilePageFromString(id);
                d.mobileDrawerOpen = false;
            }
        }
        ::ImGui::Spacing();
        ::ImGui::TextDisabled("%s", SmatchetLocalization::T("mobile.page.views", "Views"));
        ::ImGui::Separator();
        // Slice 6 — reuse the desktop Views sidebar (search / activate / rename /
        // duplicate / delete) inside the drawer; picking a view closes the drawer.
        drawMobileDrawerViews(app, d);
    }
    ::ImGui::End();
}

// Grid page dock windows (slice 5): the ticket list (reuses the embedded desktop grid body)
// and the read-only issue-detail pane, docked top/bottom inside MobileContentDock. Submitted
// as top-level windows after the shell closes. The focused-pane setup mirrors the desktop
// drawGridPaneWindows loop (skipped in mobile) so the embedded grid renders against the
// focused pane's live context.
void SmatchetUI::drawMobileGridDockWindows(AppController& app, UiDrawSession& d, unsigned int gridDockId) {
    if (d.mobileDockNeedsSeed) {
        seedMobileGridDock(gridDockId);
        d.mobileDockNeedsSeed = false;
    }

    GridPane* focused = ensureFocusedMobileGridPane(d);

    const ImGuiWindowFlags kDockWinFlags = ImGuiWindowFlags_NoCollapse;
    // The aliased wrapper Begin translates the visible "Tickets"/"Details" title while the
    // "###" suffix keeps the dock ID stable, so seedMobileGridDock's raw DockBuilder strings
    // keep matching in every language.
    HideTabBarOfLonePane(kListWindow);
    if (ImGui::Begin(kListWindow, nullptr, kDockWinFlags)) {
        if (focused != nullptr) {
            drawEmbeddedFocusedGrid(app, d, *focused);
        } else {
            ::ImGui::TextDisabled("%s", SmatchetLocalization::T("mobile.grid.no_pane", "No grid pane."));
        }
    }
    ::ImGui::End();

    if (!updateMobileDetailsOpen(d, focused)) {
        return; // the list has the whole page until a ticket is asked for
    }
    HideTabBarOfLonePane(kDetailWindow);
    if (ImGui::Begin(kDetailWindow, nullptr, kDockWinFlags)) {
        drawMobileGridDetail(app, d, focused);
    }
    ::ImGui::End();
}

// Details is shown only once the user asks for a ticket: a tap on its key cell latches the request on the press, and
// the pane opens after the finger is lifted (a layout change under the finger would hand the release to another row).
// It never opens while a cell is being edited, so it cannot cover the editor. While open it follows the active
// ticket; its Close button, Back, or having no active ticket closes it. ImGui keeps the closed pane's dock slot.
bool SmatchetUI::updateMobileDetailsOpen(UiDrawSession& d, GridPane* focused) {
    if (focused == nullptr || focused->gridState.ActiveIssueId.empty()) {
        d.mobileDetailsOpen = false;
        d.mobileDetailsRequested = false;
        return false;
    }
    SpreadsheetState& gs = focused->gridState;
    // An edit whose row a sync moved out of view is never drawn again and keeps its id; it has no caret and no popup.
    const bool editorShown = !gs.EditingId.empty() && (gs.EditJustStarted || ::ImGui::GetActiveID() != 0 ||
                                                       ::ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
    if (d.mobileDetailsRequested && !editorShown && !::ImGui::IsAnyMouseDown()) {
        d.mobileDetailsRequested = false;
        if (!d.mobileDetailsOpen) {
            d.mobileDetailsOpen = true;
            d.mobileDetailsRevealFrames = 3; // until the list has its smaller size
        }
    }
    if (d.mobileDetailsOpen && d.mobileDetailsRevealFrames > 0) {
        --d.mobileDetailsRevealFrames;
        if (gs.ActiveRow >= 0) {
            gs.ScrollToRow = gs.ActiveRow; // the ticket just tapped stays in view above its details
            gs.ScrollToCol = 0;
        }
    }
    return d.mobileDetailsOpen;
}

// One-shot DockBuilder seed: split MobileContentDock vertically, list on top, the
// issue-detail pane on the bottom, which leaves three rows of tickets in view. Runs only when the saved
// imgui_mobile.ini has no docked ticket list on mobile entry; afterwards the saved layout (incl. a user-dragged split
// ratio) wins.
void SmatchetUI::seedMobileGridDock(unsigned int gridDockId) {
    // Size the split from the dockspace the shell drew this frame, not from the whole viewport: the detail pane
    // keeps the height it is seeded with, so a share of the viewport left the ticket list a sliver between the app
    // bar, the view switcher and the bottom nav.
    ::ImVec2 seedSize = ::ImGui::GetMainViewport()->WorkSize;
    if (const ::ImGuiDockNode* live = ::ImGui::DockBuilderGetNode(gridDockId)) {
        if (live->Size.x > 0.0f && live->Size.y > 0.0f) {
            seedSize = live->Size;
        }
    }
    ::ImGui::DockBuilderRemoveNode(gridDockId);
    ::ImGui::DockBuilderAddNode(gridDockId, ImGuiDockNodeFlags_DockSpace);
    ::ImGui::DockBuilderSetNodeSize(gridDockId, seedSize);
    ImGuiID bottomNode = 0;
    ImGuiID topNode = 0;
    ::ImGui::DockBuilderSplitNode(gridDockId, ImGuiDir_Down, 0.38f, &bottomNode, &topNode);
    ::ImGui::DockBuilderDockWindow(kListWindow, topNode);
    ::ImGui::DockBuilderDockWindow(kDetailWindow, bottomNode);
    ::ImGui::DockBuilderFinish(gridDockId);
}

// Read-only issue-detail pane: the active ticket's id + each visible column's label/value,
// reusing the same date-display + clipped-text renderers as the grid cells. No editing here
// (cells stay editable in the list); this is a compact master/detail preview for small screens.
void SmatchetUI::drawMobileGridDetail(AppController& app, UiDrawSession& d, GridPane* focused) {
    if (focused == nullptr) {
        ::ImGui::TextDisabled("%s", SmatchetLocalization::T("mobile.grid.no_pane", "No grid pane."));
        return;
    }
    GridPane& pane = *focused;
    const std::string& activeId = pane.gridState.ActiveIssueId;
    // The pane has no tab strip, so its first row names the ticket and holds the way out, always in view.
    const char* closeLabel = SmatchetLocalization::T("common.close", "Close");
    const float closeW = ::ImGui::CalcTextSize(closeLabel).x + ::ImGui::GetStyle().FramePadding.x * 2.0f;
    ::ImGui::AlignTextToFramePadding();
    ::ImGui::TextUnformatted(activeId.c_str());
    ::ImGui::SameLine();
    ::ImGui::SetCursorPosX(::ImGui::GetCursorPosX() + ::ImGui::GetContentRegionAvail().x - closeW);
    if (::ImGui::Button((std::string(closeLabel) + "###MobileDetailClose").c_str())) {
        d.mobileDetailsOpen = false;
    }
    if (::ImGui::BeginChild("##MobileDetailBody")) {
        drawMobileGridDetailBody(app, d, pane, activeId);
    }
    ::ImGui::EndChild();
}

void SmatchetUI::drawMobileGridDetailBody(AppController& app, UiDrawSession& d, GridPane& pane,
                                          const std::string& activeId) {
    const auto ticketsSnap = pane.ticketsSnapshot;
    if (!ticketsSnap) {
        ::ImGui::TextDisabled("%s", SmatchetLocalization::T("mobile.grid.no_tickets", "No tickets loaded."));
        return;
    }
    const std::vector<CachedTicket>& tickets = *ticketsSnap;
    const CachedTicket* active = nullptr;
    for (const CachedTicket& t : tickets) {
        if (t.id == activeId) {
            active = &t;
            break;
        }
    }
    if (active == nullptr) {
        ::ImGui::TextDisabled("%s", SmatchetLocalization::T("mobile.grid.ticket_not_in_view",
                                                            "Selected ticket is not in the current view."));
        return;
    }

    ViewDefinition* activeView = resolvePaneView(d, pane);
    // Per-pane catalog READ routing + column resolution (shared helper with the desktop grid):
    // route the mobile pane through its OWN context catalog when populated. Single-pane on
    // mobile today, but a cross-backend mobile pane still gets its own field metadata.
    const TrackerFieldCatalogIndex* catalogIndexPtr = nullptr;
    const std::vector<TicketGridColumn>& columns =
        resolvePaneCatalogAndColumns_(app, pane, activeView, &catalogIndexPtr);
    const TrackerFieldCatalogIndex& catalogIndex = *catalogIndexPtr;

    ::ImGui::Separator();
    for (const TicketGridColumn& column : columns) {
        if (column.ColumnKind == TicketGridColumn::Kind::Id) {
            continue;
        }
        const std::string value = active->GetFieldValue(column.FieldId);
        const TrackerField* fieldMeta = catalogIndex.Find(column.FieldId);
        const std::string display = DisplayValueForTrackerDateField(
            column.FieldId, fieldMeta, value, d.cfg.DateFormatOption, d.cfg.DateCompactRelativeThresholdDays);
        ::ImGui::TextDisabled("%s", column.Label.c_str());
        // The whole value: this pane is where a text the list had to cut can be read.
        if (!display.empty() && IsDescriptionLikeFieldId(column.FieldId)) {
            DrawDescriptionValue(column.FieldId, active->GetFieldRichValue(column.FieldId), value);
        } else {
            ::ImGui::PushTextWrapPos(0.0f);
            ::ImGui::TextUnformatted(display.empty() ? "-" : display.c_str());
            ::ImGui::PopTextWrapPos();
        }
        ::ImGui::Spacing();
    }
}

// Desktop->Mobile ini edge. Captures the host's desktop imgui.ini pointer, flushes the live
// desktop layout to it (ImGui only autosaves every IniSavingRate, so a dock change made just
// before the edge would otherwise be lost), detaches it (so ImGui stops auto-saving desktop
// dock nodes), drops the in-memory desktop layout, and loads imgui_mobile.ini if present.
// Absent file -> arm the DockBuilder seed. Idempotent: re-runs are no-ops while
// mobileDockSeeded stays true and the ini is still detached. An attached ini means a new ImGui
// context: Android can start the app again in the process that Back left alive, where `d` still
// says "seeded" but the new context has no layout, and the list would come up as a loose window.
void SmatchetUI::drawMobileEnsureIniAttached(UiDrawSession& d) {
    ::ImGuiIO& io = ::ImGui::GetIO();
    if (d.mobileDockSeeded && io.IniFilename == nullptr) {
        return;
    }
    d.savedDesktopIniFilename = io.IniFilename;
    if (io.IniFilename != nullptr) {
        ::ImGui::SaveIniSettingsToDisk(io.IniFilename);
    }
    io.IniFilename = nullptr;
    ::ImGui::ClearIniSettings();
    const std::string mobileIni = ConfigManager::GetMobileImGuiSettingsPath();
    bool loaded = false;
    {
        std::error_code ec;
        if (ghc::filesystem::exists(mobileIni, ec) && !ec) {
            ::ImGui::LoadIniSettingsFromDisk(mobileIni.c_str());
            loaded = true;
        }
    }
    // A layout saved before the ticket list was ever shown (the app was closed on the first-run page) holds no
    // dock slot for it; without the seed the list and the detail pane would come up as loose windows.
    const ::ImGuiWindowSettings* list = ::ImGui::FindWindowSettingsByID(::ImHashStr(kListWindow));
    d.mobileDockNeedsSeed = !loaded || list == nullptr || list->DockId == 0;
    d.mobileDockSeeded = true;
    io.WantSaveIniSettings = false;
    LOG_DEBUG("Mobile shell: attached imgui_mobile.ini (loaded=%d, willSeed=%d)", loaded ? 1 : 0,
              d.mobileDockNeedsSeed ? 1 : 0);
}

// Mobile->Desktop ini edge. Flushes mobile geometry one last time, drops the mobile layout,
// re-attaches the captured desktop imgui.ini pointer, and reloads it so desktop windows come
// back exactly as saved (nothing in the mobile session ever writes imgui.ini). Resets the seed
// latches. MUST run at end-of-frame (SmatchetUI::EndFrame, called by the host after the plugin
// windows and right before ImGui::Render), after every window has ended: the reload rebuilds the
// dock tree immediately, and a window submitted later in the same frame would find its node not
// LastFrameAlive and undock (imgui.cpp ~21208).
void SmatchetUI::drawMobileRestoreDesktopIni(UiDrawSession& d) {
    if (!d.mobileDockSeeded) {
        return;
    }
    ::ImGui::SaveIniSettingsToDisk(ConfigManager::GetMobileImGuiSettingsPath().c_str());
    ::ImGui::ClearIniSettings();
    ::ImGuiIO& io = ::ImGui::GetIO();
    io.IniFilename = d.savedDesktopIniFilename;
    d.savedDesktopIniFilename = nullptr;
    if (io.IniFilename != nullptr) {
        ::ImGui::LoadIniSettingsFromDisk(io.IniFilename);
    }
    io.WantSaveIniSettings = false;
    d.mobileDockSeeded = false;
    d.mobileDockNeedsSeed = false;
    d.mobilePageSeeded = false;
    LOG_DEBUG("Mobile shell: restored desktop imgui.ini");
}

#undef ImGui
