// Empty bodies for the UI-side Lua glue, so SmatchetLuaTests can link the production registration
// (AppController_LuaBindings_UiApi.cpp) without ImGui or AppController. The declarations come from the production
// header: a glue function that is renamed or gets another signature fails this file's build or link. No test calls
// these; LuaApiContractSnapshot.test.cpp reads only the names they are registered under.

#include "AppController_LuaBindings_UiApi.h"

smatchet::lua::ImCmd::~ImCmd() = default;

void LuaDrawList::Text(std::string) {}
void LuaDrawList::TextUnformatted(std::string) {}
void LuaDrawList::Image(std::string, float, float) {}
void LuaDrawList::ProgressBar(float, float, float, sol::optional<std::string>) {}
void LuaDrawList::SameLine(sol::optional<float>, sol::optional<float>) {}
void LuaDrawList::Separator() {}
void LuaDrawList::Dummy(float, float) {}
void LuaDrawList::PushColor(int, float, float, float, float) {}
void LuaDrawList::PopColor(sol::optional<int>) {}
void LuaDrawList::SetTooltip(std::string) {}
void LuaDrawList::Button(std::string, sol::protected_function) {}
void LuaDrawList::InputText(std::string, std::string, int, sol::protected_function) {}
void LuaDrawList::OnDeactivated(sol::protected_function) {}
void LuaDrawList::OnDeactivatedAfterEdit(sol::protected_function) {}

namespace smatchet_lua_init_detail {

void ImGuiSameLineGlue(sol::this_state) {}
void ImGuiSeparatorGlue(sol::this_state) {}
void ImGuiProgressBarGlue(sol::this_state, float, float, float) {}
std::tuple<float, float> ImGuiGetContentRegionAvailGlue(sol::this_state) { return std::make_tuple(0.0f, 0.0f); }
bool ImGuiButtonGlue(sol::this_state, const std::string&) { return false; }
void LuaRegisterFieldDisplayCachedGlue(sol::this_state, const std::string&, sol::function) {}
void LuaUnregisterFieldDisplayCachedGlue(sol::this_state, const std::string&) {}
void LuaRegisterFieldDisplayCachedByNameGlue(sol::this_state, const std::string&, sol::function) {}
void LuaUnregisterFieldDisplayCachedByNameGlue(sol::this_state, const std::string&) {}
void LuaUiInvalidateWindowGlue(sol::this_state, const std::string&) {}
void LuaUiInvalidateFieldCacheGlue(sol::this_state, sol::optional<std::string>, sol::optional<std::string>) {}
void LuaUiUnregisterWindowGlue(sol::this_state, const std::string&) {}
void LuaRegisterFieldIconMapGlue(sol::this_state, const std::string&, sol::object, sol::optional<bool>) {}
void LuaUnregisterFieldIconMapGlue(sol::this_state, const std::string&, sol::optional<bool>) {}
void LuaImGuiTextGlue(sol::this_state, const std::string&) {}
void LuaImGuiTextUnformattedGlue(sol::this_state, const std::string&) {}
bool LuaImGuiImageGlue(sol::this_state, const std::string&, float, float) { return false; }
void LuaUiRegisterWindowGlue(sol::this_state, const std::string&, sol::function) {}
void LuaUiRegisterTicketActionGlue(sol::this_state, const std::string&, const std::string&) {}
void LuaUiRegisterGlobalActionGlue(sol::this_state, const std::string&, const std::string&) {}
void LuaAiAddContextGlue(sol::this_state, sol::object) {}
void LuaAiClearContextGlue(sol::this_state) {}
void LuaAiPromptGlue(sol::this_state, const std::string&, sol::object) {}

} // namespace smatchet_lua_init_detail
