// "Log a Bug" modal. See SmatchetBugReportUi.h. Dual-target: no GL/GLFW here;
// the screenshot toggle + capture is standalone-only (hidden on DX12).
// docs/plans/shipped/log-a-bug-github.md Slice 4.

#include "SmatchetBugReportUi.h"

#include "Commands/IAppThreading.h"
#include "Interfaces/IAppMeta.h"
#include "ConfigManager.h"
#include "Diagnostics/BugReportService.h"
#include "Diagnostics/ReportTextSafety.h"
#include "Logger.h"
#include "SmatchetHelpMarker.h"
#include "SmatchetToast.h"
#include "SmatchetTheme.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetSubmitKeys.h"

#include "imgui.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization wrapper.
#define ImGui SmatchetLocalizedImGui

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// NOTE: no <filesystem> here on purpose — sync disk I/O on the UI thread is a
// CRITICAL violation (Pillar 2). The screenshot capture + staging happens on the
// standalone capture path (Source/Standalone/main.cpp), which signals completion
// back via g_ui.bugReportShotReady; this TU never touches the filesystem.

namespace {

using smatchet::diagnostics::ReportDocument;
using smatchet::diagnostics::ReportPart;
using smatchet::diagnostics::ReportPartsState;
using smatchet::diagnostics::SubmitResult;

const double kShotCaptureTimeoutSec = 8.0;

smatchet::ui::DialogScopeState s_dialogKeys; // for Esc and Ctrl+Enter; there is one bug report

// After any change of the text. Not every frame: it builds the whole report.
void RefreshReportFacts(UiDrawSession& d) {
    d.bugReportTitle = smatchet::diagnostics::BuildIssueTitle(d.bugReportDoc.OwnText);
    d.bugReportClosingLine = smatchet::diagnostics::ClosingLine(d.bugReportDoc.OwnText);
    d.bugReportExcessBytes = smatchet::diagnostics::ReportExcessBytes(d.bugReportDoc);
}

const char* MayHaveArrivedText() {
    return SmatchetLocalization::T("bugreport.may_have_arrived",
                                   "The answer was lost, so the report may have been filed. Look for it on GitHub "
                                   "before you send it again.");
}

// Ends a send. The text cannot change while it runs, so the result belongs to the report the dialog holds.
void FinishSubmit(UiDrawSession& d, const SubmitResult& result) {
    d.bugReportInFlight = false;
    d.bugReportShotPending = false;
    if (!result.Ok) {
        d.bugReportResult = std::make_shared<SubmitResult>(result); // the banner; the report stays as it is
        if (!d.showBugReport) {
            const std::string message =
                result.MayHaveArrived
                    ? MayHaveArrivedText()
                    : SmatchetLocalization::Format("bugreport.not_filed", "Not filed: %s", result.Error.c_str());
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.bug_report", "Bug report"), message,
                                                  ToastType::Error);
        }
        return;
    }
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("toast.bug_report", "Bug report"),
        SmatchetLocalization::Format("bugreport.filed", "Filed %s", result.IssueKey.c_str()), ToastType::Success);
    d.showBugReport = false;
    d.bugReportResult.reset();
    // The crash went with this report. The next one is about something else.
    d.bugReportDoc = ReportDocument();
    d.bugReportCrashDumpPath.clear();
    d.bugReportInclCrashDump = true;
    d.bugReportPartsFailed = false;
    ++d.bugReportPartsRequest;
    RefreshReportFacts(d);
}

SubmitResult UnexpectedFailure() {
    SubmitResult result;
    result.Error = "The report could not be sent because of an unexpected error.";
    return result;
}

#ifndef SMATCHET_EMBEDDED_IN_UNREAL
// Only used by the screenshot-attach path below, which is itself
// #ifndef SMATCHET_EMBEDDED_IN_UNREAL — guard the def too, else the DX12
// target compiles it out of every call site and trips -Wunused-function -Werror.
std::string PendingShotStamp() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    return std::to_string(ms);
}
#endif

// Sends the report as it stands on a worker. `shotPath` may be empty.
void LaunchSubmit(IAppThreading& app, IAppMeta& meta, UiDrawSession& d, const std::string& shotPath) {
    smatchet::diagnostics::ReportFiles files;
    files.ScreenshotPath = shotPath;
    files.ScreenshotRedacted = d.bugReportShotRedacted;
    // Only with consent: this is the one place a dump gets attached.
    files.DumpPath = d.bugReportInclCrashDump ? d.bugReportCrashDumpPath : std::string();
    try {
        app.LaunchBackgroundTask([&app, &meta, &d, doc = d.bugReportDoc, files]() {
            const auto result =
                std::make_shared<SubmitResult>(smatchet::diagnostics::SubmitBugReport(meta, doc, files));
            app.PostCompletionToMainThread([&d, result]() { FinishSubmit(d, *result); });
        });
    } catch (const std::exception& ex) { // no thread could be started
        LOG_ERROR("BugReport: starting the send failed: %s", ex.what());
        FinishSubmit(d, UnexpectedFailure());
    }
}

// Ends a send that has no screenshot. The person asked for one, so the report does not go without it.
void FailShot(UiDrawSession& d, const char* error) {
    if (d.requestScreenshotBugReport) { // else the pending capture is a command's own
        d.requestScreenshot = false;
        d.requestScreenshotBugReport = false;
    }
    SubmitResult fail;
    fail.Error = error;
    FinishSubmit(d, fail);
}

// Per-frame screenshot handshake: advance the capture state machine before the modal
// draws. Standalone capture path sets bugReportShotReady once the PNG lands or failed; launch the
// submit worker on the ready edge, request the capture on the armed frame, time out if it
// never lands. Lifts the branch-heavy state machine out of the draw body.
void AdvanceShotHandshake(IAppThreading& app, IAppMeta& meta, UiDrawSession& d) {
    if (!(d.bugReportInFlight && d.bugReportShotPending)) {
        return;
    }
    if (d.bugReportShotReady) {
        d.bugReportShotReady = false;
        d.bugReportShotPending = false;
        if (d.bugReportShotRedacted) {
            LaunchSubmit(app, meta, d, d.bugReportStagedShotPath);
        } else {
            FailShot(d, SmatchetLocalization::T(
                            "bugreport.screenshot_failed",
                            "The screenshot could not be taken — try again, or submit without a screenshot."));
        }
    } else if (d.bugReportShotFramesLeft > 1) {
        // Drawn redacted but not captured: a window that fits its size to its text still has the width of the
        // readable text in the first redacted frame.
        --d.bugReportShotFramesLeft;
        d.requestRedactFontThisFrame = true; // for the next frame
    } else if (d.bugReportShotFramesLeft == 1) {
        // The modal is suppressed since the frame after Submit (an early exit in the
        // draw body skips it), so the captured frame won't contain the modal. Request the
        // capture now; main.cpp writes the PNG this frame and sets bugReportShotReady.
        d.bugReportShotFramesLeft = 0;
        d.requestScreenshotPath = d.bugReportStagedShotPath;
        d.requestScreenshot = true;
        d.requestScreenshotBugReport = true;
        d.bugReportShotReady = false;
        d.bugReportShotDeadline = ImGui::GetTime() + kShotCaptureTimeoutSec;
    } else if (ImGui::GetTime() > d.bugReportShotDeadline) {
        // Capture never landed (minimized window, zero-size framebuffer, …) — free the modal.
        FailShot(d,
                 SmatchetLocalization::T("bugreport.screenshot_timeout",
                                         "Screenshot capture timed out — try again, or submit without a screenshot."));
    }
}

// The dialog was closed and is open again. What the person wrote or changed is still there, and a send that runs goes
// on. Parts nobody touched are made again, so that the log is a recent one.
void OnOpened(UiDrawSession& d) {
    ReportDocument& doc = d.bugReportDoc;
    if (doc.OwnText.empty() && !doc.Crash.Reason.empty()) {
        doc.OwnText = "Smatchet closed unexpectedly. What were you doing?\n\n";
    }
    if (!d.bugReportInFlight && !smatchet::diagnostics::HasEditedPart(doc)) {
        doc.Parts.clear();
        doc.PartsState = ReportPartsState::NotMade;
        d.bugReportPartsFailed = false;
        ++d.bugReportPartsRequest;
    }
    RefreshReportFacts(d);
}

// Read-only destination indicator — resolve from the in-memory config copy (no disk I/O).
void DrawDestination(UiDrawSession& d) {
    const smatchet::diagnostics::ResolvedBugTarget target = smatchet::diagnostics::CurrentBugReportTarget(d.cfg);
    if (target.Ok && target.UseRelay) {
        ImGui::TextDisabled("Destination: relay (%s)", target.RelayUrl.c_str());
    } else if (target.Ok) {
        ImGui::TextDisabled("Destination: %s/%s (%s)", target.Owner.c_str(), target.Repo.c_str(),
                            target.BaseUrl.c_str());
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.9f, 0.5f, 0.2f, 1.0f));
        ImGui::TextWrapped("Not configured: %s", target.Error.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Separator();
}

// Crash-mode consent gate for the minidump. Before this existed the dump was attached
// silently — the preview shows only the text, so nothing in the dialog disclosed the largest
// piece of egress in the whole report. No-op without a dump.
//
// An opt-out survives a reopen: the fail-safe direction for an attachment the user can't inspect.
void DrawCrashDumpConsent(UiDrawSession& d) {
    if (d.bugReportCrashDumpPath.empty()) {
        return;
    }
    // Basename by hand: <filesystem> is banned in this TU (see the header note) and this
    // is pure string work on an already-resolved path — no disk access.
    const std::size_t slash = d.bugReportCrashDumpPath.find_last_of("/\\");
    const std::string name =
        (slash == std::string::npos) ? d.bugReportCrashDumpPath : d.bugReportCrashDumpPath.substr(slash + 1);

    ImGui::Checkbox("Attach crash minidump", &d.bugReportInclCrashDump);
    ImGui::SameLine();
    SmatchetHelpMarker::Render(
        "bugreport.crash_dump.help",
        "The minidump is what makes the crash diagnosable: it carries the call stacks and CPU "
        "state of every application thread. Module file paths are stripped, and no heap memory is "
        "captured, so in-memory secrets (API tokens, PATs) are not swept in — but each thread's "
        "stack memory is included, and stack memory can hold fragments of whatever the app was "
        "working on (a request being sent, text being typed). Untick to file the report without it.");
    if (d.bugReportInclCrashDump) {
        ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().WarningText);
        ImGui::TextWrapped("%s", SmatchetLocalization::Format(
                                     "bugreport.crash_dump_warning",
                                     "%s is uploaded with this report. It contains the crash stack — including "
                                     "stack memory, which may hold fragments of what you had open. The preview "
                                     "below shows the report text only, never the dump's contents.",
                                     name.c_str()));
        ImGui::PopStyleColor();
    }
}

// Makes the parts on a worker: it reads the change history from disk, which must never block the UI thread (Pillar 2).
void LaunchGatherParts(IAppThreading& app, IAppMeta& meta, UiDrawSession& d) {
    d.bugReportDoc.PartsState = ReportPartsState::Making;
    const std::uint64_t request = ++d.bugReportPartsRequest;
    // An answer for a report that was sent, or opened again, meanwhile is dropped.
    const auto finish = [&d, request](std::vector<ReportPart> parts, bool failed) {
        if (request != d.bugReportPartsRequest) {
            return;
        }
        d.bugReportDoc.Parts = std::move(parts);
        d.bugReportDoc.PartsState = ReportPartsState::Ready;
        d.bugReportPartsFailed = failed;
        RefreshReportFacts(d);
    };
    try {
        app.LaunchBackgroundTask([&app, &meta, doc = d.bugReportDoc, finish]() {
            auto parts = std::make_shared<std::vector<ReportPart>>();
            bool failed = false;
            try {
                *parts = smatchet::diagnostics::GatherReportParts(meta, doc);
            } catch (const std::exception& ex) {
                LOG_ERROR("BugReport: collecting the log and the system details failed: %s", ex.what());
                failed = true;
            } catch (...) {
                LOG_ERROR("BugReport: collecting the log and the system details failed with an unknown exception");
                failed = true;
            }
            app.PostCompletionToMainThread([finish, parts, failed]() { finish(std::move(*parts), failed); });
        });
    } catch (const std::exception& ex) { // no thread could be started
        LOG_ERROR("BugReport: starting to collect the details failed: %s", ex.what());
        finish(std::vector<ReportPart>(), true);
    }
}

// Everything that is sent besides the description, as it is sent, and editable, so the person can take out what they do
// not want to share.
void DrawEgressPreview(IAppThreading& app, IAppMeta& meta, UiDrawSession& d) {
    ReportDocument& doc = d.bugReportDoc;
    if (doc.PartsState == ReportPartsState::NotMade) { // never looked at: say what goes along
        ImGui::TextWrapped(
            "%s", doc.Crash.Reason.empty()
                      ? SmatchetLocalization::T("bugreport.also_sent",
                                                "Also sent: the version and system, the recent log and the recent "
                                                "change history. Open the preview to read or remove them.")
                      : SmatchetLocalization::T("bugreport.also_sent_crash",
                                                "Also sent: the version and system, the crash summary, the recent log "
                                                "and the recent change history. Open the preview to read or remove "
                                                "them."));
    }
    if (d.bugReportOpenLatch && !doc.Crash.Reason.empty()) {
        ImGui::SetNextItemOpen(true); // a crash summary goes with this report: show it
    }
    if (!ImGui::CollapsingHeader("Preview / edit what will be sent")) {
        return;
    }
    if (doc.PartsState == ReportPartsState::NotMade && !d.bugReportInFlight) {
        LaunchGatherParts(app, meta, d);
    }
    if (doc.PartsState != ReportPartsState::Ready) {
        ImGui::TextDisabled("Generating preview…");
        return;
    }
    ImGui::TextWrapped("%s", SmatchetLocalization::T("bugreport.preview_note",
                                                     "Your description and these parts are sent as shown. Edit them to "
                                                     "remove anything you don't want to share; a part you empty is "
                                                     "left out."));
    if (d.bugReportPartsFailed) {
        ImGui::TextWrapped("%s", SmatchetLocalization::T("bugreport.parts_failed",
                                                         "The version, the log and the change history could not be "
                                                         "collected. Only your description is sent."));
    }
    ImGui::TextWrapped("%s",
                       SmatchetLocalization::Format("bugreport.title_line", "Title: %s", d.bugReportTitle.c_str()));
    if (!d.bugReportClosingLine.empty()) {
        ImGui::TextWrapped(
            "%s", SmatchetLocalization::Format("bugreport.closing_line",
                                               "Your text leaves a block open. This line is added to end it: %s",
                                               d.bugReportClosingLine.c_str()));
    }
    SmatchetInput::MultilineOptions opts;
    opts.flags = d.bugReportInFlight ? ImGuiInputTextFlags_ReadOnly : ImGuiInputTextFlags_None;
    for (ReportPart& part : doc.Parts) {
        ImGui::PushID(static_cast<int>(part.Id));
        ImGui::TextUnformatted(smatchet::diagnostics::ReportPartHeading(part.Id));
        if (SmatchetInput::Multiline("##part", part.Text, ImVec2(-1.0f, 130.0f), opts).edited) {
            part.Edited = true;
            RefreshReportFacts(d);
        }
        ImGui::PopID();
    }
#ifndef SMATCHET_EMBEDDED_IN_UNREAL
    const bool screenshot = d.bugReportInclScreenshot;
#else
    const bool screenshot = false; // there is no capture in the plugin
#endif
    if (screenshot || !d.bugReportCrashDumpPath.empty()) {
        ImGui::TextWrapped("%s", SmatchetLocalization::T("bugreport.attachment_note",
                                                         "After sending, only a link to each attachment is added, or "
                                                         "a note that it could not be uploaded."));
    }
}

#if defined(SMATCHET_BUILD_UI_TESTS)
// While a test counts submits, none leaves the dialog: a test must not file a real report.
bool s_countSubmitsOnly = false;
int s_countedSubmits = 0;
#endif

// Apply a Submit action: flip in-flight, then either arm the redacted screenshot capture
// (standalone, when requested) or launch the submit worker directly. Mirrors the original
// inline Submit branch byte-for-byte.
void OnSubmit(IAppThreading& app, IAppMeta& meta, UiDrawSession& d) {
    d.bugReportInFlight = true;
    d.bugReportResult.reset();
#if defined(SMATCHET_BUILD_UI_TESTS)
    if (s_countSubmitsOnly) {
        ++s_countedSubmits;
        return;
    }
#endif
#ifndef SMATCHET_EMBEDDED_IN_UNREAL
    if (d.bugReportInclScreenshot) {
        // ARM the capture — don't request it on this frame (the modal is still drawn
        // this frame, so capturing now would include it). The handshake requests the
        // capture on the second frame from now; the modal is suppressed until then.
        d.bugReportStagedShotPath =
            ConfigManager::GetUserDataDirectory() + "bug_reports/_pending_" + PendingShotStamp() + ".png";
        d.bugReportShotReady = false;
        d.bugReportShotRedacted = false;
        d.bugReportShotPending = true;
        d.bugReportShotFramesLeft = 2;
        // Set on THIS (Submit) frame so main.cpp swaps to the redaction font before
        // NewFrame on the NEXT frame — the whole UI renders as blocks. The handshake renews it.
        d.requestRedactFontThisFrame = true;
        // Generous fallback deadline (the handshake resets it once the capture is requested).
        d.bugReportShotDeadline = ImGui::GetTime() + kShotCaptureTimeoutSec + 2.0;
    } else {
        d.bugReportShotPending = false;
        LaunchSubmit(app, meta, d, std::string());
    }
#else
    d.bugReportShotPending = false;
    LaunchSubmit(app, meta, d, std::string());
#endif
}

// The dialog's keys, read before its fields so none of them sees the key too: ImGui's own Esc in a field puts back the
// text from before the caret entered, which erased the description. Esc with text typed first leaves the field, the
// next one closes and keeps the description; Ctrl+Enter is reported to the caller. Neither acts while a report is being
// sent.
bool ReadDialogKeys(UiDrawSession& d) {
    const bool described = !d.bugReportDoc.OwnText.empty();
    const bool edited = smatchet::diagnostics::HasEditedPart(d.bugReportDoc);
    const smatchet::ui::DialogKeys keys =
        smatchet::ui::DialogReadKeys(s_dialogKeys, !described && !edited, described && !d.bugReportInFlight);
    if (keys.Esc == smatchet::dialogkeys::EscapeAction::Cancel && !d.bugReportInFlight) {
        d.showBugReport = false;
    }
    return keys.Submit;
}

// Error banner + Submit/Cancel buttons. `submitKey`: Ctrl+Enter was pressed in the dialog.
void DrawActions(IAppThreading& app, IAppMeta& meta, UiDrawSession& d, bool submitKey) {
    if (d.bugReportResult && !d.bugReportResult->Ok && !d.bugReportResult->Error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.35f, 0.35f, 1.0f));
        ImGui::TextWrapped("Submit failed: %s", d.bugReportResult->Error.c_str());
        if (d.bugReportResult->MayHaveArrived) {
            ImGui::TextWrapped("%s", MayHaveArrivedText());
        }
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    const smatchet::diagnostics::ResolvedBugTarget target = smatchet::diagnostics::CurrentBugReportTarget(d.cfg);
    // While the parts are made the person cannot know yet what would be sent.
    const bool canSubmit = target.Ok && !d.bugReportDoc.OwnText.empty() && !d.bugReportInFlight &&
                           d.bugReportDoc.PartsState != ReportPartsState::Making && d.bugReportExcessBytes == 0;
    if (d.bugReportExcessBytes > 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().WarningText);
        ImGui::TextWrapped("%s", SmatchetLocalization::Format(
                                     "bugreport.too_long",
                                     "The report is %s bytes too long. Shorten the description or a part in the "
                                     "preview.",
                                     std::to_string(d.bugReportExcessBytes).c_str()));
        ImGui::PopStyleColor();
    }
    if (!canSubmit) {
        ImGui::BeginDisabled();
    }
    // Submit names its key (Ctrl+Enter, read by ReadDialogKeys).
    const bool submitClicked = d.bugReportInFlight
                                   ? ImGui::Button("Submitting…")
                                   : smatchet::ui::KeyHintButton("Submit", smatchet::ui::CtrlEnterKeyName());
    if (!canSubmit) {
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    const bool cancelClicked = ImGui::Button("Cancel");

    if ((submitClicked || (submitKey && canSubmit))) {
        OnSubmit(app, meta, d);
    }
    if (cancelClicked && !d.bugReportInFlight) {
        d.showBugReport = false;
    }
}

} // namespace

#if defined(SMATCHET_BUILD_UI_TESTS)
extern "C" void SmatchetUiTestCountBugReportSubmits(bool on) {
    s_countSubmitsOnly = on;
    s_countedSubmits = 0;
}
extern "C" int SmatchetUiTestBugReportSubmits() { return s_countedSubmits; }
#endif

void SmatchetBugReportUi_Open(UiDrawSession& d, bool includeScreenshot) {
    const bool inProgress = d.showBugReport || d.bugReportInFlight || !d.bugReportDoc.OwnText.empty() ||
                            smatchet::diagnostics::HasEditedPart(d.bugReportDoc);
    if (!d.bugReportInFlight) {
        d.bugReportInclScreenshot = includeScreenshot && (!inProgress || d.bugReportInclScreenshot);
    }
    d.showBugReport = true;
    d.bugReportOpenLatch = true;
}

void SmatchetBugReportUi_Draw(IAppThreading& app, IAppMeta& meta, UiDrawSession& d) {
    AdvanceShotHandshake(app, meta, d);

    if (!d.showBugReport) {
        s_dialogKeys = smatchet::ui::DialogScopeState();
        d.bugReportWasShown = false;
        return;
    }

    // While a screenshot capture is pending, do NOT draw the modal — that keeps it out
    // of the captured frame (the user wants the app as it looks without this dialog).
    if (d.bugReportShotPending) {
        d.bugReportOpenLatch = false;
        return;
    }

    if (!d.bugReportWasShown) {
        OnOpened(d);
        d.bugReportWasShown = true;
    }

    // Not over a modal: focusing a window below one closes the modal, with what was typed in it.
    const bool takeFocus = d.bugReportOpenLatch && !smatchet::ui::AnyModalDialogOpen();
    if (takeFocus) {
        ImGui::SetNextWindowFocus();
    }
    ImGui::SetNextWindowSize(ImVec2(620, 560), ImGuiCond_FirstUseEver);
    SmatchetWindowExpand::BeginWindow(d, "Report a Bug");
    if (!ImGui::Begin("Report a Bug", &d.showBugReport)) {
        s_dialogKeys = smatchet::ui::DialogScopeState();
        d.bugReportOpenLatch = false; // or it would take the focus again on every frame
        ImGui::End();
        return;
    }
    SmatchetWindowExpand::DrawToggle(d);

    const bool submitKey = ReadDialogKeys(d);
    DrawDestination(d);

    ImGui::TextUnformatted("Describe the problem:");
    if (takeFocus) {
        ImGui::SetKeyboardFocusHere();
    }
    SmatchetInput::MultilineOptions descOpts;
    descOpts.flags = d.bugReportInFlight ? ImGuiInputTextFlags_ReadOnly : ImGuiInputTextFlags_None;
    if (SmatchetInput::Multiline("##bugdesc", d.bugReportDoc.OwnText, ImVec2(-1.0f, 160.0f), descOpts).edited) {
        RefreshReportFacts(d);
    }

    const bool attachmentsLocked = d.bugReportInFlight; // they belong to the report that is being sent
    if (attachmentsLocked) {
        ImGui::BeginDisabled();
    }
#ifndef SMATCHET_EMBEDDED_IN_UNREAL
    // Screenshot toggle — standalone only (DX12 has no GL capture path). The shot is
    // always redacted: every glyph renders as a block on the capture frame and images are
    // left out, so layout, colour, and icons stay sharp while the content is unreadable.
    ImGui::Checkbox("Attach screenshot (text redacted)", &d.bugReportInclScreenshot);
    ImGui::SameLine();
    SmatchetHelpMarker::Render("bugreport.screenshot_redaction.help",
                               "The screenshot is captured with all text rendered as blocks (██) — sharp, "
                               "layout-preserving, no readable text. Images and attachment previews are left out. "
                               "The app's own icons, colour and the number of characters stay visible.");
#endif

    DrawCrashDumpConsent(d);
    if (attachmentsLocked) {
        ImGui::EndDisabled();
    }

    DrawEgressPreview(app, meta, d);
    DrawActions(app, meta, d, submitKey);

    d.bugReportOpenLatch = false;
    smatchet::ui::RememberWindowKeys(s_dialogKeys);
    ImGui::End();
}

#undef ImGui
