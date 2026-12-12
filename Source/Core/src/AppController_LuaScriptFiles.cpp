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

bool AppController::IsLuaScriptConsented(const std::string& resolvedPath, bool interactive, std::string& outReason) {
    return luaScriptLibrary().IsLuaScriptConsented(resolvedPath, interactive, outReason);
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

void AppController::SeedLuaScriptConsentIfNeeded() { luaScriptLibrary().SeedLuaScriptConsentIfNeeded(); }

std::vector<std::string> AppController::PendingLuaScriptApprovals() const {
    std::lock_guard<std::mutex> lock(pendingLuaApprovalsMutex_);
    return pendingLuaApprovals_;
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
// Owned by the queued run. Its destructor runs when the last copy of that task is destroyed: after
// the run, or when the dispatcher drops or discards the task. Only the second case restores the
// row. Thread-safe: NotePendingLuaScriptApproval takes the pending-list mutex. An overflow trim can
// destroy the task while the dispatcher holds its own lock, so this destructor must only take that
// one mutex: never post, never log.
struct RestoreLuaApprovalRowIfDropped {
    RestoreLuaApprovalRowIfDropped(AppController* appIn, std::string nameIn) : app(appIn), name(std::move(nameIn)) {}
    RestoreLuaApprovalRowIfDropped(const RestoreLuaApprovalRowIfDropped&) = delete;
    RestoreLuaApprovalRowIfDropped& operator=(const RestoreLuaApprovalRowIfDropped&) = delete;
    ~RestoreLuaApprovalRowIfDropped() {
        if (!ran) {
            app->NotePendingLuaScriptApproval(name);
        }
    }
    AppController* app;
    std::string name;
    bool ran = false;
};
} // namespace

void AppController::ApproveAndRunLuaSetupScriptAsync(const std::string& scriptName) {
    // Off the pending list right away: the row disappears, so a second click before the worker
    // finishes cannot queue a second approve + run.
    ClearPendingLuaScriptApproval(scriptName);
    LaunchBackgroundTask([this, scriptName]() {
        std::string resolved;
        std::string bytes;
        // Read before approving, so a revoke at any point after this skips the queued run.
        const std::uint64_t revokeGeneration = luaScriptLibrary().RevokeGeneration();
        const VoidResult approved = luaScriptLibrary().ApproveLuaScriptReturningBytes(scriptName, resolved, bytes);
        if (!approved) {
            const std::string msg = "[LUA setup] approving " + scriptName + " failed: " + approved.error();
            LOG_WARN("%s", msg.c_str());
            NotePendingLuaScriptApproval(scriptName);
            errorSinks_.InvokeAll(msg); // the Scripting window's error panel; sinks are worker-safe
            return;
        }
        // A completion post: droppable traffic never evicts it, but completion overflow or shutdown
        // still can. The row was cleared above, so a run that is destroyed without running puts the
        // row back (the stored approval stays, so Approve and run works again).
        auto guard = std::make_shared<RestoreLuaApprovalRowIfDropped>(this, scriptName);
        mainThreadDispatcher.PostCompletionToMainThread([this, guard, scriptName, resolved, bytes, revokeGeneration]() {
            guard->ran = true;
            RunApprovedLuaSetupScript(scriptName, resolved, bytes, revokeGeneration);
        });
    });
}
