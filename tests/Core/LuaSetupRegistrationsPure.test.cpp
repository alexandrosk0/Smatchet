// What a reload of a setup script drops (#3323). The registries themselves are exercised in
// tests/ui/automation_reload_hooks_race.test.cpp.

#include "Lua/LuaSetupRegistrationsPure.h"

#include <doctest/doctest.h>

#include <vector>

using Kind = smatchet::lua::SetupRegistrationKind;
using smatchet::lua::SetupRegistration;
using smatchet::lua::SetupRegistrationTracker;

TEST_CASE("Lua setup reload: what the script no longer registers is dropped, and only that") {
    SetupRegistrationTracker tracker;
    tracker.BeginRun("Hooks.lua");
    tracker.Note(Kind::GlobalAction, "Close all");
    tracker.Note(Kind::GlobalAction, "Keep");
    tracker.Note(Kind::Window, "Panel");
    CHECK(tracker.EndRun(true).empty());

    tracker.BeginRun("Hooks.lua");
    tracker.Note(Kind::GlobalAction, "Keep");
    tracker.Note(Kind::TicketAction, "Close all"); // same name in another registry
    const std::vector<SetupRegistration> expected = {{Kind::Window, "Panel"}, {Kind::GlobalAction, "Close all"}};
    CHECK(tracker.EndRun(true) == expected);

    // Dropped once: the next reload does not report it again.
    tracker.BeginRun("Hooks.lua");
    tracker.Note(Kind::GlobalAction, "Keep");
    tracker.Note(Kind::TicketAction, "Close all");
    CHECK(tracker.EndRun(true).empty());
}

TEST_CASE("Lua setup reload: a failed run drops nothing, and the next good one catches up") {
    SetupRegistrationTracker tracker;
    tracker.BeginRun("Hooks.lua");
    tracker.Note(Kind::McpTool, "old");
    tracker.EndRun(true);

    tracker.BeginRun("Hooks.lua");
    tracker.Note(Kind::McpTool, "before the error");
    CHECK(tracker.EndRun(false).empty());

    tracker.BeginRun("Hooks.lua");
    const std::vector<SetupRegistration> expected = {{Kind::McpTool, "before the error"}, {Kind::McpTool, "old"}};
    CHECK(tracker.EndRun(true) == expected);
}

TEST_CASE("Lua setup reload: another script's registration and one made outside a run stay") {
    SetupRegistrationTracker tracker;
    tracker.BeginRun("A.lua");
    tracker.Note(Kind::IconMapById, "priority");
    tracker.EndRun(true);
    tracker.BeginRun("B.lua");
    tracker.Note(Kind::IconMapById, "priority");
    tracker.EndRun(true);
    tracker.Note(Kind::IconMapById, "from the console");

    tracker.BeginRun("A.lua");
    CHECK(tracker.EndRun(true).empty());
    tracker.BeginRun("B.lua");
    const std::vector<SetupRegistration> expected = {{Kind::IconMapById, "priority"}};
    CHECK(tracker.EndRun(true) == expected);
}
