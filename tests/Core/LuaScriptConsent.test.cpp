// LuaScriptConsent — pure decision core for the first-run Lua script consent
// gate. Fail-closed: a new or content-changed Scripts/*.lua is Blocked until the
// user approves its exact bytes; the kill-switch (enforced=false) allows all.

#include <doctest/doctest.h>

#include "LuaScriptConsent.h"

#include <string>
#include <vector>

using namespace smatchet::lua_consent;

namespace {
std::vector<LuaScriptApproval> Approved(const std::string& path, const std::string& body) {
    return {{path, FingerprintLuaScript(body)}};
}
} // namespace

TEST_CASE("FingerprintLuaScript is content-sensitive") {
    CHECK(FingerprintLuaScript("print('hi')") == FingerprintLuaScript("print('hi')"));
    CHECK(FingerprintLuaScript("print('hi')") != FingerprintLuaScript("print('HI')"));
}

TEST_CASE("IsLuaScriptApproved requires an exact path + hash match") {
    const auto approvals = Approved("Hooks.lua", "-- v1\n");
    CHECK(IsLuaScriptApproved(approvals, "Hooks.lua", FingerprintLuaScript("-- v1\n")));
    // Same path, different content → not approved (must re-consent on change).
    CHECK_FALSE(IsLuaScriptApproved(approvals, "Hooks.lua", FingerprintLuaScript("-- v2 (tampered)\n")));
    // Different path → not approved.
    CHECK_FALSE(IsLuaScriptApproved(approvals, "Other.lua", FingerprintLuaScript("-- v1\n")));
}

TEST_CASE("DecideLuaConsent blocks an unknown script when enforced") {
    const std::vector<LuaScriptApproval> none;
    CHECK(DecideLuaConsent(true, none, "New.lua", FingerprintLuaScript("evil")) == LuaConsentVerdict::Blocked);
}

TEST_CASE("DecideLuaConsent approves a matching script when enforced") {
    const auto approvals = Approved("Setup.lua", "return {}");
    CHECK(DecideLuaConsent(true, approvals, "Setup.lua", FingerprintLuaScript("return {}")) ==
          LuaConsentVerdict::Approved);
}

TEST_CASE("DecideLuaConsent blocks a changed script even if the path was approved before") {
    const auto approvals = Approved("Setup.lua", "return {}");
    CHECK(DecideLuaConsent(true, approvals, "Setup.lua", FingerprintLuaScript("os.exit()")) ==
          LuaConsentVerdict::Blocked);
}

TEST_CASE("DecideLuaConsent kill-switch (enforced=false) approves everything") {
    const std::vector<LuaScriptApproval> none;
    CHECK(DecideLuaConsent(false, none, "Whatever.lua", FingerprintLuaScript("anything")) ==
          LuaConsentVerdict::Approved);
}

TEST_CASE("WithApproval adds a new fingerprint") {
    std::vector<LuaScriptApproval> approvals;
    approvals = WithApproval(approvals, "A.lua", FingerprintLuaScript("a"));
    REQUIRE(approvals.size() == 1);
    CHECK(IsLuaScriptApproved(approvals, "A.lua", FingerprintLuaScript("a")));
}

TEST_CASE("WithApproval replaces the prior fingerprint for the same path (no duplicates)") {
    std::vector<LuaScriptApproval> approvals;
    approvals = WithApproval(approvals, "A.lua", FingerprintLuaScript("v1"));
    approvals = WithApproval(approvals, "A.lua", FingerprintLuaScript("v2"));
    CHECK(approvals.size() == 1);
    CHECK_FALSE(IsLuaScriptApproved(approvals, "A.lua", FingerprintLuaScript("v1")));
    CHECK(IsLuaScriptApproved(approvals, "A.lua", FingerprintLuaScript("v2")));
}

TEST_CASE("WithoutApproval revokes a single path and leaves others") {
    std::vector<LuaScriptApproval> approvals;
    approvals = WithApproval(approvals, "A.lua", FingerprintLuaScript("a"));
    approvals = WithApproval(approvals, "B.lua", FingerprintLuaScript("b"));
    approvals = WithoutApproval(approvals, "A.lua");
    CHECK(approvals.size() == 1);
    CHECK_FALSE(IsLuaScriptApproved(approvals, "A.lua", FingerprintLuaScript("a")));
    CHECK(IsLuaScriptApproved(approvals, "B.lua", FingerprintLuaScript("b")));
}

// First-run UX: the same approved bytes run from a new Scripts/ folder (another build
// tree, worktree or install location) instead of showing "Lua script is not approved".
TEST_CASE("DecideLuaConsent approves the same approved bytes at a different path") {
    const auto approvals = Approved("C:/old-install/Scripts/SmatchetHooks.lua", "-- hooks v1\n");
    CHECK(DecideLuaConsent(true, approvals, "D:/new-install/Scripts/SmatchetHooks.lua",
                           FingerprintLuaScript("-- hooks v1\n")) == LuaConsentVerdict::Approved);
}

TEST_CASE("DecideLuaConsent still blocks changed bytes at a different path") {
    const auto approvals = Approved("C:/old-install/Scripts/SmatchetHooks.lua", "-- hooks v1\n");
    CHECK(DecideLuaConsent(true, approvals, "D:/new-install/Scripts/SmatchetHooks.lua",
                           FingerprintLuaScript("-- hooks v1 (edited)\n")) == LuaConsentVerdict::Blocked);
}

TEST_CASE("DecideLuaConsent blocks a changed script even when its old bytes are approved elsewhere") {
    std::vector<LuaScriptApproval> approvals;
    approvals = WithApproval(approvals, "A/Hooks.lua", FingerprintLuaScript("v1"));
    approvals = WithApproval(approvals, "B/Hooks.lua", FingerprintLuaScript("v1"));
    CHECK(DecideLuaConsent(true, approvals, "B/Hooks.lua", FingerprintLuaScript("v2")) == LuaConsentVerdict::Blocked);
}

TEST_CASE("IsLuaScriptContentApproved never matches an empty fingerprint") {
    const std::vector<LuaScriptApproval> approvals = {{"A.lua", ""}};
    CHECK_FALSE(IsLuaScriptContentApproved(approvals, "A.lua", ""));
}

TEST_CASE("WithoutApproval also revokes copies of the same bytes at other paths") {
    std::vector<LuaScriptApproval> approvals;
    approvals = WithApproval(approvals, "A/Hooks.lua", FingerprintLuaScript("same"));
    approvals = WithApproval(approvals, "B/Hooks.lua", FingerprintLuaScript("same"));
    approvals = WithApproval(approvals, "C/Other.lua", FingerprintLuaScript("other"));
    approvals = WithoutApproval(approvals, "A/Hooks.lua");
    REQUIRE(approvals.size() == 1);
    CHECK(approvals[0].Path == "C/Other.lua");
    CHECK(DecideLuaConsent(true, approvals, "B/Hooks.lua", FingerprintLuaScript("same")) == LuaConsentVerdict::Blocked);
}

TEST_CASE("DecideLuaConsent binds a content match to the script's file name") {
    // Approved RunLua.lua bytes copied over SmatchetHooks.lua must not become an approved startup hook.
    const auto approvals = Approved("C:/a/Scripts/RunLua.lua", "log_info('x')\n");
    CHECK(DecideLuaConsent(true, approvals, "C:/a/Scripts/SmatchetHooks.lua",
                           FingerprintLuaScript("log_info('x')\n")) == LuaConsentVerdict::Blocked);
    // File-name match is case-insensitive (Windows paths).
    CHECK(DecideLuaConsent(true, approvals, "D:\\b\\scripts\\runlua.LUA", FingerprintLuaScript("log_info('x')\n")) ==
          LuaConsentVerdict::Approved);
}

TEST_CASE("WithoutApproval with the current fingerprint revokes an approval recorded at the old folder") {
    // Approved at the old install; revoked from the new one, where no entry exists for the new path.
    const std::string sha = FingerprintLuaScript("-- hooks\n");
    std::vector<LuaScriptApproval> approvals = Approved("C:/old/Scripts/SmatchetHooks.lua", "-- hooks\n");
    approvals = WithoutApproval(approvals, "D:/new/Scripts/SmatchetHooks.lua", sha);
    CHECK(approvals.empty());
    CHECK(DecideLuaConsent(true, approvals, "D:/new/Scripts/SmatchetHooks.lua", sha) == LuaConsentVerdict::Blocked);
}

TEST_CASE("LuaChunkTextForLoad strips a BOM and a shebang line like luaL_loadfilex, keeping line numbers") {
    CHECK(LuaChunkTextForLoad("return 1\n") == "return 1\n");
    CHECK(LuaChunkTextForLoad("\xEF\xBB\xBFreturn 1\n") == "return 1\n");
    // Shebang dropped, its newline kept so the next line is still line 2.
    CHECK(LuaChunkTextForLoad("#!/usr/bin/lua\nreturn 1\n") == "\nreturn 1\n");
    CHECK(LuaChunkTextForLoad("\xEF\xBB\xBF#!/usr/bin/lua\nreturn 1\n") == "\nreturn 1\n");
    CHECK(LuaChunkTextForLoad("#only a comment") == "");
    CHECK(LuaChunkTextForLoad("") == "");
}

TEST_CASE("RevokeGate: a run approved before or during a revoke never goes ahead") {
    RevokeGate gate;

    SUBCASE("snapshot before the revoke, run checked after it") {
        const std::uint64_t snap = gate.Snapshot();
        {
            const RevokeGate::Scope revoking(gate);
        }
        CHECK_FALSE(gate.MayRunApprovedFrom(snap));
    }
    SUBCASE("snapshot before the revoke, run checked while it is in flight") {
        const std::uint64_t snap = gate.Snapshot();
        const RevokeGate::Scope revoking(gate);
        CHECK_FALSE(gate.MayRunApprovedFrom(snap));
    }
    SUBCASE("snapshot during the revoke, run checked after its write but before it returns") {
        // The interleaving: revoke starts, the worker snapshots and approves, the revoke's write
        // removes that approval, and the UI thread checks the queued run before the revoke returns.
        const RevokeGate::Scope revoking(gate);
        const std::uint64_t snap = gate.Snapshot();
        CHECK_FALSE(gate.MayRunApprovedFrom(snap));
    }
    SUBCASE("snapshot during the revoke, run checked after it returned") {
        std::uint64_t snap = 0;
        {
            const RevokeGate::Scope revoking(gate);
            snap = gate.Snapshot();
        }
        CHECK_FALSE(gate.MayRunApprovedFrom(snap));
    }
    SUBCASE("snapshot after the revoke returned: a later approve stands") {
        {
            const RevokeGate::Scope revoking(gate);
        }
        const std::uint64_t snap = gate.Snapshot();
        CHECK(gate.MayRunApprovedFrom(snap));
    }
    SUBCASE("overlapping revokes: in flight until the last one returns") {
        const std::uint64_t snap = gate.Snapshot();
        const RevokeGate::Scope first(gate);
        {
            const RevokeGate::Scope second(gate);
            CHECK_FALSE(gate.MayRunApprovedFrom(gate.Snapshot()));
        }
        CHECK_FALSE(gate.MayRunApprovedFrom(gate.Snapshot()));
        CHECK_FALSE(gate.MayRunApprovedFrom(snap));
    }
}

TEST_CASE("WithoutApprovalsForBasename drops every approval with that file name, at any folder") {
    const std::vector<LuaScriptApproval> approvals = {
        {"C:/old-install/Scripts/SmatchetHooks.lua", "aaa"},
        {"D:/new/scripts/smatchethooks.LUA", "bbb"},
        {"C:/old-install/Scripts/RunLua.lua", "ccc"},
    };
    const std::vector<LuaScriptApproval> out =
        WithoutApprovalsForBasename(approvals, "E:/moved/Scripts/SmatchetHooks.lua");
    REQUIRE(out.size() == 1u);
    CHECK(out[0].Path == "C:/old-install/Scripts/RunLua.lua");
    // The old-folder copy can no longer authorize those bytes at the new path.
    CHECK_FALSE(IsLuaScriptContentApproved(out, "E:/moved/Scripts/SmatchetHooks.lua", "aaa"));
}
