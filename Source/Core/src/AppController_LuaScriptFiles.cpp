// AppController_LuaScriptFiles.cpp — AppController's Lua script-file + consent methods, kept as one-line
// delegators to LuaScriptLibraryService (LuaScriptLibraryService.cpp holds the bodies). The public surface,
// including the IAppAutomation overrides, is unchanged. Does not include AppControllerImpl.h, so sol2 stays
// out of this TU; the service is reached through the luaScriptLibrary() accessor.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=delegator TU, the AppController Lua-script-file methods forward to LuaScriptLibraryService and need the full class definition, adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on

#include "LuaScriptLibraryService.h"

#include <string>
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
