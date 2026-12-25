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
        wchar_t temp[MAX_PATH] = {};
        wchar_t oldCwd[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp);
        GetCurrentDirectoryW(MAX_PATH, oldCwd);
        const std::wstring root = std::wstring(temp) + L"smatchet_batch_" + std::to_wstring(GetCurrentProcessId());
        const std::wstring installed = root + L"\\R&D";
        const std::wstring planted = root + L"\\planted";
        CreateDirectoryW(root.c_str(), nullptr);
        CreateDirectoryW(installed.c_str(), nullptr);
        CreateDirectoryW(planted.c_str(), nullptr);
        const auto writeBatch = [](const std::wstring& folder, const std::string& text) {
            const std::wstring path = folder + L"\\smatchet_tool.bat";
            const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            DWORD written = 0;
            const bool ok = file != INVALID_HANDLE_VALUE &&
                            WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != FALSE;
            if (file != INVALID_HANDLE_VALUE) {
                CloseHandle(file);
            }
            return ok;
        };
        const bool ready = writeBatch(installed, "@echo installed [%~1] [%~2]\r\n") &&
                           writeBatch(planted, "@echo planted\r\n") && SetCurrentDirectoryW(planted.c_str()) != FALSE;
        std::vector<wchar_t> path(32767);
        const DWORD n = GetEnvironmentVariableW(L"PATH", path.data(), static_cast<DWORD>(path.size()));
        const std::wstring oldPath(path.data(), n < path.size() ? n : 0);
        SetEnvironmentVariableW(L"PATH", (installed + L";" + oldPath).c_str());

        SubprocessCapture::CaptureOptions opts;
        opts.argv0 = "smatchet_tool.bat";
        opts.args = {"a;b,c=d", "e f"};
        opts.timeoutMs = 10000;
        const Result<SubprocessCapture::CaptureResult> plain = SubprocessCapture::Run(opts);
        opts.args = {"C:\\a&echo.&.cpp"};
        const Result<SubprocessCapture::CaptureResult> meta = SubprocessCapture::Run(opts);

        SetEnvironmentVariableW(L"PATH", oldPath.c_str());
        SetCurrentDirectoryW(oldCwd);
        DeleteFileW((installed + L"\\smatchet_tool.bat").c_str());
        DeleteFileW((planted + L"\\smatchet_tool.bat").c_str());
        RemoveDirectoryW(installed.c_str());
        RemoveDirectoryW(planted.c_str());
        RemoveDirectoryW(root.c_str());
        REQUIRE(ready);
        REQUIRE(plain.has_value());
        CHECK(plain.value().stdoutText.find("installed [a;b,c=d] [e f]") != std::string::npos);
        CHECK_FALSE(meta.has_value());
    }
#endif
}
