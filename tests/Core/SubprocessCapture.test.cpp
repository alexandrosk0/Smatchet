#include "SubprocessCapture.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef SMATCHET_TEST_HELPER_DIR
#error "SMATCHET_TEST_HELPER_DIR must be defined via target_compile_definitions"
#endif

namespace {

#ifdef _WIN32
const char* kExeSuffix = ".exe";
#else
const char* kExeSuffix = "";
#endif

std::string HelperPath(const char* basename) {
    std::string p = SMATCHET_TEST_HELPER_DIR;
    p.push_back('/');
    p.append(basename);
    p.append(kExeSuffix);
    return p;
}

#ifdef _WIN32
/// A new folder with smatchet_tool.bat in it, under one of this process in the temporary folder.
struct BatchFolder {
    BatchFolder(const wchar_t* name, const std::string& text) {
        wchar_t temp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp);
        root = std::wstring(temp) + L"smatchet_batch_" + std::to_wstring(GetCurrentProcessId());
        folder = root + L"\\" + name;
        CreateDirectoryW(root.c_str(), nullptr);
        CreateDirectoryW(folder.c_str(), nullptr);
        ready = Write(L"", text);
    }
    ~BatchFolder() {
        DeleteFileW((Path() + L":Zone.Identifier").c_str());
        DeleteFileW(Path().c_str());
        RemoveDirectoryW(folder.c_str());
        RemoveDirectoryW(root.c_str()); // fails while another BatchFolder is in it
    }
    BatchFolder(const BatchFolder&) = delete;
    BatchFolder& operator=(const BatchFolder&) = delete;

    /// Writes the batch file, or a stream of it.
    bool Write(const std::wstring& stream, const std::string& text) const {
        const HANDLE file =
            CreateFileW((Path() + stream).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return false;
        }
        DWORD written = 0;
        const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != FALSE;
        CloseHandle(file);
        return ok;
    }

    std::wstring Path() const { return folder + L"\\smatchet_tool.bat"; }
    std::string File() const {
        const std::wstring path = Path();
        std::string utf8(path.size() * 3, '\0');
        const int n = WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), &utf8[0],
                                          static_cast<int>(utf8.size()), nullptr, nullptr);
        utf8.resize(static_cast<std::size_t>(n));
        return utf8;
    }

    std::wstring root;
    std::wstring folder;
    bool ready = false;
};

#endif

} // namespace

TEST_SUITE("SubprocessCapture::Run") {

    TEST_CASE("exit code 0 is captured") {
        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = HelperPath("subproc_helper_exit");
        opts.args.push_back("0");
        Result<SubprocessCapture::CaptureResult> r = SubprocessCapture::Run(opts);
        REQUIRE(r.has_value());
        const SubprocessCapture::CaptureResult& out = r.value();
        CHECK(out.exitCode == 0);
        CHECK_FALSE(out.timedOut);
        CHECK_FALSE(out.cancelled);
    }

    TEST_CASE("non-zero exit code is captured") {
        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = HelperPath("subproc_helper_exit");
        opts.args.push_back("7");
        Result<SubprocessCapture::CaptureResult> r = SubprocessCapture::Run(opts);
        REQUIRE(r.has_value());
        const SubprocessCapture::CaptureResult& out = r.value();
        CHECK(out.exitCode == 7);
    }

    TEST_CASE("sleep within timeout succeeds") {
        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = HelperPath("subproc_helper_sleep");
        opts.args.push_back("50");
        opts.timeoutMs = 5000;
        Result<SubprocessCapture::CaptureResult> r = SubprocessCapture::Run(opts);
        REQUIRE(r.has_value());
        const SubprocessCapture::CaptureResult& out = r.value();
        CHECK(out.exitCode == 0);
        CHECK_FALSE(out.timedOut);
        CHECK(out.durationMs >= 40);
    }

    TEST_CASE("sleep beyond timeout flips timedOut and terminates promptly") {
        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = HelperPath("subproc_helper_sleep");
        opts.args.push_back("5000");
        opts.timeoutMs = 200;
        Result<SubprocessCapture::CaptureResult> r = SubprocessCapture::Run(opts);
        REQUIRE(r.has_value());
        const SubprocessCapture::CaptureResult& out = r.value();
        CHECK(out.timedOut);
        // Allow generous slack on overburdened CI runners; the killed
        // child should still be reaped well under the original 5 s
        // sleep budget.
#if defined(__SANITIZE_ADDRESS__) || defined(SMATCHET_ASAN)
        CHECK(out.durationMs < 20000); // ASAN ~3-10x wall-clock overhead; budget loosened (#1215 pattern)
#else
        CHECK(out.durationMs < 2000);
#endif
        CHECK_FALSE(out.stderrText.empty());
    }

    TEST_CASE("stdout byte cap truncates oversize output") {
        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = HelperPath("subproc_helper_flood");
        opts.args.push_back("100000");
        opts.stdoutByteCap = 1024;
        opts.timeoutMs = 10000;
        Result<SubprocessCapture::CaptureResult> r = SubprocessCapture::Run(opts);
        REQUIRE(r.has_value());
        const SubprocessCapture::CaptureResult& out = r.value();
        CHECK(out.exitCode == 0);
        CHECK(out.stdoutCapped);
        // Cap byte budget (1024) was applied; the truncation suffix
        // is appended after the cap, so the final size is >= 1024
        // and bounded by 1024 + suffix length.
        CHECK(out.stdoutText.size() >= 1024);
        CHECK(out.stdoutText.size() < 1024 + 64);
    }

    TEST_CASE("cancel token interrupts sleeping child") {
        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = HelperPath("subproc_helper_sleep");
        opts.args.push_back("5000");
        opts.timeoutMs = 10000;
        opts.cancelToken = std::make_shared<std::atomic<bool>>(false);
        auto token = opts.cancelToken;
        std::thread flipper([token]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            token->store(true);
        });
        Result<SubprocessCapture::CaptureResult> r = SubprocessCapture::Run(opts);
        flipper.join();
        REQUIRE(r.has_value());
        const SubprocessCapture::CaptureResult& out = r.value();
        CHECK(out.cancelled);
#if defined(__SANITIZE_ADDRESS__) || defined(SMATCHET_ASAN)
        CHECK(out.durationMs < 20000); // ASAN ~3-10x wall-clock overhead; budget loosened (#1215 pattern)
#else
        CHECK(out.durationMs < 2000);
#endif
    }

    TEST_CASE("spawn failure surfaces as Err") {
        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = "smatchet_definitely_nonexistent_binary_xyz_h1";
        Result<SubprocessCapture::CaptureResult> r = SubprocessCapture::Run(opts);
        // On Windows, CreateProcessW fails up-front for a missing exe;
        // on POSIX, the parent's `Run()` succeeds at fork() and the
        // child's execvp() fails → exit 127. Either contract is
        // acceptable so long as the failure is observable (non-zero
        // exit on POSIX Ok, or an Err on Win32).
        if (r.has_value()) {
            CHECK(r.value().exitCode == 127);
        } else {
            CHECK_FALSE(r.error().empty());
        }
    }

#ifdef _WIN32
    // A program lying in the folder the app was started from must not run in place of the installed one (#3157).
    TEST_CASE("a bare name is never started from the current directory") {
        // A copy of the exit helper in a folder of its own, which is then the current directory or on PATH.
        struct PlantedProgram {
            PlantedProgram() {
                wchar_t temp[MAX_PATH] = {};
                wchar_t cwd[MAX_PATH] = {};
                GetTempPathW(MAX_PATH, temp);
                GetCurrentDirectoryW(MAX_PATH, cwd);
                oldCwd = cwd;
                folder = std::wstring(temp) + L"smatchet_planted_" + std::to_wstring(GetCurrentProcessId());
                CreateDirectoryW(folder.c_str(), nullptr);
                const std::string helper = HelperPath("subproc_helper_exit");
                exe = folder + L"\\smatchet_planted_tool.exe";
                copied = CopyFileW(std::wstring(helper.begin(), helper.end()).c_str(), exe.c_str(), FALSE) != FALSE;
                moved = SetCurrentDirectoryW(folder.c_str()) != FALSE;
                std::vector<wchar_t> path(32767);
                const DWORD n = GetEnvironmentVariableW(L"PATH", path.data(), static_cast<DWORD>(path.size()));
                oldPath.assign(path.data(), n < path.size() ? n : 0);
            }
            ~PlantedProgram() {
                SetEnvironmentVariableW(L"PATH", oldPath.c_str());
                SetCurrentDirectoryW(oldCwd.c_str());
                DeleteFileW(exe.c_str());
                RemoveDirectoryW(folder.c_str());
            }
            std::wstring folder;
            std::wstring exe;
            std::wstring oldCwd;
            std::wstring oldPath;
            bool copied = false;
            bool moved = false;
        } planted;
        REQUIRE(planted.copied);
        REQUIRE(planted.moved);

        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = "smatchet_planted_tool";
        opts.args.push_back("0");
        opts.timeoutMs = 10000;
        SetEnvironmentVariableW(L"PATH", (L".;;" + planted.oldPath).c_str());
        CHECK_FALSE(SubprocessCapture::Run(opts).has_value());
        SubprocessCapture::CaptureOptions relative = opts;
        relative.argv0 = ".\\smatchet_planted_tool.exe";
        const Result<SubprocessCapture::CaptureResult> fromHere = SubprocessCapture::Run(relative);
        REQUIRE_FALSE(fromHere.has_value());
        CHECK(fromHere.error().find("is not a full path") != std::string::npos);

        // Installed, that is on PATH by its full path, it does run.
        SetEnvironmentVariableW(L"PATH", (planted.folder + L";" + planted.oldPath).c_str());
        const Result<SubprocessCapture::CaptureResult> installed = SubprocessCapture::Run(opts);
        REQUIRE(installed.has_value());
        CHECK(installed.value().exitCode == 0);
    }

    TEST_CASE("a batch file runs from its full path, and never with text cmd.exe acts on (#3157)") {
        const BatchFolder installed(L"R&D", "@echo installed [%~1] [%~2]\r\n");
        const BatchFolder planted(L"planted", "@echo planted\r\n");
        REQUIRE(installed.ready);
        REQUIRE(planted.ready);
        wchar_t oldCwd[MAX_PATH] = {};
        GetCurrentDirectoryW(MAX_PATH, oldCwd);
        std::vector<wchar_t> path(32767);
        const DWORD n = GetEnvironmentVariableW(L"PATH", path.data(), static_cast<DWORD>(path.size()));
        const std::wstring oldPath(path.data(), n < path.size() ? n : 0);
        const bool moved = SetCurrentDirectoryW(planted.folder.c_str()) != FALSE;
        SetEnvironmentVariableW(L"PATH", (installed.folder + L";" + oldPath).c_str());

        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = "smatchet_tool.bat";
        opts.args = {"a;b,c=d", "e f"};
        opts.timeoutMs = 10000;
        const Result<SubprocessCapture::CaptureResult> plain = SubprocessCapture::Run(opts);
        opts.args = {"C:\\a&echo.&.cpp"};
        const Result<SubprocessCapture::CaptureResult> meta = SubprocessCapture::Run(opts);

        SetEnvironmentVariableW(L"PATH", oldPath.c_str());
        SetCurrentDirectoryW(oldCwd);
        REQUIRE(moved);
        REQUIRE(plain.has_value());
        CHECK(plain.value().stdoutText.find("installed [a;b,c=d] [e f]") != std::string::npos);
        CHECK_FALSE(meta.has_value());
    }

    TEST_CASE("a batch file runs from a folder with special characters in its name") {
        for (const wchar_t* name : {L"R&D", L"a & echo.b", L"a^b", L"hey! you!", L"!PATH!", L"tools (1)", L"a) b(",
                                    L"a;b,c=d", L"a 'b' `c", L"@a ~b"}) {
            const BatchFolder tool(name, "@echo ran [%~1] [%~2] [%~3]\r\n@exit /b 7\r\n");
            const std::string batch = tool.File();
            CAPTURE(batch);
            REQUIRE(tool.ready);
            SubprocessCapture::CaptureOptions opts;
            opts.timeoutMs = 10000;
            opts.args = {"e f", "", "g"};
            for (const char* ending : {"", " .", "."}) { // Windows drops these
                opts.argv0 = batch + ending;
                const Result<SubprocessCapture::CaptureResult> run = SubprocessCapture::Run(opts);
                REQUIRE(run.has_value());
                CHECK(run.value().stdoutText == "ran [e f] [] [g]\r\n");
                CHECK(run.value().stderrText == "");
                CHECK(run.value().exitCode == 7);
            }
        }
    }

    TEST_CASE("P4V is started as it is, or through cmd.exe when it is a batch file") {
        using Status = SubprocessCapture::PreparedLaunch::Status;
        using SubprocessCapture::PrepareShellLaunch;
        const BatchFolder tool(L"R&D", "@echo ran\r\n");
        const BatchFolder percent(L"100%", "@echo ran\r\n");
        REQUIRE(tool.ready);
        REQUIRE(percent.ready);

        wchar_t own[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, own, MAX_PATH);
        const SubprocessCapture::PreparedLaunch exe = PrepareShellLaunch(own, L"change 12");
        CHECK(exe.status == Status::Ok);
        CHECK((exe.program == own));
        CHECK((exe.parameters == L"change 12"));

        // A path without an extension is completed to the same file.
        const std::wstring bare = tool.Path().substr(0, tool.Path().size() - 4);
        for (const std::wstring& path : {tool.Path(), bare}) {
            const SubprocessCapture::PreparedLaunch batch = PrepareShellLaunch(path, L"change 12");
            CHECK(batch.status == Status::Ok);
            CHECK((batch.program.substr(batch.program.size() - 8) == L"\\cmd.exe"));
            CHECK((batch.parameters == L"/d /s /v:off /c \"\"" + tool.Path() + L"\" change 12\""));
        }
        CHECK(PrepareShellLaunch(percent.Path(), L"").status == Status::BatchPath);
        CHECK(PrepareShellLaunch(tool.folder + L"\\other.bat", L"").status == Status::NotFound);
        CHECK(PrepareShellLaunch(tool.folder + L"\\other", L"").status == Status::NotFound);
        CHECK(PrepareShellLaunch(tool.folder + L"\\other.exe", L"").status == Status::NotFound);
        CHECK(PrepareShellLaunch(tool.folder + L"\\smatchet_tool.1", L"").status == Status::NotFound);
        CHECK(PrepareShellLaunch(tool.folder + L"\\", L"").status == Status::NotFound);
        // Windows stops at the NUL and would run the batch file; the check of the extension would see ".exe".
        CHECK(PrepareShellLaunch(tool.Path() + std::wstring(1, L'\0') + L".exe", L"").status == Status::NotFound);
        CHECK(PrepareShellLaunch(tool.Path(), std::wstring(8200, L'a')).status == Status::TooLong);
    }

    TEST_CASE("a downloaded batch file is not started for P4V") {
        using Status = SubprocessCapture::PreparedLaunch::Status;
        const BatchFolder tool(L"downloaded", "@echo ran\r\n");
        REQUIRE(tool.ready);
        DWORD flags = 0;
        GetVolumeInformationW(tool.folder.substr(0, 3).c_str(), nullptr, 0, nullptr, nullptr, &flags, nullptr, 0);
        const bool marked = tool.Write(L":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
        REQUIRE((marked || (flags & FILE_NAMED_STREAMS) == 0)); // a FAT volume has no such mark
        if (marked) {
            CHECK(SubprocessCapture::PrepareShellLaunch(tool.Path(), L"").status == Status::Downloaded);
            REQUIRE(tool.Write(L":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=0\r\n"));
        }
        CHECK(SubprocessCapture::PrepareShellLaunch(tool.Path(), L"").status == Status::Ok);
    }

    TEST_CASE("an argument cannot end a block of the batch file") {
        const BatchFolder tool(L"block", "@if defined SMATCHET_NOT_SET ( echo one %* )\r\n@echo two [%~1] [%~2]\r\n");
        REQUIRE(tool.ready);
        SubprocessCapture::CaptureOptions opts;
        opts.timeoutMs = 10000;
        opts.argv0 = tool.File();
        for (const char* arg : {"//depot/a)else(echo.three/b.cpp",
                                "//depot/a)\xC2\xA0"
                                "else\xC2\xA0(echo.three/b.cpp",
                                "//depot/a\xC2\xA0-x.cpp"}) {
            CAPTURE(arg);
            opts.args = {arg, "last"};
            const Result<SubprocessCapture::CaptureResult> run = SubprocessCapture::Run(opts);
            REQUIRE(run.has_value());
            CHECK(run.value().stdoutText.compare(0, 5, "two [") == 0);
            CHECK(run.value().stdoutText.find("] [last]") != std::string::npos);
        }
    }

    TEST_CASE("a program or a working folder that is not valid UTF-8 is refused") {
        SubprocessCapture::CaptureOptions opts;
        opts.timeoutMs = 10000;
        opts.argv0 = HelperPath("subproc_helper_exit");
        opts.cwd = "C:\\J\xF6rg"; // o-umlaut in the Windows code page; the child must not start in our own folder
        const Result<SubprocessCapture::CaptureResult> badFolder = SubprocessCapture::Run(opts);
        REQUIRE_FALSE(badFolder.has_value());
        CHECK(badFolder.error().find("not valid UTF-8") != std::string::npos);
        opts.cwd.clear();
        opts.argv0 = "C:\\J\xF6rg\\tool.bat";
        const Result<SubprocessCapture::CaptureResult> badProgram = SubprocessCapture::Run(opts);
        REQUIRE_FALSE(badProgram.has_value());
        CHECK(badProgram.error().find("not valid UTF-8") != std::string::npos);
    }

    TEST_CASE("a batch file is refused when a line for it would be too long") {
        const BatchFolder tool(L"long", "@echo ran\r\n");
        REQUIRE(tool.ready);
        SubprocessCapture::CaptureOptions opts;
        opts.timeoutMs = 10000;
        opts.argv0 = tool.File();
        opts.args = {std::string(8200, 'a')};
        const Result<SubprocessCapture::CaptureResult> run = SubprocessCapture::Run(opts);
        REQUIRE_FALSE(run.has_value());
        CHECK(run.error().find("too long") != std::string::npos);
    }

    TEST_CASE("a batch file is refused when cmd.exe would act on its path, or when it is missing") {
        for (const wchar_t* name : {L"100%", L"%TEMP%"}) {
            const BatchFolder tool(name, "@echo ran\r\n");
            REQUIRE(tool.ready);
            SubprocessCapture::CaptureOptions opts;
            opts.timeoutMs = 10000;
            opts.argv0 = tool.File();
            const Result<SubprocessCapture::CaptureResult> run = SubprocessCapture::Run(opts);
            REQUIRE_FALSE(run.has_value());
            CHECK(run.error().find("cannot take its path") != std::string::npos);
        }
        const BatchFolder tool(L"missing", "@echo ran\r\n");
        SubprocessCapture::CaptureOptions opts;
        opts.timeoutMs = 10000;
        opts.argv0 = tool.File() + ".bat";
        const Result<SubprocessCapture::CaptureResult> run = SubprocessCapture::Run(opts);
        REQUIRE_FALSE(run.has_value());
        CHECK(run.error().find("could not find") != std::string::npos);
    }
#endif
}
