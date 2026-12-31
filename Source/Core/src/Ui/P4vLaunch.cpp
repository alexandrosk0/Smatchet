// The p4v / p4vc launcher (Windows). How a custom command template is filled in is pure: Ui/P4vLaunchArgQuotePure.h.

#include "Ui/P4vLaunch.h"

#include "Commands/IAppThreading.h"
#include "Logger.h"
#include "P4ArgumentPure.h"
#include "SmatchetLocalization.h"
#include "Ui/P4vLaunchArgQuotePure.h"
#include "Ui/SmatchetToast.h"

#ifdef _WIN32
#include "ExecutableSearchPure.h"
#include "Platform/Win32Text.h"
#include "Ui/ExternalUrlOpen.h"
#include "SubprocessCapture.h"
#include "SubprocessCapturePure.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <exception>
#include <functional>
#include <string>

namespace P4vLaunch {

#ifdef _WIN32

namespace {

using smatchet::win32::Utf8ToWide;
using smatchet::win32::WideToUtf8Lossy;

std::wstring QuoteWinArgWide(const std::wstring& arg) {
    // Delegate to the pure, unit-tested helper. The canonical CommandLineToArgvW
    // quoting algorithm (backslash-run doubling before any quote AND before the
    // closing wrap quote) lives in P4vLaunchArgQuotePure.h so the trailing-
    // backslash + embedded-quote corner cases are covered by doctest without a
    // Windows toolchain. The prior in-place version doubled neither, letting a
    // file/changelist field ending in '\' break out of its quoted argument.
    return P4vLaunch::QuoteWinArgWidePure(arg);
}

// The program registered for `name` under "App Paths", where ShellExecuteW looks too (chrome.exe, devenv.exe), when it
// is an existing file given by its full path; "" otherwise.
std::wstring RegisteredProgram(std::wstring name) {
    if (name.find(L'.') == std::wstring::npos) {
        name += L".exe";
    }
    const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + name;
    const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    for (const HKEY root : roots) {
        wchar_t value[1024] = {};
        DWORD bytes = sizeof(value);
        if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS) {
            continue;
        }
        std::wstring path(value);
        path.erase(std::remove(path.begin(), path.end(), L'"'), path.end());
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (smatchet::executable_search::IsFullyQualified(path) && attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return path;
        }
    }
    return std::wstring();
}

// The program to hand to ShellExecuteW: a path as given, a bare name as the full path of the installed program, and
// "" when it is not installed or the path depends on the current directory. ShellExecuteW would look for a bare name in
// the current directory and in the working directory given to it, here the folder of the annotated file (#3157).
std::wstring ResolveProgram(const std::string& exeUtf8, bool& refused) {
    using Kind = smatchet::executable_search::ProgramChoice::Kind;
    refused = false;
    const std::wstring setting = Utf8ToWide(exeUtf8);
    if (setting.empty()) { // also for a NUL: the checks for a batch file would see another name than Windows starts
        LOG_WARN("P4vLaunch: the program is not given, or its name is not valid UTF-8; not started");
        return std::wstring();
    }
    const smatchet::executable_search::ProgramChoice choice = smatchet::executable_search::ChooseProgram(setting);
    const std::wstring& name = choice.name;
    refused = choice.kind == Kind::Refused;
    if (refused) {
        LOG_WARN("P4vLaunch: \"%s\" is not a full path; not started", exeUtf8.c_str());
        return std::wstring();
    }
    if (choice.kind == Kind::FullPath) {
        return name;
    }
    std::wstring found = SubprocessCapture::ResolveTrustedExecutable(name, {L".exe", L".com", L".bat", L".cmd"});
    if (found.empty()) {
        found = RegisteredProgram(name);
    }
    if (found.empty()) {
        LOG_WARN(
            "P4vLaunch: \"%s\" is not installed (searched the app, system, Windows and PATH folders and App Paths)",
            exeUtf8.c_str());
    }
    return found;
}

// COM for this thread: Windows may hand the start of a program or a link to a shell extension.
class ComScope {
  public:
    ComScope() : initialized_(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {}
    ~ComScope() {
        if (initialized_) {
            CoUninitialize();
        }
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

  private:
    const bool initialized_;
};

// ShellExecuteExW for the program at the full path `app`. When it did not start, `reason` is set if there is more to
// say than that.
bool StartProgram(const std::wstring& app, const std::wstring& params, const std::wstring& workDir,
                  std::string& reason) {
    using Status = SubprocessCapture::PreparedLaunch::Status;
    const SubprocessCapture::PreparedLaunch launch = SubprocessCapture::PrepareShellLaunch(app, params);
    if (launch.status == Status::BatchPath) {
        reason = SmatchetLocalization::T("p4v.fail.batch_path",
                                         "The command was not run: Windows cannot start this batch file safely from "
                                         "its folder. Use the .exe, or move the file to a folder without % in its "
                                         "name.");
    } else if (launch.status == Status::Downloaded) {
        reason = SmatchetLocalization::T(
            "p4v.fail.downloaded", "The command was not run: this batch file was downloaded from the internet. If "
                                   "you trust it, open its Properties in Windows, select Unblock and try again.");
    }
    if (launch.status != Status::Ok) {
        return false; // logged there
    }
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI; // this thread may end right after
    info.lpFile = launch.program.c_str();
    info.lpParameters = launch.parameters.empty() ? nullptr : launch.parameters.c_str();
    info.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
    info.nShow = SW_SHOW;
    if (ShellExecuteExW(&info) == FALSE) {
        const unsigned long error = static_cast<unsigned long>(GetLastError());
        LOG_WARN("P4vLaunch: ShellExecuteExW failed, GetLastError=%lu", error);
        return false;
    }
    return true;
}

// False for a file or changelist that P4V would not get as it is.
bool CanBeOpened(const std::string& value) {
    if (smatchet::p4arg::IsSafeP4Argument(value) && (value.empty() || !Utf8ToWide(value).empty())) {
        return true;
    }
    LOG_WARN("LaunchP4VcLike: refused a value that would be read as an option, that holds control characters or that "
             "is not valid UTF-8");
    return false;
}

} // namespace

bool LaunchP4VcLike(const AnnotateAnalysisConfig& cfg, const std::string& timelapseTemplate,
                    const std::string& changeTemplate, bool isTimelapse, const std::string& file, int line,
                    const std::string& cl, std::string* outFailureReason) {
    const auto fail = [outFailureReason](const std::string& reason) {
        if (outFailureReason != nullptr) {
            *outFailureReason = reason;
        }
        return false;
    };
    const ComScope com; // for the program and for a web link
    SubprocessCapture::KeepCmdOutOfCurrentDirectory();
    // "", our own folder, for a file on no drive or, when a changelist is opened, one with a name that is not UTF-8.
    const std::wstring workDir = Utf8ToWide(smatchet::p4arg::LocalDriveFolder(file));
    const std::string& opened = isTimelapse ? file : cl;
    if (!CanBeOpened(opened)) {
        return fail(SmatchetLocalization::T("p4v.fail.not_a_path",
                                            "P4V was not started: this is not a file path or changelist."));
    }

    bool customCmd = (isTimelapse && !timelapseTemplate.empty()) || (!isTimelapse && !changeTemplate.empty());

    // Custom templates invoke arbitrary programs from config-controlled strings.
    // Require explicit opt-in so a stolen/edited config file cannot auto-exec.
    if (customCmd) {
        const TrackerConfig jiraCfg = ConfigManager::Load();
        if (!jiraCfg.AnnotateAllowCustomCommands) {
            LOG_WARN(
                "LaunchP4VcLike: custom command template present but annotate_allow_custom_commands=false; falling "
                "back to p4vc.");
            customCmd = false;
        }
    }

    const std::string unsafeValue = SmatchetLocalization::T(
        "p4v.fail.unsafe_value", "The command was not run: this file or changelist has a character in it that would "
                                 "break the command line. Open the item in P4V yourself.");
    const auto relativePath = [&fail](const std::string& exeUtf8) {
        return fail(SmatchetLocalization::Format(
            "p4v.fail.relative_path",
            "The command was not run: \"%s\" is not a full path. Under Preferences > Connections > Perforce, write "
            "the whole path from the drive on, or only the program name.",
            exeUtf8.c_str()));
    };
    bool refused = false; // the path depends on the current directory
    std::string reason;
    if (!customCmd) {
        const std::string configured = cfg.P4VcExecutable.empty() ? std::string("p4vc") : cfg.P4VcExecutable;
        const std::wstring app = ResolveProgram(configured, refused);
        const auto notStarted = [&fail, &configured]() {
            return fail(SmatchetLocalization::Format(
                "p4v.fail.start_p4vc",
                "Could not start p4vc (%s). Set the p4vc executable under Preferences > Connections > Perforce, or "
                "install P4V.",
                configured.c_str()));
        };
        if (app.empty()) {
            return refused ? relativePath(configured) : notStarted();
        }
        if (P4vLaunch::WouldRunAsCommand(WideToUtf8Lossy(app), opened)) {
            LOG_WARN("LaunchP4VcLike: refused, cmd.exe would read part of the file or changelist as a command");
            return fail(unsafeValue);
        }
        std::wstring params;
        if (isTimelapse) {
            params = L"timelapse -l " + std::to_wstring(line) + L" " + QuoteWinArgWide(Utf8ToWide(file));
        } else {
            // Quote the changelist field too: it is a user/server-supplied value
            // and an embedded space / quote / trailing backslash would otherwise
            // shift the argument boundary on the spawned p4vc command line.
            params = L"change " + QuoteWinArgWide(Utf8ToWide(cl));
        }
        LOG_INFO("LaunchP4VcLike (direct p4vc): %s | CWD=%s",
                 (WideToUtf8Lossy(app) + " " + WideToUtf8Lossy(params)).c_str(),
                 workDir.empty() ? "(inherit)" : WideToUtf8Lossy(workDir).c_str());
        return StartProgram(app, params, workDir, reason) || (reason.empty() ? notStarted() : fail(reason));
    }

    const std::string& commandTemplate = isTimelapse ? timelapseTemplate : changeTemplate;
    const P4vLaunch::CustomCommand command = P4vLaunch::BuildCustomCommand(commandTemplate, file, line, cl);
    using Status = P4vLaunch::CustomCommand::Status;
    if (command.Result == Status::UnsafeValue) {
        LOG_WARN("LaunchP4VcLike: custom command rejected because a {file}/{cl} value would break its command line");
        return fail(unsafeValue);
    }
    if (command.Result == Status::LineBreak) {
        LOG_WARN("LaunchP4VcLike: custom command rejected because it contains newline characters");
        return fail(SmatchetLocalization::T("p4v.fail.line_break",
                                            "The command was not run: it has a line break in it. Fix the command "
                                            "under Preferences > Connections > Perforce so it is on one line."));
    }
    if (command.Result != Status::Ok) {
        LOG_WARN("LaunchP4VcLike: custom command parse failed. Expected: <exe> [args]");
        return fail(SmatchetLocalization::T("p4v.fail.parse",
                                            "The command was not run: it must start with a program, like "
                                            "p4vc.exe timelapse \"{file}\". Fix it under Preferences > Connections > "
                                            "Perforce."));
    }
    if (!command.Url.empty()) {
        return ExternalUrlOpen::Open(command.Url, "LaunchP4VcLike") ||
               fail(SmatchetLocalization::T("p4v.fail.web", "The link in the command could not be opened. Check it "
                                                            "under Preferences > Connections > Perforce."));
    }
    const std::string& exeUtf8 = command.Exe;
    const std::string& argsUtf8 = command.Args;
    LOG_INFO("LaunchP4VcLike (custom direct launch): exe=\"%s\" args=\"%s\"", exeUtf8.c_str(), argsUtf8.c_str());
    const auto notStarted = [&fail, &exeUtf8]() {
        return fail(SmatchetLocalization::Format("p4v.fail.start_custom",
                                                 "Could not start \"%s\". Check the program name in the command "
                                                 "under Preferences > Connections > Perforce.",
                                                 exeUtf8.c_str()));
    };
    const std::wstring wexe = ResolveProgram(exeUtf8, refused);
    if (wexe.empty()) {
        return refused ? relativePath(exeUtf8) : notStarted();
    }
    const std::string program = WideToUtf8Lossy(wexe);
    if (P4vLaunch::TemplateWouldRunValue(program, commandTemplate, file, cl)) {
        LOG_WARN("LaunchP4VcLike: refused, a batch file or shell would read part of a value as a command");
        return fail(unsafeValue);
    }
    return StartProgram(wexe, smatchet::win32::Utf8ToWideLossy(argsUtf8), workDir, reason) ||
           (reason.empty() ? notStarted() : fail(reason));
}

#else

bool LaunchP4VcLike(const AnnotateAnalysisConfig&, const std::string&, const std::string&, bool, const std::string&,
                    int, const std::string&, std::string* outFailureReason) {
    if (outFailureReason != nullptr) {
        *outFailureReason =
            SmatchetLocalization::T("p4v.fail.windows_only", "Opening P4V from here only works on Windows.");
    }
    return false;
}

#endif

namespace {

void ShowFailure(const std::string& cause, const std::function<void(const std::string&)>& onFailure) {
    const std::string reason =
        cause.empty() ? SmatchetLocalization::T("p4v.fail.generic", "P4V did not start. Check the P4V settings under "
                                                                    "Preferences > Connections > Perforce.")
                      : cause;
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("p4v.fail.title", "Could not open Perforce"), reason,
                                          ToastType::Error);
    if (onFailure) {
        onFailure("Error: " + reason);
    }
}

} // namespace

void LaunchP4VcLikeReporting(IAppThreading& app, const AnnotateAnalysisConfig& cfg,
                             const std::string& timelapseTemplate, const std::string& changeTemplate, bool isTimelapse,
                             const std::string& file, int line, const std::string& cl,
                             std::function<void(const std::string&)> onFailure) {
    try {
        app.LaunchBackgroundTask(
            [&app, cfg, timelapseTemplate, changeTemplate, isTimelapse, file, line, cl, onFailure]() {
                std::string reason;
                if (!LaunchP4VcLike(cfg, timelapseTemplate, changeTemplate, isTimelapse, file, line, cl, &reason)) {
                    app.PostToMainThread([reason, onFailure]() { ShowFailure(reason, onFailure); });
                }
            });
    } catch (const std::exception& ex) {
        LOG_WARN("P4vLaunch: could not start a worker: %s", ex.what());
        ShowFailure(std::string(), onFailure);
    }
}

} // namespace P4vLaunch
