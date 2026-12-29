// AppController_LuaBindings_detail.h
// Private shared header between AppController_LuaBindings.cpp and
// AppController_LuaBindings_Draw.cpp. Not part of the public API — do not
// include from other TUs.
//
// All entities here have external linkage (constexpr, inline, or extern).
// They were previously in an anonymous namespace in the original monolithic TU;
// the split requires them to be visible across two TUs.

#pragma once

// AppControllerImpl.h pulls AppController.h + ILuaBindingHost.h (sol2) + AppController_LuaTypes.h
// (smatchet::lua::ImCmd etc.). After hardening #19c, sol2 + the recorder value types no longer
// live on AppController.h, so include the Impl header to get the full Lua surface.
#include "AppControllerImpl.h"
#include "AppController_LuaBindings_UiApi.h" // LuaDrawList and the UI glue functions, ImGui-free
#include <nlohmann/json.hpp>
#include "Json/LuaJsonConvert.h" // JsonToLua / LuaToJson — shared inline leaf
#include "Lua/LuaArgCheck.h"
#include "Lua/LuaHookGuard.h"
#include "Lua/LuaMemoryLimit.h"
#include "Lua/LuaSandboxEnv.h"
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>
#include <tuple>

// ---------------------------------------------------------------------------
// Compile-time constants
// ---------------------------------------------------------------------------

constexpr const char* kImmediateModeErrorMsg =
    "imgui.* not allowed inside cached provider / window — use draw:* instead";

// Recorder-method input-bounds caps per plan §Crash-safety hardening.
constexpr std::size_t kRecorderStringCap = 64u * 1024u;
constexpr std::size_t kRecorderLabelCap = 256u;
constexpr int kRecorderMaxLen = 65535;
constexpr float kRecorderSizeCap = 8192.0f;
constexpr float kRecorderOffsetCap = 4096.0f;

// ---------------------------------------------------------------------------
// Inline helpers
// ---------------------------------------------------------------------------

inline float ClampFloat(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

inline bool IsFiniteF(float v) { return std::isfinite(v); }

inline void TruncateInPlace(std::string& s, std::size_t cap) {
    if (s.size() > cap)
        s.resize(cap);
}

// ---------------------------------------------------------------------------
// Thread-local immediate-mode gate
// Defined at file scope in AppController_LuaBindings.cpp (not anon namespace)
// so File 2 can reach it via this extern declaration.
// ---------------------------------------------------------------------------
extern thread_local bool g_luaImmediateModeAllowed;

// ---------------------------------------------------------------------------
// RAII guards
// ---------------------------------------------------------------------------

struct LuaImmediateModeGuard {
    bool prev;
    explicit LuaImmediateModeGuard(bool allow) : prev(g_luaImmediateModeAllowed) { g_luaImmediateModeAllowed = allow; }
    ~LuaImmediateModeGuard() { g_luaImmediateModeAllowed = prev; }
    LuaImmediateModeGuard(const LuaImmediateModeGuard&) = delete;
    LuaImmediateModeGuard& operator=(const LuaImmediateModeGuard&) = delete;
};

// RAII Lua instruction-count hook. Uniform count = 100000 per plan §LuaHookGuard (Q7).
// The definition lives in Source/Core/include/Lua/LuaHookGuard.h so the timeout
// regression guard (tests/Lua/LuaTimeout.test.cpp) links the real guard instead of a
// copy; this alias keeps the unqualified name the two binding TUs already use.
using smatchet::lua::LuaHookGuard;

// ---------------------------------------------------------------------------
// Shared free functions (defined at file scope in AppController_LuaBindings.cpp)
// ---------------------------------------------------------------------------

bool LuaTruthy(const sol::object& o);
std::string AsciiLowerCopy(std::string s);
std::string TruncateForTrace(const std::string& s, std::size_t maxLen = 480);
// JsonToLua / LuaToJson now live in Json/LuaJsonConvert.h (included above).
// The sandbox environment and the source-text-only load mode live in Lua/LuaSandboxEnv.h (header-only,
// ImGui-free, tested by tests/Lua/LuaSandbox.test.cpp); re-exported for the binding TUs.
using smatchet::lua::CreateSandboxEnvironment;
using smatchet::lua::kLuaSourceTextOnly;

// The host resolver the UI and AI glues share. The glue functions themselves are declared in
// AppController_LuaBindings_UiApi.h.
namespace smatchet_lua_init_detail {
AppController::Impl* ResolveApp(sol::this_state L);
} // namespace smatchet_lua_init_detail
