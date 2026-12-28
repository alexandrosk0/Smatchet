#ifndef SMATCHET_STANDALONE_FRAME_LOOP_EXCEPTION_H
#define SMATCHET_STANDALONE_FRAME_LOOP_EXCEPTION_H

// What the app does with an exception that ends the frame loop (#3325).

#include "Diagnostics/CrashSink.h"

#include <cstdio>
#include <exception>

namespace smatchet {
namespace standalone {

/// Call only from a `catch (...)` block. Records the current exception for the crash report of the next start,
/// then runs `shutdown`, and returns the exit code of the process. Recorded first, because the shutdown stops
/// the log file and can fail itself.
template <typename Shutdown> int EndAfterFrameLoopException(const Shutdown& shutdown) {
    try {
        throw;
    } catch (const std::exception& ex) {
        diagnostics::CrashSinkRecordFatalException(ex.what());
        ::fprintf(stderr, "Exception caught in entry point: %s\n", ex.what()); // CLI stdout — for a terminal start
    } catch (...) { // catch-all-ok: top-level entry-point reporter — recorded below
        diagnostics::CrashSinkRecordFatalException("unknown exception type");
        ::fprintf(stderr, "Unknown exception caught in entry point.\n"); // CLI stdout — for a terminal start
    }
    shutdown();
    return 1;
}

} // namespace standalone
} // namespace smatchet

#endif // SMATCHET_STANDALONE_FRAME_LOOP_EXCEPTION_H
