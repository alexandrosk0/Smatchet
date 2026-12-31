#include "SmatchetUI.h"
#include "SmatchetAppUpdateCheck.h"
#include "DraftStore.h"
#include "AppController.h"
#include "PluginHost.h"
#include <nlohmann/json.hpp> // fan-in Phase 2: AppController.h closed the transitive json door (json_fwd); this TU uses nlohmann::json directly.
#include "SmatchetViewVisibility.h"
#include "SmatchetBottomPanelDrag.h"
#include "SmatchetStatusBarUi.h"
#include "Commands/CommandPaletteUi.h"
#include "Commands/PaletteOpenLatch.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/ScenarioCaptureQuiesce.h"
#include "Commands/PaneCommands.h"
#include "Commands/ViewCommands.h"
#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "TrackerGridFieldDisplay.h"
#include "SmatchetGridUiSupport.h"
#include "SmatchetImageTextureCache.h"
#include "SmatchetAttachmentPreviewUi.h"
#include "SmatchetTheme.h"
#include "SmatchetUiDensity.h"
#include "Ui/TouchInputRouter.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetLinkGesture.h"
#include "Ui/StartupConfigWarningText.h"
#include "Logger.h"
#include "TicketGridModel.h"
#include "UiPerfMonitor.h"
#include "SmatchetPerfUi.h"
#include "SmatchetPlanDocViewerUi.h"
#include "SmatchetGridPaneWindows.h"
#include "SmatchetViewsDashboardUi_detail.h"
#include "SmatchetBugReportUi.h"
#include "SmatchetQuickCreateIssueUi.h"
#include "SmatchetAboutUi.h"
#include "SmatchetTicketChangeNotifications.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "Win32PickFiles.h"
#if defined(SMATCHET_WITH_MCP)
#include "SmatchetMcpServerUi.h"
#include "SmatchetAiAssistantUi.h"
#endif
#include "SmatchetToast.h"
#include "Ui/GridPaneRows.h"
#include "LeftViewHistoryService.h"
#include "SmatchetLeftViewHistoryUi.h"
#include "SmatchetNotificationCenterUi.h"
#include "SmatchetImGuiFonts.h"
#include "Ui/SmatchetCjkFonts.h"
#include "SmatchetLocalization.h"
#if defined(SMATCHET_WITH_WHISPER)
#include "SmatchetWhisperOverlayUi.h"
#include "DictationInsertionRouter.h"
#endif
#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <chrono>
#include <exception>
#include <mutex>
#include <string>
#include <vector>

UiDrawSession g_ui;
static SmatchetPerfUi g_perfUi;

#if defined(_WIN32)
static bool g_openFilePathsHandlerInstalled = false;
#endif

// Forward decls for helpers shared with SmatchetUI_Layout.cpp / SmatchetUI_MainMenu.cpp.
// Declarations duplicated here (and in SmatchetUI_Internal.h) so this TU can keep using
// the raw `imgui.h` macro setup of SmatchetLocalizedImGui without dragging in the internal
// header's redefinitions (which clash with `imgui_internal.h` consumers further down).
namespace smatchet {
namespace ui_detail {
void PersistWindowOpenPreferences(UiDrawSession& d);
void DrainAppUpdateCheck(UiDrawSession& d);
void DrawAppUpdateModal(AppController& app, UiDrawSession& d);
} // namespace ui_detail
} // namespace smatchet

static void ApplyLoggingSettingsFromConfig(const TrackerConfig& cfg) {
    Logger::Instance().SetMinLevel(Logger::ParseLogLevelString(cfg.LogMinLevel, LogLevel::Info));
    Logger::Instance().SetLogTrackerHttpBodies(cfg.LogTrackerHttpBodies);
    Logger::Instance().SetLogP4Io(cfg.LogP4Io);
}

// `SmatchetUI::prepareTopLevelWindow`, `SmatchetUI::repairTopLevelWindow`,
// `SmatchetUI::resetWindowLayoutToDefault`, and the free function
// `SmatchetUI_ResetLayoutToDefault` moved to `SmatchetUI_Layout.cpp` per
// `docs/plans/shipped/large-files-and-phase-2.md` § A4.

namespace {

// At the end of Draw, after every Core window: an OS file drop no zone claimed this frame goes where every drop went
// before the drop zones existed (plan input-ux-w3-attachments-drop-paste, S6). The viewer sorts
// markdown from the rest and says so when a file was not opened.
void routeUnclaimedFileDrop(UiDrawSession& d) {
    std::vector<std::string> unclaimed = smatchet::ui::FileDropEndFrameTakeUnclaimed();
    if (!unclaimed.empty()) {
        smatchet::PlanDocViewerOpenDroppedPaths(d, unclaimed);
    }
}

} // namespace

void SmatchetUI::Draw(AppController& app) {
    // Marks "inside Draw": an OS drop callback that runs from a message loop inside this frame is refused.
    smatchet::ui::DrawScope linkDropScope;
    UiDrawSession& d = g_ui;
    // Before any window draws: a dropped file posted by the host since the last frame is offered to
    // this frame's drop zones (Ui/SmatchetFileDrop.h).
    smatchet::ui::FileDropBeginFrame();
    // Before any window draws: hands the caret back to the field that had it when the last modal closed.
    smatchet::ui::ServiceDialogFocusReturn();
    // Dictation reload before the palette, Quick Create and bug report overlays draw. It covers splices from
    // hosts that also drain the dispatcher before NewFrame, such as the spawn and Android loops (#2458).
    SmatchetLocalizedImGui::ApplyPendingDictationReload();
    drawInitConfigOnce(app, d);
    drawResolveUiMode(d);
    drawApplyAppearanceSettings(d);
    drawPerFrameTicksAndHandlers(app, d);
    // Deferred view-create/-delete latches (Pillar 3 crash fix — see
    // UiDrawSession::viewsPendingCreate / viewsPendingDeleteActive): the store
    // mutations run HERE, before any ViewDefinition* is resolved for the frame, so
    // they can never invalidate a live pointer held by the dashboard / pane draw
    // contexts. Every Views store mutation that resizes the vector MUST go through
    // one of these latches — never mid-frame from a click handler.
    applyPendingViewCreate(app, d);
    applyPendingViewDelete(app, d);
    // A pasted or dropped issue link text, and the gesture's next step; it can add a view, so it runs here too.
    applyPendingLinkGesture(app, d);
    UiPerfMonitor::Instance().BeginFrame();
    SmatchetImageTextureCache::TickPendingDestroys();
    drawPreWindowOverlays(app, d);

    SMATCHET_UI_PERF_SCOPE("SmatchetUI::Draw");
    // Per-frame view/connectivity state (incl. the MainThreadDispatcher drain that runs
    // worker-thread callbacks) must execute in BOTH modes — so it stays ahead of the fork.
    drawViewStateAndConnectivity(app, d);

    // Mobile fork (dual-ui-mode-desktop-mobile plan, slice 3). The host viewport dockspace
    // is already created by the host layer; the mobile shell is a fullscreen window drawn
    // on top of it. Skip the entire desktop chrome + docked-window path; global overlays
    // (toasts + update modal) and end-of-frame persistence still run.
    //
    // While the mobile ini is attached (mobileDockSeeded) the live dock tree is the mobile one,
    // so the Mobile->Desktop edge frame still draws the shell and swaps the ini back only in
    // EndFrame, which the host calls after the plugin windows (the Scripting window, Lua script
    // windows) have been submitted too. A swap before any window rebuilds dock nodes the host's
    // DockSpaceOverViewport has already walked this frame, so they are not LastFrameAlive and
    // BeginDocked undocks that window (imgui.cpp ~21208) — the undocked layout then autosaves.
    // Desktop windows first submit next frame, after the host marks the tree alive.
    if (d.effectiveUiMode == EffectiveUiMode::Mobile || d.mobileDockSeeded) {
        drawMobileShell(app, d);
        drawGlobalOverlays(app, d);
        smatchet::ui::SetLinkTextDropAcceptable(false);
        routeUnclaimedFileDrop(d);
        drawEndOfFramePersistence(d);
        return;
    }

    drawChromeAndModeToggles(app, d);
    drawSecondaryWindows(app, d);
    // P4V-style bottom-panel gestures: splitter drag-to-hide + the drag-up reveal grip.
    // Runs after the docked windows so this frame's dock tree is settled.
    SmatchetBottomPanelDrag::Tick(d);
    drawDockDebugOverlay(d);
    // Shared "Set shortcut..." quick-bind modal. Drawn late (top level, after the toolbar
    // + palette have submitted their context menus this frame) so a request latched this
    // frame opens the modal this frame, and the modal stacks above all docked windows.
    drawQuickBindPopup(app, d);
    // Dialogs first: the paste note then sees a modal one of them opened this frame.
    drawLinkGestureDialogs(d);
    noteLinkGesturePasteChord(d);
    routeUnclaimedFileDrop(d);
    drawEndOfFramePersistence(d);
}

void SmatchetUI::EndFrame() {
    if (shiftHiddenForPaste_) {
        // ImGui asserts at the end of the frame that io.KeyMods still matches the keys that are down.
        ::ImGuiIO& io = ::ImGui::GetIO();
        io.KeyMods |= ImGuiMod_Shift;
        io.KeyShift = true;
        shiftHiddenForPaste_ = false;
    }
    UiDrawSession& d = g_ui;
    if (d.effectiveUiMode == EffectiveUiMode::Desktop && d.mobileDockSeeded) {
        drawMobileRestoreDesktopIni(d);
    }
}

// drawResolveUiMode + the mobile shell methods + the Auto-mode width-hysteresis consts
// live in SmatchetMobileShellUi.cpp (dual-ui-mode-desktop-mobile plan, slice 3).

// One-time config load + layout-schema migration. Latches `cfgInitialized`; subsequent
// frames early-out.
void SmatchetUI::drawInitConfigOnce(AppController& app, UiDrawSession& d) {
    (void)app;
    (void)d; // body operates on the g_ui singleton directly (d aliases g_ui)
    if (g_ui.cfgInitialized) {
        return;
    }
    g_ui.cfg = ConfigManager::Load();
    g_ui.cfg.UiLanguage = SmatchetLocalization::NormalizeLanguageCode(g_ui.cfg.UiLanguage);
    SmatchetLocalization::SetLanguage(g_ui.cfg.UiLanguage);
    g_ui.showPreferences = g_ui.cfg.ShowPreferencesWindow;
    g_ui.showViewsDashboard = g_ui.cfg.ShowViewsDashboardWindow;
    g_ui.showPerformance = g_ui.cfg.ShowPerformanceWindow;
    g_ui.showLogWindow = g_ui.cfg.ShowLogWindow;
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    g_ui.showLuaAutomationWindow = g_ui.cfg.ShowLuaAutomationWindow;
#endif
#if defined(SMATCHET_WITH_MCP)
    g_ui.showMcpServerWindow = g_ui.cfg.ShowMcpServerWindow;
#endif
    // Commit-last layout migration: reset dock layout first, then bump version and
    // persist. If killed between the two steps the next launch re-migrates safely.
    // ConfigManager::Save uses AtomicWriteTextFile (write-tmp + MoveFileEx rename)
    // internally via WriteConfigJson — already atomic.
    if (g_ui.cfg.LayoutSchemaVersion < ConfigManager::kCurrentLayoutSchemaVersion) {
        LOG_INFO("SmatchetUI: LayoutSchemaVersion %d < %d — resetting layout to VS shell default.",
                 g_ui.cfg.LayoutSchemaVersion, ConfigManager::kCurrentLayoutSchemaVersion);
        resetWindowLayoutToDefault(g_ui);
        g_ui.pendingLayoutResetOffersUndo = false; // the old layout does not fit this version
        g_ui.cfg.LayoutSchemaVersion = ConfigManager::kCurrentLayoutSchemaVersion;
        ConfigManager::Save(g_ui.cfg);
    }

    // Typed-text drafts (DraftStore.h): read on the store's own worker, then restored as surfaces open.
    smatchet::drafts::Start(smatchet::drafts::DefaultPath());

    g_ui.cfgInitialized = true;
    // Config (incl. cfg.Keybindings) just loaded — force the shortcut parse cache to
    // rebuild from it on the first dispatchKeybindings this frame.
    keybindingCacheDirty_ = true;
    ApplyLoggingSettingsFromConfig(g_ui.cfg);

    if (!g_ui.cfg.SelectedFontName.empty() && g_ui.cfg.SelectedFontName != "Segoe UI") {
        SmatchetRequestFontReload(g_ui.cfg.SelectedFontName, 16.0f);
    }
    SmatchetSetCjkGlyphs(g_ui.cfg.CjkGlyphs);
}

// Per-frame zoom / density / theme re-application. All three are idempotent and only
// touch ImGui style when the corresponding cfg value drifts from the last applied value.
void SmatchetUI::drawApplyAppearanceSettings(UiDrawSession& d) {
    // Zoom: per-frame FontGlobalScale from cfg.FontSizePt. Cheap, instant, no atlas rebuild.
    // In Mobile the touch-density preset multiplies the base zoom so glyphs reach finger size
    // (dual-ui-mode slice 8); this is idempotent so it runs every frame and auto-reverts on the
    // flip back to Desktop. The matching size/spacing scale (ScaleAllSizes, non-idempotent) is
    // applied once per flip in the dirty gate below.
    float fontScale = static_cast<float>(d.cfg.FontSizePt) / 16.0f;
    if (d.effectiveUiMode == EffectiveUiMode::Mobile) {
        fontScale *= mobileTouchDensityScale(d.cfg.MobileTouchDensity);
    }
    ::ImGui::GetIO().FontGlobalScale = fontScale;

    // Desktop touchscreen router (absent on Android / CLI contexts): push the current settings, then
    // ask whether hit targets should be touch-sized right now.
    smatchet::ui::touch::TouchInputRouter* touchRouter =
        smatchet::ui::touch::TouchInputRouter::ForContext(::ImGui::GetCurrentContext());
    if (touchRouter != nullptr) {
        touchRouter->SetMode(d.cfg.TouchInput);
        touchRouter->SetLongPressSeconds(d.cfg.TouchLongPressSeconds);
        touchRouter->SetPixelScale(SmatchetTheme::HostDensityScale());
    }
    // Only hosts that installed the router (desktop) do touch sizing; Android has its own Mobile path.
    const bool touchTargetsNow = touchRouter != nullptr && touchRouter->WantsTouchSizing();

    // Apply density padding — only re-apply when the setting changes. Density writes FramePadding
    // absolutely, so a touch overlay already in place is re-layered on top.
    if (d.cfg.Density != lastAppliedDensity_) {
        lastAppliedDensity_ = d.cfg.Density;
        smatchet::ui_density::ApplyDensityToImGuiStyle(d.cfg.Density);
        if (lastAppliedTouchTargets_) {
            SmatchetTheme::ApplyTouchTargetOverlay(SmatchetTheme::HostDensityScale());
        }
    }

    // Panel visibility is driven by the d.show* / cfg.Show* flags that gate each ImGui::Begin call.
    // ImGui collapses empty dock nodes automatically — no per-frame bit-manipulation needed.
    // (HiddenTabBar fights the layout on resize; removed in favour of the natural empty-node path.)

    // Style-rebuild dirty gate (theme + dual-ui-mode slice 8 touch scaling, unified). ApplyStyle is
    // the one path that rewrites the whole style from baseline (ApplyCommonStyle resets ItemSpacing /
    // FramePadding to Normal-density and ReapplyHostDensityScale re-asserts the HOST density base), so
    // EVERY trigger that needs a rebuild must run through this single gate and then re-establish the
    // FULL layered scale stack — otherwise one trigger (e.g. a theme change while already in Mobile)
    // rebuilds to host base and silently drops the touch enlargement another trigger had composed.
    // Triggers: cfg.Theme drift (host seeds SmatchetDark pre-cfg; first frame after Load catches the
    // saved value), an effective-mode flip, or a MobileTouchDensity change while already in Mobile.
    // ScaleAllSizes is multiplicative (non-idempotent), so this must fire ONCE per change, never every
    // frame. After the rebuild: in Mobile, COMPOSE the touch scale via ApplyTouchScale — a pure
    // live-style multiply that never writes g_hostDensityScale, so net Mobile scale is host*touch and
    // the host base survives untouched (Android ~2.6 / Windows-HiDPI 1.6 stay intact — the Auto
    // logical-width divisor + mobile band heights read HostDensityScale()); in Desktop, re-push the
    // user's density spacing (touchScale would be 1.0 / inert anyway) so the flip back is identical.
    const bool mobileNow = (d.effectiveUiMode == EffectiveUiMode::Mobile);
    const bool themeChanged = (d.cfg.Theme != lastAppliedTheme_);
    const bool modeChanged = (d.effectiveUiMode != lastAppliedEffectiveUiMode_);
    const bool densityChangedInMobile = mobileNow && (d.cfg.MobileTouchDensity != lastAppliedMobileDensity_);
    const bool touchTargetsChanged = (touchTargetsNow != lastAppliedTouchTargets_);
    if (themeChanged || modeChanged || densityChangedInMobile || touchTargetsChanged) {
        SmatchetTheme::ApplyStyle(d.cfg.Theme);
        lastAppliedTheme_ = d.cfg.Theme;
        if (mobileNow) {
            // Compose touch enlargement on top of the host base ApplyStyle just re-asserted.
            SmatchetTheme::ApplyTouchScale(mobileTouchDensityScale(d.cfg.MobileTouchDensity));
        } else {
            // Desktop restores the user's density spacing onto the (host-base) rebuilt style.
            smatchet::ui_density::ApplyDensityToImGuiStyle(d.cfg.Density);
        }
        // Touch-sized hit targets go on last: max-semantics, so they only grow what the layers
        // above left smaller than a finger needs.
        if (touchTargetsNow) {
            SmatchetTheme::ApplyTouchTargetOverlay(SmatchetTheme::HostDensityScale());
        }
        lastAppliedTouchTargets_ = touchTargetsNow;
        lastAppliedEffectiveUiMode_ = d.effectiveUiMode;
        lastAppliedMobileDensity_ = d.cfg.MobileTouchDensity;
    }
}

// Per-frame background work: startup banners, update-check kickoff, panel-status expiry,
// offline-queue ticks, and one-time attachment / open-file handler registration.
void SmatchetUI::drawPerFrameTicksAndHandlers(AppController& app, UiDrawSession& d) {
    // The startup cache open runs on a worker: when it takes visibly long (a file another process holds), say so.
    {
        static std::chrono::steady_clock::time_point s_openingSince;
        static bool s_openingCueShown = false;
        if (app.IsLocalCacheOpening()) {
            const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
            if (s_openingSince == std::chrono::steady_clock::time_point()) {
                s_openingSince = now;
            } else if (!s_openingCueShown && now - s_openingSince > std::chrono::milliseconds(250)) {
                s_openingCueShown = true;
                SmatchetToastManager::Instance().Push(
                    SmatchetLocalization::T("toast.local_cache", "Local database"),
                    SmatchetLocalization::T("cache.opening_cue", "Opening the local database..."), ToastType::Info,
                    4000);
            }
        } else {
            // Each open is timed on its own: a Preferences Retry starts a new one after the startup open ended.
            s_openingSince = std::chrono::steady_clock::time_point();
            s_openingCueShown = false;
        }
    }
    // A write on the open cache reported corruption: say so once, with where the repair is (a persistent line and the
    // button live in Preferences > General; the toast is gone after a while).
    {
        const std::string repairNotice = app.TakeLocalCacheRepairNotice();
        if (!repairNotice.empty()) {
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.local_cache", "Local database"),
                                                  repairNotice, ToastType::Error, 20000);
        }
    }
    // A config write failed (#2641): the change is kept and retried by the config-save worker, but the user must
    // not believe it is saved when it is not. One toast per failure episode (ConfigManager lowers the latch).
    if (ConfigManager::TakeConfigWriteFailureNotice()) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.settings", "Settings"),
            SmatchetLocalization::T("config.write_failed",
                                    "Some settings could not be saved to disk (see the log). If this persists, check "
                                    "free disk space and that the settings files are not locked."),
            ToastType::Error, 15000);
    }
    // Saved views or the pane layout were replaced by defaults (#2898). Polled, because the panes load after startup.
    ConfigManager::StartupConfigWarning layoutWarning;
    if (ConfigManager::TakeLayoutFileWarning(layoutWarning)) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.settings", "Settings"),
                                              smatchet::ui::LayoutFileWarningText(layoutWarning), ToastType::Warning,
                                              12000);
    }
    // The startup banners wait for the cache open: the legacy-pending banner and the cache notice are produced by it.
    if (d.cfgInitialized && !d.offlineLegacyStartupBannerConsumed && !app.IsLocalCacheOpening()) {
        d.offlineLegacyStartupBannerConsumed = true;
        d.offlineLegacyStartupBannerText = app.TakeLegacyPendingStartupBanner();
        // Same seam for the cache: a memory-only session (the open failed) or a rebuilt-after-corruption file was
        // previously visible only in the log.
        const std::string cacheNotice = app.TakeLocalCacheStartupNotice();
        if (!cacheNotice.empty()) {
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.local_cache", "Local database"),
                                                  cacheNotice, ToastType::Warning, 15000);
        }
        // One-shot corrupt-config notice (previously log-only: settings reverted to defaults
        // with zero UI signal). Same startup seam as the legacy banner; UI thread only.
        const std::string badConfigText =
            smatchet::ui::StartupConfigWarningText(ConfigManager::TakeStartupConfigWarning(d.cfg));
        if (!badConfigText.empty()) {
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.settings", "Settings"), badConfigText,
                                                  ToastType::Warning, 12000);
        }
    }
    // Never fire the startup update check in an ephemeral CLI-spawned session. The check is
    // an async GitHub round-trip whose completion frame depends on network latency, and
    // DrainAppUpdateCheck opens the "Update Available" modal the moment it lands. That
    // modal takes ImGui nav focus and keeps it even after the popup goes away — so a
    // bucket-C capture whose golden shows a focused dock node (TitleBgActive) instead
    // renders the dimmed TitleBg palette: a screenshot-diff flake with no visible modal
    // in the frame to explain it.
    // ephemeralSession, not a ScenarioRunner query: `--spawn` launches the child and only
    // THEN sends `scenario.run` over MCP, so no scenario exists in the child while this
    // startup branch first runs. Any scenario-state test — Active() or a sticky
    // ever-started latch — is therefore false here and suppresses nothing (measured: no
    // change in the flake rate). The process identity is the only signal available this
    // early, and it covers the whole session by construction.
    if (d.cfgInitialized && d.cfg.UpdateCheckEnabled && !d.appUpdateStartupCheckStarted && !d.ephemeralSession) {
        d.appUpdateStartupCheckStarted = true;
#if !defined(__ANDROID__) // the installer the dialog offers is for Windows; Preferences can still check
        smatchet::ui_detail::StartAppUpdateCheck(d, app, false);
#endif
    }
    if (d.deadLetterPanelStatusHasClearDeadline && std::chrono::steady_clock::now() >= d.deadLetterPanelStatusClearAt) {
        d.deadLetterPanelStatus.clear();
        d.deadLetterPanelStatusHasClearDeadline = false;
    }
    if (d.offlineQueuePanelStatusHasClearDeadline &&
        std::chrono::steady_clock::now() >= d.offlineQueuePanelStatusClearAt) {
        d.offlineQueuePanelStatus.clear();
        d.offlineQueuePanelStatusHasClearDeadline = false;
    }
    // Drain the offline create queue opportunistically (rate-limited internally).
    app.TickOfflineCreates();
    app.TickOfflineFieldEdits();
    app.TickPendingActions();
    app.TickAllContexts(); // all live pane contexts under one shared deadline (multi-grid Slice 3)
    if (!g_ui.attachmentPreviewCallbackRegistered) {
        app.SetAttachmentPreviewHandler([](const std::string& localPath, const std::string& mimeType,
                                           const std::string& filename, const std::string& sourceUrl) -> bool {
            if (!IsSupportedImageMime(mimeType)) {
                return false;
            }
            std::lock_guard<std::mutex> lock(g_ui.attachmentPreviewMutex);
            AttachmentPreviewUpdate update;
            update.LocalPath = localPath;
            update.MimeType = mimeType;
            update.Filename = filename;
            update.Url = sourceUrl;
            g_ui.attachmentPreviewUpdateQueue.push_back(std::move(update));
            return true;
        });
        app.SetAttachmentCollectionHandler([](const std::vector<AppController::AttachmentDescriptor>& attachments) {
            std::lock_guard<std::mutex> lock(g_ui.attachmentPreviewMutex);
            AttachmentCollectionRequest request;
            request.Attachments = attachments;
            g_ui.attachmentCollectionQueue.push_back(std::move(request));
        });
        g_ui.attachmentPreviewCallbackRegistered = true;
    }
#if defined(_WIN32)
    if (!g_openFilePathsHandlerInstalled) {
        app.SetOpenFilePathsHandler([](bool allowMultiple, const std::string& initialDirectoryUtf8,
                                       std::function<void(std::vector<std::string>)> onComplete) {
            // GLFW: PlatformHandle is GLFWwindow*; PlatformHandleRaw is HWND (see imgui_impl_glfw).
            void* hwnd = nullptr;
            if (ImGui::GetCurrentContext()) {
                if (const ImGuiViewport* vp = ImGui::GetMainViewport()) {
                    hwnd = vp->PlatformHandleRaw;
                }
            }
            std::vector<std::string> paths;
            std::string lastDir;
            if (SmatchetWin32PickOpenFilePaths(hwnd, allowMultiple, initialDirectoryUtf8, &lastDir, paths)) {
                if (PickSetsImportFolder(allowMultiple, lastDir)) {
                    g_ui.cfg.LastImportDirectory = std::move(lastDir);
                    ConfigManager::Save(g_ui.cfg);
                }
            }
            if (onComplete) {
                onComplete(std::move(paths));
            }
        });
        g_openFilePathsHandlerInstalled = true;
        // Tells surfaces with a "pick a file" affordance (plan-doc viewer's
        // "Open..." button) that RequestOpenFilePaths can actually produce a
        // dialog on this platform.
        g_ui.openFileDialogAvailable = true;
    }
#endif
}

// Pre-window overlays that must run before any sub-window draw so they intercept key
// events first: the rebindable keyboard-shortcut dispatch, the command palette, the
// bug-report modal, and the scenario tick.
void SmatchetUI::drawPreWindowOverlays(AppController& app, UiDrawSession& d) {
    // Rebindable keyboard shortcuts (replaces the former hardcoded handle*Shortcuts plus
    // the inline dock-debug Ctrl+Alt+D, F11, palette-toggle, and bug-report polls). Runs
    // first so a bound hotkey is dispatched before any sub-window can swallow the key
    // event. ui.command_palette is special-cased inside dispatchKeybindings (the palette is a
    // widget, not a registry command).
    dispatchKeybindings(app, d);

    // Unified Command System: palette window render. The Ctrl+Shift+P open/close is
    // dispatched above (ui.command_palette pseudo-binding); this block only renders the
    // palette. Skip while the first-launch tracker gate is active so it can't bypass it.
    if (g_ui.cfg.BackendHasBeenReachable) {
        // Honour the bucket-C scenario request to open + pre-filter the palette
        // before its Draw runs this frame. Consume-once: the scenario sets the
        // flag, we drain it here. Subsequent frames render the steady palette
        // state, which is what the screenshot diff golden captures.
        const smatchet::cmd::PaletteOpenDecision paletteOpen =
            smatchet::cmd::ConsumePaletteOpenLatch(g_ui.requestCommandPaletteOpen, g_ui.requestCommandPaletteFilter);
        if (paletteOpen.Open && paletteOpen.Filter == smatchet::cmd::kPaletteViewSwitcherRequest) {
            // view.switcher (#65): the saved views by name, copied now so the palette never points into the store.
            ViewState.EnsureLoaded(d.cfg);
            const ViewsStore& store = ViewState.GetStore();
            std::vector<smatchet::cmd::ViewSwitchEntry> views;
            views.reserve(store.Views.size());
            for (const ViewDefinition& v : store.Views) {
                views.push_back(smatchet::cmd::ViewSwitchEntry{v.Id, v.Name});
            }
            commandPalette_.OpenViewSwitcher(std::move(views), store.ActiveViewId);
        } else if (paletteOpen.Open) {
            commandPalette_.Open();
            // P2-M7: ui.open_view's id-prefix request becomes a category SCOPE (human
            // "Views" chip, empty search box) instead of a literal "view.toggle." query.
            if (paletteOpen.Filter == "view.toggle.") {
                commandPalette_.SetCategoryPrefix("view.toggle.", "Views");
            } else if (!paletteOpen.Filter.empty()) {
                commandPalette_.SetFilterText(paletteOpen.Filter.c_str());
            }
        }
        // Re-focus request (bucket-C capture determinism — see the field doc). Kept
        // separate from the open latch so re-arming focus does not also reset the
        // filter buffer / selection the way a fresh Open() would.
        if (g_ui.requestCommandPaletteFocus) {
            g_ui.requestCommandPaletteFocus = false;
            commandPalette_.FocusFilterInput();
        }
        // Borrow the live keybinding table so palette rows surface their bound combo.
        commandPalette_.SetKeybindings(&d.cfg.Keybindings.Bindings);
        commandPalette_.Draw(app);
    }

    // "Log a Bug" modal. Its opener is now the rebindable app.bug_report.open
    // binding, default hotkey Ctrl+Shift+B, dispatched up in dispatchKeybindings.
    // This block only renders the modal once showBugReport latches, and is drawn
    // unconditionally so it still works while the active backend is unreachable.
    SmatchetBugReportUi_Draw(app, app, g_ui);

    // Quick-create issue popup — opener is the rebindable issue.quick_create.open
    // binding (default Ctrl+Shift+T). Drawn unconditionally so its in-flight create
    // future is polled (and toasted) even after the window closes.
    SmatchetQuickCreateIssueUi_Draw(app, g_ui);

    // Deferred scenario unwinds staged by the previous frame's OnFinish. Runs
    // BEFORE the tick below (a scenario started before that point drains them
    // itself, in ScenarioRunner::Start), and — the point of the deferral — after the post-swap handler captured the
    // frame that OnFinish staged. See ScenarioCaptureQuiesce.h § QueuePostCaptureRestore.
    smatchet::cmd::RunPendingPostCaptureRestore();

    // Scenario tick: drive the active scenario one frame and propagate scroll state
    // into the session so SmatchetActiveProjectGridUi can honor it.
    {
        bool scenScrollActive = false;
        int scenScrollTarget = -1;
        app.Scenarios().Tick(app, scenScrollActive, scenScrollTarget);
        d.scenarioScrollActive = scenScrollActive;
        d.scenarioScrollTarget = scenScrollTarget;
    }
}

// Same tracker kind, another site or account (#2268): the previous site's catalog, users and not-yet-sent
// grid edits must not carry over. Tickets are swapped by TicketSyncService when the sync that changed the
// key starts, so the sync latches are left alone (resetting them would start a second sync).
static void ResetOnCacheSiteChange(AppController& app, UiDrawSession& d) {
    const std::string siteKey = app.FocusedCacheBackendKey();
    std::string& last = d.lastCacheSiteKey;
    const bool sameKindNewSite =
        !last.empty() && siteKey != last &&
        smatchet::cache_keys::CacheBackendKeyKind(siteKey) == smatchet::cache_keys::CacheBackendKeyKind(last);
    const bool sameSiteNowKnown =
        sameKindNewSite && smatchet::cache_keys::IsSameLinearSiteIdentified(d.cfg, last, siteKey);
    last = siteKey;
    if (!sameKindNewSite) {
        return;
    }
    if (sameSiteNowKnown) {
        d.triggerCatalogRefetch = true; // all stays in view; the catalog is to be saved under the new key too
        return;
    }
    LOG_INFO("SmatchetUI: tracker site changed to '%s' — resetting site-specific session state",
             smatchet::cache_keys::DescribeCacheBackendKey(siteKey).c_str());
    DiscardQueuedGridFieldEditsOnBackendSwitch(d);
    app.ClearFieldCatalogInMemory();
    d.fieldCatalogWarning.clear();
    // fieldCatalogLoading / the future are left alone: an in-flight fetch for the previous site is
    // discarded by the result guard in drawEnsureCatalogAndInitialSync, while restarting over it would
    // move-assign the running std::async future and block this frame until the old fetch returns.
    d.triggerCatalogRefetch = true;
}

void FollowLinearUser(AppController& app, UiDrawSession& d) {
    smatchet::cache_keys::ShownLinearRows shown = smatchet::cache_keys::LinearRowsToShow(d.cfg);
    if (smatchet::cache_keys::IsAnotherLinearUser(d.shownLinearRows, shown)) {
        SmatchetToastManager::Instance().ForgetAll(); // they name issues, and say nothing of the site
    }
    d.shownLinearRows = std::move(shown);
    app.ShowLinearRowsOf(d.shownLinearRows);
    for (GridPane& pane : d.gridPanes) {
        smatchet::ui::ForgetRowsOfOtherLinearUsers(d.shownLinearRows, pane); // also of a pane that is not drawn now
    }
}

// ViewState load + backend-key change reset, view-command registration, connectivity
// monitor tick, first-launch unlock latch, stale-banner clears, dispatcher drain,
// catalog/initial-sync, and the per-frame catalog+column cache rebuild.
void SmatchetUI::drawViewStateAndConnectivity(AppController& app, UiDrawSession& d) {
    {
        SMATCHET_UI_PERF_SCOPE("ViewState::EnsureLoaded");
        const std::string bk = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
        ViewState.EnsureLoaded(g_ui.cfg);
        // SESSION-level backend-change detector (review HIGH-4): the state this reset
        // guards (catalog, initial sync, live context, view-editor buffers) is
        // session-scoped, so the delta must be too. Per-pane tracking went blind on
        // A→B→A pane-focus hops — the returning pane's own key never changed — and
        // the reset never fired. A pane focus switch re-points cfg.TrackerType, so
        // this fires on host focus switches as well.
        std::string& lastViewsBackendKey = d.lastViewsBackendKey;
        if (!lastViewsBackendKey.empty() && lastViewsBackendKey != bk) {
            // Before the catalog reset clears any error banner (which lifts grid read-only and lets the
            // pump run): queued edits with no pane target would bind to this backend and must not be sent.
            DiscardQueuedGridFieldEditsOnBackendSwitch(d);
            app.ClearFieldCatalogInMemory();
            d.fieldCatalogWarning.clear();
            // An in-flight catalog fetch keeps running (see ResetOnCacheSiteChange): its result fails the
            // backend-key guard and re-triggers the fetch, without blocking this frame on the old future.
            d.appliedInitialView = false;
            d.initialTicketSyncStarted = false;
            d.initialTicketSyncLoading = false;
            d.initialTicketSyncFuture = {};
            d.connectivityRecoveryTicketFetchLoading = false;
            d.connectivityRecoveryTicketFetchFuture = {};
            d.connectivityRecoveryTicketResyncPending = false;
            d.triggerCatalogRefetch = true;
            d.viewDraftId.clear();
        }
        lastViewsBackendKey = bk;
        ResetOnCacheSiteChange(app, d);
    }
    // Register view.* commands once ViewState is loaded (idempotent — skips on 2nd+ call).
    smatchet::cmd::RegisterViewCommands(app, ViewState);
    // Register pane.* commands (multi-grid Slice 4) — same idempotent guard; the grid-pane
    // state lives on the UiDrawSession singleton, so pass the live session in.
    smatchet::cmd::RegisterPaneCommands(app, app, d);
    // Register the ticket-change-monitor focus handler once (ticket-change-monitor plan item 11).
    // Clicking a ticket-change row in the Notification Center calls this on the UI thread: switch
    // focus to the owning pane (host reassignment latch), select the changed ticket, and arm the
    // one-shot scroll latch drained by drawActiveProjectGridRows.
    static bool s_ticketFocusHandlerRegistered = false;
    if (!s_ticketFocusHandlerRegistered) {
        s_ticketFocusHandlerRegistered = true;
        SetLeftViewHistoryOpenHandler([]() {
            g_ui.showLeftViewHistory = true;
            g_ui.requestLeftViewHistoryFocus = true;
        });
        SetTicketChangeFocusHandler([](const std::string& paneId, const std::string& issueId) {
            if (!paneId.empty()) {
                g_ui.focusedPaneId = paneId;
                g_ui.gridPaneFocusReassigned = true;
                if (GridPane* p = FindGridPaneById(g_ui.gridPanes, paneId)) {
                    p->gridState.SetActiveIssue(issueId);
                }
            }
            g_ui.pendingFocusIssueId = issueId;
        });
    }
    {
        SMATCHET_UI_PERF_SCOPE("TickTrackerConnectivityMonitor");
        app.TickTrackerConnectivityMonitor(g_ui.cfg);
    }
    // Per-pane ticket-change monitor (ticket-change-monitor plan, S1c-2). Hosted right after
    // the connectivity tick so it reads the freshest reachability and the same g_ui.cfg
    // (monitor enable + interval). Single per-frame site — TickAllContexts is called from two
    // hosts, so the change poll is NOT nested inside it.
    app.TickChangeMonitors(g_ui.cfg);
    // First-launch gate: unlock the main UI permanently once the backend has been
    // confirmed reachable. Latches true forever; never re-locks on later launches.
    if (!g_ui.cfg.BackendHasBeenReachable &&
        app.GetLastTrackerConnectivityState() == AppController::TrackerConnectivityState::AuthenticatedReachable) {
        g_ui.cfg.BackendHasBeenReachable = true;
        ConfigManager::Save(g_ui.cfg);
    }
    auto clearStaleQueuedOfflineGridBanner = []() {
        // Stale green banner: "Queued offline…" is wrong once Jira is reachable again (probe or live API).
        if (!g_ui.gridEditSuccess.empty() && g_ui.gridEditSuccess.find("Queued offline") != std::string::npos) {
            g_ui.gridEditSuccess.clear();
        }
    };
    if (app.ConsumeTrackerConnectivityRecovery()) {
        g_ui.triggerCatalogRefetch = true;
        clearStaleQueuedOfflineGridBanner();
    }
    if (app.TakeRecoveryResync()) {
        g_ui.connectivityRecoveryTicketResyncPending = true;
    }
    if (app.ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny()) {
        clearStaleQueuedOfflineGridBanner();
    }
    if (app.ConsumeFieldCatalogRefetchAfterLiveTicketSync()) {
        g_ui.triggerCatalogRefetch = true;
    }
    {
        SMATCHET_UI_PERF_SCOPE("MainThreadDispatcher::Drain");
        app.mainThreadDispatcher.Drain();
    }
    if (ConfigManager::AdoptLinearAccounts(g_ui.cfg)) {
        app.ResyncPanesOffActiveSite(g_ui.cfg, /*skipFocused=*/false); // the panes of the key that is known now
    }
    FollowLinearUser(app, d);
    // After the drain (dictation post-backs splice there) and before the panels draw (#2458).
    SmatchetLocalizedImGui::ApplyPendingDictationReload();
    {
        SMATCHET_UI_PERF_SCOPE("drawEnsureCatalogAndInitialSync");
        drawEnsureCatalogAndInitialSync(app, d);
    }
    {
        // Build the per-frame catalog+column cache once before any consumer.
        const std::uint64_t catalogRev = app.GetFieldCatalogRevision();
        const std::uint64_t viewsRev = ViewState.GetRevision();
        ViewDefinition* av = ViewState.GetActiveViewMutable();
        const std::string avId = av ? av->Id : "";
        // viewsRevision invalidates the cache when the active view is mutated
        // in place (column widths, fields, order edits) without its id changing.
        if (!gridFrameCtx_.catalogIndex || gridFrameCtx_.catalogRevision != catalogRev ||
            gridFrameCtx_.viewsRevision != viewsRev || gridFrameCtx_.activeViewId != avId) {
            gridFrameCtx_.catalogRevision = catalogRev;
            gridFrameCtx_.viewsRevision = viewsRev;
            gridFrameCtx_.activeViewId = avId;
            // The index holds raw pointers into the catalog vector, so the frame context owns the snapshot it
            // was built from. The snapshot is swapped in after the index: the previous one is released only
            // once the index built from it is gone.
            std::string catalogProjectKey;
            std::shared_ptr<const std::vector<TrackerField>> catalog = app.GetAvailableFields(catalogProjectKey);
            gridFrameCtx_.catalogIndex = std::make_unique<TrackerFieldCatalogIndex>(*catalog);
            gridFrameCtx_.columns = av ? TicketGridColumnsBuilder::Build(*av, *gridFrameCtx_.catalogIndex)
                                       : std::vector<TicketGridColumn>();
            gridFrameCtx_.catalogFields = std::move(catalog);
            gridFrameCtx_.catalogProjectKey = std::move(catalogProjectKey);
        }
    }
}

// Menu bar, toolbar, Whisper banner/overlay, dock-debug toggle, status bar, and the
// fullscreen / Zen-mode chrome toggles. Zen key-chord + esc-esc state hoisted to
// drawBodyState_ (was function-local statics).
void SmatchetUI::drawChromeAndModeToggles(AppController& app, UiDrawSession& d) {
    if (!d.cfg.ZenMode) {
        SMATCHET_UI_PERF_SCOPE("drawMainMenuBar");
        drawMainMenuBar(app, d);
    }
    if (!d.cfg.ZenMode) {
        SMATCHET_UI_PERF_SCOPE("SmatchetToolbarUi::Draw");
        toolbar_.Draw(app, d.cfg);
    }
    // Plugin-contributed banners under the toolbar (each plugin owns its visibility test), e.g. the
    // Whisper first-run dictation setup banner. Zen mode suppresses them all.
    if (!d.cfg.ZenMode) {
        if (::PluginHost* ph = app.RuntimePluginHost()) {
            if (ph->DrawMainWindowBanners(app, d.cfg)) {
                MarkPrefsDirty(d); // debounced, written off the UI thread by the config-save worker
            }
        }
    }
#if defined(SMATCHET_WITH_WHISPER)
    // Phase E — floating amplitude-meter overlay while push-to-talk capture is
    // active. Cheap when idle (single atomic load + early return); when active
    // draws one ImGui::ProgressBar + a Cancel button.
    {
        SMATCHET_UI_PERF_SCOPE("SmatchetWhisperOverlayUi::Render");
        smatchet::whisper::overlay::Render(app);
    }
#endif
    // (Ctrl+Alt+D dock-debug toggle migrated to the rebindable app.dock_debug.toggle binding,
    // dispatched in dispatchKeybindings.)
    // Status bar — must be drawn before dockspace/other windows (viewport side-bar reservation).
    const StatusBarAutoHidePure::Mode sbMode =
        StatusBarAutoHidePure::ModeFromConfig(d.cfg.ShowStatusBar, d.cfg.StatusBarAutoHide);
    if (sbMode == StatusBarAutoHidePure::Mode::Always && !d.cfg.ZenMode) {
        DrawStatusBar(app, d);
    }

    // (F11 full-screen toggle migrated to the rebindable app.fullscreen.toggle binding
    // — standalone-only command, dispatched in dispatchKeybindings.)

    // Zen Mode: Ctrl+M then Z chord (1 s timeout). Esc Esc to exit. Chord state lives in
    // drawBodyState_ (hoisted from the former function-local `static KeyChord s_zenChord`).
    {
        static const float kZenChordTimeout = 1.0f;
        const ImGuiIO& zcIo = ::ImGui::GetIO();
        const bool ctrlM = zcIo.KeyCtrl && !zcIo.KeyShift && !zcIo.KeyAlt && ::ImGui::IsKeyPressed(ImGuiKey_M, false);
        const bool keyZ = !zcIo.KeyCtrl && !zcIo.KeyShift && !zcIo.KeyAlt && ::ImGui::IsKeyPressed(ImGuiKey_Z, false);
        bool zenChordFired = false;
        if (ctrlM) {
            drawBodyState_.zenChordPrefixArmed = true;
            drawBodyState_.zenChordTimeoutSec = 0.0f;
        }
        if (drawBodyState_.zenChordPrefixArmed) {
            drawBodyState_.zenChordTimeoutSec += zcIo.DeltaTime;
            if (drawBodyState_.zenChordTimeoutSec > kZenChordTimeout) {
                drawBodyState_.zenChordPrefixArmed = false;
            }
            if (zcIo.WantTextInput) {
                drawBodyState_.zenChordPrefixArmed = false;
            }
            if (keyZ && drawBodyState_.zenChordPrefixArmed) {
                drawBodyState_.zenChordPrefixArmed = false;
                zenChordFired = true;
            }
        }
        if (zenChordFired) {
            d.cfg.ZenMode = !d.cfg.ZenMode;
        }
    }
    // Esc Esc to exit Zen Mode; an Esc that closes a popup or the command palette (which is no ImGui popup), or leaves
    // a text field, does not count (audit #93).
    const bool escapeTakenNow =
        ::ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) ||
        commandPalette_.IsOpen() || ::ImGui::GetIO().WantTextInput;
    if (d.cfg.ZenMode && drawBodyState_.zenEscapes.Step(::ImGui::IsKeyPressed(ImGuiKey_Escape, false),
                                                        escapeTakenNow || drawBodyState_.zenEscapeTakenLastFrame,
                                                        ::ImGui::GetIO().DeltaTime)) {
        d.cfg.ZenMode = false;
    }
    drawBodyState_.zenEscapeTakenLastFrame = escapeTakenNow;
}

// All secondary windows + the legacy startup banner, drawn after the menu bar / toolbar.
// Each pre-existing SMATCHET_UI_PERF_SCOPE seam is reused verbatim.
void SmatchetUI::drawSecondaryWindows(AppController& app, UiDrawSession& d) {
    if (!d.offlineLegacyStartupBannerText.empty()) {
        SMATCHET_UI_PERF_SCOPE("drawLegacyStartupBanner");
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.78f, 0.4f, 1.0f));
        ImGui::TextWrapped("%s", d.offlineLegacyStartupBannerText.c_str());
        ImGui::PopStyleColor();
        if (ImGui::SmallButton("Dismiss##legacyStartupBanner")) {
            d.offlineLegacyStartupBannerText.clear();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Hide this one-time migration notice.");
        }
        ImGui::Separator();
    }
    {
        SMATCHET_UI_PERF_SCOPE("SmatchetPerfUi::DrawWindow");
        if (g_ui.showPerformance) {
            prepareTopLevelWindow(g_ui, "performance", 580.0f, 380.0f);
            // Unified focus path: hand wantFocus to DrawWindow which applies the
            // SetNextWindowFocus-before-Begin + SetWindowFocus-after-Begin pattern internally.
            const bool wantPerfFocus = g_ui.requestPerformanceFocus;
            // Raises the tab when the window is docked behind a sibling (#2274); held while it does not exist yet.
            const bool keepPerfFocusArmed =
                SmatchetWindowExpand::ServiceDockedFocusRequest(g_ui, "Performance", wantPerfFocus);
            g_perfUi.DrawWindow(&g_ui.showPerformance, wantPerfFocus);
            g_ui.requestPerformanceFocus = keepPerfFocusArmed;
            if (wantPerfFocus) {
                LOG_DEBUG("Performance window: focused via menu request");
            }
        } else if (g_ui.requestPerformanceFocus) {
            // Defensive: clear the latch if the window is somehow disabled before consumption.
            g_ui.requestPerformanceFocus = false;
        }
    }
    if (g_ui.showAnnotateAnalysis) {
        annotateAnalysisUi_.DrawWindow(app, &g_ui.showAnnotateAnalysis, g_ui.focusedPane().gridState.ActiveIssueId);
    }
    {
        SMATCHET_UI_PERF_SCOPE("SmatchetUserInfoUi::DrawWindow");
        // Bind once: the User Info popup TU stays decoupled from view plumbing.
        if (!g_ui.onUserInfoAddToQuery) {
            AppController* appPtr = &app;
            g_ui.onUserInfoAddToQuery = [this, appPtr](const std::string& paneId, const std::string& issueKey) {
                userInfoAddToQuery(*appPtr, g_ui, paneId, issueKey);
            };
        }
        // Before the window is prepared: size and dock settings nobody takes would go to the next window drawn.
        userInfoUi_.CloseForAnotherLinearUser(app, g_ui, g_ui.showUserInfo);
        const bool wantUserInfoFocus = g_ui.requestUserInfoFocus;
        // Hidden window: nothing to focus, so the latch is simply consumed below.
        bool userInfoFocusResolved = true;
        if (g_ui.showUserInfo) {
            prepareTopLevelWindow(g_ui, "user_info", 720.0f, 560.0f, wantUserInfoFocus);
            if (wantUserInfoFocus) {
                // User Info shares the bottom-panel dock node with Preferences, and
                // SetNextWindowFocus() cannot raise a docked tab (see selectDockedTab).
                // On the first-ever open the ImGuiWindow does not exist until DrawWindow's
                // Begin runs below, so this misses and the latch has to survive the frame.
                userInfoFocusResolved = selectDockedTab("User Info");
            }
        }
        // Always called (even hidden) so the close-edge cleanup + future drain run.
        userInfoUi_.DrawWindow(app, g_ui, &g_ui.showUserInfo);
        if (wantUserInfoFocus &&
            !smatchet::ui::FocusRequestStaysArmed(userInfoFocusResolved, g_ui.requestUserInfoFocusRetries,
                                                  kFocusRequestRetryFrames)) {
            g_ui.requestUserInfoFocus = false;
        }
    }
    {
        SMATCHET_UI_PERF_SCOPE("drawPreferencesWindow");
        drawPreferencesWindow(app, d);
    }
    {
        SMATCHET_UI_PERF_SCOPE("drawViewsDashboardWindow");
        // First-launch gate: hide Views & Queries until backend connection works.
        if (d.cfg.BackendHasBeenReachable) {
            drawViewsDashboardWindow(app, d);
        }
    }
    {
        SMATCHET_UI_PERF_SCOPE("drawActiveProjectWindow");
        // Slice 2 (multi-grid-tabs): one dockable window PER GridPane; the host loops
        // the re-entrant drawActiveProjectWindow over d.gridPanes.
        drawGridPaneWindows(app, d);
    }
    {
        SMATCHET_UI_PERF_SCOPE("drawAttachmentPreviewWindow");
        drawAttachmentPreviewWindow(app, d);
    }
    {
        SMATCHET_UI_PERF_SCOPE("drawBulkImportWindow");
        drawBulkImportWindow(app, d);
    }
    {
        SMATCHET_UI_PERF_SCOPE("drawBulkExportWindow");
        drawBulkExportWindow(app, d);
    }
    {
        SMATCHET_UI_PERF_SCOPE("DrawPlanDocViewer");
        // "Open..." request from the viewer, serviced here so the viewer TU stays
        // off the AppController fan-in list. The host handler is synchronous (a
        // system-modal dialog, same accepted stall as the attachment picker), so
        // the &d capture never outlives this frame.
        if (d.requestPlanDocOpenFileDialog) {
            d.requestPlanDocOpenFileDialog = false;
            app.RequestOpenFilePaths(true, d.cfg.LastImportDirectory, [&d](const std::vector<std::string>& paths) {
                smatchet::PlanDocViewerOpenExternalFiles(d, paths);
            });
        }
        smatchet::DrawPlanDocViewer(d);
    }
    drawSecondaryWindowsTail(app, d);
}

// "Add to view query" from the User Info window's issue-key context menu: replace the
// source pane's view query with a single-key lookup and re-sync. Falls back to the
// focused pane when the source pane was closed since the window opened.
void SmatchetUI::userInfoAddToQuery(AppController& app, UiDrawSession& d, const std::string& sourcePaneId,
                                    const std::string& issueKey) {
    if (issueKey.empty()) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.user_info", "User Info"),
                                              SmatchetLocalization::T("userinfo.no_issue_key", "No issue key to add."),
                                              ToastType::Warning);
        return;
    }
    GridPane* target = FindGridPaneById(d.gridPanes, sourcePaneId);
    if (!target) {
        target = FindGridPaneById(d.gridPanes, d.focusedPaneId);
    }
    if (!target) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.user_info", "User Info"),
            SmatchetLocalization::T("userinfo.source_pane_gone", "Source pane is gone; cannot update its view query."),
            ToastType::Warning);
        return;
    }
    const std::string query = app.BuildIssueKeyQuery(target->backendKey, issueKey);
    if (query.empty()) {
        // Never apply an empty query: the view would list every issue.
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.user_info", "User Info"),
                                              SmatchetLocalization::Format("userinfo.query_unsupported",
                                                                           "This view cannot be narrowed to %s.",
                                                                           issueKey.c_str()),
                                              ToastType::Warning);
        return;
    }
    // Shared apply path (slice 2b) — same core the grid search box drives. Each variant maps
    // to this command's own User-Info toast copy; UpdateFailed stays a silent no-op to match
    // the original behaviour (ViewState.UpdateActive false → no toast).
    switch (applyQueryToPaneView(app, d, *target, query)) {
    case ApplyQueryResult::Ok:
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.user_info", "User Info"),
            SmatchetLocalization::Format("userinfo.query_set", "View query set to %s.", issueKey.c_str()),
            ToastType::Success);
        break;
    case ApplyQueryResult::ViewUnavailable:
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.user_info", "User Info"),
            SmatchetLocalization::T("userinfo.view_unavailable", "Target view is unavailable; cannot update query."),
            ToastType::Warning);
        break;
    case ApplyQueryResult::UpdateFailed:
    case ApplyQueryResult::SourceChanged: // unreachable: no expected query is passed
        break;
    }
}

// Mode-independent floating overlays — toasts + the app-update and About modals. Drawn by
// BOTH the desktop path (head of drawSecondaryWindowsTail) and the mobile fork, so neither
// mode loses transient notifications or the update prompt. Each owns its own ImGui scope.
void SmatchetUI::drawGlobalOverlays(AppController& app, UiDrawSession& d) {
    {
        SMATCHET_UI_PERF_SCOPE("SmatchetToastManager::Render");
        SmatchetToastManager::Instance().Render();
    }
    // Drained here, not on the desktop path alone: the check also runs in Mobile mode, and must end there too.
    smatchet::ui_detail::DrainAppUpdateCheck(d);
    smatchet::ui_detail::DrawAppUpdateModal(app, d);
    // Not with the bar: a shortcut can open the editor where the bar is not drawn (Zen mode, the mobile layout).
    toolbar_.DrawEditor(app, d.cfg);
    smatchet::ui::DrawCommandConfirmDialog(app);
    // Global-overlay placement is deliberate: About must be reachable regardless of
    // docking layout or which panel has focus.
    DrawAboutModal(app, d);
}

// Tail half of drawSecondaryWindows: toasts, update modal, audit, AI assistant, watchers/votes
// list windows, MCP server, log window, FPS overlay. Split out for function-size compliance.
void SmatchetUI::drawSecondaryWindowsTail(AppController& app, UiDrawSession& d) {
    // Auto-hide status bar: draw it floating above docked panels, before toasts so toasts appear on top.
    const StatusBarAutoHidePure::Mode sbMode =
        StatusBarAutoHidePure::ModeFromConfig(d.cfg.ShowStatusBar, d.cfg.StatusBarAutoHide);
    if (sbMode == StatusBarAutoHidePure::Mode::AutoHide && !d.cfg.ZenMode) {
        SMATCHET_UI_PERF_SCOPE("DrawStatusBarAutoHide");
        DrawStatusBarAutoHide(app, d, statusBarAutoHide_);
    }

    drawGlobalOverlays(app, d);
    {
        SMATCHET_UI_PERF_SCOPE("drawAuditWindow");
        drawAuditWindow(app, d);
    }
#if defined(SMATCHET_WITH_AI)
    {
        SMATCHET_UI_PERF_SCOPE("drawAiAssistantPanel");
        drawAiAssistantPanel(app, d);
    }
#endif
    {
        SMATCHET_UI_PERF_SCOPE("TrackerGridFieldDisplay::DrawWatchersListWindow");
        TrackerGridFieldDisplay::DrawWatchersListWindow(g_ui.trackerGridAsync);
    }
    {
        SMATCHET_UI_PERF_SCOPE("TrackerGridFieldDisplay::DrawVotesListWindow");
        TrackerGridFieldDisplay::DrawVotesListWindow(g_ui.trackerGridAsync);
    }
#if defined(SMATCHET_WITH_MCP)
    {
        SMATCHET_UI_PERF_SCOPE("SmatchetDrawMcpServerWindow");
        SmatchetDrawMcpServerWindow(app, d);
    }
#endif
    if (d.showLogWindow) {
        SMATCHET_UI_PERF_SCOPE("drawLogWindow");
        drawLogWindow(d);
    }
    // Notification Center. A clicked transient toast raises the manager's open-center request,
    // consumed here on the UI thread so the window opens from any Push surface, then drawn below.
    if (SmatchetToastManager::Instance().ConsumeOpenCenterRequest()) {
        d.showNotificationCenterWindow = true;
        d.requestNotificationCenterFocus = true;
    }
    if (d.showNotificationCenterWindow) {
        SMATCHET_UI_PERF_SCOPE("SmatchetDrawNotificationCenterWindow");
        SmatchetDrawNotificationCenterWindow(d);
    }
    if (d.showLeftViewHistory && app.LeftViewHistory() != nullptr) {
        SMATCHET_UI_PERF_SCOPE("SmatchetDrawLeftViewHistoryWindow");
        SmatchetDrawLeftViewHistoryWindow(d, *app.LeftViewHistory());
    }
    if (g_ui.showPerformance) {
        g_perfUi.DrawFpsOverlay();
    }
}

SmatchetUI::~SmatchetUI() {
    SmatchetGridPaneWindows::FlushPanesSave(g_ui, ViewState.IsFromUnreadableFile());
    if (g_ui.viewLayoutSaveAt == std::chrono::steady_clock::time_point::max()) {
        return;
    }
    g_ui.viewLayoutSaveAt = std::chrono::steady_clock::time_point::max();
    try {
        saveViewsKeepingConfirmedQuery(g_ui);
    } catch (const std::exception& ex) {
        LOG_ERROR("SmatchetUI: layout save at exit failed: %s", ex.what());
    } catch (...) {
        LOG_ERROR("SmatchetUI: layout save at exit failed (unknown exception)");
    }
}

bool SmatchetUI::saveViewsKeepingConfirmedQuery(UiDrawSession& d) {
    if (!d.viewsDirty) {
        ViewState.Save();
        return true;
    }
    // An unconfirmed query edit sits in the same live ViewDefinition that Save() serializes whole,
    // so write the view with the query the strip would restore on Discard, then put the live one
    // back. Save() copies the store before returning; nothing keeps the swapped value.
    ViewDefinition* active = ViewState.GetActiveViewMutable();
    if (active == nullptr || !d.viewsHasOriginalSnapshot || active->Id != d.viewsOriginalSnapshot.Id) {
        return false;
    }
    std::string liveJql = active->Jql;
    active->Jql = d.viewsOriginalSnapshot.Jql;
    ViewState.Save();
    active->Jql = std::move(liveJql);
    return true;
}

// End-of-frame coalesced persistence: debounced ViewState save, window-open prefs,
// forced layout-defaults ini flush, and the debounced prefs ConfigManager::Save.
void SmatchetUI::drawEndOfFramePersistence(UiDrawSession& d) {
    // Drain a latched layout reset HERE, at end-of-frame. SmatchetUI_ResetLayoutToDefault is
    // always invoked mid-frame (menu / command) and only sets the latch; applying the heavy
    // dock work (LoadIniSettingsFromMemory + force-redock arming) inline corrupts the live tree.
    // This is the proven-safe timing — the queued node rebuild lands on the next NewFrame and
    // the force-redock pass then runs against a freshly-built tree. Runs before the
    // layoutForceDefaultsFrames countdown below so the freshly-armed 8 frames take effect.
    SmatchetUI_ApplyDeferredLayoutReset(d);
    // Every window has ended by now, which is the only safe point to amend a dock node's
    // tab bar (it re-Begins the dock HOST window). Also runs the expand self-heal, so it
    // must come AFTER the layout reset above cleared its state on a reset frame.
    SmatchetWindowExpand::EndFrame(d);
    // Drain the debounced layout autosave (column-view-save-simplification): the grid table
    // write-back / DrawSortByPopupBody arm g_ui.viewLayoutSaveAt whenever a width/order/sort/
    // hide-parents/story-group edit lands on the live active view. Disarm BEFORE calling
    // Save() (not after) so a fresh edit arriving inside Save()'s own I/O can re-arm rather
    // than being clobbered by this drain resetting it back to disarmed afterward.
    if (std::chrono::steady_clock::now() >= g_ui.viewLayoutSaveAt) {
        g_ui.viewLayoutSaveAt = std::chrono::steady_clock::time_point::max();
        SMATCHET_UI_PERF_SCOPE("ViewState::SaveDebounced");
        if (!saveViewsKeepingConfirmedQuery(g_ui)) {
            // The query strip is up but its confirmed query is unknown, so a write could commit
            // a query the user has not confirmed. Retry until the strip is resolved.
            g_ui.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        }
    }
    smatchet::ui_detail::PersistWindowOpenPreferences(g_ui);
    if (g_ui.layoutForceDefaultsFrames > 0) {
        --g_ui.layoutForceDefaultsFrames;
        if (g_ui.layoutForceDefaultsFrames == 0) {
            ImGui::SaveIniSettingsToDisk(ConfigManager::GetImGuiSettingsPath().c_str());
        }
    }
    // Coalesced ConfigManager::Save for SmatchetPreferencesUi widget mutations.
    // Each MarkPrefsDirty call arms `prefsDirty` + a ~100 ms debounce window;
    // we drain at end-of-frame (after all panels have drawn) so the write
    // happens outside any mid-panel state. See SmatchetUiSession.h MarkPrefsDirty
    // and docs/plans/shipped/pillar-1-2-audit-2026-05-17.md § H11 + § Pillar 1 P1.
    if (g_ui.prefsDirty && std::chrono::steady_clock::now() >= g_ui.prefsSaveDueAt) {
        SMATCHET_UI_PERF_SCOPE("config_save::EnqueueTrackerConfig (prefs-debounced)");
        // Pillar 2 (#2145 audit): the debounce already coalesces the *frequency* of this write,
        // but the write itself still ran on the frame thread. Hand the snapshot to the config-save
        // worker instead — it coalesces again (latest-wins) and does the whole-file replace
        // off-thread. The teardown drain (DrainUiDrawSessionFuturesBeforeAppTeardown) enqueues
        // through the same slot, so the newest snapshot wins. At exit, Stop() writes the queued
        // snapshot before it joins. Clearing the dirty flag here is safe: a write that fails goes back
        // into the worker's slot and is retried there, and the failure raises a toast (Issue #2641,
        // ConfigSaveWorker.h).
        smatchet::config_save::EnqueueTrackerConfig(g_ui.cfg);
        g_ui.prefsDirty = false;
    }
}

#if defined(SMATCHET_WITH_AI)
void SmatchetUI::drawAiAssistantPanel(AppController& app, UiDrawSession& d, bool embedded) {
    // Free function lives in SmatchetAiAssistantUi.cpp; this member exists to keep
    // SmatchetUI.h's private-method contract uniform with the other window drawers.
    // Phase C: forward the active view definition so the panel's auto-context builder
    // can populate the ActiveView block. embedded forwards the mobile page-body mode.
    SmatchetDrawAiAssistantPanel(app, d, ViewState.GetActiveView(), embedded);
}
#endif

// `SmatchetUI::drawMainMenuBar` moved to `SmatchetUI_MainMenu.cpp` per
// `docs/plans/shipped/large-files-and-phase-2.md` § A4. Only call site is
// `SmatchetUI::Draw` above (the declaration stays in `SmatchetUI.h`).

// `DrainUiDrawSessionFuturesBeforeAppTeardown` and `UiDrawSession::~UiDrawSession`
// moved to `SmatchetUI_Layout.cpp` per `docs/plans/shipped/large-files-and-phase-2.md` § A4.
