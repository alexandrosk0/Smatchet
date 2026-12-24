// SMATCHET_DEVIATION(rule=tu-line-ceiling; reason=UI orchestrator TU over the 1,200-line advisory ceiling; split in debt 2026-10-03-ui-tu-ceiling-splits; owner=orchestrator; revisit=2027-06-30)
#include "SmatchetUI.h"
#include "SmatchetAppUpdateCheck.h"
#include "DraftStore.h"
#include "AppController.h"
#include "PluginHost.h"
#include <nlohmann/json.hpp> // fan-in Phase 2: AppController.h closed the transitive json door (json_fwd); this TU uses nlohmann::json directly.
#include "SmatchetViewVisibility.h"
#include "SmatchetBottomPanelDrag.h"
#include "SmatchetDockNodeIds.h"
#include "SmatchetStatusBarUi.h"
#include "Commands/CommandPaletteUi.h"
#include "Commands/CommandRegistry.h"
#include "Commands/PaletteOpenLatch.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/ScenarioCaptureQuiesce.h"
#include "Commands/PaneCommands.h"
#include "Commands/ViewCommands.h"
#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Tracker/TrackerBackendKind.h"
#include "TrackerGridFieldDisplay.h"
#include "SmatchetGridUiSupport.h"
#include "SmatchetImageTextureCache.h"
#include "SmatchetAttachmentPreviewUi.h"
#include "SmatchetTheme.h"
#include "SmatchetUiDensity.h"
#include "Ui/ActionKeysPure.h"
#include "Ui/AsyncLoadGatePure.h"
#include "Ui/PaneKeysPure.h"
#include "Ui/SmatchetScriptsKeyboard.h"
#include "Ui/TouchInputRouter.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetLinkGesture.h"
#include "Ui/StartupConfigWarningText.h"
#include "Logger.h"
#include "Sync/CatalogRestorePure.h"
#include "Sync/LookupFreshnessPure.h"
#include "TimeNowPure.h"
#include "LookupPayloadsPure.h"
#include "NavigationHistory.h"
#include "ProjectResolver.h"
#include "TicketGridModel.h"
#include "UiPerfMonitor.h"
#include "SmatchetPerfUi.h"
#include "SmatchetPlanDocViewerUi.h"
#include "SmatchetViewsDashboardUi_detail.h"
#include "SmatchetBugReportUi.h"
#include "SmatchetQuickCreateIssueUi.h"
#include "SmatchetAboutUi.h"
#include "ImGuiHotkey.h"
#include "SmatchetTicketChangeNotifications.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "Win32PickFiles.h"
#if defined(SMATCHET_WITH_MCP)
#include "SmatchetMcpServerUi.h"
#include "SmatchetAiAssistantUi.h"
#endif
#include "SmatchetToast.h"
#include "SmatchetLeftViewHistoryUi.h"
#include "SmatchetNotificationCenterUi.h"
#include "SmatchetImGuiFonts.h"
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
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <future>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

UiDrawSession g_ui;
static SmatchetPerfUi g_perfUi;

static bool g_openFilePathsHandlerInstalled = false;

// Forward decls for helpers shared with SmatchetUI_Layout.cpp / SmatchetUI_MainMenu.cpp.
// Declarations duplicated here (and in SmatchetUI_Internal.h) so this TU can keep using
// the raw `imgui.h` macro setup of SmatchetLocalizedImGui without dragging in the internal
// header's redefinitions (which clash with `imgui_internal.h` consumers further down).
namespace smatchet {
namespace ui_detail {
void PersistWindowOpenPreferences(UiDrawSession& d);
} // namespace ui_detail
} // namespace smatchet

static void ApplyLoggingSettingsFromConfig(const TrackerConfig& cfg) {
    Logger::Instance().SetMinLevel(Logger::ParseLogLevelString(cfg.LogMinLevel, LogLevel::Info));
    Logger::Instance().SetLogTrackerHttpBodies(cfg.LogTrackerHttpBodies);
    Logger::Instance().SetLogP4Io(cfg.LogP4Io);
}

static const char* UpdateCheckFailedText() {
    return SmatchetLocalization::T("updates.check_failed",
                                   "Update check failed — check your network connection and try again. You can "
                                   "also download releases from the GitHub page.");
}

namespace smatchet {
namespace ui_detail {

void StartAppUpdateCheck(UiDrawSession& d, const IAppMeta& meta, bool manual) {
    // The slot as well as the latch: a screenshot scenario clears the latch while its check still runs.
    const bool running = d.appUpdateFuture.valid() &&
                         d.appUpdateFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
    if (d.appUpdateCheckInFlight || running) {
        return;
    }
    const bool includePrerelease = d.cfg.UpdateIncludePrerelease;
    std::string error;
    if (!smatchet::async_load::LaunchIntoSlot(
            d.appUpdateFuture, d.appUpdateCheckInFlight,
            [&meta, includePrerelease] {
                return std::async(std::launch::async,
                                  [&meta, includePrerelease] { return meta.CheckForAppUpdate(includePrerelease); });
            },
            error)) {
        LOG_WARN("StartAppUpdateCheck: %s", error.c_str());
        if (manual) {
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.updates", "Updates"),
                                                  UpdateCheckFailedText(), ToastType::Error);
        }
        return;
    }
    d.appUpdateActionStatus.clear();
    d.appUpdateCheckManual = manual;
}

} // namespace ui_detail
} // namespace smatchet

/// In an ephemeral CLI-spawned session (`d.ephemeralSession`) the "Update Available"
/// popup must never open: it is raised on whichever frame the async GitHub round-trip
/// happens to land on, it takes ImGui nav focus, and it keeps that focus even after the
/// popup itself stops being submitted. A bucket-C capture then renders every dock node
/// in the unfocused TitleBg palette instead of the golden's TitleBgActive, with no modal
/// in frame to explain the diff. Second line of defence behind the start-site gate below
/// (a manual `app.checkUpdate` over MCP can still put a check in flight); the future is
/// always drained here, only the UI surfacing is skipped.
static void DrainAppUpdateCheck(UiDrawSession& d) {
    if (!d.appUpdateCheckInFlight || !d.appUpdateFuture.valid()) {
        return;
    }
    if (d.appUpdateFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }

    d.appUpdateCheckInFlight = false;
    const char* const checkFailedMsg = UpdateCheckFailedText();
    try {
        d.appUpdateInfo = d.appUpdateFuture.get();
    } catch (const std::exception& ex) {
        LOG_WARN("DrainAppUpdateCheck: %s", ex.what());
        d.appUpdateInfo = {};
        d.appUpdateInfo.Error = checkFailedMsg;
    } catch (...) {
        LOG_WARN("DrainAppUpdateCheck: unknown exception");
        d.appUpdateInfo = {};
        d.appUpdateInfo.Error = checkFailedMsg;
    }

    if (!d.appUpdateInfo.Error.empty()) {
        if (d.appUpdateCheckManual) {
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.updates", "Updates"),
                                                  d.appUpdateInfo.Error, ToastType::Error, 5000);
        }
        return;
    }
    if (!d.appUpdateInfo.UpdateAvailable) {
        if (d.appUpdateCheckManual) {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.updates", "Updates"),
                SmatchetLocalization::T("updates.already_latest", "You are already on the latest release."),
                ToastType::Success, 3500);
        }
        return;
    }
    if (!d.appUpdateCheckManual && !d.cfg.UpdateSkipVersion.empty() &&
        d.cfg.UpdateSkipVersion == d.appUpdateInfo.LatestVersion) {
        return;
    }

    if (d.ephemeralSession) {
        return;
    }
    d.appUpdateModalOpen = true; // DrawAppUpdateModal shows it once no other dialog or popup is up
    if (d.appUpdateCheckManual) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.updates", "Updates"),
                                              SmatchetLocalization::T("updates.new_version", "New version found."),
                                              ToastType::Info, 2500);
    }
}

// Keys (smatchet::ui dialog contract): the dialog opens by itself, often while the user is typing, so the
// keyboard starts on Later and Enter straight away installs nothing. Esc is Later.
static smatchet::ui::DialogScopeState s_appUpdateDialog;
static bool s_appUpdateShown = false; // on ImGui's popup stack since an earlier frame

/// Puts the wanted update dialog on ImGui's popup stack once, when nothing else is there: opening it over another
/// dialog would close that one and lose what was typed in it. Closed from outside (another window took the focus), it
/// waits for the same quiet moment and comes back. False while it waits.
static bool OpenAppUpdatePopupWhenQuiet() {
    static const char* const kPopup = "Update Available###AppUpdateAvailable";
    if (s_appUpdateShown && ImGui::IsPopupOpen(kPopup)) {
        return true;
    }
    s_appUpdateShown = false;
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        return false;
    }
    ImGui::OpenPopup(kPopup);
    s_appUpdateShown = true;
    return true;
}

/// Closing the dialog while the installer downloads stops the download: finished later, it would start the installer
/// and quit the app under the user.
static void CancelInstallerDownloadIfClosed(const UiDrawSession& d) {
    if (!d.appUpdateModalOpen && d.installerDownloadInFlight && d.installerDownloadCancel) {
        d.installerDownloadCancel->store(true, std::memory_order_release);
    }
}

static void DrawAppUpdateModal(AppController& app, UiDrawSession& d) {
    // appUpdateModalOpen is authoritative for SUBMISSION, not only for opening.
    // Clearing the flag alone does not close a popup that is already on ImGui's
    // popup stack — BeginPopupModal would keep returning true and keep painting
    // the dialog. Not submitting it does close it (ImGui drops a popup whose
    // Begin* is skipped), which is what lets a screenshot scenario suppress a
    // modal the async update check opened mid-capture (QuiesceCaptureFrame
    // clears the flag from the scenario tick, which runs earlier in the frame).
    // Production behaviour is unchanged: every path that clears the flag (Skip
    // This Version / Later / the title-bar close) already closes the popup too.
    if (!d.appUpdateModalOpen) {
        s_appUpdateShown = false;
        return;
    }
    if (!OpenAppUpdatePopupWhenQuiet()) {
        return;
    }
    if (!smatchet::ui::BeginDialog(s_appUpdateDialog, "Update Available###AppUpdateAvailable", &d.appUpdateModalOpen,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
        CancelInstallerDownloadIfClosed(d);
        return;
    }

    ImGui::Text("Current version: %s", d.appUpdateInfo.CurrentVersion.c_str());
    ImGui::Text("Latest version:  %s", d.appUpdateInfo.LatestVersion.c_str());
    if (!d.appUpdateInfo.ReleaseTag.empty()) {
        ImGui::TextDisabled("Release tag: %s", d.appUpdateInfo.ReleaseTag.c_str());
    }
    if (!d.appUpdateInfo.ReleaseUrl.empty() && ImGui::SmallButton("Open Release Page")) {
        app.OpenUrl(d.appUpdateInfo.ReleaseUrl);
    }

    ImGui::Spacing();
    ImGui::TextWrapped("A newer Smatchet release is available on GitHub.");
    if (!d.appUpdateInfo.ReleaseNotes.empty()) {
        ImGui::Spacing();
        ImGui::TextUnformatted("Release notes");
        ImGui::BeginChild("UpdateReleaseNotes", ImVec2(620.0f, 220.0f), ImGuiChildFlags_Borders);
        ImGui::TextWrapped("%s", d.appUpdateInfo.ReleaseNotes.c_str());
        ImGui::EndChild();
    }
    if (!d.appUpdateActionStatus.empty()) {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", d.appUpdateActionStatus.c_str());
    }

    ImGui::Spacing();
    if (d.installerDownloadInFlight) {
        ImGui::TextUnformatted("Downloading installer...");
        // Indeterminate progress bar — cpr doesn't expose byte-count callbacks without restructuring
        // the WriteCallback signature; the spinner satisfies the < 100ms-cue Pillar 2 contract.
        const float t = static_cast<float>(ImGui::GetTime());
        ImGui::ProgressBar(-1.0f * t, ImVec2(280.0f, 0.0f), "");
        ImGui::SameLine();
        if (ImGui::Button("Cancel##installer_cancel", ImVec2(90.0f, 0.0f))) {
            if (d.installerDownloadCancel) {
                d.installerDownloadCancel->store(true, std::memory_order_release);
            }
        }
    } else {
        // Auto-size: the labels translate, so a fixed width clips the French text.
        smatchet::ui::ConfirmFooterSpec footer = smatchet::ui::ConsentFooter("Download and Install");
        footer.AlternateLabel = "Skip This Version";
        footer.CancelLabel = "Later";
        const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(s_appUpdateDialog, footer);
        if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
            d.installerDownloadInFlight = true;
            d.installerDownloadCancel = std::make_shared<std::atomic<bool>>(false);
            const std::string downloadUrl = d.appUpdateInfo.InstallerAsset.DownloadUrl;
            const std::string assetName = d.appUpdateInfo.InstallerAsset.Name;
            std::shared_ptr<std::atomic<bool>> cancelFlag = d.installerDownloadCancel;
            d.appUpdateActionStatus =
                SmatchetLocalization::T("updates.downloading_installer", "Downloading installer...");
            app.LaunchBackgroundTask([&app, downloadUrl, assetName, cancelFlag]() {
                const VoidResult r = app.DownloadAndLaunchInstallerUpdate(downloadUrl, assetName, cancelFlag);
                const bool ok = r.has_value();
                std::string err = ok ? std::string{} : r.error();
                app.PostCompletionToMainThread([ok, err]() {
                    g_ui.installerDownloadInFlight = false;
                    g_ui.installerDownloadCancel.reset();
                    if (ok) {
                        g_ui.appUpdateActionStatus = SmatchetLocalization::T(
                            "updates.installer_launched",
                            "Installer launched. Smatchet will close so the update can proceed.");
                    } else if (err.empty()) {
                        g_ui.appUpdateActionStatus = SmatchetLocalization::T("updates.installer_launch_failed",
                                                                             "Failed to launch installer update.");
                    } else {
                        g_ui.appUpdateActionStatus = err;
                    }
                });
            });
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Alternate) {
            d.cfg.UpdateSkipVersion = d.appUpdateInfo.LatestVersion;
            ConfigManager::Save(d.cfg);
            d.appUpdateModalOpen = false;
            ImGui::CloseCurrentPopup();
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
            d.appUpdateModalOpen = false; // ConfirmFooter closed the popup
        }
    }
    CancelInstallerDownloadIfClosed(d);
    smatchet::ui::EndDialog(s_appUpdateDialog);
}

/// The project the field catalog is scoped to for a view's JQL: the one value both the catalog fetch and the
/// startup-skip decision (a saved snapshot must have been saved for the same project) must agree on.
static std::string ResolveCatalogProjectKey(const std::shared_ptr<ITrackerBackend>& backend,
                                            const TrackerConfig& fetchCfg, const std::string& activeViewJql) {
    // Plane keeps its own resolver (its project is a UUID read from the view or the config query).
    if (smatchet::tracker::IsPlaneBackendType(fetchCfg.TrackerType) && backend != nullptr) {
        return smatchet::ResolvePlaneOperationProject(&backend->Connectivity(), activeViewJql, fetchCfg.JqlQuery);
    }
    return smatchet::ResolveProjectForDraft(backend ? &backend->Connectivity() : nullptr, activeViewJql, std::string(),
                                            std::string());
}

// The grid's catalog fetch, run on a worker: fills `result`, which the UI thread applies.
static void FetchGridFieldCatalogInto(FieldCatalogFetchResult& result, const TrackerConfig& fetchCfg,
                                      const std::string& activeViewJql,
                                      const std::shared_ptr<ITrackerBackend>& latchedBackend,
                                      const std::string& cacheBackendKey) {
    result.BackendKey = ConfigManager::NormalizeViewsBackendKey(fetchCfg.TrackerType);
    result.CacheBackendKey = cacheBackendKey;
    const std::shared_ptr<ITrackerBackend> backend = latchedBackend;
    const std::string projectKey = ResolveCatalogProjectKey(backend, fetchCfg, activeViewJql);
    result.ProjectKey = projectKey;
    std::string error;
    TrackerFieldCatalogResult catalog;
    if (!backend) {
        error = "Tracker backend is not initialized.";
        result.Ok = false;
        result.Error = error;
        return;
    }
    if (!backend->FieldCatalog()) {
        error = "FetchFieldCatalog is not supported by this backend.";
        result.Ok = false;
        result.Error = error;
        return;
    }
    auto catalogResult = backend->FieldCatalog()->FetchFieldCatalog(fetchCfg, projectKey);
    result.Ok = static_cast<bool>(catalogResult);
    if (!result.Ok) {
        result.Error = catalogResult.error().Detail;
        result.ErrorTransient = catalogResult.error().IsRetryable();
        return;
    }
    catalog = std::move(catalogResult.value());
    result.Fields = std::move(catalog.Fields);
    result.Components = std::move(catalog.Components);
    result.IssueTypeMeta = std::move(catalog.IssueTypeMeta);
    result.Users = std::move(catalog.Users);
    result.Warning = std::move(catalog.Warning);
    // Serialized here, off the UI thread, for the offline copy of the roster (Pillar 6). The fetch and the
    // stored row have separate caps (jira_users_max_pages, lookup_max_stored_users), and SerializeUsers keeps
    // only a prefix past the stored cap. A partial roster is never saved: the older full row stays instead.
    if (result.Users.size() > smatchet::lookup::MaxStoredUsers()) {
        LOG_WARN("SmatchetUI: user roster (%zu users) is over lookup_max_stored_users (%zu); not saving it for "
                 "offline use",
                 result.Users.size(), smatchet::lookup::MaxStoredUsers());
    } else if (!result.Users.empty()) {
        result.UsersPayloadJson = smatchet::lookup::SerializeUsers(result.Users);
        if (result.UsersPayloadJson.empty()) {
            LOG_WARN("SmatchetUI: user roster too large to save for offline use (%zu users)", result.Users.size());
        }
    }
}

// A fetch that threw still answers for its tracker and project, so the UI's failure path restores that
// project's saved catalog. Nothing else it filled in is kept.
static FieldCatalogFetchResult FailedGridCatalogFetch(const FieldCatalogFetchResult& partial, std::string error) {
    FieldCatalogFetchResult failed;
    failed.BackendKey = partial.BackendKey;
    failed.CacheBackendKey = partial.CacheBackendKey;
    failed.ProjectKey = partial.ProjectKey;
    failed.Ok = false;
    failed.Error = std::move(error);
    return failed;
}

static std::future<FieldCatalogFetchResult>
StartFieldCatalogFetchAsync(AppController& app, const TrackerConfig& fetchCfg, const std::string& activeViewJql) {
    // Latch backend on the UI thread: focusedContext().Backend can become null while the worker
    // runs (multi-grid Slice 3 — focus moves to a freshly spun-up pane before its sync swaps
    // a backend in). FetchFieldCatalog re-reads focusedContext() and would fail spuriously.
    const std::shared_ptr<ITrackerBackend> latchedBackend = app.BackendShared();
    const std::string cacheBackendKey = app.FocusedCacheBackendKey();
    return std::async(std::launch::async, [fetchCfg, activeViewJql, latchedBackend, cacheBackendKey]() {
        FieldCatalogFetchResult result;
        try {
            FetchGridFieldCatalogInto(result, fetchCfg, activeViewJql, latchedBackend, cacheBackendKey);
        } catch (const std::exception& ex) {
            result = FailedGridCatalogFetch(result, std::string("Field catalog load failed: ") + ex.what());
        } catch (...) {
            result = FailedGridCatalogFetch(result, "Field catalog load failed.");
        }
        return result;
    });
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
    // A pasted or dropped Jira link text, and the gesture's next step; it can add a view, so it runs here too.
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
    // event. ui.command_palette is special-cased inside dispatchKeybindings so it can
    // self-gate on BackendHasBeenReachable.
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
    last = siteKey;
    if (!sameKindNewSite) {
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

// ViewState load + backend-key change reset, view-command registration, connectivity
// monitor tick, first-launch unlock latch, stale-banner clears, dispatcher drain,
// catalog/initial-sync, and the per-frame catalog+column cache rebuild.
void SmatchetUI::drawViewStateAndConnectivity(AppController& app, UiDrawSession& d) {
    {
        SMATCHET_UI_PERF_SCOPE("ViewState::EnsureLoaded");
        ViewState.EnsureLoaded(g_ui.cfg);
        const std::string bk = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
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
        // A live ticket sync already refreshes the grid; queueing resync here while streaming runs
        // caused a second "Syncing" toast after the first session finished.
        if (!app.IsStreamingSyncActive()) {
            g_ui.connectivityRecoveryTicketResyncPending = true;
        }
        clearStaleQueuedOfflineGridBanner();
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
    // Esc Esc to exit Zen Mode. Counter / timer hoisted to drawBodyState_.
    if (d.cfg.ZenMode) {
        drawBodyState_.zenEscTimer += ::ImGui::GetIO().DeltaTime;
        if (drawBodyState_.zenEscTimer > 0.5f) {
            drawBodyState_.zenEscCount = 0;
            drawBodyState_.zenEscTimer = 0.0f;
        }
        if (::ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ++drawBodyState_.zenEscCount;
            drawBodyState_.zenEscTimer = 0.0f;
            if (drawBodyState_.zenEscCount >= 2) {
                d.cfg.ZenMode = false;
                drawBodyState_.zenEscCount = 0;
            }
        }
    }
}

#if defined(SMATCHET_BUILD_UI_TESTS)
// Test seam: a bucket-E test that programmatically rebinds a hotkey needs to trigger the
// dispatch-cache rebuild (MarkKeybindingsDirty), which no other accessor reaches on the live
// SmatchetUI. The shim sets a process-global REQUEST FLAG rather than caching a SmatchetUI* — the
// live instance consumes it at the top of its next dispatchKeybindings and marks itself dirty, so
// there is no cached instance pointer to dangle if the UI object is torn down between calls. This is
// the rebind→dirty→rebuild→fire seam that was the keybindings-editor residue; compiled out entirely
// in ship builds (zero cost).
namespace {
std::atomic<bool> g_uiTestKeybindingsDirtyRequest{false};
} // namespace
extern "C" void SmatchetUiTestMarkKeybindingsDirty() {
    g_uiTestKeybindingsDirtyRequest.store(true, std::memory_order_release);
}
#endif

// Rebuilds keybindingCache_ from cfg.Keybindings: parses each enabled binding's hotkey
// strings once, drops disabled / unparseable entries, and keeps ArgsJson as text (parsed
// lazily at dispatch — only when a hotkey actually fires). Cleared + rebuilt whenever
// keybindingCacheDirty_ is set: once after config load (drawInitConfigOnce) and on any
// future editor save. Runs on the UI thread.
//
// A binding's alternative combos are FLATTENED into one cache entry each (all tagged
// with the binding's index) so the per-frame loop stays flat; an unparseable combo is
// skipped individually, leaving its siblings live.
void SmatchetUI::rebuildKeybindingCache(UiDrawSession& d) {
    keybindingCache_.clear();
    size_t comboCount = 0;
    for (size_t i = 0; i < d.cfg.Keybindings.Bindings.size(); ++i) {
        comboCount += d.cfg.Keybindings.Bindings[i].Hotkeys.size();
    }
    keybindingCache_.reserve(comboCount);
    actionLastFiredFrame_.assign(d.cfg.Keybindings.Bindings.size(), -1);
    for (size_t i = 0; i < d.cfg.Keybindings.Bindings.size(); ++i) {
        const Keybinding& b = d.cfg.Keybindings.Bindings[i];
        if (!b.Enabled) {
            continue;
        }
        for (size_t h = 0; h < b.Hotkeys.size(); ++h) {
            smatchet::ui::ImGuiBugHotkey hk;
            if (!smatchet::ui::ParseImGuiHotkey(b.Hotkeys[h], hk)) {
                LOG_WARN("Keybindings: skipping unparseable hotkey \"%s\" for command \"%s\".", b.Hotkeys[h].c_str(),
                         b.CommandId.c_str());
                continue;
            }
            ParsedKeybinding pk;
            pk.hk = hk;
            pk.commandId = b.CommandId;
            pk.argsJson = b.ArgsJson;
            pk.actionIndex = static_cast<int>(i);
            keybindingCache_.push_back(std::move(pk));
        }
    }
    keybindingCacheDirty_ = false;
}

// Per-frame rebindable keyboard-shortcut dispatch. Replaces the former hardcoded
// handleViewKeyboardShortcuts / handlePanelVisibilityShortcuts / handleViewRevealShortcuts
// plus the inline dock-debug (Ctrl+Alt+D), F11, palette-toggle (Ctrl+Shift+P), and
// bug-report polls. Lazily rebuilds the parse cache, then matches each binding against the
// current ImGui input and routes a match through the command registry. The
// ui.command_palette pseudo-binding is handled inline so it can self-gate on
// BackendHasBeenReachable and drive the palette open/close directly (the palette is a UI
// widget, not a registry command). Runs on the UI thread, before any sub-window draws.
namespace {
// Adds this frame's wheel delta to `accum` once (for the first wheel binding that matches) and
// reports whether a whole notch in `wheelDir`'s direction is available. A touchpad sends many small
// deltas per gesture; firing on each one's sign would zoom many steps per gesture.
bool WheelNotchReady(float& accum, bool& accumulatedThisFrame, float wheelDelta, int wheelDir) {
    if (!accumulatedThisFrame) {
        if (accum != 0.0f && (accum > 0.0f) != (wheelDelta > 0.0f)) {
            accum = 0.0f; // the direction flipped: start a new notch
        }
        accum += wheelDelta;
        accumulatedThisFrame = true;
    }
    return wheelDir > 0 ? accum >= 1.0f : accum <= -1.0f;
}

// True when a tab key (Ui/PaneKeysPure.h) must not run this frame. Ctrl+W must not close a tab mid-edit,
// or one the user cannot see because Preferences, the Log or the Assistant has the keyboard: a grid pane
// window had it on the last frame when lastPaneFocusReport names a pane. Closing the only tab is refused
// here with a notice, instead of the silent error result pane.close gives a CLI caller.
bool TabKeySuppressed(const UiDrawSession& d, const ImGuiIO& io, const std::string& commandId) {
    const bool desktop = d.effectiveUiMode != EffectiveUiMode::Mobile && !d.mobileDockSeeded;
    if (!smatchet::ui::PaneKeyAllowed(commandId.c_str(), io.WantTextInput, !d.lastPaneFocusReport.empty(), desktop)) {
        return true;
    }
    if (commandId == "pane.close" && d.gridPanes.size() <= 1) {
        const std::string title = SmatchetLocalization::T("tabs.only_one.title", "Tab not closed");
        const std::string body = SmatchetLocalization::T("tabs.only_one.body", "This is the only tab.");
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        if (!toasts.HasLive(title, body)) {
            toasts.Push(title, body, ToastType::Info, 2500);
        }
        return true;
    }
    return false;
}

// Where the keyboard was, for the app-wide action keys (Ui/ActionKeysPure.h). Every window stamp is from the
// last frame a window drew, since dispatch runs before any window does.
smatchet::ui::ActionKeyContext BuildActionKeyContext(const UiDrawSession& d, const ImGuiIO& io, int frame) {
    smatchet::ui::ActionKeyContext at;
    at.scriptsHasKeyboard = d.scriptsKeyboard.HeldAt(frame);
    at.typing = io.WantTextInput || at.scriptsHasKeyboard;
    const bool desktop = d.effectiveUiMode != EffectiveUiMode::Mobile && !d.mobileDockSeeded;
    // lastPaneFocusReport is written only by the desktop pane host, so in the mobile shell it is stale.
    at.focusedPaneHasKeyboard = desktop && !d.lastPaneFocusReport.empty() && d.lastPaneFocusReport == d.focusedPaneId;
    at.viewUnsaved = d.viewsDirty;
    at.viewsDashboardHasKeyboard = d.viewsDashboardKeyboard.HeldAt(frame);
    return at;
}

// One frame older: a request the window that owns its action never consumed (that window is not drawn) dies.
void CountDownActionRequests(UiDrawSession& d) {
    for (int* frames : {&d.viewSaveRequestFrames, &d.viewSaveAsRequestFrames, &d.viewsDashboardNewRequestFrames,
                        &d.viewsDashboardApplyRequestFrames}) {
        if (*frames > 0) {
            --*frames;
        }
    }
}

bool IsPlainF5(const smatchet::ui::ImGuiBugHotkey& hk) {
    return hk.key == ImGuiKey_F5 && !hk.ctrl && !hk.shift && !hk.alt && !hk.super;
}

bool IsCtrlShiftV(const smatchet::ui::ImGuiBugHotkey& hk) {
    return hk.key == ImGuiKey_V && hk.ctrl && hk.shift && !hk.alt && !hk.super;
}

// Whether a matched binding leaves this press to something else: a tab key or an action key outside the place
// it acts in (Ui/PaneKeysPure.h, Ui/ActionKeysPure.h), or Ctrl+Shift+V pasting into a text field.
bool BindingYields(const UiDrawSession& d, const ImGuiIO& io, const std::string& commandId,
                   const smatchet::ui::ImGuiBugHotkey& hk, const smatchet::ui::ActionKeyContext& actionAt,
                   bool pasteAsPlain) {
    return TabKeySuppressed(d, io, commandId) ||
           !smatchet::ui::ActionKeyAllowed(commandId.c_str(), IsPlainF5(hk), actionAt) ||
           (pasteAsPlain && IsCtrlShiftV(hk));
}
} // namespace

namespace smatchet {
namespace ui {
void NoteScriptsWindowKeyboard() { g_ui.scriptsKeyboard.Note(::ImGui::GetFrameCount()); }
} // namespace ui
} // namespace smatchet

void SmatchetUI::dispatchKeybindings(AppController& app, UiDrawSession& d) {
#if defined(SMATCHET_BUILD_UI_TESTS)
    // Consume a pending rebuild request from the keybindings rebind test seam (flag, not a cached
    // instance pointer — nothing to dangle). Runs before the dirty-check so the rebuild lands this
    // same frame.
    if (g_uiTestKeybindingsDirtyRequest.exchange(false, std::memory_order_acq_rel)) {
        MarkKeybindingsDirty();
    }
#endif
    if (keybindingCacheDirty_) {
        rebuildKeybindingCache(d);
    }
    const ImGuiIO& io = ::ImGui::GetIO();
    CountDownActionRequests(d);
    // P2-M4: while a rebind control is capturing, the combo being pressed is INPUT to
    // the capture, not a command — without this, pressing a combo during capture also
    // executes its old binding on the same frame.
    if (smatchet::ui::HotkeyCaptureArmedRecently()) {
        return;
    }
    const int frame = ::ImGui::GetFrameCount();
    const bool modalUp = smatchet::ui::AnyModalDialogOpen();
    const smatchet::ui::ActionKeyContext actionAt = BuildActionKeyContext(d, io, frame);
    // Ctrl+Shift+V over a text field is "paste as plain text", as in a browser (audit #150): no binding on that
    // chord runs, and after the loop the field is shown Ctrl+V.
    const bool pasteAsPlain = smatchet::ui::PastesAsPlainText(actionAt.typing, io.KeyCtrl, io.KeyShift, io.KeyAlt,
                                                              io.KeySuper, ::ImGui::IsKeyDown(ImGuiKey_V));
    bool consumedWheel = false;
    bool wheelAccumulated = false;
    bool wheelFired = false;
    for (size_t i = 0; i < keybindingCache_.size(); ++i) {
        const ParsedKeybinding& pk = keybindingCache_[i];
        if (!smatchet::ui::MatchHotkey(io, pk.hk)) {
            continue;
        }
        // Audit #88: nothing runs behind a modal dialog. A command there could change or remove what the
        // dialog asks about (Delete view? with its pending target), or open the palette over it. Only zoom,
        // fullscreen and the focus-scoped list / splitter keys pass (GlobalShortcutAllowedUnderModal). Checked
        // first: a muted wheel combo leaves the wheel to the dialog, and a muted combo does not count as this
        // frame's firing of its action in the alias de-dup.
        if (modalUp && !smatchet::dialogkeys::GlobalShortcutAllowedUnderModal(pk.commandId.c_str())) {
            continue;
        }
        // Wheel bindings own the delta for this frame — mark now, clear after the
        // loop so every wheel binding can MatchHotkey against the live sign (Up vs
        // Down and distinct actions on the same notch). Clear below so ImGui / grid /
        // tooltip scroll do not also run (browser-like Ctrl+wheel = zoom only).
        if (pk.hk.wheelDir != 0) {
            consumedWheel = true;
            if (!WheelNotchReady(wheelBindingAccum_, wheelAccumulated, io.MouseWheel, pk.hk.wheelDir)) {
                continue;
            }
            wheelFired = true;
        }
        // P2-M4: combos that plain typing can produce (no Ctrl/Alt/Win, non-F-key —
        // e.g. a legacy bare "K" binding) must not fire while a text field is active.
        const bool typingSafe =
            pk.hk.ctrl || pk.hk.alt || pk.hk.super || (pk.hk.key >= ImGuiKey_F1 && pk.hk.key <= ImGuiKey_F12);
        // actionAt.typing, not io.WantTextInput alone: the Scripts editor has the caret without setting it, and a
        // ? typed there must not open the shortcut list.
        if (!typingSafe && actionAt.typing) {
            continue;
        }
        if (BindingYields(d, io, pk.commandId, pk.hk, actionAt, pasteAsPlain)) {
            continue;
        }
        // Alias de-dup: an action's alternative combos are separate cache entries and
        // two of them can match in the same frame (Ctrl held while both '=' and the
        // keypad '+' arrive), which would otherwise zoom twice. Fire each action at
        // most once per frame; distinct actions on one keystroke still all fire, since
        // the loop deliberately does not break. Ahead of the palette pseudo-binding so
        // that cannot double-toggle either.
        if (pk.actionIndex >= 0 && pk.actionIndex < static_cast<int>(actionLastFiredFrame_.size())) {
            const std::size_t ai = static_cast<std::size_t>(pk.actionIndex);
            if (actionLastFiredFrame_[ai] == frame) {
                continue;
            }
            actionLastFiredFrame_[ai] = frame;
        }
        // Pseudo-binding: the command palette is a UI widget, not a registry command.
        // Toggle it directly, gated exactly like the pre-migration Ctrl+Shift+P path.
        if (pk.commandId == "ui.command_palette") {
            if (g_ui.cfg.BackendHasBeenReachable) {
                if (commandPalette_.IsOpen()) {
                    commandPalette_.Close();
                } else {
                    commandPalette_.Open();
                }
            }
            continue;
        }
        if (toolbar_.RunUiAction(pk.commandId)) {
            continue;
        }
        // Args that are not a JSON object are refused with a notice, the same as on a toolbar button: a
        // shortcut set from a button carries that button's args.
        smatchet::ui::DispatchCommandWithArgsText(app, pk.commandId, pk.argsJson,
                                                  smatchet::ui::ArgsTextOrigin::Shortcut);
    }
    if (!consumedWheel && io.MouseWheel != 0.0f) {
        // A wheel event no binding claimed (the modifier was released): a later gesture starts from
        // zero. Frames with no wheel event leave the sum alone: touchpad deltas arrive less often
        // than frames, so resetting on every quiet frame would never let them add up to a notch.
        wheelBindingAccum_ = 0.0f;
    } else if (wheelFired) {
        wheelBindingAccum_ += wheelBindingAccum_ > 0.0f ? -1.0f : 1.0f; // one notch spent
    }
    if (consumedWheel) {
        ::ImGuiIO& mutIo = ::ImGui::GetIO();
        mutIo.MouseWheel = 0.0f;
        mutIo.MouseWheelH = 0.0f;
    }
    if (pasteAsPlain) {
        // Every frame the chord is down, key repeat included: Dear ImGui's InputText reads io.KeyMods and the
        // script editor reads io.KeyShift, and both then see Ctrl+V. The chord is read from the physical keys
        // again next frame, so nothing is left reduced once Shift is released.
        ::ImGuiIO& mutIo = ::ImGui::GetIO();
        mutIo.KeyMods &= ~ImGuiMod_Shift;
        mutIo.KeyShift = false;
    }
}

// Drives the shared "Set shortcut…" quick-bind modal for the toolbar + command-palette
// right-click entry points. Each owner (toolbar_, commandPalette_) latches a one-shot
// request id we poll-and-clear here; a non-empty id opens the modal seeded with the
// command's registry Summary as the human label. A committed rebind marks the dispatch
// cache dirty + arms the debounced ConfigManager::Save via the config-save worker.
// Polled late in Draw (after both owners drew this frame) so a same-frame request opens
// same-frame. This TU's `#define ImGui` does not reach the popup — it draws via the
// shared smatchet::ui widget, which uses raw ImGui.
void SmatchetUI::drawQuickBindPopup(AppController& app, UiDrawSession& d) {
    // argsJson defaults to "{}"; the toolbar overwrites it with the clicked button's real args
    // so a parametrized button binds its (commandId, args) identity, not the default variant.
    // Command-palette rows are bare commands, so that path keeps the "{}" default.
    std::string argsJson = "{}";
    std::string cmdId = toolbar_.TakeQuickBindRequest(argsJson);
    if (cmdId.empty()) {
        cmdId = commandPalette_.TakeQuickBindRequest();
    }
    if (!cmdId.empty()) {
        std::string label = cmdId;
        const smatchet::cmd::Command* c = app.Commands().FindLocked(cmdId);
        if (c != nullptr && !c->Summary.empty()) {
            label = c->Summary;
        }
        quickBind_.Open(cmdId, label, argsJson);
    }
    if (quickBind_.Draw(d.cfg)) {
        MarkKeybindingsDirty();
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    }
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
    // Per-backend key clause: Plane filter syntax vs Jira JQL.
    const std::string query = (target->backendKey == "plane") ? ("key:" + issueKey) : ("key = \"" + issueKey + "\"");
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
    DrainAppUpdateCheck(d);
    DrawAppUpdateModal(app, d);
    // Mode-independent home for the layout-reset confirm (latched by the View menu
    // items): if it were submitted only from the menu-bar path, flipping Zen mode (or the
    // mobile fork) mid-confirm would leave an unsubmitted modal in ImGui's popup stack —
    // invisible, yet blocking all mouse input via GetTopMostPopupModal.
    drawLayoutResetConfirmModal(d);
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

// Dock-node debug overlay — toggled by the rebindable app.dock_debug.toggle keybinding
// (default Ctrl+Alt+D). Owns its own ::ImGui::Begin/End pair.
// LOG_DEBUG throttle counter hoisted to drawBodyState_.
void SmatchetUI::drawDockDebugOverlay(UiDrawSession& d) {
    if (!d.showDockDebug) {
        return;
    }
    const ImGuiWindowFlags kDbgFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    ::ImGui::Begin("##DockDebug", nullptr, kDbgFlags);
    // Resolve the live hotkey bound to app.dock_debug.toggle so the hint stays correct
    // after a rebind (default Ctrl+Alt+D); show no key if the user disabled the binding.
    // Shares the one display lookup every other surface uses (menus, palette, toolbar).
    const std::string dbgHotkey = BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "app.dock_debug.toggle");
    if (dbgHotkey.empty()) {
        ::ImGui::TextDisabled("Dock Node Debug");
    } else {
        ::ImGui::TextDisabled("Dock Node Debug (%s to hide)", dbgHotkey.c_str());
    }
    ::ImGui::Separator();
    static const ImGuiID kNodes[] = {
        SmatchetDockNodeIds::kPrimarySideBar,
        SmatchetDockNodeIds::kBottomPanel,
        SmatchetDockNodeIds::kSecondarySideBar,
    };
    static const char* const kNames[] = {
        "PrimarySideBar(0x4)",
        "BottomPanel(0xA)",
        "SecondarySideBar(0x10)",
    };
    for (int i = 0; i < 3; ++i) {
        ImGuiDockNode* node = ::ImGui::DockBuilderGetNode(kNodes[i]);
        if (!node) {
            ::ImGui::TextDisabled("%s: NOT FOUND", kNames[i]);
            continue;
        }
        ::ImGui::Text("%s: size=(%.0f,%.0f) flags=0x%X tabs=%d empty=%d", kNames[i], node->Size.x, node->Size.y,
                      static_cast<int>(node->LocalFlags), node->Windows.Size, static_cast<int>(node->IsEmpty()));
    }
    ::ImGui::Separator();
    ::ImGui::Text("ShowPrimary=%d ShowPanel=%d ShowSecondary=%d", d.cfg.ShowPrimarySideBar, d.cfg.ShowPanel,
                  d.cfg.ShowSecondarySideBar);
    ::ImGui::End();

    // Per-frame LOG_DEBUG throttled to every 120 frames.
    ++drawBodyState_.dockDebugLogFrame;
    if (drawBodyState_.dockDebugLogFrame >= 120) {
        drawBodyState_.dockDebugLogFrame = 0;
        for (int i = 0; i < 3; ++i) {
            ImGuiDockNode* node = ::ImGui::DockBuilderGetNode(kNodes[i]);
            if (!node) {
                LOG_DEBUG("DockDebug: %s NOT FOUND", kNames[i]);
            } else {
                LOG_DEBUG("DockDebug: %s size=(%.0f,%.0f) flags=0x%X tabs=%d empty=%d", kNames[i], node->Size.x,
                          node->Size.y, static_cast<int>(node->LocalFlags), node->Windows.Size,
                          static_cast<int>(node->IsEmpty()));
            }
        }
        LOG_DEBUG("DockDebug: ShowPrimary=%d ShowPanel=%d ShowSecondary=%d", d.cfg.ShowPrimarySideBar, d.cfg.ShowPanel,
                  d.cfg.ShowSecondarySideBar);
    }
}

SmatchetUI::~SmatchetUI() {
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

namespace {
// A saved catalog still inside its lifetime that covers every column of the active view stands in for the
// startup fetch (offline-first: it is what the grid draws, with a "saved" cue); one refresh is scheduled for
// when it expires.
void TrySkipStartupCatalogFetch(AppController& app, UiDrawSession& d, const ViewDefinition* skipView) {
    std::vector<std::string> catalogIds;
    const std::shared_ptr<const std::vector<TrackerField>> catalog = app.GetAvailableFields();
    for (const TrackerField& f : *catalog) {
        catalogIds.push_back(f.Id);
    }
    const std::int64_t nowUnix = TimeNowPure::NowUnixSeconds();
    const std::int64_t savedUnix = app.StartupCatalogSnapshotSavedUnix();
    // The snapshot is only a stand-in for the fetch the view would make: same project scope, or it is
    // missing the project-scoped data (component options) that fetch brings.
    // UI thread: only the pure query parse is allowed here. Plane's resolver may list projects over the
    // network when the query names none, so a Plane startup never skips (the worker fetch resolves it).
    const bool pureResolve = !smatchet::tracker::IsPlaneBackendType(d.cfg.TrackerType);
    const std::string viewProjectKey =
        pureResolve ? ResolveCatalogProjectKey(app.BackendShared(), d.cfg, skipView ? skipView->Jql : d.cfg.JqlQuery)
                    : std::string();
    if (pureResolve &&
        smatchet::sync::CanSkipCatalogFetch(savedUnix, nowUnix, d.cfg.FieldCatalogRefreshTtlSec,
                                            skipView ? skipView->Fields : std::vector<std::string>(), catalogIds,
                                            app.StartupCatalogSnapshotProjectKey(), viewProjectKey)) {
        d.fieldCatalogFetchStarted = true;
        d.catalogServedFromSnapshot = true;
        d.catalogSnapshotRefreshAtUnix =
            nowUnix + smatchet::sync::SecondsUntilLookupStale(savedUnix, nowUnix, d.cfg.FieldCatalogRefreshTtlSec);
        app.SeedAvailableUsersFromStoreAsync(); // the roster the skipped fetch would have brought
        LOG_INFO("SmatchetUI: saved field catalog is fresh; skipping the startup catalog fetch.");
    }
}

// Consumes the finished catalog fetch (if any) into the AppController. Returns false when the result belonged to
// another pane's site and was discarded (the caller ends the frame; a refetch is queued).
bool ApplyReadyFieldCatalogFetch(AppController& app, UiDrawSession& d) {
    if (d.fieldCatalogLoading && d.fieldCatalogFuture.valid() &&
        d.fieldCatalogFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        try {
            FieldCatalogFetchResult result = d.fieldCatalogFuture.get();
            // Same tracker kind is not enough: focus may have moved to a pane on another site of that
            // kind, whose catalog and users these are not.
            if (result.BackendKey != ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) ||
                result.CacheBackendKey != app.FocusedCacheBackendKey()) {
                d.fieldCatalogLoading = false;
                d.triggerCatalogRefetch = true;
                return false;
            }
            // The result belongs to the pane and configuration latched when the fetch started (#2328): applied there,
            // keyed by them, and dropped if that pane has since switched tracker or site or cleared its catalog. If
            // focus moved to another pane of the same site meanwhile, that pane fetches its own.
            const GridCatalogFetchLatch& latch = d.fieldCatalogFetchLatch;
            if (!app.IsGridCatalogFetchForFocusedPane(latch)) {
                d.triggerCatalogRefetch = true;
            }
            if (result.Ok) {
                // The project the fetch was scoped to keys the snapshot (the project-scoped cache entry carries
                // Phase-3 component options) and is pinned with the catalog.
                const bool applied = app.ApplyGridFieldCatalogResult(
                    latch, d.fieldCatalogFetchConfig, result.ProjectKey, std::move(result.Fields),
                    std::move(result.Components), std::move(result.IssueTypeMeta), std::string(), false);
                // Push the fetched user list into the AppController cache so JQL
                // autocomplete can suggest assignees / reporters by display name. A catalog fetch still
                // succeeds when its user lookup fails (the catalog carries a Warning and no users), so an
                // empty list keeps the roster seeded from the store and never overwrites the saved one. The
                // roster belongs to the site, which the check above matched to the focused pane, so it is kept
                // even when the catalog itself was dropped; the catalog's warning is shown only with its catalog.
                if (!result.Users.empty()) {
                    app.SetAvailableUsers(std::move(result.Users));
                    app.SaveAvailableUsersForOfflineAsync(result.CacheBackendKey, std::move(result.UsersPayloadJson));
                }
                if (applied && app.IsGridCatalogFetchForFocusedPane(latch)) {
                    d.fieldCatalogWarning = result.Warning;
                }
            } else if (result.Error.find("Tracker backend is not initialized") != std::string::npos) {
                d.fieldCatalogLoading = false;
                d.fieldCatalogFetchStarted = false;
                d.triggerCatalogRefetch = true;
            } else {
                // The failure is the fetch's project's too: its offline snapshot is the one to restore.
                app.ApplyGridFieldCatalogResult(latch, d.fieldCatalogFetchConfig, result.ProjectKey, {}, {}, {},
                                                result.Error.empty() ? std::string("Failed to fetch field catalog.")
                                                                     : result.Error,
                                                result.ErrorTransient);
                d.fieldCatalogWarning.clear();
            }
        } catch (const std::exception& ex) {
            // No result, so no resolved project: the failure restores the latched pane's unscoped snapshot.
            app.ApplyGridFieldCatalogResult(d.fieldCatalogFetchLatch, d.fieldCatalogFetchConfig, std::string(), {}, {},
                                            {}, std::string("Field catalog load failed: ") + ex.what(), false);
            d.fieldCatalogWarning.clear();
            LOG_ERROR("SmatchetUI: field catalog future exception: %s", ex.what());
        } catch (...) {
            app.ApplyGridFieldCatalogResult(d.fieldCatalogFetchLatch, d.fieldCatalogFetchConfig, std::string(), {}, {},
                                            {}, "Field catalog load failed.", false);
            d.fieldCatalogWarning.clear();
            LOG_ERROR("SmatchetUI: field catalog future unknown exception");
        }
        d.fieldCatalogLoading = false;
    }
    return true;
}

// First initial-view apply: persist the config, clear the sync warning, and kick the focused pane's live sync
// (unless a same-frame backend switch asked to suppress it).
void StartInitialTicketSync(AppController& app, UiDrawSession& d) {
    // Pillar 2 (#2145 audit): this block re-runs every frame until the grid panes are
    // loaded (neither latch is set on that path), so the save is repeating, not one-shot.
    // `d.cfg` is passed by pointer to the sync kicks below, so deferring only the disk
    // write changes nothing they observe.
    smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    app.ClearLastTrackerTicketSyncWarning();
    // Initial refresh already covers a same-frame connectivity-recovery latch; skip the
    // follow-up resync on the next frame (would duplicate SyncWithBackend / toasts).
    d.connectivityRecoveryTicketResyncPending = false;
    const bool suppressKeyMatches =
        d.suppressNextBackendSwitchInitialSyncKey == ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    const bool suppressThisKick = d.suppressNextBackendSwitchInitialSync && suppressKeyMatches;
    // Consume-once either way — a stale latch (key mismatch, e.g. a same-frame
    // Preferences backend switch) must not survive to swallow a later sync.
    d.suppressNextBackendSwitchInitialSync = false;
    d.suppressNextBackendSwitchInitialSyncKey.clear();
    if (suppressThisKick) {
        d.initialTicketSyncStarted = true;
        d.appliedInitialView = true;
    } else if (d.gridPanesLoaded && !d.gridPanes.empty()) {
        const GridPane& focused = d.focusedPane();
        if (!app.IsPaneSyncLive(focused.id)) {
            TrackerConfig paneCfg = d.cfg;
            if (!focused.backendKey.empty()) {
                paneCfg.TrackerType = focused.backendKey;
            }
            app.EnsurePaneLiveSyncStarted(focused.id, paneCfg, focused.viewId);
        }
        d.initialTicketSyncStarted = true;
        d.appliedInitialView = true;
    }
    // else: panes not loaded yet — drawGridPaneWindows kicks the focused pane same
    // frame (EnsurePanesLoaded + SetFocusedPane) and marks initialTicketSyncStarted.
}
} // namespace

// Fetch field catalog on first draw and trigger initial backend sync with configuration persistence.
// Handles grid pane initialization and connectivity recovery sync attempts.
void SmatchetUI::drawEnsureCatalogAndInitialSync(AppController& app, UiDrawSession& d) {
    const auto startCatalogFetch = [&](const TrackerConfig& fetchCfg) {
        if (d.fieldCatalogLoading) {
            return;
        }
        if (!app.BackendShared()) {
            return;
        }
        d.fieldCatalogLoading = true;
        d.fieldCatalogFetchStarted = true;
        d.catalogServedFromSnapshot = false;
        d.catalogSnapshotRefreshAtUnix = 0;
        // Pillar 6: a pane with no users yet shows the roster saved by an earlier session until (or
        // unless) this fetch brings a live one.
        app.SeedAvailableUsersFromStoreAsync();
        const ViewDefinition* activeView = ViewState.GetActiveView();
        const std::string jql = activeView ? activeView->Jql : fetchCfg.JqlQuery;
        // Latched with the backend StartFieldCatalogFetchAsync latches: the result is applied to this pane, keyed by
        // this configuration, or dropped (#2328). Focus moving to another pane of the same site does not redirect
        // it; one on another site discards it first (ApplyReadyFieldCatalogFetch).
        d.fieldCatalogFetchLatch = app.LatchGridCatalogFetch();
        d.fieldCatalogFetchConfig = fetchCfg;
        d.fieldCatalogFuture = StartFieldCatalogFetchAsync(app, fetchCfg, jql);
    };

    // A saved catalog still inside its lifetime that covers every column of the active view stands in for the
    // startup fetch (offline-first: it is what the grid draws, with a "saved" cue); one refresh is scheduled for
    // when it expires. Only the first start may skip: later requests are explicit (tracker or preference change).
    // The saved catalog is read on a worker (Pillar 2): the skip decision reads its age, project and columns, so it
    // (and the live fetch it would replace) waits for the read to land, a few frames at most.
    app.PollStartupCatalogRestore();
    const bool catalogRestorePending =
        smatchet::sync::StartupCatalogDecisionMustWait(app.IsStartupCatalogRestorePending());
    if (!catalogRestorePending && !d.fieldCatalogFetchStarted && !d.catalogStartupSkipTried && !d.fieldCatalogLoading) {
        d.catalogStartupSkipTried = true;
        TrySkipStartupCatalogFetch(app, d, ViewState.GetActiveView());
    }
    if (d.catalogSnapshotRefreshAtUnix != 0 && TimeNowPure::NowUnixSeconds() >= d.catalogSnapshotRefreshAtUnix) {
        d.catalogSnapshotRefreshAtUnix = 0;
        d.triggerCatalogRefetch = true; // the snapshot expired: refresh it
    }

    if (!catalogRestorePending && (!d.fieldCatalogFetchStarted || d.triggerCatalogRefetch) && !d.fieldCatalogLoading) {
        d.triggerCatalogRefetch = false;
        startCatalogFetch(d.cfg);
    }

    if (!ApplyReadyFieldCatalogFetch(app, d)) {
        return; // focus moved to another site mid-fetch: the result was discarded and a refetch queued
    }

    if (!d.appliedInitialView) {
        const ViewDefinition* activeView = ViewState.GetActiveView();
        if (activeView) {
            d.cfg.JqlQuery = activeView->Jql;
            d.cfg.SelectedFields = activeView->Fields;
            d.navHistory.Push(NavigationEntry{d.cfg.JqlQuery});
        }
        if (!d.initialTicketSyncStarted) {
            StartInitialTicketSync(app, d);
        }
    }

    else if (d.connectivityRecoveryTicketResyncPending) {
        // In this branch `appliedInitialView` is already true (paired with the `if (!appliedInitialView)` above).
        // Avoid overlapping with an in-flight streaming ticket sync (e.g. initial load): a second
        // SyncWithBackend defers via supersede and replays with a second "Syncing" toast.
        if (app.IsStreamingSyncActive()) {
            return;
        }
        // Pillar 2 (#2145 audit): per-sync path — one write per connectivity recovery, on the
        // frame thread. Same treatment as SyncWithCurrentView; SyncWithBackend reads `d.cfg` by
        // pointer.
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
        app.ClearLastTrackerTicketSyncWarning();
        d.connectivityRecoveryTicketResyncPending = false;
        app.SyncWithBackend(&d.cfg, &ViewState.GetStore());
    }
}

// `SmatchetUI::drawMainMenuBar` moved to `SmatchetUI_MainMenu.cpp` per
// `docs/plans/shipped/large-files-and-phase-2.md` § A4. Only call site is
// `SmatchetUI::Draw` above (the declaration stays in `SmatchetUI.h`).

// `DrainUiDrawSessionFuturesBeforeAppTeardown` and `UiDrawSession::~UiDrawSession`
// moved to `SmatchetUI_Layout.cpp` per `docs/plans/shipped/large-files-and-phase-2.md` § A4.
