// Binding-author rules for this file: docs/guides/lua.md section 5 (Binding authors).
#include "AppControllerImpl.h" // AppController::Impl — cold sol2/automation member storage (pImpl #19b)
#include "ILuaBindingHost.h"
#include "LuaAutomationHost.h"
#include "LocalCacheManager.h" // direct: AppController.h now fwd-decls LocalCacheManager (fan-in Phase 1); this TU calls app_.Cache-> methods.

#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"

#include "AiAssistantController.h"
#include "AiLuaPromptRateLimit.h"
#include "ConfigManager.h"
#include "FieldEditAuditSource.h"
#include "IssueTableSerializer.h"
#include "LuaAutomationHookPolicyPure.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"

#include <algorithm>
#include <stdexcept>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <exception>
#include <future>
#include <ghc/filesystem.hpp>
#include <limits>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <unordered_set>
#include <iterator>

#include <nlohmann/json.hpp>

#include "Json/BoundedJsonParse.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiContext, to see whether a frame is open
#include "Logger.h"
#include "LuaImagePathPolicyPure.h"
#include "SmatchetFieldIconRender.h"
#include "StringUtil.h"
#include "TicketGridModel.h"
#include "TrackerFieldValueUtils.h"
#include "UiPerfMonitor.h"

#include "AppController_LuaBindings_detail.h"

namespace smatchet_lua_init_detail {

/// Every imgui.* function calls this first. Raises a Lua error unless the script may draw right now: not while a cached
/// provider or a window is being recorded, only on the UI thread (a ticket or global action and an MCP tool run on a
/// worker), only inside a frame, and never while a setup script runs: a reload would draw into whatever window is open.
/// Throws instead of calling luaL_error, because sol2 drops the text of the latter.
void RequireImGuiFrame(lua_State* L) {
    // cppcheck-suppress knownConditionTrueFalse
    if (!g_luaImmediateModeAllowed) {
        throw std::runtime_error(kImmediateModeErrorMsg);
    }
    const AppController::Impl* const app = ResolveApp(sol::this_state{L});
    const ImGuiContext* const imgui = ImGui::GetCurrentContext();
    if (app == nullptr || !app->LuaRunsOnUiThread() || app->runningSetupRegistrations_ != nullptr || imgui == nullptr ||
        !imgui->WithinFrameScope || imgui->CurrentWindow == nullptr) {
        throw std::runtime_error(
            "imgui.* can draw only while the window is being drawn. A setup script and a script in the "
            "background cannot use it; draw in a function registered with ui.register_window instead.");
    }
}

void ImGuiSameLineGlue(sol::this_state L) {
    RequireImGuiFrame(L);
    ImGui::SameLine();
}

void ImGuiSeparatorGlue(sol::this_state L) {
    RequireImGuiFrame(L);
    ImGui::Separator();
}

void ImGuiProgressBarGlue(sol::this_state L, float fraction, sol::optional<float> width, sol::optional<float> height) {
    RequireImGuiFrame(L);
    ImVec2 sz(width.value_or(0.0f), height.value_or(0.0f));
    if (sz.x < 0.0f) {
        sz.x = ImGui::GetContentRegionAvail().x;
    }
    if (sz.y <= 0.0f) {
        sz.y = ImGui::GetFrameHeight();
    }
    ImGui::ProgressBar(fraction, sz);
}

std::tuple<float, float> ImGuiGetContentRegionAvailGlue(sol::this_state L) {
    RequireImGuiFrame(L);
    const ImVec2 v = ImGui::GetContentRegionAvail();
    return std::make_tuple(v.x, v.y);
}

bool ImGuiButtonGlue(sol::this_state L, const std::string& label) {
    RequireImGuiFrame(L);
    return ImGui::Button(label.c_str());
}

void LuaRegisterFieldDisplayCachedGlue(sol::this_state L, const std::string& fieldId, sol::function fn) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaRegisterFieldDisplayCachedBind(fieldId, std::move(fn));
}

void LuaUnregisterFieldDisplayCachedGlue(sol::this_state L, const std::string& fieldId) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUnregisterFieldDisplayCachedBind(fieldId);
}

void LuaRegisterFieldDisplayCachedByNameGlue(sol::this_state L, const std::string& displayName, sol::function fn) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaRegisterFieldDisplayCachedByNameBind(displayName, std::move(fn));
}

void LuaUnregisterFieldDisplayCachedByNameGlue(sol::this_state L, const std::string& displayName) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUnregisterFieldDisplayCachedByNameBind(displayName);
}

void LuaUiInvalidateWindowGlue(sol::this_state L, const std::string& name) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->app_.LuaUiInvalidateWindowBind(name);
}

void LuaUiInvalidateFieldCacheGlue(sol::this_state L, sol::optional<std::string> ticketId,
                                   sol::optional<std::string> fieldId) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUiInvalidateFieldCacheBind(ticketId, fieldId);
}

void LuaUiUnregisterWindowGlue(sol::this_state L, const std::string& name) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUiUnregisterWindowBind(name);
}

void LuaRegisterFieldIconMapGlue(sol::this_state L, const std::string& fieldKey, sol::table map,
                                 sol::optional<bool> byName) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaRegisterFieldIconMapBind(fieldKey, std::move(map), byName);
}

void LuaUnregisterFieldIconMapGlue(sol::this_state L, const std::string& fieldKey, sol::optional<bool> byName) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUnregisterFieldIconMapBind(fieldKey, byName);
}

void LuaImGuiTextGlue(sol::this_state L, const smatchet::lua::LuaText& s) {
    RequireImGuiFrame(L);
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaImGuiTextBind(s.Value);
}

void LuaImGuiTextUnformattedGlue(sol::this_state L, const smatchet::lua::LuaText& s) {
    RequireImGuiFrame(L);
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaImGuiTextUnformattedBind(s.Value);
}

bool LuaImGuiImageGlue(sol::this_state L, const std::string& path, sol::optional<float> w, sol::optional<float> h) {
    RequireImGuiFrame(L);
    AppController::Impl* app = ResolveApp(L);
    return app ? app->LuaImGuiImageBind(path, w.value_or(0.0f), h.value_or(0.0f)) : false;
}

void LuaUiRegisterWindowGlue(sol::this_state L, const std::string& name, sol::function drawFn) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUiRegisterWindowBind(name, std::move(drawFn));
}

void LuaUiRegisterTicketActionGlue(sol::this_state L, const std::string& name, const std::string& cb) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUiRegisterTicketActionBind(name, cb);
}

void LuaUiRegisterGlobalActionGlue(sol::this_state L, const std::string& name, const std::string& cb) {
    AppController::Impl* app = ResolveApp(L);
    if (app)
        app->LuaUiRegisterGlobalActionBind(name, cb);
}

} // namespace smatchet_lua_init_detail

void AppController::Impl::LuaRegisterFieldDisplayCachedBind(const std::string& fieldId, sol::function fn) {
    if (fieldId.empty() || !fn.valid()) {
        return;
    }
    fieldDisplayCachedProviders_[fieldId] = sol::protected_function(std::move(fn));
    // Bump invalidates every cached entry that holds a (possibly-stale) provider ref. Per-entry
    // input comparison in TryRenderCachedLuaField handles ordinary value changes; this is the
    // explicit "registration churn happened" channel.
    app_.luaProviderGen_.fetch_add(1);
    NoteLuaRegistration(LuaRegistrationKind::FieldRenderer, fieldId);
}

void AppController::Impl::LuaUnregisterFieldDisplayCachedBind(const std::string& fieldId) {
    fieldDisplayCachedProviders_.erase(fieldId);
    app_.luaProviderGen_.fetch_add(1);
}

void AppController::Impl::LuaRegisterFieldDisplayCachedByNameBind(const std::string& displayName, sol::function fn) {
    if (displayName.empty() || !fn.valid()) {
        return;
    }
    fieldDisplayCachedProvidersByName_[AsciiLowerCopy(displayName)] = sol::protected_function(std::move(fn));
    app_.luaProviderGen_.fetch_add(1);
    NoteLuaRegistration(LuaRegistrationKind::FieldRendererByName, AsciiLowerCopy(displayName));
}

void AppController::Impl::LuaUnregisterFieldDisplayCachedByNameBind(const std::string& displayName) {
    fieldDisplayCachedProvidersByName_.erase(AsciiLowerCopy(displayName));
    app_.luaProviderGen_.fetch_add(1);
}

void AppController::Impl::LuaRegisterFieldIconMapBind(const std::string& fieldKey, sol::table map,
                                                      sol::optional<bool> byName) {
    // sol2 also takes a C++ object for a table, and reading one as a table corrupts memory.
    if (fieldKey.empty() || map.get_type() != sol::type::table) {
        return;
    }
    std::unordered_map<std::string, std::string> inner;
    map.for_each([&](sol::object kObj, sol::object vObj) {
        if (kObj.is<std::string>() && vObj.is<std::string>()) {
            inner[ToLowerAsciiCopy(kObj.as<std::string>())] = vObj.as<std::string>();
        }
    });
    std::lock_guard<std::mutex> lock(fieldIconMapsMutex_);
    if (byName.value_or(false)) {
        fieldIconMapsByDisplayName_[ToLowerAsciiCopy(fieldKey)] = std::move(inner);
    } else {
        fieldIconMapsByFieldId_[fieldKey] = std::move(inner);
    }
    NoteLuaRegistration(byName.value_or(false) ? LuaRegistrationKind::IconMapByName : LuaRegistrationKind::IconMap,
                        byName.value_or(false) ? ToLowerAsciiCopy(fieldKey) : fieldKey);
}

void AppController::Impl::LuaUnregisterFieldIconMapBind(const std::string& fieldKey, sol::optional<bool> byName) {
    std::lock_guard<std::mutex> lock(fieldIconMapsMutex_);
    if (byName.value_or(false)) {
        fieldIconMapsByDisplayName_.erase(ToLowerAsciiCopy(fieldKey));
    } else {
        fieldIconMapsByFieldId_.erase(fieldKey);
    }
}

void AppController::Impl::LuaImGuiTextBind(const std::string& s) { ImGui::TextUnformatted(s.c_str()); }

void AppController::Impl::LuaImGuiTextUnformattedBind(const std::string& s) { ImGui::TextUnformatted(s.c_str()); }

bool AppController::Impl::LuaImGuiImageBind(const std::string& path, float w, float h) {
    if (!LuaImagePathPolicyPure::IsAllowedLuaImagePath(path.c_str())) {
        LOG_WARN("Lua imgui.image: refused '%s'; a script may show only images from this computer.", path.c_str());
        return false;
    }
    return SmatchetFieldIconRender::DrawImagePathOrUrl(app_, path, w, h);
}

void AppController::ApplyOrQueueLuaWindowOp(smatchet::lua::PendingLuaWindowOp op) {
    // UI-thread-only. See plan §Explicit window invalidation (F1).
    if (inDrawLuaWindows_) {
        impl_->pendingLuaWindowOps_.push_back(std::move(op));
        return;
    }
    switch (op.kind) {
    case smatchet::lua::PendingLuaWindowOp::Kind::Invalidate: {
        auto it = std::find_if(impl_->luaWindows_.begin(), impl_->luaWindows_.end(),
                               [&](const smatchet::lua::LuaWindowEntry& w) { return w.name == op.name; });
        if (it != impl_->luaWindows_.end()) {
            it->dirty = true;
            it->hasError = false;
            it->errorMessage.clear();
            return;
        }
        break;
    }
    case smatchet::lua::PendingLuaWindowOp::Kind::Register: {
        auto it = std::find_if(impl_->luaWindows_.begin(), impl_->luaWindows_.end(),
                               [&](const smatchet::lua::LuaWindowEntry& w) { return w.name == op.name; });
        if (it != impl_->luaWindows_.end())
            impl_->luaWindows_.erase(it);
        smatchet::lua::LuaWindowEntry e;
        e.name = op.name;
        e.drawFn = std::move(op.drawFn);
        e.dirty = true;
        impl_->luaWindows_.push_back(std::move(e));
        break;
    }
    case smatchet::lua::PendingLuaWindowOp::Kind::Unregister:
        impl_->luaWindows_.erase(
            std::remove_if(impl_->luaWindows_.begin(), impl_->luaWindows_.end(),
                           [&](const smatchet::lua::LuaWindowEntry& w) { return w.name == op.name; }),
            impl_->luaWindows_.end());
        break;
    }
}

void AppController::Impl::LuaUiRegisterWindowBind(const std::string& name, sol::function drawFn) {
    smatchet::lua::PendingLuaWindowOp op;
    op.kind = smatchet::lua::PendingLuaWindowOp::Kind::Register;
    op.name = name;
    if (drawFn.valid()) {
        op.drawFn = sol::protected_function(std::move(drawFn));
    }
    // F1 timing: on-UI uses the in-frame queue so a callback fired inside DrawLuaWindows
    // takes effect this frame, not the next. Off-UI hops the dispatcher first.
    NoteLuaRegistration(LuaRegistrationKind::Window, name);
    if (app_.IsOnUiThread()) {
        app_.ApplyOrQueueLuaWindowOp(std::move(op));
    } else {
        AppController* self = &app_;
        app_.mainThreadDispatcher.PostToMainThread(
            [self, opCap = std::move(op)]() mutable { self->ApplyOrQueueLuaWindowOp(std::move(opCap)); });
    }
}

void AppController::Impl::LuaUiUnregisterWindowBind(const std::string& name) {
    smatchet::lua::PendingLuaWindowOp op;
    op.kind = smatchet::lua::PendingLuaWindowOp::Kind::Unregister;
    op.name = name;
    if (app_.IsOnUiThread()) {
        app_.ApplyOrQueueLuaWindowOp(std::move(op));
    } else {
        AppController* self = &app_;
        app_.mainThreadDispatcher.PostToMainThread(
            [self, opCap = std::move(op)]() mutable { self->ApplyOrQueueLuaWindowOp(std::move(opCap)); });
    }
}

void AppController::LuaUiInvalidateWindowBind(const std::string& name) {
    smatchet::lua::PendingLuaWindowOp op;
    op.kind = smatchet::lua::PendingLuaWindowOp::Kind::Invalidate;
    op.name = name;
    if (IsOnUiThread()) {
        ApplyOrQueueLuaWindowOp(std::move(op));
    } else {
        AppController* self = this;
        mainThreadDispatcher.PostToMainThread(
            [self, opCap = std::move(op)]() mutable { self->ApplyOrQueueLuaWindowOp(std::move(opCap)); });
    }
}

void AppController::Impl::LuaUiInvalidateFieldCacheBind(sol::optional<std::string> ticketId,
                                                        sol::optional<std::string> fieldId) {
    const std::string tid = ticketId.value_or(std::string());
    const std::string fid = fieldId.value_or(std::string());
    const bool hasTicket = static_cast<bool>(ticketId);
    const bool hasField = static_cast<bool>(fieldId);
    auto apply = [this, hasTicket, hasField, tid, fid]() {
        if (!hasTicket) {
            luaFieldCache_.clear();
            return;
        }
        if (!hasField) {
            for (auto it = luaFieldCache_.begin(); it != luaFieldCache_.end();) {
                const std::string& key = it->first;
                const std::size_t nul = key.find('\0');
                if (nul != std::string::npos && key.compare(0, nul, tid) == 0)
                    it = luaFieldCache_.erase(it);
                else
                    ++it;
            }
            return;
        }
        std::string key = tid;
        key.push_back('\0');
        key.append(fid);
        luaFieldCache_.erase(key);
    };
    if (app_.IsOnUiThread()) {
        apply();
    } else {
        app_.mainThreadDispatcher.PostToMainThread(std::move(apply));
    }
}

void AppController::NotifyLuaTicketDataChanged() { luaWindowDataGen_.fetch_add(1); }

void AppController::Impl::LuaUiRegisterTicketActionBind(const std::string& name, const std::string& callbackFuncName) {
    std::lock_guard<std::mutex> lock(luaActionsMutex_);
    luaTicketActions_.erase(
        std::remove_if(luaTicketActions_.begin(), luaTicketActions_.end(),
                       [&](const std::pair<std::string, std::string>& p) { return p.first == name; }),
        luaTicketActions_.end());
    if (!callbackFuncName.empty()) {
        luaTicketActions_.push_back({name, callbackFuncName});
        NoteLuaRegistration(LuaRegistrationKind::TicketAction, name);
    }
}

void AppController::Impl::LuaUiRegisterGlobalActionBind(const std::string& name, const std::string& callbackFuncName) {
    {
        std::lock_guard<std::mutex> lock(luaActionsMutex_);
        luaGlobalActions_.erase(
            std::remove_if(luaGlobalActions_.begin(), luaGlobalActions_.end(),
                           [&](const std::pair<std::string, std::string>& p) { return p.first == name; }),
            luaGlobalActions_.end());
        if (!callbackFuncName.empty()) {
            luaGlobalActions_.push_back({name, callbackFuncName});
        }
    }
    if (callbackFuncName.empty()) {
        return;
    }
    NoteLuaRegistration(LuaRegistrationKind::GlobalAction, name);
    // Not under luaActionsMutex_: the registry has its own lock.
    MirrorLuaGlobalActionCommand(name);
}

void AppController::Impl::MirrorLuaGlobalActionCommand(const std::string& name) {
    // The action as a `lua.<name>` command, so the CLI, MCP and the palette find it. The setup script runs before the
    // registry exists; InitCommands mirrors what it registered.
    const std::string cmdName = "lua." + name;
    if (!app_.commandRegistry_ || name.empty() || app_.commandRegistry_->HasExact(cmdName)) {
        return; // one command per name serves every later registration under it
    }
    smatchet::cmd::Command c;
    c.Name = cmdName;
    c.Category = "lua";
    c.Summary = "(Lua) " + name;
    c.Description = "Lua global action registered via ui.register_global_action(\"" + name +
                    "\", ...). Over MCP, from the command line and from the Unreal console it needs "
                    "confirmation.";
    c.Idempotent = false; // Lua actions may mutate state
    c.AsyncSafe = true;
    AppController* const app = &app_;
    c.Handler = [app, name](const nlohmann::json& /*args*/, const smatchet::cmd::CommandContext& ctx) {
        // What the action does is not known here, so a caller outside the app confirms it: MCP, the command line, and
        // the Unreal console, whose strings can come from level content. In the app the person clicks it, or an
        // approved script calls it.
        const bool inApp = ctx.Source == smatchet::cmd::CommandSource::Palette ||
                           ctx.Source == smatchet::cmd::CommandSource::Lua ||
                           ctx.Source == smatchet::cmd::CommandSource::Internal;
        if (!inApp && !ctx.ConfirmedDestructive) {
            return smatchet::cmd::CommandResult::Failure(smatchet::cmd::ErrorCode::ConfirmRequired,
                                                         "the Lua global action '" + name +
                                                             "' can change tickets and requires explicit confirmation.",
                                                         "Re-run with --yes (CLI) or \"__confirm\": true (MCP).");
        }
        const std::vector<std::string> registered = app->GetLuaGlobalActionNames();
        if (std::find(registered.begin(), registered.end(), name) == registered.end()) {
            return smatchet::cmd::CommandResult::Failure(
                smatchet::cmd::ErrorCode::NotFound, "the Lua global action '" + name + "' is no longer registered");
        }
        if (!inApp) {
            LOG_WARN("Lua global action '%s' was run from outside the app, with confirmation.", name.c_str());
        }
        app->ExecuteLuaGlobalAction(name); // by action name: its callback may have been replaced since
        return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
    };
    try {
        app_.commandRegistry_->Register(std::move(c));
    } catch (const std::exception& ex) {
        LOG_WARN("MirrorLuaGlobalActionCommand: could not register '%s' in registry: %s", cmdName.c_str(), ex.what());
    }
}
