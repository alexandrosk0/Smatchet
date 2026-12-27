#include "SubprocessCapture.h"

#include "ChildProcessSpawn.h"
#include "ExecutableSearchPure.h"
#include "Logger.h"
#include "SubprocessCapturePure.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace SubprocessCapture {

namespace {

constexpr int kKillExitCode = 124;
// CPP_CODE_AUDIT.md #26: safety-net timeout applied only when a caller passed
// a zero timeout budget AND no cancel token — the one combination with no way
// to ever interrupt the pump loop (e.g. a p4/git command stuck against a dead
// server hangs the worker thread forever). Callers that supplied a cancel
// token keep their existing unbounded-until-cancelled behavior unchanged. Ten
// minutes covers the slowest legitimate p4/git operations in this codebase's
// call sites while still bounding a truly stuck child.
constexpr int kFallbackTimeoutMsWhenUnguarded = 10 * 60 * 1000;
#ifndef _WIN32
constexpr int kCancelExitCode = 130; // 128 + SIGINT — conventional cancel exit on POSIX (unused on Windows).
#endif

void AppendCapped(std::string& dst, const char* src, size_t count, size_t cap, bool& capped) {
    if (capped || count == 0) {
        return;
    }
    const size_t remaining = (dst.size() < cap) ? (cap - dst.size()) : 0;
    const size_t toAppend = std::min(remaining, count);
    if (toAppend > 0) {
        dst.append(src, toAppend);
    }
    if (toAppend < count || dst.size() >= cap) {
        capped = true;
        static const char* kSuffix = "\n... [capture capped]";
        dst.append(kSuffix);
    }
}

// CPP_CODE_AUDIT.md #31: hard cap on a single accumulated (newline-free) line.
// `AppendCapped`'s byte cap bounds the aggregate `dst` text but not `pending` —
// a child that never emits '\n' would otherwise grow `pending` without bound
// (host OOM) even while `dst` is already capped. 16 MiB matches the default
// `stdoutByteCap` magnitude; no current caller's line-oriented protocol
// (NDJSON/stream-json) legitimately produces a single line anywhere near it.
constexpr size_t kMaxPendingLineBytes = 16u * 1024u * 1024u;

// Newline-terminated line dispatcher. Accumulates inter-chunk bytes in
// `pending` and fires `cb` once per complete line (trailing '\n' stripped).
// CR before LF is also stripped so Windows children that emit "\r\n" deliver
// the same logical line shape as POSIX children. Final unterminated bytes
// stay in `pending` for the FlushLinesEof tail call after the child exits.
void DispatchLines(const char* src, size_t count, std::string& pending,
                   const std::function<void(const std::string&)>& cb) {
    if (!cb || count == 0) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        const char c = src[i];
        if (c == '\n') {
            if (!pending.empty() && pending.back() == '\r') {
                pending.pop_back();
            }
            cb(pending);
            pending.clear();
        } else if (pending.size() >= kMaxPendingLineBytes) {
            // Overflow: flush what's accumulated (flagged, not silently dropped) and
            // start fresh rather than growing further. The flushed chunk isn't a real
            // line — callers parsing NDJSON will simply fail to parse it, same as any
            // other malformed line.
            pending.append("...[line capped]");
            cb(pending);
            pending.clear();
            pending.push_back(c); // don't drop the byte that triggered the flush
        } else {
            pending.push_back(c);
        }
    }
}

// At end-of-stream emit any trailing unterminated line so callers that hand
// the runner a child that exits without a final newline still receive every
// JSON object (the stream-json spec emits NDJSON but treat-as-best-effort is
// the safer contract).
void FlushLinesEof(std::string& pending, const std::function<void(const std::string&)>& cb) {
    if (!cb || pending.empty()) {
        pending.clear();
        return;
    }
    if (pending.back() == '\r') {
        pending.pop_back();
    }
    if (!pending.empty()) {
        cb(pending);
    }
    pending.clear();
}

#ifdef _WIN32

using SubprocessCapturePure::Utf8ToWide;

std::string WideToUtf8(const std::wstring& w) {
    const int size = static_cast<int>(w.size());
    const int n = w.empty() ? 0 : WideCharToMultiByte(CP_UTF8, 0, w.data(), size, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>((std::max)(n, 0)), '\0');
    if (n > 0) {
        WideCharToMultiByte(CP_UTF8, 0, w.data(), size, &s[0], n, nullptr, nullptr);
    }
    return s;
}

// The value of a Windows call that fills a caller's buffer and returns the length, or the size it needs.
template <typename Fill> std::wstring ReadWindowsString(Fill fill) {
    std::wstring value(MAX_PATH, L'\0');
    for (;;) {
        const DWORD got = fill(&value[0], static_cast<DWORD>(value.size()));
        if (got < value.size()) { // 0 on failure
            value.resize(got);
            return value;
        }
        // GetModuleFileNameW returns the buffer size itself when it cut the path short; the others the size needed.
        value.resize(got > value.size() ? got : value.size() * 2);
    }
}

std::wstring OwnFolder() {
    std::wstring path = ReadWindowsString([](wchar_t* buf, DWORD n) { return GetModuleFileNameW(nullptr, buf, n); });
    const std::size_t slash = path.find_last_of(L"\\/");
    path.resize(slash == std::wstring::npos ? 0 : slash);
    return path;
}

bool IsExistingFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// The lpApplicationName for `argv0`, which does not depend on the current directory: a path as given, a bare name
// through ResolveTrustedExecutable ("" when it is in none of the trusted folders). Never the bare name itself, which
// CreateProcessW would look up in the current directory first.
std::wstring ResolveApplicationName(const std::string& argv0) {
    const std::wstring name = Utf8ToWide(argv0);
    return smatchet::executable_search::IsBareName(name) ? ResolveTrustedExecutable(name, {L".exe"}) : name;
}

std::wstring SystemFolder() {
    return ReadWindowsString([](wchar_t* buf, DWORD n) { return GetSystemDirectoryW(buf, n); });
}

// True when Windows marked the file as coming from the internet.
bool IsFromInternet(const std::wstring& path) {
    const HANDLE stream = CreateFileW((path + L":Zone.Identifier").c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (stream == INVALID_HANDLE_VALUE) {
        return false;
    }
    char text[1024];
    DWORD got = 0;
    const bool read = ReadFile(stream, text, sizeof(text), &got, nullptr) != FALSE;
    CloseHandle(stream);
    return read && smatchet::executable_search::NamesInternetZone(std::string(text, got));
}

// cmd.exe and the parameters with which it runs the batch file at the full path `batch`; `arguments` are quoted as
// SubprocessCapturePure::BuildBatchParametersWindows describes.
PreparedLaunch PrepareBatchLaunch(const std::string& batch, const std::string& arguments) {
    using Status = PreparedLaunch::Status;
    constexpr std::size_t kCmdLineLimit = 8191; // of cmd.exe, in UTF-16 units; the path of cmd.exe itself counts too
    PreparedLaunch out;
    const std::string path = smatchet::executable_search::BatchPathForCmd(batch);
    const std::wstring systemFolder = SystemFolder();
    if (path.empty()) {
        out.status = Status::BatchPath;
    } else if (!IsExistingFile(Utf8ToWide(path))) { // cmd.exe would try other extensions
        out.status = Status::NotFound;
    } else if (systemFolder.empty()) {
        out.status = Status::NoCmd;
    } else {
        out.program = systemFolder + L"\\cmd.exe";
        out.parameters = Utf8ToWide(SubprocessCapturePure::BuildBatchParametersWindows(path, arguments));
        const std::size_t length = out.program.size() + out.parameters.size() + 3; // two quotes and a space
        out.status = length < kCmdLineLimit ? Status::Ok : Status::TooLong;
    }
    if (out.status != Status::Ok) {
        LOG_WARN("SubprocessCapture: batch file not started, reason %d", static_cast<int>(out.status));
    }
    return out;
}

std::string BatchFailureText(PreparedLaunch::Status status, const std::string& batch) {
    using Status = PreparedLaunch::Status;
    if (status == Status::BatchPath) {
        return "\"" + batch +
               "\" is a batch file, and the Windows command prompt cannot take its path. Use the .exe itself, or a "
               "folder without % in its name";
    }
    if (status == Status::TooLong) {
        return "the command line is too long for a batch file";
    }
    return status == Status::NoCmd ? "could not find the Windows system folder" : "could not find \"" + batch + "\"";
}

// What CreateProcessW is given.
struct WindowsLaunch {
    std::wstring appName;
    std::wstring cmdLine;
};

// A program gets its arguments quoted so that they round-trip through CommandLineToArgvW in the child; a batch file
// goes through PrepareBatchLaunch. False, with outError set, when there is nothing to start or cmd.exe would act on a
// character in an argument.
bool PrepareWindowsLaunch(const CaptureOptions& opts, WindowsLaunch& out, std::string& outError) {
    namespace search = smatchet::executable_search;
    out.appName = ResolveApplicationName(opts.argv0);
    if (out.appName.empty()) {
        outError = opts.argv0.empty() ? "empty argv0" : "could not find \"" + opts.argv0 + "\" on PATH";
        return false;
    }
    const std::string app = WideToUtf8(out.appName);
    if (!search::MayRunThroughCmd(app)) {
        out.cmdLine = Utf8ToWide(SubprocessCapturePure::BuildCommandLineWindows(opts.argv0, opts.args));
        return true;
    }
    if (std::any_of(opts.args.begin(), opts.args.end(), search::HasCmdMetaCharacter)) {
        outError = "\"" + opts.argv0 +
                   "\" is a batch file, and an argument has a character in it that the Windows command prompt would "
                   "act on. Use the .exe itself";
        LOG_WARN("SubprocessCapture: refused, a batch file and an argument with a cmd.exe character");
        return false;
    }
    if (!search::IsBatchFile(app)) {
        out.cmdLine = Utf8ToWide(SubprocessCapturePure::BuildCommandLineWindows(app, opts.args, true));
        return true;
    }
    PreparedLaunch batch = PrepareBatchLaunch(app, SubprocessCapturePure::BuildArgumentsWindows(opts.args, true));
    if (batch.status != PreparedLaunch::Status::Ok) {
        outError = BatchFailureText(batch.status, opts.argv0);
        return false;
    }
    out.cmdLine = L"\"" + batch.program + L"\" " + batch.parameters;
    out.appName = std::move(batch.program);
    return true;
}

std::string LowerAscii(std::string s) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] >= 'A' && s[i] <= 'Z') {
            s[i] = static_cast<char>(s[i] + ('a' - 'A'));
        }
    }
    return s;
}

// Pull parent env, drop entries shadowed by opts.env (and, when `scrub` is
// set, any secret-bearing parent var per IsScrubbedEnvName), then append the
// overrides. The Windows env block is case-insensitive at name lookup so dedupe
// on a lowercased key. Returns the merged (parent-minus-shadowed-minus-scrubbed,
// then overrides) entry vector.
std::vector<std::pair<std::string, std::string>>
MergeParentEnvWindows(const std::vector<std::pair<std::string, std::string>>& overrides, bool scrub,
                      const std::vector<std::string>& keepSensitive) {
    std::vector<std::string> overrideKeys;
    overrideKeys.reserve(overrides.size());
    for (size_t i = 0; i < overrides.size(); ++i) {
        overrideKeys.push_back(LowerAscii(overrides[i].first));
    }
    std::vector<std::pair<std::string, std::string>> merged;
    LPWCH parentBlock = GetEnvironmentStringsW();
    if (parentBlock != nullptr) {
        for (LPWCH p = parentBlock; *p != L'\0';) {
            const size_t entryLen = wcslen(p);
            // Convert each NAME=VAL to UTF-8, split on first '='.
            const std::string entry = WideToUtf8(std::wstring(p, entryLen));
            if (!entry.empty()) {
                const size_t eq = entry.find('=');
                if (eq != std::string::npos && eq > 0) {
                    std::string name = entry.substr(0, eq);
                    std::string value = entry.substr(eq + 1);
                    const std::string lname = LowerAscii(name);
                    const bool shadowed = std::any_of(overrideKeys.begin(), overrideKeys.end(),
                                                      [&lname](const std::string& k) { return k == lname; });
                    if (!shadowed && !(scrub && SubprocessCapturePure::IsScrubbedEnvName(name, keepSensitive))) {
                        merged.emplace_back(std::move(name), std::move(value));
                    }
                }
            }
            p += entryLen + 1;
        }
        FreeEnvironmentStringsW(parentBlock);
    }
    for (size_t i = 0; i < overrides.size(); ++i) {
        merged.push_back(overrides[i]);
    }
    return merged;
}

// Build the wide env block for CreateProcessW. With no overrides AND no scrub
// requested, returns an empty string and the caller passes a null
// lpEnvironment, so the child inherits the parent's env. The replaceParentEnv
// flag gives the child ONLY the supplied entries — the allow-list shape.
// Otherwise the supplied entries merge on top of the parent's env, mimicking
// the POSIX additive setenv semantic so P4Annotate-style overrides hold
// cross-platform. When scrubSensitiveEnv is set the parent's secret-bearing
// vars are dropped from that merge per audit #15, and the merge runs even with
// no overrides so the scrubbed block actually replaces the full inheritance.
// UTF-16 env block — CREATE_UNICODE_ENVIRONMENT pairs with this so
// CreateProcessW reads it as wide characters. The pure helper handles
// UTF-8 → UTF-16 conversion so non-ASCII values (Unicode paths,
// locale-translated user dirs) round-trip cleanly. Without UTF-16,
// ANSI interpretation corrupts any byte > 0x7F.
std::wstring BuildWindowsEnvBlock(const CaptureOptions& opts) {
    const bool scrub = opts.scrubSensitiveEnv && !opts.replaceParentEnv;
    if (opts.env.empty() && !scrub) {
        return std::wstring();
    }
    std::vector<std::pair<std::string, std::string>> effectiveEnv =
        opts.replaceParentEnv ? opts.env : MergeParentEnvWindows(opts.env, scrub, opts.keepSensitiveEnv);
    return SubprocessCapturePure::BuildEnvBlockWindows(effectiveEnv);
}

// Owns the four anonymous-pipe handles plus the NUL stdin handle for a
// Windows child. C-ABI handles closed in the destructor; the spawn path
// releases the write ends explicitly via CloseWriteEnds once the child
// inherits them.
struct WindowsPipes {
    HANDLE rdOut = nullptr;               // C-ABI handle
    HANDLE wrOut = nullptr;               // C-ABI handle
    HANDLE rdErr = nullptr;               // C-ABI handle
    HANDLE wrErr = nullptr;               // C-ABI handle
    HANDLE nullIn = INVALID_HANDLE_VALUE; // C-ABI handle

    WindowsPipes() = default;
    WindowsPipes(const WindowsPipes&) = delete;
    WindowsPipes& operator=(const WindowsPipes&) = delete;

    void CloseWriteEnds() {
        if (wrOut) {
            CloseHandle(wrOut);
            wrOut = nullptr;
        }
        if (wrErr) {
            CloseHandle(wrErr);
            wrErr = nullptr;
        }
    }

    ~WindowsPipes() {
        CloseWriteEnds();
        if (rdOut) {
            CloseHandle(rdOut);
        }
        if (rdErr) {
            CloseHandle(rdErr);
        }
        if (nullIn != INVALID_HANDLE_VALUE) {
            CloseHandle(nullIn);
        }
    }
};

// Create the stdout/stderr pipes and the NUL stdin handle. Returns false
// (with outError set) only on CreatePipe failure; a failed NUL open is
// tolerated (the child then gets no stdin handle).
bool SetupWindowsPipes(WindowsPipes& pipes, SECURITY_ATTRIBUTES& sa, std::string& outError) {
    if (!CreatePipe(&pipes.rdOut, &pipes.wrOut, &sa, 0) || !CreatePipe(&pipes.rdErr, &pipes.wrErr, &sa, 0)) {
        outError = "CreatePipe failed";
        LOG_ERROR("SubprocessCapture: CreatePipe failed GetLastError=%lu", static_cast<unsigned long>(GetLastError()));
        return false;
    }
    SetHandleInformation(pipes.rdOut, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(pipes.rdErr, HANDLE_FLAG_INHERIT, 0);
    pipes.nullIn =
        CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    return true;
}

// Non-blocking peek-then-read of a single Windows pipe. ReadFile on a
// synchronous anonymous pipe blocks when the child has produced no
// output; PeekNamedPipe bounds each iteration to whatever bytes are
// already buffered so the timeout / cancel checks run on schedule even
// against a silent child. Returns true if any bytes were read.
bool DrainWindowsPipe(HANDLE h, char* buf, size_t bufSize, std::string& dst, size_t cap, bool& capped,
                      std::string* linePending, const std::function<void(const std::string&)>* lineCb) {
    DWORD avail = 0;
    if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
        return false;
    }
    DWORD n = 0;
    if (ReadFile(h, buf, static_cast<DWORD>(bufSize), &n, nullptr) && n > 0) {
        AppendCapped(dst, buf, static_cast<size_t>(n), cap, capped);
        if (linePending && lineCb && *lineCb) {
            DispatchLines(buf, static_cast<size_t>(n), *linePending, *lineCb);
        }
        return true;
    }
    return false;
}

// Drain a Windows pipe to exhaustion after the child exited or was
// terminated. The write end is closed (by the child's exit or by
// TerminateProcess closing the process and its handles), so each
// ReadFile returns once the pipe is fully drained.
void DrainWindowsPipeToEof(HANDLE h, char* buf, size_t bufSize, std::string& dst, size_t cap, bool& capped,
                           std::string* linePending, const std::function<void(const std::string&)>* lineCb) {
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
            break;
        }
        DWORD n = 0;
        if (!ReadFile(h, buf, static_cast<DWORD>(bufSize), &n, nullptr) || n == 0) {
            break;
        }
        AppendCapped(dst, buf, static_cast<size_t>(n), cap, capped);
        if (linePending && lineCb && *lineCb) {
            DispatchLines(buf, static_cast<size_t>(n), *linePending, *lineCb);
        }
    }
}

// Main IO pump: drain both pipes non-blockingly, then poll process
// exit / cancel-token / timeout each iteration. Sets timedOut /
// cancelled by reference and returns when the child has exited or been
// terminated. `stdoutLinePending` accumulates partial stdout lines for
// the line-dispatcher; stderr stays buffered only.
void PumpWindowsLoop(const CaptureOptions& opts, CaptureResult& out, const WindowsPipes& pipes, HANDLE hProcess,
                     char* buf, size_t bufSize, std::string& stdoutLinePending,
                     std::chrono::steady_clock::time_point startTp, bool& timedOut, bool& cancelled) {
    for (;;) {
        bool sawAnyRead = false;
        sawAnyRead |= DrainWindowsPipe(pipes.rdOut, buf, bufSize, out.stdoutText, opts.stdoutByteCap, out.stdoutCapped,
                                       &stdoutLinePending, &opts.onStdoutLine);
        sawAnyRead |= DrainWindowsPipe(pipes.rdErr, buf, bufSize, out.stderrText, opts.stderrByteCap, out.stderrCapped,
                                       nullptr, nullptr);
        if (WaitForSingleObject(hProcess, 0) == WAIT_OBJECT_0) {
            break;
        }
        if (opts.cancelToken && opts.cancelToken->load()) {
            cancelled = true;
            LOG_WARN("SubprocessCapture: cancel token flipped; terminating child");
            TerminateProcess(hProcess, kKillExitCode);
            WaitForSingleObject(hProcess, 5000);
            break;
        }
        if (opts.timeoutMs > 0 &&
            SubprocessCapturePure::RemainingTimeoutMs(startTp, static_cast<int64_t>(opts.timeoutMs)) <= 0) {
            timedOut = true;
            LOG_WARN("SubprocessCapture: timeout after %d ms; terminating child", opts.timeoutMs);
            TerminateProcess(hProcess, kKillExitCode);
            WaitForSingleObject(hProcess, 5000);
            break;
        }
        if (!sawAnyRead) {
            Sleep(1);
        }
    }
}

// Launch the child with its stdio on `pipes`. The child inherits ONLY those
// three handles: bInheritHandles = TRUE without a handle list would hand it
// every inheritable handle the parent holds, including the write ends of a
// concurrent Run's pipes on another thread (holding that capture open) and the
// parent's own stdout pipe. Returns the CreateProcessW result; outError is set
// only when the handle list could not be built.
BOOL StartWindowsChild(const CaptureOptions& opts, const WindowsLaunch& launch, const WindowsPipes& pipes,
                       PROCESS_INFORMATION& pi, std::string& outError) {
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdOutput = pipes.wrOut;
    si.StartupInfo.hStdError = pipes.wrErr;
    // No GetStdHandle fallback: the parent's stdin may be non-inheritable (a
    // handle list rejects it) and the child has no business reading it anyway.
    si.StartupInfo.hStdInput = (pipes.nullIn != INVALID_HANDLE_VALUE) ? pipes.nullIn : nullptr;

    ChildProcessSpawn::InheritOnlyHandleList inherit;
    if (!inherit.Init({pipes.wrOut, pipes.wrErr, si.StartupInfo.hStdInput})) {
        const unsigned long err = static_cast<unsigned long>(GetLastError()); // before outError allocates
        outError = "InitializeProcThreadAttributeList failed";
        LOG_ERROR("SubprocessCapture: building the inherit-only handle list failed GetLastError=%lu", err);
        return FALSE;
    }
    si.lpAttributeList = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(inherit.AttributeList());

    std::wstring envBlock = BuildWindowsEnvBlock(opts);
    LPVOID envPtr = envBlock.empty() ? nullptr : static_cast<LPVOID>(&envBlock[0]);

    // Working directory. Empty = inherit.
    std::wstring cwdW = Utf8ToWide(opts.cwd);
    LPCWSTR cwdPtr = opts.cwd.empty() ? nullptr : cwdW.c_str();

    std::vector<wchar_t> mutableCmd(launch.cmdLine.begin(), launch.cmdLine.end());
    mutableCmd.push_back(L'\0');
    // CREATE_UNICODE_ENVIRONMENT — pairs with the UTF-16 env block built
    // above (envPtr points at a wchar_t buffer). Without this flag,
    // CreateProcessW interprets the buffer as ANSI and corrupts every
    // non-ASCII byte in keys or values (Unicode paths, locale-translated
    // user-dirs, GH_TOKEN containing high-bit bytes, etc).
    // EXTENDED_STARTUPINFO_PRESENT — pairs with si.lpAttributeList (the handle list).
    return CreateProcessW(launch.appName.c_str(), mutableCmd.data(), nullptr, nullptr, TRUE,
                          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, envPtr, cwdPtr,
                          &si.StartupInfo, &pi);
}

bool RunWindows(const CaptureOptions& opts, CaptureResult& out, std::string& outError) {
    KeepCmdOutOfCurrentDirectory();
    if (smatchet::executable_search::DependsOnCurrentDirectory(Utf8ToWide(opts.argv0))) {
        outError = "\"" + opts.argv0 + "\" is not a full path; write the whole path or only the program name";
        return false;
    }
    WindowsLaunch launch;
    if (!PrepareWindowsLaunch(opts, launch, outError)) {
        return false;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    WindowsPipes pipes;
    if (!SetupWindowsPipes(pipes, sa, outError)) {
        return false;
    }

    PROCESS_INFORMATION pi{};
    const BOOL ok = StartWindowsChild(opts, launch, pipes, pi, outError);
    pipes.CloseWriteEnds();
    if (!ok) {
        if (outError.empty()) { // a handle-list failure already set + logged its own error
            const unsigned long err = static_cast<unsigned long>(GetLastError());
            outError = "CreateProcessW failed";
            LOG_ERROR("SubprocessCapture: CreateProcessW failed GetLastError=%lu", err);
        }
        return false;
    }

    char buf[4096];
    bool timedOut = false;
    bool cancelled = false;
    // Per-stream line accumulator — only stdout dispatches lines. stderr stays
    // in the buffered capture for the caller to inspect on completion.
    std::string stdoutLinePending;
    const auto startTp = std::chrono::steady_clock::now();
    PumpWindowsLoop(opts, out, pipes, pi.hProcess, buf, sizeof(buf), stdoutLinePending, startTp, timedOut, cancelled);

    DrainWindowsPipeToEof(pipes.rdOut, buf, sizeof(buf), out.stdoutText, opts.stdoutByteCap, out.stdoutCapped,
                          &stdoutLinePending, &opts.onStdoutLine);
    DrainWindowsPipeToEof(pipes.rdErr, buf, sizeof(buf), out.stderrText, opts.stderrByteCap, out.stderrCapped, nullptr,
                          nullptr);
    FlushLinesEof(stdoutLinePending, opts.onStdoutLine);

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    out.exitCode = static_cast<int>(code);
    if (timedOut && out.exitCode == static_cast<int>(STILL_ACTIVE)) {
        out.exitCode = kKillExitCode;
    }
    if (timedOut && out.stderrText.empty()) {
        out.stderrText = "process timed out";
    }
    out.timedOut = timedOut;
    out.cancelled = cancelled;
    const auto endTp = std::chrono::steady_clock::now();
    out.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTp - startTp).count();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

#else // !_WIN32

// Child-side of the POSIX fork. Redirects stdout and stderr onto the pipe
// write ends, closes inherited descriptors, optionally changes directory,
// applies the env policy, then execs. Never returns on success — it either
// execs or exits. Runs in the forked child only.
//
// CPP_CODE_AUDIT.md #26: this function does non-async-signal-safe work between
// fork() and exec() — the argv std::vector build, string parsing for the env
// scrub allow-list, and setenv/unsetenv/clearenv all potentially call malloc.
// In this multithreaded process, if another thread held the allocator's arena
// lock at the instant of fork(), the child's single surviving thread inherits
// that lock already held (and un-unlockable) — the next allocation here can
// deadlock. A fully correct fix prebuilds argv/envp in the parent (before
// fork()) so the child does only async-signal-safe calls (dup2/close/chdir/
// execve). Accepted as latent risk rather than rewritten here: the deadlock
// window is a narrow race that has not manifested in practice, and rewriting
// this file's env-scrub allow-list / PATH-search semantics carries real
// regression risk for every P4 and Git subprocess call site for a Low-severity
// finding. See docs/plans/shipped/cpp-code-audit-remediation.md § Deviations.
// The safety-net timeout in Run() (CPP_CODE_AUDIT.md #26's other half — a
// zero-timeout caller with no cancel token could hang forever) IS fixed.
//
// Env overrides apply additively in the child via setenv rather than
// rebuilding envp, because execvpe is glibc-only while setenv plus execvp
// works on every POSIX. An empty opts.env inherits the parent's environment
// unchanged, the P4Annotate contract. When replaceParentEnv is set AND env is
// non-empty, the child sees ONLY the supplied entries, the env allow-list
// path. clearenv is POSIX.1-2024 and glibc; on systems without it the additive
// path remains the documented fallback.
void PosixChildExec(const CaptureOptions& opts, int* pipeOutFds, int* pipeErrFds, int fdSweepLimit) {
    // A failed redirect exits rather than run with the parent's stdout/stderr attached.
    if (dup2(pipeOutFds[1], STDOUT_FILENO) < 0 || dup2(pipeErrFds[1], STDERR_FILENO) < 0) {
        _exit(126);
    }
    // Everything above stderr goes, the four pipe ends included: a sibling
    // capture's pipe (another thread's Run) or any other descriptor the parent
    // holds without close-on-exec must not stay open for this child's lifetime.
    ChildProcessSpawn::CloseDescriptorsFromInChild(STDERR_FILENO + 1, fdSweepLimit);
    if (!opts.cwd.empty()) {
        if (chdir(opts.cwd.c_str()) != 0) {
            _exit(126);
        }
    }
    std::vector<char*> argv;
    argv.reserve(opts.args.size() + 2);
    argv.push_back(const_cast<char*>(opts.argv0.c_str()));
    for (size_t i = 0; i < opts.args.size(); ++i) {
        argv.push_back(const_cast<char*>(opts.args[i].c_str()));
    }
    argv.push_back(nullptr);
    if (opts.replaceParentEnv && !opts.env.empty()) {
#if defined(__GLIBC__) || (defined(_POSIX_VERSION) && _POSIX_VERSION >= 202405L)
        clearenv();
#else
        // Best-effort manual purge: walk environ and unset every name we
        // can read. Less robust than clearenv() but the runner runs
        // Windows-first today; this path is only exercised under tests.
        // Use ::environ from <unistd.h> rather than a block-scope `extern
        // char** environ;`: under C++14 [basic.link]/6 a block-scope extern
        // inside this anonymous namespace ignores the global declaration and
        // mints a new internal-linkage entity, which then links-fails on
        // Bionic (host glibc takes the clearenv() #if side, hiding it).
        while (::environ && ::environ[0]) {
            const char* eq = std::strchr(::environ[0], '=');
            if (!eq) {
                break;
            }
            // ::environ[0] is char*, eq is const char* — the two-iterator
            // std::string(first, last) ctor needs matching pointer types, which
            // Bionic's libc++ rejects (host glibc takes the clearenv() #if side and
            // never compiles this #else, so the mismatch only surfaces on Android).
            // The (ptr, length) ctor is unambiguous on every stdlib.
            std::string name(::environ[0], static_cast<size_t>(eq - ::environ[0]));
            unsetenv(name.c_str());
        }
#endif
    } else if (opts.scrubSensitiveEnv) {
        // Drop secret-bearing parent vars before the child execs (audit #15).
        // Collect first, then unset: unsetenv() mutates ::environ in place, so
        // unsetting mid-walk would skip neighbours. PATH / HOME / locale / P4PORT /
        // P4CLIENT / GIT_DIR and the like do not match, and opts.keepSensitiveEnv
        // names what this child needs although it does.
        std::vector<std::string> toDrop;
        for (char** e = ::environ; e && *e; ++e) {
            const char* eq = std::strchr(*e, '=');
            if (!eq) {
                continue;
            }
            std::string name(*e, static_cast<size_t>(eq - *e));
            if (SubprocessCapturePure::IsScrubbedEnvName(name, opts.keepSensitiveEnv)) {
                toDrop.push_back(std::move(name));
            }
        }
        for (size_t i = 0; i < toDrop.size(); ++i) {
            unsetenv(toDrop[i].c_str());
        }
    }
    for (size_t i = 0; i < opts.env.size(); ++i) {
        setenv(opts.env[i].first.c_str(), opts.env[i].second.c_str(), 1);
    }
    execvp(opts.argv0.c_str(), argv.data());
    _exit(127);
}

void SetFdNonBlocking(int fd) {
    const int old = fcntl(fd, F_GETFL, 0);
    if (old >= 0) {
        fcntl(fd, F_SETFL, old | O_NONBLOCK);
    }
}

// Drain one non-blocking POSIX fd until read() reports EAGAIN /
// EWOULDBLOCK / EOF. stdout dispatches lines; stderr stays buffered.
void DrainPosixFd(int fd, const CaptureOptions& opts, char* buf, size_t bufSize, std::string& dst, size_t cap,
                  bool& capped, std::string& stdoutLinePending, bool isStdout) {
    for (;;) {
        const ssize_t n = read(fd, buf, bufSize);
        if (n <= 0) {
            // EAGAIN / EWOULDBLOCK / EOF — caller decides loop continuation.
            return;
        }
        AppendCapped(dst, buf, static_cast<size_t>(n), cap, capped);
        if (isStdout) {
            DispatchLines(buf, static_cast<size_t>(n), stdoutLinePending, opts.onStdoutLine);
        }
    }
}

// Map a waitpid()-collected status into the exit-code convention:
// normal exit → raw status, signalled → 128 + signum, else -1.
int PosixExitCodeFromStatus(int childStatus) {
    if (WIFEXITED(childStatus)) {
        return WEXITSTATUS(childStatus);
    }
    if (WIFSIGNALED(childStatus)) {
        return 128 + WTERMSIG(childStatus);
    }
    return -1;
}

// Main POSIX IO pump. Polls child exit with WNOHANG, selects both pipe read
// ends with a 200 ms slice, drains readable fds, then checks the cancel token
// and timeout. Sets timedOut, cancelled, and out.exitCode by reference, and
// returns when the child has been reaped or killed.
void PumpPosixLoop(const CaptureOptions& opts, CaptureResult& out, pid_t child, int pipeOutFd, int pipeErrFd, char* buf,
                   size_t bufSize, std::string& stdoutLinePending, std::chrono::steady_clock::time_point startTp,
                   bool& timedOut, bool& cancelled) {
    for (;;) {
        int childStatus = 0;
        const pid_t waitRes = waitpid(child, &childStatus, WNOHANG);
        if (waitRes == child) {
            out.exitCode = PosixExitCodeFromStatus(childStatus);
            break;
        }

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(pipeOutFd, &readSet);
        FD_SET(pipeErrFd, &readSet);
        const int nfds = (pipeOutFd > pipeErrFd ? pipeOutFd : pipeErrFd) + 1;
        timeval timeout{};
        timeout.tv_sec = 0;
        timeout.tv_usec = 200000;
        const int sel = select(nfds, &readSet, nullptr, nullptr, &timeout);
        if (sel > 0) {
            if (FD_ISSET(pipeOutFd, &readSet)) {
                DrainPosixFd(pipeOutFd, opts, buf, bufSize, out.stdoutText, opts.stdoutByteCap, out.stdoutCapped,
                             stdoutLinePending, true);
            }
            if (FD_ISSET(pipeErrFd, &readSet)) {
                DrainPosixFd(pipeErrFd, opts, buf, bufSize, out.stderrText, opts.stderrByteCap, out.stderrCapped,
                             stdoutLinePending, false);
            }
        }

        if (opts.cancelToken && opts.cancelToken->load()) {
            cancelled = true;
            kill(child, SIGKILL);
            int statusAfterKill = 0;
            waitpid(child, &statusAfterKill, 0);
            out.exitCode = kCancelExitCode;
            if (out.stderrText.empty()) {
                out.stderrText = "process cancelled";
            }
            break;
        }

        if (opts.timeoutMs > 0 &&
            SubprocessCapturePure::RemainingTimeoutMs(startTp, static_cast<int64_t>(opts.timeoutMs)) <= 0) {
            timedOut = true;
            kill(child, SIGKILL);
            int statusAfterKill = 0;
            waitpid(child, &statusAfterKill, 0);
            out.exitCode = kKillExitCode;
            if (out.stderrText.empty()) {
                out.stderrText = "process timed out";
            }
            break;
        }
    }
}

bool RunPosix(const CaptureOptions& opts, CaptureResult& out, std::string& outError) {
    // Two separate pipes so stdout and stderr stay distinct on POSIX,
    // mirroring the Windows path. Collapsing both onto one pipe — the prior
    // shape — left out.stderrText permanently empty and made it impossible to
    // distinguish error output from data output, which matters to the
    // gh-pr-create style stderr-on-failure flows.
    int pipeOutFds[2] = {-1, -1};
    int pipeErrFds[2] = {-1, -1};
    if (pipe(pipeOutFds) != 0) {
        outError = std::string("pipe(stdout) failed: ") + std::strerror(errno);
        LOG_ERROR("SubprocessCapture: pipe(stdout) failed errno=%d %s", errno, std::strerror(errno));
        return false;
    }
    if (pipe(pipeErrFds) != 0) {
        outError = std::string("pipe(stderr) failed: ") + std::strerror(errno);
        LOG_ERROR("SubprocessCapture: pipe(stderr) failed errno=%d %s", errno, std::strerror(errno));
        close(pipeOutFds[0]);
        close(pipeOutFds[1]);
        return false;
    }
    // Close-on-exec on all four ends, so a child some OTHER spawner in this process
    // starts (posix_spawnp, fork+exec) never inherits this capture's pipes; the
    // child's dup2 copies onto 1/2 below do not carry the flag.
    const int captureFds[4] = {pipeOutFds[0], pipeOutFds[1], pipeErrFds[0], pipeErrFds[1]};
    for (int i = 0; i < 4; ++i) {
        fcntl(captureFds[i], F_SETFD, FD_CLOEXEC);
    }
    const int fdSweepLimit = ChildProcessSpawn::DescriptorSweepLimit(); // sysconf: parent side only
    const pid_t child = fork();
    if (child < 0) {
        outError = std::string("fork() failed: ") + std::strerror(errno);
        LOG_ERROR("SubprocessCapture: fork() failed errno=%d %s", errno, std::strerror(errno));
        close(pipeOutFds[0]);
        close(pipeOutFds[1]);
        close(pipeErrFds[0]);
        close(pipeErrFds[1]);
        return false;
    }
    if (child == 0) {
        PosixChildExec(opts, pipeOutFds, pipeErrFds, fdSweepLimit);
    }

    close(pipeOutFds[1]);
    close(pipeErrFds[1]);
    SetFdNonBlocking(pipeOutFds[0]);
    SetFdNonBlocking(pipeErrFds[0]);

    const auto startTp = std::chrono::steady_clock::now();
    bool timedOut = false;
    bool cancelled = false;
    char buf[4096];
    // Line-dispatcher accumulator for opts.onStdoutLine — only stdout
    // dispatches lines; stderr stays buffered. Mirrors the Windows path
    // contract: cross-platform consumers see one shape.
    std::string stdoutLinePending;
    PumpPosixLoop(opts, out, child, pipeOutFds[0], pipeErrFds[0], buf, sizeof(buf), stdoutLinePending, startTp,
                  timedOut, cancelled);

    // Post-exit drain — read any bytes the child wrote between the last
    // select wake and termination. Both pipes are non-blocking so each
    // call returns once drained.
    DrainPosixFd(pipeOutFds[0], opts, buf, sizeof(buf), out.stdoutText, opts.stdoutByteCap, out.stdoutCapped,
                 stdoutLinePending, true);
    DrainPosixFd(pipeErrFds[0], opts, buf, sizeof(buf), out.stderrText, opts.stderrByteCap, out.stderrCapped,
                 stdoutLinePending, false);
    FlushLinesEof(stdoutLinePending, opts.onStdoutLine);

    close(pipeOutFds[0]);
    close(pipeErrFds[0]);
    out.timedOut = timedOut;
    out.cancelled = cancelled;
    const auto endTp = std::chrono::steady_clock::now();
    out.durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTp - startTp).count();
    return true;
}

#endif

} // namespace

#ifdef _WIN32
void KeepCmdOutOfCurrentDirectory() {
    SetEnvironmentVariableW(L"NoDefaultCurrentDirectoryInExePath", L"1"); // read by cmd.exe itself
}

std::wstring BuildInheritedEnvBlock(const std::vector<std::pair<std::string, std::string>>& overrides) {
    return SubprocessCapturePure::BuildEnvBlockWindows(MergeParentEnvWindows(overrides, /*scrub=*/false, {}));
}

PreparedLaunch PrepareShellLaunch(const std::wstring& program, const std::wstring& parameters) {
    namespace search = smatchet::executable_search;
    PreparedLaunch out;
    out.program = program;
    const std::size_t file = program.find_last_of(L"\\/") + 1; // npos + 1 is 0
    if (program.find(L'.', file) == std::wstring::npos) {
        out.program = search::FindInFolders(program.substr(file), {program.substr(0, file)},
                                            {L".exe", L".com", L".bat", L".cmd"}, IsExistingFile);
        if (out.program.empty()) {
            return out;
        }
    }
    const std::string path = WideToUtf8(out.program);
    if (!search::IsBatchFile(path)) {
        // Windows would try extensions on a name that is no file.
        out.status = IsExistingFile(out.program) ? PreparedLaunch::Status::Ok : PreparedLaunch::Status::NotFound;
        out.parameters = parameters;
        return out;
    }
    out = PrepareBatchLaunch(path, WideToUtf8(parameters));
    if (out.status == PreparedLaunch::Status::Ok && IsFromInternet(Utf8ToWide(search::BatchPathForCmd(path)))) {
        LOG_WARN("SubprocessCapture: batch file not started: it was downloaded from the internet");
        out.status = PreparedLaunch::Status::Downloaded;
    }
    return out;
}

std::wstring ResolveTrustedExecutable(const std::wstring& name, std::initializer_list<const wchar_t*> extensions) {
    const std::vector<std::wstring> folders = smatchet::executable_search::TrustedFolders(
        OwnFolder(), SystemFolder(),
        ReadWindowsString([](wchar_t* buf, DWORD n) { return GetWindowsDirectoryW(buf, n); }),
        ReadWindowsString([](wchar_t* buf, DWORD n) { return GetEnvironmentVariableW(L"PATH", buf, n); }));
    return smatchet::executable_search::FindInFolders(name, folders, extensions, IsExistingFile);
}
#endif

Result<CaptureResult> Run(const CaptureOptions& opts) {
    if (opts.argv0.empty()) {
        return Result<CaptureResult>::Err("empty argv0");
    }
    CaptureResult out;
    std::string outError;
    bool ran = false;
    // CPP_CODE_AUDIT.md #26: a zero timeout budget with no cancel token can never
    // be interrupted; apply the safety-net fallback for that one combination only
    // (see the constant's doc comment).
    if (opts.timeoutMs == 0 && !opts.cancelToken) {
        CaptureOptions guarded = opts;
        guarded.timeoutMs = kFallbackTimeoutMsWhenUnguarded;
#ifdef _WIN32
        ran = RunWindows(guarded, out, outError);
#else
        ran = RunPosix(guarded, out, outError);
#endif
    } else {
#ifdef _WIN32
        ran = RunWindows(opts, out, outError);
#else
        ran = RunPosix(opts, out, outError);
#endif
    }
    if (!ran) {
        return Result<CaptureResult>::Err(std::move(outError));
    }
    return Result<CaptureResult>::Ok(std::move(out));
}

} // namespace SubprocessCapture
