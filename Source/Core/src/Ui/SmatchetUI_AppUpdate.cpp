// SmatchetUI_AppUpdate.cpp — the check for a newer release: starting it on a worker, taking its result, and the
// "Update Available" dialog. A SmatchetUI.cpp companion.

#include "SmatchetUI_Internal.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of SmatchetUI.cpp, a companion TU whose update check and dialog call AppController methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "ConfigSaveWorker.h"
#include "Interfaces/IAppMeta.h"
#include "Logger.h"
#include "SmatchetAppUpdateCheck.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "Ui/AsyncLoadGatePure.h"
#include "Ui/SmatchetDialogScope.h"

#include <chrono>
#include <exception>
#include <future>
#include <string>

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

/// In an ephemeral CLI-spawned session (`d.ephemeralSession`) the "Update Available"
/// popup must never open: it is raised on whichever frame the async GitHub round-trip
/// happens to land on, it takes ImGui nav focus, and it keeps that focus even after the
/// popup itself stops being submitted. A bucket-C capture then renders every dock node
/// in the unfocused TitleBg palette instead of the golden's TitleBgActive, with no modal
/// in frame to explain the diff. Second line of defence behind the start-site gate in SmatchetUI.cpp
/// (a manual `app.checkUpdate` over MCP can still put a check in flight); the future is
/// always drained here, only the UI surfacing is skipped.
void DrainAppUpdateCheck(UiDrawSession& d) {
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

void DrawAppUpdateModal(AppController& app, UiDrawSession& d) {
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
            smatchet::config_save::EnqueueTrackerConfig(d.cfg);
            d.appUpdateModalOpen = false;
            ImGui::CloseCurrentPopup();
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
            d.appUpdateModalOpen = false; // ConfirmFooter closed the popup
        }
    }
    CancelInstallerDownloadIfClosed(d);
    smatchet::ui::EndDialog(s_appUpdateDialog);
}

} // namespace ui_detail
} // namespace smatchet
