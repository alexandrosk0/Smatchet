// CrashSink doctest — marker round-trip + consume semantics.
// docs/plans/shipped/log-a-bug-github.md § Phase 2.

#include "CrashSink.h"
#include "Logger.h"
#include "ScopedTempDir.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <fstream>
#include <iterator>
#include <string>

namespace fs = ghc::filesystem;
using namespace smatchet::diagnostics;

TEST_CASE("CrashSink — no marker means nothing pending") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string& dir = tmp.Path();
    CrashSinkInit(dir);
    CHECK_FALSE(CrashSinkHasPending());
    const CrashInfo none = CrashSinkConsume();
    CHECK_FALSE(none.Pending);
}

TEST_CASE("CrashSink — write marker -> pending -> consume -> cleared") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string& dir = tmp.Path();
    CrashSinkInit(dir);
    CrashSinkBreadcrumb("editing grid");

    CrashSinkWriteMarkerAsyncSafe("SIGSEGV (segfault)");
    CHECK(CrashSinkHasPending());

    const CrashInfo info = CrashSinkConsume();
    CHECK(info.Pending);
    CHECK(info.Reason == "SIGSEGV (segfault)");
    CHECK(info.Breadcrumb == "editing grid");

    // Consuming deletes the marker — never loop on the same crash.
    CHECK_FALSE(CrashSinkHasPending());
    CHECK_FALSE(CrashSinkConsume().Pending);
}

TEST_CASE("CrashSink — log-tail: stashes the crashed session's log path across launches") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string& dir = tmp.Path();
    // Write a fake "crashed session" log next to the crash dir.
    const std::string logPath = (fs::path(dir) / "session.log").string();
    {
        std::ofstream f(logPath);
        for (int i = 0; i < 5; ++i) {
            f << "[INFO] line " << i << " token=supersecretvalue123longenoughtotriprule\n";
        }
    }
    // Session A: records its log path, then "crashes" (writes a marker).
    CrashSinkInit(dir, logPath);
    CrashSinkWriteMarkerAsyncSafe("SIGSEGV (segfault)");

    // Session B (next launch): Init stashes the previous log path BEFORE overwriting,
    // because a marker is pending. Consume returns a redacted tail of the crashed log.
    CrashSinkInit(dir, (fs::path(dir) / "session_B.log").string());
    const CrashInfo info = CrashSinkConsume();
    REQUIRE(info.Pending);
    CHECK(info.LogTail.find("line 4") != std::string::npos);              // crashed log content present
    CHECK(info.LogTail.find("supersecretvalue123") == std::string::npos); // redacted
}

TEST_CASE("CrashSink — append-breadcrumb-line keeps the activity breadcrumb and adds the terminate reason") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string& dir = tmp.Path();
    CrashSinkInit(dir);
    CrashSinkBreadcrumb("editing grid");

    // #987: terminate handler appends the active exception's what() — the
    // normal activity breadcrumb must survive above it, newline-separated.
    CrashSinkAppendBreadcrumbLine("terminate: ", "system_error: thread ctor failed");
    CrashSinkWriteMarkerAsyncSafe("std::terminate (unhandled C++ exception)");

    const CrashInfo info = CrashSinkConsume();
    REQUIRE(info.Pending);
    CHECK(info.Breadcrumb == "editing grid\nterminate: system_error: thread ctor failed");
}

TEST_CASE("CrashSink — a caught fatal exception reaches the marker, the breadcrumb and the log file") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string logPath = (fs::path(tmp.Path()) / "session.log").string();
    Logger& log = Logger::Instance();
    log.SetFileSinkPath(logPath);
    CrashSinkInit(tmp.Path(), logPath);
    CrashSinkBreadcrumb("editing grid");

    CrashSinkRecordFatalException("frame loop broke");

    std::ifstream in(logPath);
    const std::string logged((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    log.SetFileSinkPath("");
    CHECK(logged.find("frame loop broke") != std::string::npos);

    const CrashInfo info = CrashSinkConsume();
    CHECK(info.Pending);
    CHECK(info.Breadcrumb == "editing grid\nexception: frame loop broke");
}

TEST_CASE("CrashSink — a secret in an exception text does not reach the report") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    CrashSinkInit(tmp.Path(), std::string());
    CrashSinkRecordFatalException("GET failed: Authorization: Bearer sk-abc123def456ghi789jkl");

    const CrashInfo info = CrashSinkConsume();
    CHECK(info.Breadcrumb.find("GET failed") != std::string::npos);
    CHECK(info.Breadcrumb.find("abc123def456") == std::string::npos);
}

TEST_CASE("CrashSink — append-breadcrumb-line tolerates null prefix/text") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string& dir = tmp.Path();
    CrashSinkInit(dir);
    CrashSinkBreadcrumb("idle");
    CrashSinkAppendBreadcrumbLine(nullptr, "only text");
    CrashSinkAppendBreadcrumbLine("only prefix: ", nullptr);
    CrashSinkWriteMarkerAsyncSafe("std::terminate (unhandled C++ exception)");
    const CrashInfo info = CrashSinkConsume();
    REQUIRE(info.Pending);
    CHECK(info.Breadcrumb == "idle\nonly text\nonly prefix: ");
}

TEST_CASE("CrashSink — marker first-write-wins: a later overwrite cannot clobber the root reason") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string& dir = tmp.Path();
    CrashSinkInit(dir);
    // A single crash that fires two handlers: the frame-loop SEH filter records the root
    // reason, then the std::exit() it triggers used to overwrite the marker with the less-
    // specific terminate reason. First-write-wins must preserve the root.
    CrashSinkWriteMarkerAsyncSafe("SEH exception in frame loop");
    CrashSinkWriteMarkerAsyncSafe("std::terminate (unhandled C++ exception)");
    const CrashInfo info = CrashSinkConsume();
    REQUIRE(info.Pending);
    CHECK(info.Reason == "SEH exception in frame loop");

    // A fresh session (re-Init) clears the per-session latch so the next crash is recorded.
    CrashSinkInit(dir);
    CrashSinkWriteMarkerAsyncSafe("SIGSEGV (segfault)");
    const CrashInfo info2 = CrashSinkConsume();
    REQUIRE(info2.Pending);
    CHECK(info2.Reason == "SIGSEGV (segfault)");
}

TEST_CASE("CrashSink — pending dump path is non-empty after Init") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_crashsink_");
    const std::string& dir = tmp.Path();
    CrashSinkInit(dir);
    const char* p = CrashSinkPendingDumpPath();
    REQUIRE(p != nullptr);
    CHECK(std::string(p).find("pending_crash.dmp") != std::string::npos);
}
