// AppController_LuaScriptFiles.cpp — AppController's Lua script-file + consent methods, kept as one-line
// delegators to LuaScriptLibraryService (LuaScriptLibraryService.cpp holds the bodies). The public surface,
// including the IAppAutomation overrides, is unchanged. Does not include AppControllerImpl.h, so sol2 stays
// out of this TU; the service is reached through the luaScriptLibrary() accessor.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=delegator TU, the AppController Lua-script-file methods forward to LuaScriptLibraryService and need the full class definition, adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on

#include "LuaScriptLibraryService.h"

#include "Logger.h"

#include <algorithm>
#include <exception>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

std::string AppController::LuaScriptsRootDirectory() const { return luaScriptLibrary().LuaScriptsRootDirectory(); }

std::string AppController::ResolveLuaScriptPath(const std::string& filename) const {
    return luaScriptLibrary().ResolveLuaScriptPath(filename);
}

bool AppController::HasLuaScriptsDirectory() const { return luaScriptLibrary().HasLuaScriptsDirectory(); }

std::vector<std::string> AppController::ListLuaScriptFiles() const { return luaScriptLibrary().ListLuaScriptFiles(); }

std::string AppController::GetAutomationScriptContent() { return luaScriptLibrary().GetAutomationScriptContent(); }

bool AppController::SaveAutomationScriptContent(const std::string& content, std::string& outError) {
    return luaScriptLibrary().SaveAutomationScriptContent(content, outError);
}

VoidResult AppController::ApproveLuaScript(const std::string& scriptName) {
    return luaScriptLibrary().ApproveLuaScript(scriptName);
}

VoidResult AppController::RevokeLuaScript(const std::string& scriptName) {
    return luaScriptLibrary().RevokeLuaScript(scriptName);
}

std::vector<std::string> AppController::ListApprovedLuaScriptPaths() const {
    return luaScriptLibrary().ListApprovedLuaScriptPaths();
}

void AppController::NoteLuaScriptVersionInEditor(const std::string& scriptName, const std::string& sha256) {
    luaScriptLibrary().NoteVersionInEditor(scriptName, sha256);
}

void AppController::SeedLuaScriptConsentIfNeeded() { luaScriptLibrary().SeedLuaScriptConsentIfNeeded(); }

std::vector<std::string> AppController::PendingLuaScriptApprovals() const {
    std::lock_guard<std::mutex> lock(pendingLuaApprovalsMutex_);
    std::vector<std::string> out;
    for (const std::string& name : pendingLuaApprovals_) {
        if (std::find(luaApprovalsInFlight_.begin(), luaApprovalsInFlight_.end(), name) ==
            luaApprovalsInFlight_.end()) {
            out.push_back(name);
        }
    }
    return out;
}

void AppController::ReleaseLuaApprovalClaim(const std::string& scriptName) {
    std::lock_guard<std::mutex> lock(pendingLuaApprovalsMutex_);
    luaApprovalsInFlight_.erase(std::remove(luaApprovalsInFlight_.begin(), luaApprovalsInFlight_.end(), scriptName),
                                luaApprovalsInFlight_.end());
}

void AppController::NotePendingLuaScriptApproval(const std::string& scriptName) {
    std::lock_guard<std::mutex> lock(pendingLuaApprovalsMutex_);
    if (std::find(pendingLuaApprovals_.begin(), pendingLuaApprovals_.end(), scriptName) == pendingLuaApprovals_.end()) {
        pendingLuaApprovals_.push_back(scriptName);
    }
}

void AppController::ClearPendingLuaScriptApproval(const std::string& scriptName) {
    std::lock_guard<std::mutex> lock(pendingLuaApprovalsMutex_);
    pendingLuaApprovals_.erase(std::remove(pendingLuaApprovals_.begin(), pendingLuaApprovals_.end(), scriptName),
                               pendingLuaApprovals_.end());
}

namespace {
// Owned by the Approve-and-run task, first the worker and then the queued run. Its destructor runs
// when the last copy is destroyed: after the run, or when the worker fails, is never started, or
// the dispatcher drops or discards the run. It always releases the in-progress claim, and puts the
// row back unless the run happened. Thread-safe: both calls take only the pending-list mutex. An
// overflow trim can destroy the task while the dispatcher holds its own lock, so this destructor
// must only take that one mutex: never post, never log.
struct LuaApprovalTaskGuard {
    LuaApprovalTaskGuard(AppController* appIn, std::string nameIn) : app(appIn), name(std::move(nameIn)) {}
    LuaApprovalTaskGuard(const LuaApprovalTaskGuard&) = delete;
    LuaApprovalTaskGuard& operator=(const LuaApprovalTaskGuard&) = delete;
    ~LuaApprovalTaskGuard() {
        if (!ran) {
            app->NotePendingLuaScriptApproval(name);
        }
        app->ReleaseLuaApprovalClaim(name);
    }
    AppController* app;
    std::string name;
    std::atomic<bool> ran{false};
};
} // namespace

void AppController::ApproveAndRunLuaSetupScriptAsync(const std::string& scriptName,
                                                     const smatchet::lua_consent::EditorScriptVersion& editor) {
    // Snapshot at the click, on the calling thread (one atomic load, no I/O), so a revoke that
    // lands before the worker gets going still refuses this approve; a click after the revoke
    // snapshots past it and is stored as usual.
    const std::uint64_t revokeSnapshot = luaScriptLibrary().RevokeSnapshot();
    // Likewise the version held back now: a reload before the worker runs must not swap it.
    const std::string heldBackVersion = luaScriptLibrary().HeldBackVersion(scriptName);
    {
        // One approve per script at a time. The claim outlives the pending row: a Run that reloads
        // the hooks while this approve is in progress can put the row back, but it stays hidden and
        // a second click does nothing until this one runs, fails or is dropped.
        std::lock_guard<std::mutex> lock(pendingLuaApprovalsMutex_);
        if (std::find(luaApprovalsInFlight_.begin(), luaApprovalsInFlight_.end(), scriptName) !=
            luaApprovalsInFlight_.end()) {
            return;
        }
        luaApprovalsInFlight_.push_back(scriptName);
        pendingLuaApprovals_.erase(std::remove(pendingLuaApprovals_.begin(), pendingLuaApprovals_.end(), scriptName),
                                   pendingLuaApprovals_.end());
    }
    // Created before the worker launches, so a worker that is never started (refused at shutdown,
    // or thread creation throwing) still releases the claim and brings the row back.
    auto guard = std::make_shared<LuaApprovalTaskGuard>(this, scriptName);
    try {
        LaunchBackgroundTask([this, guard, scriptName, editor, heldBackVersion, revokeSnapshot]() {
            std::string resolved;
            std::string bytes;
            const VoidResult approved = luaScriptLibrary().ApproveLuaScriptReturningBytes(
                scriptName, editor, heldBackVersion, revokeSnapshot, resolved, bytes);
            if (!approved) {
                const std::string msg = "[LUA setup] approving " + scriptName + " failed: " + approved.error();
                LOG_WARN("%s", msg.c_str());
                errorSinks_.InvokeAll(msg); // the Scripting window's error panel; sinks are worker-safe
                return;                     // the guard puts the row back
            }
            const std::string approvedVersion = smatchet::lua_consent::FingerprintLuaScript(bytes);
            // A completion post: droppable traffic never evicts it, but completion overflow or
            // shutdown still can; the guard then puts the row back (the stored approval stays).
            mainThreadDispatcher.PostCompletionToMainThread([this, guard, scriptName, resolved, bytes, revokeSnapshot,
                                                             approvedVersion]() {
                // The click took the row away, so a row there now is from a reload that held a version back since.
                // Unless that is the version approved, it still waits for the user: put the row back after the
                // run, which removes it by name.
                bool heldBackSince = false;
                {
                    std::lock_guard<std::mutex> lock(pendingLuaApprovalsMutex_);
                    heldBackSince = std::find(pendingLuaApprovals_.begin(), pendingLuaApprovals_.end(), scriptName) !=
                                    pendingLuaApprovals_.end();
                }
                const bool newerWaits = heldBackSince && !luaScriptLibrary().IsHeldBack(scriptName, approvedVersion);
                guard->ran = true;
                RunApprovedLuaSetupScript(scriptName, resolved, bytes, revokeSnapshot);
                if (newerWaits) {
                    NotePendingLuaScriptApproval(scriptName);
                }
            });
        });
    } catch (const std::exception& e) {
        const std::string msg = "[LUA setup] could not start approving " + scriptName + ": " + e.what();
        LOG_WARN("%s", msg.c_str());
        errorSinks_.InvokeAll(msg); // the guard (last copy dropped below) puts the row back
    }
}
