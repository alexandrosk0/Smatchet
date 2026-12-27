// LuaBindings.test.cpp -- end-to-end round-trip of the `smatchet::lua::InitLuaCore`
// surface (`_plan-locks` § Phase-6-unblocker).
// Drives the `Ticket` usertype + `smatchet` / `tracker` / `mcp` / `commands`
// global tables through a `FakeLuaBindingHost`, asserting:
//   - `CachedTicket` round-trips C++ -> Lua -> C++ via `smatchet.get_ticket`
//     ([high-risk] -- the get_ticket glue is what `tracker-fixture` style tests
//     prove byte-clean).
//   - Lua-side errors propagate as the production-shape tuple `(nil, err)`.
//   - `Ticket:set_field` + `Ticket:transition` forward through to
//     `ILuaBindingHost::SubmitFieldEditOrQueue` with the right values, and report an
//     edit saved to the offline queue as (true, "queued").
//   - `mcp.register_tool` records the registration callback.
//   - `commands.invoke` returns the `{ok, data, error}` table shape and routes
//     through the host's `CommandRegistry`.
//   - The ImGui-free `InitLuaCore` does NOT regress the `LuaSandbox.test.cpp`
//     closure invariant -- see the dedicated case at the bottom.
//
// Test target: `SmatchetLuaTests`. Production .cpp linked into the same target
// (`AppController_LuaBindingsCore.cpp`) -- direct cast site exercised.

#include "FakeLuaBindingHost.h"
#include "LuaHostFixture.h"

#include "CachedTicketTypes.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "ILuaBindingHost.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet_test::LuaHostFixture;
using smatchet_tests::FakeLuaBindingHost;

namespace {

// Boots a sol::state mirroring production via `smatchet::lua::InitLuaCore`,
// then re-installs the panic-as-exception handler + the os whitelist (both of
// which `InitLuaCore` honours but the doctest runner relies on for safety).
// Returns by value so each TEST_CASE owns its own state -- no cross-case
// leakage.
struct CoreFixture {
    LuaHostFixture lua;
    FakeLuaBindingHost host;

    CoreFixture() {
        // InitLuaCore stashes `host` into state["__smatchet_app"]; the glues
        // resolve through that key. Tests do NOT set `__smatchet_app_ui` --
        // UI glues are not in this slice's scope.
        smatchet::lua::InitLuaCore(lua.state(), &host);
        // FakeLuaBindingHost needs the lua_State* to construct sol::object
        // instances inside the LuaGetTicketBind / LuaDecodeJsonBind callbacks.
        host.AttachState(lua.state());
    }

    sol::state& state() { return lua.state(); }
};

// Helper: run a Lua chunk, REQUIRE it didn't error. The chunk can leave a
// result on the stack (which doctest can pull via `.get<T>()`).
sol::protected_function_result Run(sol::state& L, const char* src) {
    sol::protected_function_result r = L.safe_script(src, sol::script_pass_on_error);
    REQUIRE(r.valid());
    return r;
}

} // namespace

// =============================================================================
// Ticket usertype round-trip
// =============================================================================

// * doctest::test_suite("[high-risk]") -- forces
// `AppController_LuaBindingsCore.cpp::LuaGetTicketGlue` (~line 188) -> the
// `host->LuaGetTicketBind(issueId)` round-trip. If the glue body ever stopped
// returning the host's tuple verbatim (e.g. a refactor that lost the field
// payload), the `t:get_field("summary") == "x"` assertion below fails.
// Mutation-sanity per backlog #48 taxonomy path 2.
TEST_CASE("Lua bindings · smatchet.get_ticket round-trips CachedTicket" * doctest::test_suite("[high-risk]")) {
    CoreFixture fx;

    CachedTicket t;
    t.id = "ABC-1";
    t.fieldValues["summary"] = "x";
    t.fieldValues["priority"] = "High";
    fx.host.TicketsById["ABC-1"] = t;

    sol::protected_function_result r = Run(fx.state(), R"(
        local tk, err = smatchet.get_ticket("ABC-1")
        if not tk then return tostring(err) end
        return tk.id .. "|" .. tk:get_field("summary") .. "|" .. tk:get_field("priority")
    )");
    CHECK_EQ(r.get<std::string>(), std::string("ABC-1|x|High"));
}

// * doctest::test_suite("[high-risk]") -- forces the failure-path tuple
// `(sol::nil, "not found")` from `LuaGetTicketGlue`. If the glue body lost the
// error-string passthrough (e.g. always returned `("", "")`), the script's
// `err ~= ""` assertion would flip false.
TEST_CASE("Lua bindings · smatchet.get_ticket returns (nil, err) on miss" * doctest::test_suite("[high-risk]")) {
    CoreFixture fx;
    // No tickets registered.

    sol::protected_function_result r = Run(fx.state(), R"(
        local tk, err = smatchet.get_ticket("MISSING")
        local tk_is_nil = (tk == nil)
        local err_nonempty = (type(err) == "string" and #err > 0)
        return tk_is_nil and err_nonempty
    )");
    CHECK_EQ(r.get<bool>(), true);
}

TEST_CASE("Lua bindings · smatchet.get_active_tickets exposes N-element list") {
    CoreFixture fx;

    CachedTicket a;
    a.id = "A-1";
    CachedTicket b;
    b.id = "B-2";
    CachedTicket c;
    c.id = "C-3";
    fx.host.ActiveTickets = {a, b, c};

    sol::protected_function_result r = Run(fx.state(), R"(
        local arr = smatchet.get_active_tickets()
        local ids = ""
        for i, t in ipairs(arr) do ids = ids .. t.id .. "," end
        return #arr, ids
    )");
    const int n = r.get<int>(0);
    const std::string ids = r.get<std::string>(1);
    CHECK_EQ(n, 3);
    CHECK_EQ(ids, std::string("A-1,B-2,C-3,"));
}

// =============================================================================
// log_info + decode_json
// =============================================================================

TEST_CASE("Lua bindings · log_info forwards into host LoggedInfo") {
    CoreFixture fx;

    Run(fx.state(), R"(log_info("hello"); log_info("world"))");

    REQUIRE_EQ(fx.host.LoggedInfo.size(), 2u);
    CHECK_EQ(fx.host.LoggedInfo[0], std::string("hello"));
    CHECK_EQ(fx.host.LoggedInfo[1], std::string("world"));
}

TEST_CASE("Lua bindings · decode_json valid -> table, invalid -> nil + err") {
    CoreFixture fx;

    sol::protected_function_result r1 = Run(fx.state(), R"(
        local t, err = decode_json('{"a":1,"b":"two"}')
        if not t then return "ERR:" .. tostring(err) end
        return tostring(t.a) .. "|" .. tostring(t.b)
    )");
    CHECK_EQ(r1.get<std::string>(), std::string("1.0|two"));

    sol::protected_function_result r2 = Run(fx.state(), R"(
        local t, err = decode_json('{{not-json')
        local t_is_nil = (t == nil)
        local err_nonempty = (type(err) == "string" and #err > 0)
        return t_is_nil and err_nonempty
    )");
    CHECK_EQ(r2.get<bool>(), true);
}

// Security finding A (SECURITY_AUDIT, Pillar 3 — Never crash): `decode_json`
// parses ATTACKER-CONTROLLED text. nlohmann's recursive parser overflows the C++
// stack on a deeply-nested payload BEFORE conversion. The bounded SAX parse must
// reject past the depth cap (and the node cap) with a graceful (nil, err) tuple —
// NOT a crash, NOT a C++ throw across the sol2 boundary. The deep string is built
// in Lua (not a C++ nlohmann::json) so there is no deep C++ tree to construct or
// recursively destruct in the fixture.
TEST_CASE("Lua bindings · decode_json rejects over-deep nesting without crashing" *
          doctest::test_suite("[high-risk]")) {
    CoreFixture fx;

    // 5000 '[' then 5000 ']' — depth 5000, well past kDecodeJsonMaxDepth (256).
    // Production stack-overflows here without the bound; with it we expect a clean
    // rejection.
    sol::protected_function_result r = Run(fx.state(), R"(
        local n = 5000
        local s = string.rep("[", n) .. string.rep("]", n)
        local t, err = decode_json(s)
        local t_is_nil = (t == nil)
        local err_nonempty = (type(err) == "string" and #err > 0)
        return t_is_nil and err_nonempty
    )");
    CHECK_EQ(r.get<bool>(), true);

    // Shallow-but-legitimate JSON still decodes after the deep rejection — the cap
    // did not poison the fixture or leave the parser in a broken state.
    sol::protected_function_result ok = Run(fx.state(), R"(
        local t, err = decode_json('{"a":[1,2,3]}')
        if not t then return "ERR:" .. tostring(err) end
        return tostring(t.a[1]) .. "|" .. tostring(t.a[3])
    )");
    CHECK_EQ(ok.get<std::string>(), std::string("1.0|3.0"));
}

// Security finding A — node-count cap. A wide-but-shallow payload (a single array
// with > kDecodeJsonMaxNodes elements) must also be rejected gracefully: depth
// alone does not bound total allocation.
TEST_CASE("Lua bindings · decode_json rejects excessive node count" * doctest::test_suite("[high-risk]")) {
    CoreFixture fx;

    // A flat array of 250000 zeros (> kDecodeJsonMaxNodes = 200000).
    sol::protected_function_result r = Run(fx.state(), R"(
        local s = "[" .. string.rep("0,", 249999) .. "0]"
        local t, err = decode_json(s)
        local t_is_nil = (t == nil)
        local err_nonempty = (type(err) == "string" and #err > 0)
        return t_is_nil and err_nonempty
    )");
    CHECK_EQ(r.get<bool>(), true);
}

// =============================================================================
// smatchet.create_issue — state-relative marshalling (cross-thread race fix)
// =============================================================================

// * doctest::test_suite("[high-risk]") — guards the state-relative marshalling
// contract introduced by docs/plans/shipped/mcp-lua-fresh-state-race.md. The three
// sol::object-returning binds (LuaGetTicketBind / LuaDecodeJsonBind /
// LuaCreateIssueBind) now take the *calling* sol::state_view and build their
// result on it, never on a member state — required so MCP / automation workers
// can run on a fresh per-call state without touching (or returning objects bound
// to) the UI-thread `lua`. This drives smatchet.create_issue end-to-end through
// LuaCreateIssueGlue → host->LuaCreateIssueBind(sv, spec): the result table is
// built on the script's state and read back by the script, so a regression that
// reverted the bind to marshal on a member state (cross-state object) would fail
// the readback here. create_issue's result-table path is otherwise uncovered.
TEST_CASE("Lua bindings · smatchet.create_issue marshals its result on the calling state" *
          doctest::test_suite("[high-risk]")) {
    CoreFixture fx;

    // The fake builds the result table on the sol::state_view it is handed — i.e.
    // the calling script's state when sv is threaded correctly through the glue.
    fx.host.CreateIssueScripter = [](sol::state_view sv) {
        sol::table t = sv.create_table();
        t["ok"] = true;
        t["issue_key"] = std::string("NEW-42");
        return t;
    };

    sol::protected_function_result r = Run(fx.state(), R"(
        local res, err = smatchet.create_issue({ summary = "hello", project = "ABC" })
        if not res then return "ERR:" .. tostring(err) end
        return tostring(res.ok) .. "|" .. tostring(res.issue_key)
    )");
    CHECK_EQ(r.get<std::string>(), std::string("true|NEW-42"));

    // The spec table marshalled inbound on the calling state too — assert the
    // actual keys arrived, not just that the call happened.
    REQUIRE_EQ(fx.host.CreateIssueSpecKeys.size(), 1u);
    const std::vector<std::string>& keys = fx.host.CreateIssueSpecKeys[0];
    bool sawSummary = false;
    bool sawProject = false;
    for (const std::string& k : keys) {
        if (k == "summary") {
            sawSummary = true;
        }
        if (k == "project") {
            sawProject = true;
        }
    }
    CHECK(sawSummary);
    CHECK(sawProject);
}

// =============================================================================
// Ticket:set_field + Ticket:transition
// =============================================================================

TEST_CASE("Lua bindings · retained Ticket edits keep their original tracker target" *
          doctest::test_suite("[high-risk]")) {
    CoreFixture fx;
    CachedTicket ticket;
    ticket.id = "ABC-5";
    ticket.EditTarget.PaneId = "pane-a";
    ticket.EditTarget.BackendKey = "tracker-a";
    ticket.EditTarget.BackendGeneration = 7;
    fx.host.TicketsById[ticket.id] = ticket;
    fx.host.ActiveTickets = {ticket};
    TrackerField field;
    field.Id = "priority";
    fx.host.FieldsById[field.Id] = field;
    field.Id = "status";
    fx.host.FieldsById[field.Id] = field;

    Run(fx.state(), R"(
        retained = smatchet.get_ticket("ABC-5")
        retained_active = smatchet.get_active_tickets()[1]
    )");
    // Later reads reflect a different focused tracker, even with the same issue id.
    ticket.EditTarget.PaneId = "pane-b";
    ticket.EditTarget.BackendKey = "tracker-b";
    ticket.EditTarget.BackendGeneration = 9;
    fx.host.TicketsById[ticket.id] = ticket;
    fx.host.ActiveTickets = {ticket};
    auto result = Run(fx.state(), R"(
        local edited = retained:set_field("priority", "High")
        local transitioned = retained_active:transition("Done")
        return edited and transitioned
    )");
    CHECK(result.get<bool>());
    REQUIRE_EQ(fx.host.SubmitFieldEditCalls.size(), 2u);
    for (const auto& call : fx.host.SubmitFieldEditCalls) {
        CHECK_EQ(call.Target.PaneId, "pane-a");
        CHECK_EQ(call.Target.BackendKey, "tracker-a");
        CHECK_EQ(call.Target.BackendGeneration, 7u);
        CHECK_EQ(call.IssueId, "ABC-5");
    }
}

// * doctest::test_suite("[high-risk]") -- forces
// `AppController_LuaBindingsCore.cpp::TicketSetFieldGlue` (~line 145) ->
// `host->FindFieldById` + `host->SubmitFieldEditOrQueue`. If the glue stopped pushing
// the single-element vector (e.g. dropped `vals.push_back(val)`), the
// recorded `Values[0] == "High"` assertion would fail.
TEST_CASE("Lua bindings · Ticket:set_field forwards to SubmitFieldEditOrQueue" * doctest::test_suite("[high-risk]")) {
    CoreFixture fx;

    CachedTicket t;
    t.id = "ABC-5";
    fx.host.TicketsById["ABC-5"] = t;

    TrackerField prio;
    prio.Id = "priority";
    prio.Name = "Priority";
    fx.host.FieldsById["priority"] = prio;

    fx.host.SubmitFieldEditKind = PendingActionSubmitResult::Kind::Sent;

    sol::protected_function_result r = Run(fx.state(), R"(
        local tk = smatchet.get_ticket("ABC-5")
        local ok, err = tk:set_field("priority", "High")
        return ok, tostring(err)
    )");
    CHECK_EQ(r.get<bool>(0), true);
    CHECK_EQ(r.get<std::string>(1), std::string(""));

    REQUIRE_EQ(fx.host.SubmitFieldEditCalls.size(), 1u);
    CHECK_EQ(fx.host.SubmitFieldEditCalls[0].IssueId, std::string("ABC-5"));
    CHECK_EQ(fx.host.SubmitFieldEditCalls[0].FieldId, std::string("priority"));
    REQUIRE_EQ(fx.host.SubmitFieldEditCalls[0].Values.size(), 1u);
    CHECK_EQ(fx.host.SubmitFieldEditCalls[0].Values[0], std::string("High"));
}

TEST_CASE("Lua bindings · Ticket:set_field surfaces failure path") {
    CoreFixture fx;

    CachedTicket t;
    t.id = "ABC-7";
    fx.host.TicketsById["ABC-7"] = t;
    TrackerField prio;
    prio.Id = "priority";
    prio.Name = "Priority";
    fx.host.FieldsById["priority"] = prio;

    fx.host.SubmitFieldEditKind = PendingActionSubmitResult::Kind::Failed;
    fx.host.SubmitFieldEditError = "tracker rejected value";

    sol::protected_function_result r = Run(fx.state(), R"(
        local tk = smatchet.get_ticket("ABC-7")
        local ok, err = tk:set_field("priority", "Bogus")
        return ok, err
    )");
    CHECK_EQ(r.get<bool>(0), false);
    CHECK_EQ(r.get<std::string>(1), std::string("tracker rejected value"));
}

TEST_CASE("Lua bindings · Ticket:set_field unknown field returns error") {
    CoreFixture fx;

    CachedTicket t;
    t.id = "ABC-9";
    fx.host.TicketsById["ABC-9"] = t;
    // No fields registered -- FindFieldById returns nullptr.

    sol::protected_function_result r = Run(fx.state(), R"(
        local tk = smatchet.get_ticket("ABC-9")
        local ok, err = tk:set_field("does_not_exist", "v")
        return ok, err
    )");
    CHECK_EQ(r.get<bool>(0), false);
    CHECK(r.get<std::string>(1).find("does_not_exist") != std::string::npos);
    // SubmitFieldEditOrQueue was NOT called -- glue bails on the FindFieldById null.
    CHECK_EQ(fx.host.SubmitFieldEditCalls.size(), 0u);
}

// Quality Pillar 6: offline, the edit is saved to the queue — a success the script can tell apart.
TEST_CASE("Lua bindings · Ticket:set_field and Ticket:transition report a queued edit") {
    CoreFixture fx;

    CachedTicket t;
    t.id = "ABC-13";
    fx.host.TicketsById["ABC-13"] = t;
    TrackerField prio;
    prio.Id = "priority";
    prio.Name = "Priority";
    fx.host.FieldsById["priority"] = prio;
    TrackerField status;
    status.Id = "status";
    status.Name = "Status";
    fx.host.FieldsById["status"] = status;
    fx.host.SubmitFieldEditKind = PendingActionSubmitResult::Kind::Queued;

    sol::protected_function_result r = Run(fx.state(), R"(
        local tk = smatchet.get_ticket("ABC-13")
        local ok1, err1 = tk:set_field("priority", "High")
        local ok2, err2 = tk:transition("Done")
        return ok1, err1, ok2, err2
    )");
    CHECK_EQ(r.get<bool>(0), true);
    CHECK_EQ(r.get<std::string>(1), std::string("queued"));
    CHECK_EQ(r.get<bool>(2), true);
    CHECK_EQ(r.get<std::string>(3), std::string("queued"));
    CHECK_EQ(fx.host.SubmitFieldEditCalls.size(), 2u);
}

TEST_CASE("Lua bindings · Ticket:transition uses status field") {
    CoreFixture fx;

    CachedTicket t;
    t.id = "ABC-11";
    fx.host.TicketsById["ABC-11"] = t;
    TrackerField status;
    status.Id = "status";
    status.Name = "Status";
    fx.host.FieldsById["status"] = status;

    Run(fx.state(), R"(
        local tk = smatchet.get_ticket("ABC-11")
        tk:transition("Done")
    )");
    REQUIRE_EQ(fx.host.SubmitFieldEditCalls.size(), 1u);
    CHECK_EQ(fx.host.SubmitFieldEditCalls[0].FieldId, std::string("status"));
    REQUIRE_EQ(fx.host.SubmitFieldEditCalls[0].Values.size(), 1u);
    CHECK_EQ(fx.host.SubmitFieldEditCalls[0].Values[0], std::string("Done"));
}

// =============================================================================
// mcp.register_tool
// =============================================================================

TEST_CASE("Lua bindings · mcp.register_tool forwards toolDef + callback") {
    CoreFixture fx;

    Run(fx.state(), R"(
        mcp.register_tool({name="echo", description="echo back"}, function(args)
            return args
        end)
        mcp.register_tool({name="ping"}, function() return "pong" end)
    )");
    REQUIRE_EQ(fx.host.McpRegistrations.size(), 2u);
    const std::string n0 = fx.host.McpRegistrations[0].ToolDef["name"];
    const std::string n1 = fx.host.McpRegistrations[1].ToolDef["name"];
    CHECK_EQ(n0, std::string("echo"));
    CHECK_EQ(n1, std::string("ping"));
}

// =============================================================================
// commands.invoke
// =============================================================================

TEST_CASE("Lua bindings · commands.invoke unknown command returns ok=false") {
    CoreFixture fx;
    // Empty registry.

    sol::protected_function_result r = Run(fx.state(), R"(
        local res = commands.invoke("does.not.exist")
        return res.ok, res.error.code
    )");
    CHECK_EQ(r.get<bool>(0), false);
    CHECK_EQ(r.get<std::string>(1), std::string("unknown-command"));
}

TEST_CASE("Lua bindings · commands.invoke routes through host registry") {
    CoreFixture fx;

    smatchet::cmd::Command cmd;
    cmd.Name = "test.echo";
    cmd.Category = "test";
    cmd.Summary = "echo a value back";
    cmd.Handler = [](const nlohmann::json& args, const smatchet::cmd::CommandContext& /*ctx*/) {
        nlohmann::json data;
        data["v"] = args.value("v", std::string("(none)"));
        return smatchet::cmd::CommandResult::Success(std::move(data));
    };
    fx.host.Commands().Register(std::move(cmd));

    sol::protected_function_result r = Run(fx.state(), R"(
        local res = commands.invoke("test.echo", {v="hello"})
        return res.ok, res.data.v
    )");
    CHECK_EQ(r.get<bool>(0), true);
    CHECK_EQ(r.get<std::string>(1), std::string("hello"));
}

// =============================================================================
// Tracker / commands / mcp table structural smokes
// =============================================================================

TEST_CASE("Lua bindings · top-level tables are present and well-formed") {
    CoreFixture fx;

    sol::protected_function_result r = Run(fx.state(), R"(
        local function isfn(v) return type(v) == "function" end
        local function istbl(v) return type(v) == "table" end
        return
            istbl(smatchet), isfn(smatchet.get_ticket), isfn(smatchet.get_active_tickets),
            istbl(tracker),  isfn(tracker.get_type),    isfn(tracker.create_issue),
            istbl(mcp),      isfn(mcp.register_tool),
            istbl(commands), isfn(commands.invoke),
            isfn(log_info),  isfn(decode_json)
    )");
    CHECK(r.get<bool>(0));  // smatchet table
    CHECK(r.get<bool>(1));  // smatchet.get_ticket
    CHECK(r.get<bool>(2));  // smatchet.get_active_tickets
    CHECK(r.get<bool>(3));  // tracker table
    CHECK(r.get<bool>(4));  // tracker.get_type
    CHECK(r.get<bool>(5));  // tracker.create_issue
    CHECK(r.get<bool>(6));  // mcp table
    CHECK(r.get<bool>(7));  // mcp.register_tool
    CHECK(r.get<bool>(8));  // commands table
    CHECK(r.get<bool>(9));  // commands.invoke
    CHECK(r.get<bool>(10)); // log_info global
    CHECK(r.get<bool>(11)); // decode_json global
}

TEST_CASE("Lua bindings · tracker.get_type returns config tracker type") {
    CoreFixture fx;
    // ConfigManager::Load() default is SmatchetDefaults::kDefaultBackendType
    // ("Jira"). The test does not write a smatchet_config.json so the default
    // path triggers. The assertion is contract-shape, not value-precise:
    // tracker.get_type() must return a non-empty trimmed string.

    sol::protected_function_result r = Run(fx.state(), R"(
        local t = tracker.get_type()
        return type(t), t
    )");
    CHECK_EQ(r.get<std::string>(0), std::string("string"));
    const std::string v = r.get<std::string>(1);
    CHECK_FALSE(v.empty());
}

// =============================================================================
// Sandbox-closure regression smoke (after InitLuaCore runs against the fake)
// =============================================================================

// Self-improvement notes flag the [high-risk] closure invariant from
// `LuaSandbox.test.cpp` -- assert here that running `InitLuaCore` against a
// FakeLuaBindingHost does NOT regress the closure (i.e. doesn't accidentally
// open `sol::lib::os` or expose `os.execute`). The dedicated [high-risk] case
// for that invariant lives in LuaSandbox.test.cpp; this is a cheap smoke that
// the test-side wiring didn't undermine it.
TEST_CASE("Lua bindings · InitLuaCore does not regress sandbox closure") {
    CoreFixture fx;

    sol::protected_function_result r = Run(fx.state(), R"(
        return os.execute == nil
           and os.remove  == nil
           and io         == nil
           and require    == nil
    )");
    CHECK_EQ(r.get<bool>(), true);
}

// =============================================================================
// ai.* off-UI-thread unreachability contract (Issue #1678)
// =============================================================================

// Issue #1678 (agent code-audit finding B5) claimed the background automation
// worker's per-job Lua state could reach `ai.add_context` / `ai.clear_context` /
// `ai.prompt` and race `AiAssistantController`'s UI-thread-only state. Verified
// false: `ai.*` is registered ONLY inside `AppController::Impl::InitLuaUi`
// (AppController_LuaBindings.cpp) -- NEVER inside `InitLuaCore` -- and every
// off-UI-thread state (`AutomationWorkerLoop`'s per-job `bgState`, and the MCP
// run_lua / registered-tool fresh states) is built via
// `AppController::Impl::PrepareFreshLuaState`, which calls `InitLuaCore` only.
// So `ai` is unreachable off the UI thread by construction (table absence),
// not by a runtime check. This test locks that invariant in against `CoreFixture`
// (which drives the exact same `smatchet::lua::InitLuaCore` entry point) so a
// future refactor that moves `ai` registration into `InitLuaCore` fails here
// instead of silently reopening the race.
TEST_CASE("Lua bindings · ai.* table is absent without InitLuaUi (off-UI-thread contract)") {
    CoreFixture fx;

    sol::object aiObj = fx.state()["ai"];
    CHECK_FALSE(aiObj.valid());
    CHECK_EQ(aiObj.get_type(), sol::type::lua_nil);

    sol::protected_function_result r = Run(fx.state(), R"(
        return ai == nil
    )");
    CHECK_EQ(r.get<bool>(), true);
}

// =============================================================================
// Values of the wrong type
// =============================================================================

namespace {

/// Runs `body` the way the host runs a script, with `tk` bound to a ticket. The error text, or "ok".
std::string RunSandboxedWithTicket(CoreFixture& fx, const std::string& body) {
    CachedTicket t;
    t.id = "ABC-1";
    t.fieldValues["summary"] = std::string(200, 's'); // on the heap, so a second free is one
    fx.host.TicketsById["ABC-1"] = t;
    sol::state& L = fx.state();
    sol::environment sandbox = smatchet::lua::CreateSandboxEnvironment(L);
    const sol::protected_function_result r =
        L.safe_script("local tk = smatchet.get_ticket('ABC-1')\n" + body, sandbox, sol::script_pass_on_error);
    if (r.valid()) {
        return "ok";
    }
    const sol::error err = r;
    return err.what();
}

} // namespace

TEST_CASE("Lua bindings · a value of the wrong type is a Lua error, not a reinterpreted one" *
          doctest::test_suite("[high-risk]")) {
    for (const char* call : {"tk.get_field('x')", "tk.get_field()", "tk.get_field({}, 'summary')"}) {
        CAPTURE(call);
        CoreFixture fx;
        CHECK(RunSandboxedWithTicket(fx, call) != "ok"); // refused by sol2 itself, in its own words
    }
    const char* const calls[] = {
        "tk.set_field('x', 'summary', 'v')",
        "tk.set_field({}, 'summary', 'v')",
        "tk.set_field(nil, 'summary', 'v')",
        "tk.transition('Done')",
        "tk.transition(5, 'Done')",
        "smatchet.create_issue('x')",
        "smatchet.create_issue(tk)",
        "smatchet.create_issue()",
        "tracker.create_issue('x')",
        "tracker.create_issue(tk)",
        "mcp.register_tool('x', function() end)",
        "mcp.register_tool(tk, function() end)",
        "commands.invoke('no.such.command', tk)",
        "commands.invoke('no.such.command', 5)",
        "tk:set_field('summary', nil)", // an empty value would clear the field
        "tk:set_field('summary', {})",
        "tk:transition(nil)",
    };
    for (const char* call : calls) {
        CAPTURE(call);
        CoreFixture fx;
        const std::string error = RunSandboxedWithTicket(fx, call);
        CAPTURE(error);
        const bool named =
            error.find(": expected a ") != std::string::npos || error.find(": wrong 'self'") != std::string::npos;
        CHECK(named);
    }
    CoreFixture fx;
    CHECK_EQ(RunSandboxedWithTicket(fx, "assert(#tk:get_field('summary') == 200)"), std::string("ok"));
}

TEST_CASE("Lua bindings · the active tickets are a plain table, whatever a script puts in or takes out" *
          doctest::test_suite("[high-risk]")) {
    CachedTicket ticket;
    ticket.id = "A-1";
    ticket.fieldValues["summary"] = std::string(200, 'a'); // on the heap, so a use after free is one
    const std::string list = "local ts = smatchet.get_active_tickets()\n";
    const auto run = [&ticket, &list](const std::string& body) {
        CoreFixture fx;
        fx.host.ActiveTickets = {ticket, ticket, ticket};
        return RunSandboxedWithTicket(fx, list + body);
    };

    // Any value may stand in the script's own table, at any place. None is read as a ticket.
    for (const char* value : {"5", "'x'", "{}", "true", "nil", "ts", "tk", "function() end"}) {
        for (const char* place : {"1", "3", "4", "0", "-5", "99", "'x'"}) {
            const std::string body = std::string("ts[") + place + "] = " + value;
            CAPTURE(body);
            CHECK_EQ(run(body), std::string("ok"));
        }
    }
    // The list has no methods: a call of one is an error with the name in it.
    for (const char* name : {"add", "insert", "set", "erase", "clear", "get", "find"}) {
        for (const char* args : {"", "nil", "5", "1, 5", "99, tk", "-5, tk", "'x'", "ts"}) {
            const std::string body = std::string("ts:") + name + "(" + args + ")";
            CAPTURE(body);
            const std::string error = run(body);
            CAPTURE(error);
            CHECK(error.find(std::string("'") + name + "'") != std::string::npos);
        }
    }
    CHECK_EQ(run("assert(type(ts) == 'table' and #ts == 3 and ts[4] == nil and ts[0] == nil)"), std::string("ok"));
}

TEST_CASE("Lua bindings · a ticket from the active list lives as long as the script holds it" *
          doctest::test_suite("[high-risk]")) {
    CoreFixture fx;
    CachedTicket ticket;
    ticket.id = "A-1";
    ticket.fieldValues["summary"] = std::string(200, 'a');
    fx.host.ActiveTickets = {ticket, ticket, ticket};

    sol::state& L = fx.state();
    Run(L, R"(
        held = smatchet.get_active_tickets()
        first = held[1]
        for i = 1, 50 do table.insert(held, first) end
        for i = #held, 1, -1 do table.remove(held, i) end
        held = nil
    )");
    L.collect_garbage();
    CHECK_EQ(Run(L, "return #first:get_field('summary')").get<int>(), 200);

    // What a script does to its list or to a ticket does not reach the next call.
    Run(L, "local ts = smatchet.get_active_tickets(); ts[1].id = 'changed'; ts[2] = nil");
    CHECK_EQ(Run(L, "local ts = smatchet.get_active_tickets(); return #ts .. ts[1].id").get<std::string>(),
             std::string("3A-1"));

    fx.host.ActiveTickets.clear();
    CHECK(Run(L, "local ts = smatchet.get_active_tickets(); return type(ts) == 'table' and #ts == 0").get<bool>());
    L["__smatchet_app"] = sol::lua_nil; // the app is closing
    CHECK(Run(L, "local ts = smatchet.get_active_tickets(); return type(ts) == 'table' and #ts == 0").get<bool>());
}

TEST_CASE("Lua bindings · a userdata inside a command's arguments is not walked as a table" *
          doctest::test_suite("[high-risk]")) {
    CoreFixture fx;
    CHECK_EQ(RunSandboxedWithTicket(fx, "commands.invoke('no.such.command', { a = tk })"), std::string("ok"));
    CHECK_EQ(RunSandboxedWithTicket(fx, "commands.invoke('no.such.command')"), std::string("ok"));
}

TEST_CASE("Lua bindings · a script does not reach a type's method table or the host pointer" *
          doctest::test_suite("[high-risk]")) {
    CoreFixture fx;
    CHECK_EQ(RunSandboxedWithTicket(fx, "assert(not Ticket and not __smatchet_app and not _G.Ticket)"),
             std::string("ok"));
    // The global table itself still has the type: only the scripts' view of it is cut off.
    const sol::object real = fx.state()["Ticket"];
    CHECK(real.get_type() == sol::type::table);
}

TEST_CASE("Lua bindings · os.date refuses a format some C runtimes abort on") {
    CoreFixture fx;
    CHECK(RunSandboxedWithTicket(fx, "os.date('%Q')") != "ok");
    CHECK(RunSandboxedWithTicket(fx, "os.date('100%')") != "ok");
    CHECK_EQ(RunSandboxedWithTicket(fx, "assert(os.date('%Y 100%%', 0):sub(-4) == '100%')"), std::string("ok"));
#if defined(_WIN32)
    CHECK_EQ(RunSandboxedWithTicket(fx, "assert(#os.date('%#d', 86400 * 3) == 1)"), std::string("ok"));
#else
    CHECK_EQ(RunSandboxedWithTicket(fx, "assert(#os.date('%-d', 86400 * 3) == 1)"), std::string("ok"));
    CHECK(RunSandboxedWithTicket(fx, "os.date('%-')") != "ok");
#endif
}
