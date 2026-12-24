#pragma once

// Taking the result of a background task on the UI thread. std::future::get() rethrows whatever the
// task threw, and on the draw path nothing catches it: one failed task would end the application.
// GetFutureOr turns that throw into an ordinary failed result built by the caller.

#include "Logger.h"
#include "Tracker/IssueCreatePipeline.h" // IssueCreateResult

#include <exception>
#include <future>
#include <string>

namespace smatchet {
namespace ui {

/// `future.get()`, or `onFailure(reason)` when the task threw. `onFailure` takes the exception's
/// message (`const std::string&`) and returns the value to use in place of the task's result.
template <typename T, typename OnFailure> T GetFutureOr(std::future<T>& future, OnFailure&& onFailure) {
    try {
        return future.get();
    } catch (const std::exception& e) {
        LOG_ERROR("GetFutureOr: a background task threw: %s", e.what());
        return onFailure(std::string(e.what()));
    } catch (...) {
        LOG_ERROR("GetFutureOr: a background task threw an unknown exception");
        return onFailure(std::string("unknown error"));
    }
}

/// The result to show for a create task that threw. The request may already have reached the tracker,
/// so it is marked as one a resend could duplicate: the UI asks the user to check before sending again.
inline IssueCreateResult CreateResultForFailedTask(const std::string& reason) {
    IssueCreateResult result;
    result.Ok = false;
    result.ReplayMayDuplicate = true;
    result.Error = "The create did not finish (" + reason + "). Check the tracker before sending it again.";
    return result;
}

} // namespace ui
} // namespace smatchet
