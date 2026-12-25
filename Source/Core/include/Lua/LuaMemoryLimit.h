#ifndef SMATCHET_LUA_MEMORY_LIMIT_H
#define SMATCHET_LUA_MEMORY_LIMIT_H

// A memory limit for the scripts of one Lua state. The instruction hook (Lua/LuaHookGuard.h) cannot do
// this: one library call, such as string.rep, may ask for gigabytes within a single instruction.
//
// The limit binds only while a script may run, which is while an instruction hook is installed; what the host
// builds between runs is counted but never refused.
//
// Lua reports a refused allocation by throwing, and sol2 allocates in functions it declares noexcept (every
// stored reference), where that would end the process. So a refusal comes in two forms. A string-building
// buffer is refused outright: its caller raises an ordinary "not enough memory" error. For any other object Lua
// collects its garbage and asks a second time; that request is granted from a reserve, and the script is
// stopped at its next instruction instead.

// <limits> + <cstdint> before sol/sol.hpp: see LuaHookGuard.h.
#include <limits>
#include <cstdint>

#include "Lua/LuaHookGuard.h"

#include <sol/sol.hpp>

#include <cstddef>
#include <cstdlib>

namespace smatchet {
namespace lua {

/// What the scripts of one state may hold, garbage included until Lua collects it.
constexpr std::size_t kLuaMemoryLimitBytes = 256u * 1024u * 1024u;

/// What the built-in function that crossed the limit may still use until the script is stopped.
constexpr std::size_t kLuaMemoryReserveBytes = 16u * 1024u * 1024u;

/// Counts what one Lua state holds and stops a running script that crosses the limit.
class LuaMemoryBudget {
  public:
    explicit LuaMemoryBudget(std::size_t limitBytes) : limit_(limitBytes) {}
    LuaMemoryBudget(const LuaMemoryBudget&) = delete;
    LuaMemoryBudget& operator=(const LuaMemoryBudget&) = delete;

    /// The main thread of the state, whose hook tells a running script from host work.
    void Attach(lua_State* mainThread) { mainThread_ = mainThread; }

    std::size_t UsedBytes() const { return used_; }

    /// The lua_Alloc function; `self` is the budget. Giving memory back never fails, as Lua requires.
    static void* Allocate(void* self, void* block, std::size_t oldSize, std::size_t newSize) {
        LuaMemoryBudget& budget = *static_cast<LuaMemoryBudget*>(self);
        const std::size_t held = block != nullptr ? oldSize : 0u; // for a new block oldSize is a type tag
        if (newSize == 0u) {
            std::free(block);
            budget.used_ -= held;
            return nullptr;
        }
        if (newSize > held && budget.Refuses(block, newSize, newSize - held)) {
            return nullptr;
        }
        void* moved = std::realloc(block, newSize);
        if (moved == nullptr) {
            if (newSize > held) {
                return nullptr;
            }
            moved = block; // Lua does not expect shrinking to fail; the old block is valid and large enough
        }
        budget.used_ = budget.used_ - held + newSize;
        return moved;
    }

  private:
    bool Refuses(const void* block, std::size_t newSize, std::size_t growth) {
        const bool scriptRuns = mainThread_ != nullptr && lua_gethook(mainThread_) != nullptr;
        if (!scriptRuns || Fits(growth, limit_)) {
            refusedSize_ = 0u; // the collection made room: a later refusal is a first one again
            return false;
        }
        // Lua asks for nothing else between a refusal and its second try.
        const bool secondTry = newSize == refusedSize_ && block == refusedBlock_;
        refusedBlock_ = block;
        refusedSize_ = newSize;
        if (!secondTry) {
            return true;
        }
        lua_sethook(mainThread_, &StopScript, LUA_MASKCOUNT, 1);
        return !Fits(growth, limit_ + kLuaMemoryReserveBytes);
    }

    bool Fits(std::size_t growth, std::size_t limit) const { return used_ < limit && growth <= limit - used_; }

    static void StopScript(lua_State* L, lua_Debug* /*ar*/) { RaiseLuaLimitError(L, "not enough memory"); }

    const std::size_t limit_;
    std::size_t used_ = 0u;
    const void* refusedBlock_ = nullptr; ///< with refusedSize_, the last refused request; only compared
    std::size_t refusedSize_ = 0u;
    lua_State* mainThread_ = nullptr;
};

namespace detail {

/// Base-from-member: constructed before, and destroyed after, the state that allocates through it.
struct LuaMemoryBudgetHolder {
    explicit LuaMemoryBudgetHolder(std::size_t limitBytes) : memory(limitBytes) {}
    LuaMemoryBudget memory;
};

} // namespace detail

/// A `sol::state` whose scripts have a memory limit. Every state that runs scripts is one of these.
class LimitedLuaState : private detail::LuaMemoryBudgetHolder, public sol::state {
  public:
    explicit LimitedLuaState(std::size_t limitBytes = kLuaMemoryLimitBytes)
        : detail::LuaMemoryBudgetHolder(limitBytes),
          sol::state(sol::default_at_panic, &LuaMemoryBudget::Allocate, &memory) {
        memory.Attach(lua_state());
    }
    // The state holds a pointer to its budget.
    LimitedLuaState(LimitedLuaState&&) = delete;
    LimitedLuaState& operator=(LimitedLuaState&&) = delete;

    std::size_t UsedBytes() const { return memory.UsedBytes(); }
};

} // namespace lua
} // namespace smatchet

#endif // SMATCHET_LUA_MEMORY_LIMIT_H
