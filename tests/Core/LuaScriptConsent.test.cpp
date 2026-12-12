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

TEST_CASE("RevokeGenerationScope: a generation read before or during a revoke no longer matches after it") {
    std::atomic<std::uint64_t> generation{0};
    const std::uint64_t before = generation.load();
    std::uint64_t during = 0;
    {
        const RevokeGenerationScope revoking(generation);
        // A worker reading here approves while the revoke's write is still to come; the write can
        // then remove that approval, so its queued run must be skipped.
        during = generation.load();
        CHECK(during != before);
    }
    CHECK(generation.load() != before);
    CHECK(generation.load() != during);
    // A read after the revoke belongs to a later approve: nothing moves until the next revoke.
    const std::uint64_t after = generation.load();
    CHECK(generation.load() == after);
}
