// Binding-author rules for this file: docs/guides/lua.md section 5 (Binding authors).
#include "AppController.h"

// Phase E (AI assistant) note: the `ai.*` Lua glues live entirely inside
// `AppController_LuaBindings_Ai.cpp` (a SMATCHET_WITH_LUA_AUTOMATION=ON TU) and
// resolve through `__smatchet_app_ui` to call `AppController::AddAiContext` /
// `ClearAiContext` / `PromptAi`. Those AppController members are **always-on**
// stubs defined in `AppController_AiContext.cpp` (gated only on the implementation side
// via `#if defined(SMATCHET_WITH_AI)`), compiled unconditionally in both Lua
// modes. The OFF / DX12 build therefore needs no `ai.*`-specific entry here.
// Sentinel: `tests/Lua/LuaStubsCompile.test.cpp` continues to enforce the
// public Lua surface; `AddAiContext`/`ClearAiContext`/`PromptAi` are not Lua-
// specific (they exist for the panel + Lua + future MCP) so they are NOT in
// the sentinel.

void AppController::InitLua() {}

// The script-file functions in AppController_LuaScriptFiles.cpp are defined in every build; do NOT stub them here, or
// the linker reports a multiple-definition error in the no-Lua build.

VoidResult AppController::RunLuaSetupScript(const std::string& /*scriptPath*/) {
    return VoidResult::Err("Lua automation disabled");
}

VoidResult AppController::RunLuaSetupBytes(const std::string& /*scriptName*/, const std::string& /*bytes*/) {
    return VoidResult::Err("Lua automation disabled");
}

void AppController::RunApprovedLuaSetupScript(const std::string& /*scriptName*/, const std::string& /*resolvedPath*/,
                                              const std::string& /*bytes*/,
                                              std::uint64_t /*revokeGenerationAtApprove*/) {}

std::vector<std::string> AppController::GetLuaTicketActionNames() const { return {}; }

void AppController::ExecuteLuaTicketAction(const std::string& /*name*/, const std::string& /*issueId*/) {}

std::vector<std::string> AppController::GetLuaGlobalActionNames() const { return {}; }

void AppController::ExecuteLuaGlobalAction(const std::string& /*name*/) {}

bool AppController::ExecuteLuaConsoleSnippet(const std::string& /*code*/, std::string& outError,
                                             std::string& outResultSummary) {
    outError = "Lua automation disabled";
    outResultSummary.clear();
    return false;
}

bool AppController::TryGetFieldIconMapTarget(const std::string& /*fieldId*/, const TrackerField* /*field*/,
                                             const std::string& /*rawValue*/, std::string& /*outPathOrUrl*/) const {
    return false;
}

bool AppController::TryRenderCachedLuaField(const std::string& /*fieldId*/, const CachedTicket& /*ticket*/,
                                            const std::string& /*rawValue*/, float /*availWidth*/,
                                            const TrackerField* /*fieldMeta*/, bool /*allowEdits*/) {
    return false;
}

void AppController::NotifyLuaTicketDataChanged() {}

void AppController::LuaUiInvalidateWindowBind(const std::string& /*name*/) {}

bool AppController::ScenarioRegisterLuaCachedProvider(const std::string& /*fieldId*/, const std::string& /*luaFnName*/,
                                                      std::string& outError) {
    outError = "Lua automation disabled";
    return false;
}

bool AppController::ScenarioRegisterLuaCachedProvider(const std::string& /*fieldId*/, const std::string& /*luaFnName*/,
                                                      const std::vector<std::string>& /*extraScripts*/,
                                                      std::string& outError) {
    outError = "Lua automation disabled";
    return false;
}

void AppController::ScenarioUnregisterLuaCachedProvider(const std::string& /*fieldId*/) {}

void AppController::ScenarioInvalidateLuaFieldCache() {}

void AppController::RunAutoScript(const std::string& /*scriptPath*/, const std::vector<std::string>& /*selectedIds*/,
                                  bool /*processAll*/) {}
void AppController::RunFlatScriptAsync(const std::string& /*scriptPath*/) {}
