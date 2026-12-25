// The p4v / p4vc launcher (Windows). How a custom command template is filled in is pure: Ui/P4vLaunchArgQuotePure.h.

#include "Ui/P4vLaunch.h"

#include "Logger.h"
#include "SmatchetLocalization.h"
#include "Ui/P4vLaunchArgQuotePure.h"
#include "Ui/SmatchetToast.h"

#ifdef _WIN32
#include "ExecutableSearchPure.h"
#include "Ui/ExternalUrlOpen.h"
#include "SubprocessCapture.h"
#include "SubprocessCapturePure.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <string>

namespace P4vLaunch {

#ifdef _WIN32

namespace {

using SubprocessCapturePure::Utf8ToWide;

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
    const smatchet::executable_search::ProgramChoice choice =
        smatchet::executable_search::ChooseProgram(Utf8ToWide(exeUtf8));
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

// The folder of a file on a drive, or "" (keep ours). Not for `//server/share/...`: the path may be text from a ticket,
// and starting a program there would contact whatever server it names.
std::wstring WorkingDirWideForFile(const std::string& fileUtf8) {
    if (fileUtf8.size() < 3 || fileUtf8[1] != ':') {
        return std::wstring();
    }
    const size_t slash = fileUtf8.find_last_of("\\/");
    if (slash == std::string::npos || slash == 0) {
        return std::wstring();
    }
    return Utf8ToWide(fileUtf8.substr(0, slash));
}

std::string WideToUtf8ForLog(const std::wstring& w) {
    if (w.empty()) {
        return std::string();
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) {
        return std::string();
    }
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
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
    SubprocessCapture::KeepCmdOutOfCurrentDirectory();
    const std::wstring workDir = WorkingDirWideForFile(file);
    const wchar_t* workDirPtr = workDir.empty() ? nullptr : workDir.c_str();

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
        const std::string& value = isTimelapse ? file : cl;
        if (P4vLaunch::ReadsAsOption(value) || P4vLaunch::WouldRunAsCommand(WideToUtf8ForLog(app), value)) {
            LOG_WARN("LaunchP4VcLike: refused, the file or changelist would be read as an option or by cmd.exe");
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
                 (WideToUtf8ForLog(app) + " " + WideToUtf8ForLog(params)).c_str(),
                 workDirPtr ? WideToUtf8ForLog(workDir).c_str() : "(inherit)");
        SetLastError(0);
        const INT_PTR r = reinterpret_cast<INT_PTR>(
            ShellExecuteW(nullptr, nullptr, app.c_str(), params.c_str(), workDirPtr, SW_SHOW));
        if (r <= 32) {
            LOG_WARN("LaunchP4VcLike: ShellExecuteW failed, result=%lld GetLastError=%lu", static_cast<long long>(r),
                     static_cast<unsigned long>(GetLastError()));
            return notStarted();
        }
        return true;
    }

    const P4vLaunch::CustomCommand command =
        P4vLaunch::BuildCustomCommand(isTimelapse ? timelapseTemplate : changeTemplate, file, line, cl);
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
    const std::string program = WideToUtf8ForLog(wexe);
    if (P4vLaunch::WouldRunAsCommand(program, file) || P4vLaunch::WouldRunAsCommand(program, cl)) {
        LOG_WARN("LaunchP4VcLike: refused, a batch file or shell would read part of a value as a command");
        return fail(unsafeValue);
    }
    const std::wstring wargs = Utf8ToWide(argsUtf8);
    SetLastError(0);
    const INT_PTR r = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, nullptr, wexe.c_str(), wargs.empty() ? nullptr : wargs.c_str(), workDirPtr, SW_SHOW));
    if (r <= 32) {
        LOG_WARN("LaunchP4VcLike: ShellExecuteW(custom) failed, result=%lld GetLastError=%lu",
                 static_cast<long long>(r), static_cast<unsigned long>(GetLastError()));
        return notStarted();
    }
    return true;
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

bool LaunchP4VcLikeReporting(const AnnotateAnalysisConfig& cfg, const std::string& timelapseTemplate,
                             const std::string& changeTemplate, bool isTimelapse, const std::string& file, int line,
                             const std::string& cl, std::string* outStatusLine) {
    std::string reason;
    if (LaunchP4VcLike(cfg, timelapseTemplate, changeTemplate, isTimelapse, file, line, cl, &reason)) {
        return true;
    }
    if (reason.empty()) {
        reason = SmatchetLocalization::T("p4v.fail.generic", "P4V did not start. Check the P4V settings under "
                                                             "Preferences > Connections > Perforce.");
    }
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("p4v.fail.title", "Could not open Perforce"), reason,
                                          ToastType::Error);
    if (outStatusLine != nullptr) {
        *outStatusLine = "Error: " + reason;
    }
    return false;
}

} // namespace P4vLaunch
