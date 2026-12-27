// An exception that ends the frame loop is recorded for the next start before the app shuts down (#3325).

#include "../../Source/Standalone/FrameLoopException.h"

#include "Diagnostics/CrashSink.h"
#include "ScopedTempDir.h"

#include <doctest/doctest.h>

#include <stdexcept>
#include <string>

using namespace smatchet::diagnostics;
using smatchet::standalone::EndAfterFrameLoopException;

TEST_CASE("Frame loop exception · the text is recorded before the shutdown runs") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_frameloop_");
    CrashSinkInit(tmp.Path());
    CrashSinkBreadcrumb("editing grid");
    int shutdowns = 0;
    bool recordedBeforeShutdown = false;
    int exitCode = 0;

    try {
        throw std::runtime_error("frame loop broke");
    } catch (...) { // catch-all-ok: the call under test
        exitCode = EndAfterFrameLoopException([&shutdowns, &recordedBeforeShutdown] {
            ++shutdowns;
            recordedBeforeShutdown = CrashSinkHasPending();
        });
    }

    CHECK(exitCode == 1);
    CHECK(shutdowns == 1);
    CHECK(recordedBeforeShutdown);
    const CrashInfo info = CrashSinkConsume();
    CHECK(info.Pending);
    CHECK(info.Breadcrumb == "editing grid\nexception: frame loop broke");
}

TEST_CASE("Frame loop exception · a type without a text is recorded too") {
    const smatchet_tests::ScopedTempDir tmp("smatchet_frameloop_");
    CrashSinkInit(tmp.Path());
    CrashSinkBreadcrumb("idle");
    int shutdowns = 0;
    bool recordedBeforeShutdown = false;
    int exitCode = 0;

    try {
        throw 42;
    } catch (...) { // catch-all-ok: the call under test
        exitCode = EndAfterFrameLoopException([&shutdowns, &recordedBeforeShutdown] {
            ++shutdowns;
            recordedBeforeShutdown = CrashSinkHasPending();
        });
    }

    CHECK(exitCode == 1);
    CHECK(shutdowns == 1);
    CHECK(recordedBeforeShutdown);
    CHECK(CrashSinkConsume().Breadcrumb == "idle\nexception: unknown exception type");
}
