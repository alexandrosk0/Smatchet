// Binding-author rules for this file: docs/guides/lua.md section 5 (Binding authors).

// AppController_LuaBindings_UiApi.cpp -- registers the UI-side Lua API by name.
//
// **Strict no-ImGui rule.** SmatchetLuaTests links this TU with stub glue bodies to freeze the names it registers
// (tests/contracts/lua-api-ui.snap). Register a UI binding here and nowhere else, or no test sees it.

#include "AppController_LuaBindings_UiApi.h"

namespace smatchet_lua_init_detail {

void RegisterLuaUiApi(sol::state& state) {
    // Cached-cmd-list cell renderer. Provider receives a 7th arg `draw` -- a recorder; the
    // returned recording replays every frame until cache-key inputs change. See plan §Cells.
    state.set_function("register_field_display_cached", &LuaRegisterFieldDisplayCachedGlue);
    state.set_function("unregister_field_display_cached", &LuaUnregisterFieldDisplayCachedGlue);
    state.set_function("register_field_display_cached_by_name", &LuaRegisterFieldDisplayCachedByNameGlue);
    state.set_function("unregister_field_display_cached_by_name", &LuaUnregisterFieldDisplayCachedByNameGlue);
    state.set_function("register_field_icon_map", &LuaRegisterFieldIconMapGlue);
    state.set_function("unregister_field_icon_map", &LuaUnregisterFieldIconMapGlue);

    // Recorder usertype: only methods on this object may be called inside cached providers
    // and window draw fns. The C++ side hands a shared_ptr to Lua at recording time
    // and Deactivate()s it when done. Stashing the recorder past that point errors cleanly via the
    // active_ flag.
    // Scripts have no use for a recorder of their own: C++ replays only the one it handed out. sol2 adds a
    // `new` to the type all the same; the sandbox blocks the type's table.
    state.new_usertype<LuaDrawList>(
        "SmatchetDrawList", "text", &LuaDrawList::Text, "text_unformatted", &LuaDrawList::TextUnformatted, "image",
        &LuaDrawList::Image, "progress_bar", &LuaDrawList::ProgressBar, "same_line", &LuaDrawList::SameLine,
        "separator", &LuaDrawList::Separator, "dummy", &LuaDrawList::Dummy, "push_color", &LuaDrawList::PushColor,
        "pop_color", &LuaDrawList::PopColor, "set_tooltip", &LuaDrawList::SetTooltip, "button", &LuaDrawList::Button,
        "input_text", &LuaDrawList::InputText, "on_deactivated", &LuaDrawList::OnDeactivated,
        "on_deactivated_after_edit", &LuaDrawList::OnDeactivatedAfterEdit);

    sol::table imgui = state.create_table();
    imgui.set_function("progress_bar", &ImGuiProgressBarGlue);
    imgui.set_function("text", &LuaImGuiTextGlue);
    imgui.set_function("text_unformatted", &LuaImGuiTextUnformattedGlue);
    imgui.set_function("get_content_region_avail", &ImGuiGetContentRegionAvailGlue);
    imgui.set_function("button", &ImGuiButtonGlue);
    imgui.set_function("same_line", &ImGuiSameLineGlue);
    imgui.set_function("separator", &ImGuiSeparatorGlue);
    imgui.set_function("image", &LuaImGuiImageGlue);
    state["imgui"] = imgui;

    sol::table ui = state.create_table();
    ui.set_function("register_window", &LuaUiRegisterWindowGlue);
    ui.set_function("unregister_window", &LuaUiUnregisterWindowGlue);
    ui.set_function("invalidate_window", &LuaUiInvalidateWindowGlue);
    ui.set_function("invalidate_field_cache", &LuaUiInvalidateFieldCacheGlue);
    ui.set_function("invalidate_field_cache_for", &LuaUiInvalidateFieldCacheGlue);
    ui.set_function("register_ticket_action", &LuaUiRegisterTicketActionGlue);
    ui.set_function("register_global_action", &LuaUiRegisterGlobalActionGlue);
    state["ui"] = ui;

    // Phase E: `ai.*` surface. Registered here (not in `InitLuaCore`) because the
    // glues resolve through `__smatchet_app_ui` (an `AppController*`); the Core
    // table only stores an `ILuaBindingHost*`. See the `ResolveApp` note in AppController_LuaBindings.cpp.
    sol::table aiTbl = state.create_table();
    aiTbl.set_function("add_context", &LuaAiAddContextGlue);
    aiTbl.set_function("clear_context", &LuaAiClearContextGlue);
    aiTbl.set_function("prompt", &LuaAiPromptGlue);
    state["ai"] = aiTbl;
}

} // namespace smatchet_lua_init_detail
