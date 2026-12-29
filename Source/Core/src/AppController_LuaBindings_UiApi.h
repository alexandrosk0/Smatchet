// AppController_LuaBindings_UiApi.h
// The Lua API that only the main (UI) state has: `imgui`, `ai`, `SmatchetDrawList`, the working `ui.*` and the
// field renderers. Declarations only, and free of ImGui and of AppController, so SmatchetLuaTests links the
// registration (AppController_LuaBindings_UiApi.cpp) with stub bodies and records its names
// (tests/Lua/LuaApiContractSnapshot.test.cpp). Not part of the public API.

#pragma once

#include "ILuaBindingHost.h"        // sol2, in the include order it needs
#include "AppController_LuaTypes.h" // smatchet::lua::ImCmd

#include <string>
#include <tuple>
#include <utility>
#include <vector>

// LuaDrawList class declaration
// Method bodies live in AppController_LuaBindings_Draw.cpp.
class LuaDrawList {
  public:
    LuaDrawList() = default;
    LuaDrawList(const LuaDrawList&) = delete;
    LuaDrawList& operator=(const LuaDrawList&) = delete;
    LuaDrawList(LuaDrawList&&) = delete;
    LuaDrawList& operator=(LuaDrawList&&) = delete;

    void Text(std::string s);
    void TextUnformatted(std::string s);
    void Image(std::string path, float w, float h);
    void ProgressBar(float frac, float w, float h, sol::optional<std::string> overlay);
    void SameLine(sol::optional<float> offset, sol::optional<float> spacing);
    void Separator();
    void Dummy(float w, float h);
    void PushColor(int idx, float r, float g, float b, float a);
    void PopColor(sol::optional<int> count);
    void SetTooltip(std::string s);
    void Button(std::string label, sol::protected_function onClick);
    void InputText(std::string label, std::string initial, int maxLen, sol::protected_function onCommit);
    void OnDeactivated(sol::protected_function fn);
    void OnDeactivatedAfterEdit(sol::protected_function fn);

    void Deactivate() { active_ = false; }
    std::vector<smatchet::lua::ImCmd> Take() { return std::move(cmds_); }

  private:
    void RequireActive(const char* method) const;
    smatchet::lua::ImCmd* LastInteractive();

    std::vector<smatchet::lua::ImCmd> cmds_;
    int interactiveIndex_ = 0;
    bool active_ = true;
};

// Glue functions, defined in AppController_LuaBindings_Ui.cpp and _Ai.cpp
namespace smatchet_lua_init_detail {
void ImGuiSameLineGlue(sol::this_state L);
void ImGuiSeparatorGlue(sol::this_state L);
void ImGuiProgressBarGlue(sol::this_state L, float fraction, float width, float height);
std::tuple<float, float> ImGuiGetContentRegionAvailGlue(sol::this_state L);
bool ImGuiButtonGlue(sol::this_state L, const std::string& label);
void LuaRegisterFieldDisplayCachedGlue(sol::this_state L, const std::string& fieldId, sol::function fn);
void LuaUnregisterFieldDisplayCachedGlue(sol::this_state L, const std::string& fieldId);
void LuaRegisterFieldDisplayCachedByNameGlue(sol::this_state L, const std::string& displayName, sol::function fn);
void LuaUnregisterFieldDisplayCachedByNameGlue(sol::this_state L, const std::string& displayName);
void LuaUiInvalidateWindowGlue(sol::this_state L, const std::string& name);
void LuaUiInvalidateFieldCacheGlue(sol::this_state L, sol::optional<std::string> ticketId,
                                   sol::optional<std::string> fieldId);
void LuaUiUnregisterWindowGlue(sol::this_state L, const std::string& name);
void LuaRegisterFieldIconMapGlue(sol::this_state L, const std::string& fieldKey, sol::object map,
                                 sol::optional<bool> byName);
void LuaUnregisterFieldIconMapGlue(sol::this_state L, const std::string& fieldKey, sol::optional<bool> byName);
void LuaImGuiTextGlue(sol::this_state L, const std::string& s);
void LuaImGuiTextUnformattedGlue(sol::this_state L, const std::string& s);
bool LuaImGuiImageGlue(sol::this_state L, const std::string& path, float w, float h);
void LuaUiRegisterWindowGlue(sol::this_state L, const std::string& name, sol::function drawFn);
void LuaUiRegisterTicketActionGlue(sol::this_state L, const std::string& name, const std::string& cb);
void LuaUiRegisterGlobalActionGlue(sol::this_state L, const std::string& name, const std::string& cb);
void LuaAiAddContextGlue(sol::this_state L, sol::object block);
void LuaAiClearContextGlue(sol::this_state L);
void LuaAiPromptGlue(sol::this_state L, const std::string& prompt, sol::object extraBlocks);

/// Adds the UI-side API to a state that InitLuaCore has set up, replacing the inert placeholders it left. Runs no
/// glue: they resolve `__smatchet_app_ui` when a script calls them, so the caller sets that key.
void RegisterLuaUiApi(sol::state& state);
} // namespace smatchet_lua_init_detail
